#include "BLEMouse.hpp"
#include "Ble.hpp"
#include "Settings.hpp"   // Bluetooth switch, status-bar Bluetooth icon, wake-lock
#include <cstring>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "host/ble_hs.h"

extern "C" {
    LV_IMG_DECLARE(trackpad_icon);
}

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "BLEMouse"
#include "esp_lib_utils.h"


// Report ID 1 = mouse (4 bytes: buttons, dx, dy, wheel)
// Report ID 2 = consumer control (2 bytes: 16-bit usage code)
static const uint8_t HID_REPORT_MAP[] = {
    // ---- Mouse (Report ID 1) ----
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01, 0x09, 0x01,
    0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00,
    0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01,
    0x75, 0x05, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03,
    0x81, 0x06, 0xC0, 0xC0,
    // ---- Consumer Control (Report ID 2) ----
    0x05, 0x0C,                    // Usage Page (Consumer)
    0x09, 0x01,                    // Usage (Consumer Control)
    0xA1, 0x01,                    // Collection (Application)
    0x85, 0x02,                    //   Report ID (2)
    0x15, 0x00,                    //   Logical Min (0)
    0x26, 0xFF, 0x03,              //   Logical Max (0x3FF)
    0x19, 0x00,                    //   Usage Min (0)
    0x2A, 0xFF, 0x03,              //   Usage Max (0x3FF)
    0x75, 0x10,                    //   Report Size (16)
    0x95, 0x01,                    //   Report Count (1)
    0x81, 0x00,                    //   Input (Data,Array,Abs)
    0xC0,                          // End Collection
};
static const uint8_t HID_INFO[] = { 0x11, 0x01, 0x00, 0x02 };
static const uint8_t HID_BOOT_FLAGS = 0;

// Value handles, set by NimBLE when the Ble component registers gatt_svcs.
static uint16_t s_input_h      = 0;
static uint16_t s_consumer_h   = 0;
static uint16_t s_boot_in_h    = 0;
static uint8_t  s_proto_mode  = 1;
static uint8_t  s_ctrl_pt     = 0;
static const uint8_t REPORT_ID = 1;
static const uint8_t REPORT_TYPE_INPUT = 1;

static int access_cb(uint16_t, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        switch (uuid) {
        case 0x2A4A: os_mbuf_append(ctxt->om, HID_INFO, sizeof(HID_INFO)); return 0;
        case 0x2A4B: os_mbuf_append(ctxt->om, HID_REPORT_MAP, sizeof(HID_REPORT_MAP)); return 0;
        case 0x2A4E: os_mbuf_append(ctxt->om, &s_proto_mode, 1); return 0;
        case 0x2A4D: { uint8_t z[4] = {0}; os_mbuf_append(ctxt->om, z, 4); return 0; }
        case 0x2A33: { uint8_t z[3] = {0}; os_mbuf_append(ctxt->om, z, 3); return 0; }
        }
    } else if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (uuid == 0x2A4E) { uint16_t l; ble_hs_mbuf_to_flat(ctxt->om, &s_proto_mode, 1, &l); return 0; }
        if (uuid == 0x2A4C) { uint16_t l; ble_hs_mbuf_to_flat(ctxt->om, &s_ctrl_pt, 1, &l); return 0; }
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int report_ref_mouse_cb(uint16_t, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_DSC) {
        uint8_t v[2] = { 1 /*Report ID*/, REPORT_TYPE_INPUT };
        os_mbuf_append(ctxt->om, v, 2);
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int report_ref_consumer_cb(uint16_t, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_DSC) {
        uint8_t v[2] = { 2 /*Report ID*/, REPORT_TYPE_INPUT };
        os_mbuf_append(ctxt->om, v, 2);
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const ble_uuid16_t UUID_HID         = BLE_UUID16_INIT(0x1812);
static const ble_uuid16_t UUID_HID_INFO    = BLE_UUID16_INIT(0x2A4A);
static const ble_uuid16_t UUID_REPORT_MAP  = BLE_UUID16_INIT(0x2A4B);
static const ble_uuid16_t UUID_REPORT      = BLE_UUID16_INIT(0x2A4D);
static const ble_uuid16_t UUID_BOOT_MOUSE  = BLE_UUID16_INIT(0x2A33);
static const ble_uuid16_t UUID_PROTO_MODE  = BLE_UUID16_INIT(0x2A4E);
static const ble_uuid16_t UUID_CTRL_PT     = BLE_UUID16_INIT(0x2A4C);
static const ble_uuid16_t UUID_REPORT_REF  = BLE_UUID16_INIT(0x2908);

static const struct ble_gatt_dsc_def report_dsc_mouse[] = {
    { .uuid = (ble_uuid_t *)&UUID_REPORT_REF, .att_flags = BLE_ATT_F_READ, .access_cb = report_ref_mouse_cb },
    { 0 },
};
static const struct ble_gatt_dsc_def report_dsc_consumer[] = {
    { .uuid = (ble_uuid_t *)&UUID_REPORT_REF, .att_flags = BLE_ATT_F_READ, .access_cb = report_ref_consumer_cb },
    { 0 },
};

static const struct ble_gatt_chr_def hid_chrs[] = {
    { .uuid = (ble_uuid_t *)&UUID_HID_INFO,    .access_cb = access_cb, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC },
    { .uuid = (ble_uuid_t *)&UUID_REPORT_MAP,  .access_cb = access_cb, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC },
    { .uuid = (ble_uuid_t *)&UUID_PROTO_MODE,  .access_cb = access_cb, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP },
    { .uuid = (ble_uuid_t *)&UUID_CTRL_PT,     .access_cb = access_cb, .flags = BLE_GATT_CHR_F_WRITE_NO_RSP },
    { .uuid = (ble_uuid_t *)&UUID_REPORT, .access_cb = access_cb, .descriptors = (struct ble_gatt_dsc_def *)report_dsc_mouse,    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &s_input_h },
    { .uuid = (ble_uuid_t *)&UUID_REPORT, .access_cb = access_cb, .descriptors = (struct ble_gatt_dsc_def *)report_dsc_consumer, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &s_consumer_h },
    { .uuid = (ble_uuid_t *)&UUID_BOOT_MOUSE,  .access_cb = access_cb, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY, .val_handle = &s_boot_in_h },
    { 0 }
};

static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = (ble_uuid_t *)&UUID_HID,
        .characteristics = hid_chrs,
    },
    { 0 },
};

static void send_mouse_report(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel = 0)
{
    const uint8_t r[4] = { buttons, (uint8_t)dx, (uint8_t)dy, (uint8_t)wheel };
    esp_brookesia::apps::Ble::notify(s_input_h, r, sizeof(r));
}

extern "C" void ble_mouse_send_consumer(uint16_t code)
{
    const uint8_t r[2] = { (uint8_t)(code & 0xFF), (uint8_t)((code >> 8) & 0xFF) };
    esp_brookesia::apps::Ble::notify(s_consumer_h, r, sizeof(r));
}

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"

static i2c_master_dev_handle_t s_tp_dev = nullptr;

// Read the FocalTech touch controller directly: TD_STATUS (0x02, low nibble =
// number of fingers) followed by the first two touch records (6 bytes each,
// 0x03..0x0E). LVGL only ever sees the first point and the controller is free
// to swap which finger comes first, so for scrolling we use the mean Y of all
// fingers instead of LVGL's point: that is stable across a swap.
//
// Returns the finger count (0 on error) and, when count > 0, their mean Y.
// Shares the BSP I2C bus with the esp_lcd_touch driver. Both run on the LVGL
// task, so the two readers never interleave.
static int read_touch(int *mean_y)
{
    if (s_tp_dev == nullptr) {
        i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
        if (!bus) return 0;
        i2c_device_config_t cfg = {};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address  = 0x38;   // FT5x06 family (FT3168 on this board)
        cfg.scl_speed_hz    = 400000;
        esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &s_tp_dev);
        if (err != ESP_OK) {
            static bool warned = false;
            if (!warned) { warned = true; ESP_UTILS_LOGW("touch dev add failed: %s", esp_err_to_name(err)); }
            s_tp_dev = nullptr;
            return 0;
        }
    }
    uint8_t reg = 0x02;                 // TD_STATUS, then P1 (0x03..0x08), P2 (0x09..0x0E)
    uint8_t buf[1 + 2 * 6] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_tp_dev, &reg, 1, buf, sizeof(buf), 50);
    if (err != ESP_OK) {
        ESP_UTILS_LOGD("touch read failed: %s", esp_err_to_name(err));
        return 0;
    }
    int n = buf[0] & 0x0F;
    if (n <= 0 || n > 5) return 0;
    int use = (n > 2) ? 2 : n;
    int sum_y = 0;
    for (int i = 0; i < use; i++) {
        const uint8_t *p = &buf[1 + i * 6];
        // Same decode as esp_lcd_touch_ft5x06: Y = (P_YH & 0x0F) << 8 | P_YL
        sum_y += (((int)p[2] & 0x0F) << 8) | p[3];
    }
    if (mean_y) *mean_y = sum_y / use;
    return n;
}

static int read_finger_count(void)
{
    return read_touch(nullptr);
}

namespace esp_brookesia::apps {

static constexpr char APP_NAME[] = "BLE Mouse";

BLEMouse *BLEMouse::_instance = nullptr;

BLEMouse *BLEMouse::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) _instance = new BLEMouse(use_status_bar, use_navigation_bar);
    return _instance;
}

BLEMouse::BLEMouse(bool use_status_bar, bool use_navigation_bar)
    : App(APP_NAME, &trackpad_icon,
          true, use_status_bar, use_navigation_bar)
{
    // Horizontal drags from the pad edges are cursor moves, not "back". The
    // bottom-edge swipe (home / recents) still leaves the app.
    disableNavigationGestureBack();
}

BLEMouse::~BLEMouse() { _instance = nullptr; }

bool BLEMouse::init()
{
    // App inits run in registry order, which is not defined: make sure the
    // saved config is loaded before reading the Bluetooth switch.
    Settings::ensureLoaded();
    Ble::addServices(gatt_svcs);                  // before the stack starts
    Ble::setAdvertising(0x1812, 0x03C2);          // HID service, mouse appearance
    Ble::addListener(&BLEMouse::onConnectionChanged);
    if (!Settings::cfg.bluetooth.enabled) {
        ESP_UTILS_LOGI("Bluetooth disabled in Settings, stack not started");
        return true;
    }
    // Off the boot path; a Wi-Fi start queued later by Settings::init() comes after Bluetooth.
    Ble::startInBackground();
    return true;
}

bool BLEMouse::deinit() { return true; }

bool BLEMouse::run()
{
    claimButton();
    if (!Ble::isRunning()) {
        ESP_UTILS_LOGW("Bluetooth is off (Settings > Bluetooth); the pad will not send anything");
    }
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x030303), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    _pad = lv_obj_create(scr);
    lv_obj_set_size(_pad, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(_pad, lv_color_hex(0x030303), 0);
    lv_obj_set_style_border_width(_pad, 0, 0);
    lv_obj_set_style_radius(_pad, 0, 0);
    lv_obj_clear_flag(_pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(_pad, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(_pad, &BLEMouse::onPadPress,    LV_EVENT_PRESSED,  this);
    lv_obj_add_event_cb(_pad, &BLEMouse::onPadPressing, LV_EVENT_PRESSING, this);
    lv_obj_add_event_cb(_pad, &BLEMouse::onPadRelease,  LV_EVENT_RELEASED, this);

    // Scroll strip hint along the right edge. Not clickable, so presses on it
    // are delivered to _pad and classified in onPadPress().
    _strip = lv_obj_create(_pad);
    lv_obj_set_size(_strip, SCROLL_STRIP_PX, lv_pct(100));
    lv_obj_align(_strip, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(_strip, lv_color_hex(0x141414), 0);
    lv_obj_set_style_bg_opa(_strip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(_strip, 0, 0);
    lv_obj_set_style_radius(_strip, 0, 0);
    lv_obj_set_style_pad_all(_strip, 0, 0);
    lv_obj_clear_flag(_strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(_strip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *strip_lbl = lv_label_create(_strip);
    lv_label_set_text(strip_lbl, LV_SYMBOL_UP "\n\n" LV_SYMBOL_DOWN);
    lv_obj_set_style_text_color(strip_lbl, lv_color_hex(0x3A3A3A), 0);
    lv_obj_set_style_text_align(strip_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(strip_lbl);

    // _lbl_status = lv_label_create(scr);
    // lv_obj_set_style_text_color(_lbl_status, lv_color_white(), 0);
    // lv_obj_set_style_text_font(_lbl_status, &lv_font_montserrat_18, 0);
    // lv_obj_align(_lbl_status, LV_ALIGN_BOTTOM_MID, 0, 0);
    // lv_label_set_text(_lbl_status, Ble::isConnected() ? "Connected" : "Advertising...");

    refreshStatusIcon();

    _poll = lv_timer_create(&BLEMouse::onPollTimer, 30, this);
    Settings::sleep_locked = true;     // hold wake-lock while mouse is used
    return true;
}

bool BLEMouse::back()
{
    notifyCoreClosed();
    return true;
}

bool BLEMouse::pause()
{
    UserButton::release(this);
    return true;
}

bool BLEMouse::resume()
{
    claimButton();
    refreshStatusIcon();
    return true;
}

void BLEMouse::claimButton()
{
    UserButton::claim(this);
    _btn_presses = UserButton::pressCount();   // a press already held is no click
    _btn_armed = false;
}

bool BLEMouse::close()
{
    UserButton::release(this);
    _pad = nullptr;
    _strip = nullptr;
    _lbl_status = nullptr;
    _poll = nullptr;
    _has_last = false;
    return true;
}

// ---------------------------------------------------------------------------
// Pad gestures
//   1 finger drag        -> cursor move
//   quick tap (1 finger) -> left click      (< TAP_MAX_US, < TAP_MAX_MOVE_PX)
//   2 finger drag        -> wheel scroll    (slide down = scroll down)
//   right-strip drag     -> wheel scroll
// No left/right edge "back" swipe (Brookesia's is off for this app, see the
// constructor); leave with the bottom-edge swipe.
//
// LVGL only ever reports one pointer (the touch driver's first point), so the
// second finger is detected by reading the FT5x06 touch-count register
// directly (read_finger_count()). Once a second finger has been seen the
// whole press is treated as a scroll gesture, even if one finger lifts
// early: that avoids a cursor jump when the reported point swaps fingers.
// ---------------------------------------------------------------------------

void BLEMouse::onPadPress(lv_event_t *e)
{
    auto *self = static_cast<BLEMouse *>(lv_event_get_user_data(e));
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t p; lv_indev_get_point(ind, &p);
    self->_last_point   = p;
    self->_start_point  = p;
    self->_has_last     = true;
    self->_press_us      = esp_timer_get_time();
    self->_move_total    = 0;
    self->_scroll_accum  = 0;
    self->_scroll_last_y = -1;
    {
        int my = 0;
        self->_two_finger = (read_touch(&my) >= 2);
        if (self->_two_finger) self->_scroll_last_y = my;
    }
    int w = lv_obj_get_width(self->_pad);
    // Press in the right-edge strip = one-finger scroll gesture.
    self->_strip_scroll = (p.x >= w - SCROLL_STRIP_PX);
    self->_strip_last_y = p.y;
}

void BLEMouse::onPadPressing(lv_event_t *e)
{
    auto *self = static_cast<BLEMouse *>(lv_event_get_user_data(e));
    if (!self->_has_last) return;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t p; lv_indev_get_point(ind, &p);

    int raw_dx = p.x - self->_last_point.x;
    int raw_dy = p.y - self->_last_point.y;

    // Finger count + mean Y straight from the controller (see read_touch()).
    int mean_y = 0;
    int fingers = read_touch(&mean_y);

    // Diagnostic: log every change of the reported finger count. If this never
    // prints "fingers=2" with two fingers on the glass, the FT3168 firmware is
    // in its 1-point + gesture mode and two-finger scroll cannot work; use the
    // right-edge strip instead.
    {
        static int s_last_fingers = -1;
        if (fingers != s_last_fingers) {
            s_last_fingers = fingers;
            ESP_UTILS_LOGI("touch: fingers=%d", fingers);
        }
    }

    // Latch scroll mode as soon as a second finger shows up.
    if (!self->_two_finger && fingers >= 2) {
        self->_two_finger    = true;
        self->_scroll_accum  = 0;
        self->_scroll_last_y = mean_y;   // start measuring from here, not from the landing jump
        self->_last_point    = p;
        ESP_UTILS_LOGD("scroll: start (fingers=%d, y=%d)", fingers, mean_y);
        return;
    }

    if (self->_two_finger) {
        self->_last_point = p;           // keep the cursor path in sync for the release handler
        if (fingers < 2) {
            // One finger lifted early: stay in scroll mode but stop measuring
            // until both are back, so the remaining finger does not scroll.
            self->_scroll_last_y = -1;
            return;
        }
        if (self->_scroll_last_y < 0) {  // first sample after a resync
            self->_scroll_last_y = mean_y;
            return;
        }
        int dy = mean_y - self->_scroll_last_y;
        self->_scroll_last_y = mean_y;
        if (dy > SCROLL_JUMP_PX || dy < -SCROLL_JUMP_PX) return;   // glitch, ignore

        self->_scroll_accum += dy;
        int notches = self->_scroll_accum / SCROLL_STEP_PX;   // truncates toward zero
        if (notches != 0) {
            self->_scroll_accum -= notches * SCROLL_STEP_PX;
            // HID wheel: +1 = scroll up. Sliding the fingers down scrolls down.
            int wheel = -notches;
            if (wheel > 127)  wheel = 127;
            if (wheel < -127) wheel = -127;
            ESP_UTILS_LOGD("scroll: dy=%d wheel=%d", dy, wheel);
            send_mouse_report(0, 0, 0, (int8_t)wheel);
        }
        return;
    }

    // Right-edge strip: one-finger vertical drag = wheel.
    if (self->_strip_scroll) {
        int dy = p.y - self->_strip_last_y;
        self->_strip_last_y = p.y;
        self->_last_point   = p;
        self->_scroll_accum += dy;
        int notches = self->_scroll_accum / SCROLL_STEP_PX;
        if (notches != 0) {
            self->_scroll_accum -= notches * SCROLL_STEP_PX;
            int wheel = -notches;            // slide down = scroll down
            if (wheel > 127)  wheel = 127;
            if (wheel < -127) wheel = -127;
            send_mouse_report(0, 0, 0, (int8_t)wheel);
        }
        return;
    }

    // Single finger: cursor move.
    int dx = (int)(raw_dx * MOVE_GAIN);
    int dy = (int)(raw_dy * MOVE_GAIN);
    if (dx > 127) dx = 127;
    if (dx < -127) dx = -127;
    if (dy > 127) dy = 127;
    if (dy < -127) dy = -127;
    if (dx != 0 || dy != 0) {
        self->_move_total += (raw_dx < 0 ? -raw_dx : raw_dx) + (raw_dy < 0 ? -raw_dy : raw_dy);
        send_mouse_report(0, (int8_t)dx, (int8_t)dy);
        self->_last_point = p;
    }
}

void BLEMouse::onPadRelease(lv_event_t *e)
{
    auto *self = static_cast<BLEMouse *>(lv_event_get_user_data(e));
    self->_has_last = false;

    const int64_t held_us = esp_timer_get_time() - self->_press_us;
    const bool strip_drag = self->_strip_scroll && self->_scroll_accum != 0;
    const bool tap = !self->_two_finger && !strip_drag &&
                     held_us < TAP_MAX_US &&
                     self->_move_total < TAP_MAX_MOVE_PX;

    // Quick, still, single-finger tap = left click (press + release).
    if (tap) {
        send_mouse_report(0x01, 0, 0);
        send_mouse_report(0x00, 0, 0);
    }

    self->_two_finger   = false;
    self->_strip_scroll = false;
}

void BLEMouse::onPollTimer(lv_timer_t *t)
{
    auto *self = static_cast<BLEMouse *>(lv_timer_get_user_data(t));
    if (!UserButton::isOwner(self)) return;

    const uint32_t presses = UserButton::pressCount();
    const bool pressed = UserButton::isPressed();
    if (presses != self->_btn_presses) {
        self->_btn_presses = presses;
        self->_btn_press_us = esp_timer_get_time();
        self->_btn_armed = true;
    }
    if (!self->_btn_armed) return;
    if (!pressed) {                                                   // short press: left click
        send_mouse_report(0x01, 0, 0);
        send_mouse_report(0x00, 0, 0);
        self->_btn_armed = false;
    } else if (esp_timer_get_time() - self->_btn_press_us >= LONG_PRESS_US) {   // right click
        send_mouse_report(0x02, 0, 0);
        send_mouse_report(0x00, 0, 0);
        self->_btn_armed = false;
    }
}

void BLEMouse::refreshStatusIcon()
{
    // The Wi-Fi icon used to mirror the BLE link here. The status bar now has
    // its own Bluetooth icon (Settings), and the Wi-Fi icon follows the Wi-Fi /
    // ESP-NOW switches. Caller holds the LVGL lock.
    Settings::setBluetoothConnected(Ble::isConnected());
}

void BLEMouse::onConnectionChanged(bool connected, void *)
{
    // Ble listener: NimBLE host task, or the caller of Ble::stop(). LVGL is not
    // thread safe: take the port lock (recursive, held by the LVGL task around
    // lv_timer_handler()). The status-bar icon is Settings' own listener.
    if (_instance == nullptr || _instance->_lbl_status == nullptr) return;
    if (!bsp_display_lock(1000)) {
        ESP_UTILS_LOGW("BLE state change: LVGL lock timeout, UI not updated");
        return;
    }
    if (_instance != nullptr && _instance->_lbl_status != nullptr) {
        lv_label_set_text(_instance->_lbl_status, connected ? "Connected" : "Advertising...");
    }
    bsp_display_unlock();
}

ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, BLEMouse, APP_NAME, []()
{
    return std::shared_ptr<BLEMouse>(BLEMouse::requestInstance(), [](BLEMouse *p) {});
})

} // namespace esp_brookesia::apps
