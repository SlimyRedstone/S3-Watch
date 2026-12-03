/*
 * Settings app - persistent config on SD, AXP2101 -> status-bar battery icon,
 * vibration motor, and the glue between the EEZ-generated menu (ui/) and the
 * hardware. See Settings.hpp for the JSON layout.
 */
#include "Settings.hpp"
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <mutex>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "bsp/esp-bsp.h"
#include "bsp_board_extra.h"
#include "screen.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "mbedtls/sha256.h"                             // settings sync hash
#include "src/display/lv_display_private.h"            // perf_label / perf timer (no public toggle), rendering_in_progress
#if LV_USE_PERF_MONITOR
#include "src/others/sysmon/lv_sysmon_private.h"
#endif

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Settings"
#include "esp_lib_utils.h"

// XPowersLib: select AXP2101 chip and pull in templated header.
#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"


// ---------------------------------------------------------------------------
// File-scope PMU singleton + I2C device. Independent from ClockApp's PMU
// instance: each app gets its own dev handle on the shared bus, both can
// read the AXP2101 at 0x34 in parallel without conflict.
// ---------------------------------------------------------------------------
static XPowersPMU              s_pmu;
static bool                    s_pmu_inited = false;
static i2c_master_dev_handle_t s_pmu_dev    = nullptr;

// The C bridge below lives outside the namespace; pull the class in.
using esp_brookesia::apps::Settings;

// Text of the label that sits in the same menu row as `widget`. The generated
// create_slider()/create_switch() build: menu cont { [icon image], label, widget }.
static const char *row_label_text(lv_obj_t *widget)
{
    lv_obj_t *row = widget ? lv_obj_get_parent(widget) : nullptr;
    if (row == nullptr) return "";
    uint32_t n = lv_obj_get_child_count(row);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(row, (int32_t)i);
        if (lv_obj_check_type(c, &lv_label_class)) {
            const char *t = lv_label_get_text(c);
            return t ? t : "";
        }
    }
    return "";
}

// Row titles exactly as the generated ui/screens.c writes them. They are the
// only handle the generated code gives us: every slider shares one callback
// with no user data, and the switch callback never calls the setters.
static constexpr const char *ROW_BRIGHTNESS      = "Brightness";
static constexpr const char *ROW_DIM             = "Dim screen on light sleep";
static constexpr const char *ROW_BTN_WAKE        = "User button wake-up";
static constexpr const char *ROW_NO_SLEEP_CHARGE = "Disable sleep when charging";
static constexpr const char *ROW_SMART_SHUTDOWN  = "Smart Shutdown";
static constexpr const char *ROW_LS_BRIGHTNESS   = "Brightness (Light Sleep)";
static constexpr const char *ROW_LS_DELAY        = "Time before light sleep";
static constexpr const char *ROW_DS_DELAY        = "Time before deep sleep";
static constexpr const char *ROW_VIBRATIONS      = "Vibrations";
static constexpr const char *ROW_VOLUME          = "Volume";
static constexpr const char *ROW_WIFI            = "Enable WiFi";
static constexpr const char *ROW_WIFI_BOOT_OFF   = "Disable WiFi on boot";
static constexpr const char *IP_LABEL_PREFIX     = "IP Address: ";   // get_wifi_ip_address() text, found again by it
static constexpr const char *ROW_BLUETOOTH       = "Enable Bluetooth";
static constexpr const char *ROW_ESPNOW          = "Enable ESP-Now";
static constexpr const char *ROW_PERF_COUNTER    = "Enable Performance counter";
static constexpr const char *ROW_FULL_REFRESH    = "Enable Full Refresh";
static constexpr const char *ROW_BATTERY_PERCENT = "Display percentage";

extern "C" {
    #include "settings_ui_bridge.h"   // prototypes missing from generated actions.h
    #include "ui.h"
    #include "vars.h"
    #include "styles.h"
    #include "structs.h"
    #include "images.h"
    #include "fonts.h"
    #include "screens.h"
    LV_IMG_DECLARE(settings_icon);
    LV_IMG_DECLARE(sd_card_icon);
    LV_IMG_DECLARE(bluetooth_icon_2);   // 16x16, same size as the SD icon

    // EEZ-generated screens.c calls these C getters/setters. They are plain
    // views over the persistent Settings::cfg (declared inside
    // namespace esp_brookesia::apps, hence the using-declaration above).
    char version_text[64] = {0};

    bool get_dim_screen_value(void)            { return Settings::cfg.display.dim_screen; }
    void set_dim_screen_value(bool value)      { Settings::cfg.display.dim_screen = value; }

    bool get_user_wake_up_button_value(void)   { return Settings::cfg.display.user_button_wake_up; }
    void set_user_wake_up_button_value(bool v) { Settings::cfg.display.user_button_wake_up = v; }

    bool get_sleep_charge_button_value(void)   { return Settings::cfg.display.disable_sleep_on_charge; }
    void set_sleep_charge_button_value(bool v) { Settings::cfg.display.disable_sleep_on_charge = v; }

    // Display > "Smart Shutdown". The switch is on/off, the setting is hours
    // (0 = off): off -> 0, on -> the last hours used this session (a value
    // hand-edited in the file survives an off/on), else the default (4 h).
    bool get_smart_shutdown_value(void)        { return Settings::cfg.display.smart_shutdown_h > 0; }
    void set_smart_shutdown_value(bool on)     {
        static int s_last_h = Settings::SMART_SHUTDOWN_DEFAULT_H;
        int &h = Settings::cfg.display.smart_shutdown_h;
        if (h > 0) s_last_h = h;
        h = on ? s_last_h : 0;
    }

    bool get_vibrations_value(void)            { return Settings::cfg.audio.vibrations; }
    void set_vibrations_value(bool value)      { Settings::cfg.audio.vibrations = value; }

    bool get_wifi_value(void)                  { return Settings::cfg.wifi.enabled; }
    void set_wifi_value(bool value)            {
        Settings::cfg.wifi.enabled = value;
        Settings::applyWifi();                         // connect / stand by / stop, per wifi.disabled_on_boot
        Settings::refreshWifiIcon();
    }

    // WiFi > "Disable WiFi on boot". Same rule as at boot: off -> connect now
    // (if Wi-Fi is enabled); on -> standby, radio off once no app needs it.
    bool get_wifi_disable_on_boot_value(void)  { return Settings::cfg.wifi.disabled_on_boot; }
    void set_wifi_disable_on_boot_value(bool v) {
        Settings::cfg.wifi.disabled_on_boot = v;
        Settings::applyWifi();
    }

    // WiFi > IP address row. Static buffer: lv_label_set_text() copies it.
    // Settings::refreshIpLabel() keeps the row current while the menu is open.
    const char *get_wifi_ip_address(void) {
        static char txt[48];
        char ip[16];
        if (Settings::wifiIpText(ip, sizeof(ip))) {
            snprintf(txt, sizeof(txt), "%s%s", IP_LABEL_PREFIX, ip);
        } else {
            snprintf(txt, sizeof(txt), "%s%s", IP_LABEL_PREFIX,
                     (Settings::wifiStatus() == Settings::WifiStatus::CONNECTING) ? "connecting..." : "not connected");
        }
        return txt;
    }

    bool get_bluetooth_value(void)             { return Settings::cfg.bluetooth.enabled; }
    void set_bluetooth_value(bool value)       {
        Settings::cfg.bluetooth.enabled = value;
        if (!Settings::applyBluetooth()) Settings::cfg.bluetooth.enabled = false;   // could not start: stay off
    }

    bool get_upgrade_value(void)               { return Settings::cfg.upgrade.enabled; }
    void set_upgrade_value(bool value)         { Settings::cfg.upgrade.enabled = value; }

    bool get_espnow_value(void)                { return Settings::cfg.espnow.enabled; }
    void set_espnow_value(bool value)          { Settings::cfg.espnow.enabled = value; Settings::refreshWifiIcon(); }

    bool get_battery_perc_text_value(void)     { return Settings::cfg.battery.show_percentage; }
    void set_battery_perc_text_value(bool v)   {
        Settings::cfg.battery.show_percentage = v;
        Settings::applyBatteryPercentage();
    }

    // Display > "Enable Full Refresh": whole-screen refreshes only (see Settings::applyFullRefresh()).
    bool get_full_refresh_value(void)          { return Settings::cfg.display.full_refresh; }
    void set_full_refresh_value(bool enable)   {
        Settings::cfg.display.full_refresh = enable;
        Settings::applyFullRefresh();
    }

    bool get_developer_performance_value(void)                { return Settings::cfg.developer.performance_counter; }
    void set_developer_performance_value(bool value)          {
        Settings::cfg.developer.performance_counter = value;
        Settings::applyPerformanceCounter();
    }

    const char *get_version_value(const char* prefix, const char *suffix) {
        // static: the generated UI keeps the returned pointer (label text),
        // a stack buffer here was a dangling pointer (-Wreturn-local-addr).
        static char txt[128] = {0};
        if (prefix == NULL) prefix = "";
        if (suffix == NULL) suffix = "";

        if (strlen(prefix) + strlen(suffix) > (sizeof(txt)/2)) return Settings::getVersionText();
        snprintf(txt, sizeof(txt), "%s%s%s", prefix, Settings::getVersionText(), suffix);
        return txt;
    }
    void set_version_value(const char * value) {
        // sizeof(value) was the pointer size (4), not the buffer size.
        strncpy(version_text, value, sizeof(version_text) - 1);
        version_text[sizeof(version_text) - 1] = 0;
    }

    // Every switch (LV_EVENT_CLICKED, fired after lv_switch has toggled its
    // CHECKED state) and the two plain buttons land here.
    void action_button_pressed(lv_event_t *e) {
        if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
        lv_obj_t *target = (lv_obj_t *)lv_event_get_target(e);
        if (target == NULL) return;

        if (lv_obj_check_type(target, &lv_switch_class)) {
            const bool  on   = lv_obj_has_state(target, LV_STATE_CHECKED);
            const char *name = row_label_text(target);
            if      (strcmp(name, ROW_DIM) == 0)             set_dim_screen_value(on);
            else if (strcmp(name, ROW_BTN_WAKE) == 0)        set_user_wake_up_button_value(on);
            else if (strcmp(name, ROW_NO_SLEEP_CHARGE) == 0) set_sleep_charge_button_value(on);
            else if (strcmp(name, ROW_SMART_SHUTDOWN) == 0)  set_smart_shutdown_value(on);
            else if (strcmp(name, ROW_VIBRATIONS) == 0)      { set_vibrations_value(on); if (on) Settings::vibrate(); }
            else if (strcmp(name, ROW_WIFI) == 0)            set_wifi_value(on);
            else if (strcmp(name, ROW_WIFI_BOOT_OFF) == 0)   set_wifi_disable_on_boot_value(on);
            else if (strcmp(name, ROW_BLUETOOTH) == 0) {
                set_bluetooth_value(on);
                if (on && !Settings::cfg.bluetooth.enabled) {
                    lv_obj_remove_state(target, LV_STATE_CHECKED);   // start refused: show it
                }
            }
            else if (strcmp(name, ROW_ESPNOW) == 0)          set_espnow_value(on);
            else if (strcmp(name, ROW_PERF_COUNTER) == 0)    set_developer_performance_value(on);
            else if (strcmp(name, ROW_FULL_REFRESH) == 0)    set_full_refresh_value(on);
            else if (strcmp(name, ROW_BATTERY_PERCENT) == 0) set_battery_perc_text_value(on);
            else { ESP_UTILS_LOGW("switch '%s' not mapped", name); return; }
            ESP_UTILS_LOGI("switch '%s' -> %d", name, (int)on);
            Settings::saveLater();
            return;
        }

        // Plain buttons carry a buttons_t id in their user data.
        buttons_t type = (buttons_t)(uintptr_t)lv_obj_get_user_data(target);
        switch (type) {
            case BUTTON_CHECK_UPDATES:
                ESP_UTILS_LOGI("Check updates button pressed");
                Settings::checkForUpdates();
                break;
            case BUTTON_UPDATE_TIME_RTC:
                ESP_UTILS_LOGI("Update time button pressed");
                Settings::syncTimeNtp();                 // asks for confirmation first
                break;
            case BUTTON_TEST:
                ESP_UTILS_LOGI("Test button pressed");
                Settings::vibrate();
                break;
            default:
                break;
        }
    }

    // Every slider (LV_EVENT_VALUE_CHANGED, continuous while dragging).
    void action_slider_changed(lv_event_t *e) {
        lv_obj_t *slider = (lv_obj_t *)lv_event_get_target(e);
        if (slider == NULL) return;
        const int   v    = (int)lv_slider_get_value(slider);
        const char *name = row_label_text(slider);

        if (strcmp(name, ROW_BRIGHTNESS) == 0) {
            Settings::cfg.display.brightness = v;
            Settings::applyBrightness();                 // live
        } else if (strcmp(name, ROW_LS_BRIGHTNESS) == 0) {
            Settings::cfg.display.light_sleep_brightness = v;
        } else if (strcmp(name, ROW_LS_DELAY) == 0) {
            Settings::cfg.display.light_sleep_delay_s = v;
        } else if (strcmp(name, ROW_DS_DELAY) == 0) {
            Settings::cfg.display.deep_sleep_delay_s = v;
        } else if (strcmp(name, ROW_VOLUME) == 0) {
            Settings::cfg.audio.volume = v;
            Settings::applyVolume();                     // live
        } else {
            ESP_UTILS_LOGW("slider '%s' not mapped", name);
            return;
        }
        Settings::saveLater();
    }


    /* static const char * kb_azerty_map[] = {"A", "Z", "E", "R", "T", "Y", "U", "I", "O", "P", LV_SYMBOL_BACKSPACE, "\n", "Q", "S", "D", "F", "G", "J", "K", "L", "M",  LV_SYMBOL_NEW_LINE, "\n", "W", "X", "C", "V", "B", "N", ",", ".", ":", "!", "?", "\n", LV_SYMBOL_CLOSE, " ",  " ", " ", LV_SYMBOL_OK, NULL };

    static const lv_buttonmatrix_ctrl_t kb_azerty_ctrl[] = {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 6, 4, 4, 4, 4, 4, 4, 4, 4, 4, 6, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 2, LV_BUTTONMATRIX_CTRL_HIDDEN | 2, 6, LV_BUTTONMATRIX_CTRL_HIDDEN | 2, 2 };

    static const char * kb_hex_map[] = { 
        " ", "1", "2", "3", " ", LV_SYMBOL_BACKSPACE, "\n",
        " ", "4", "5", "6", "0", "\n",
        " ", "7", "8", "9", " ", "\n",
        "A", "B", "C", "D", "E", "F", "\n",
        LV_SYMBOL_CLOSE, " ", " ", " ", LV_SYMBOL_OK, NULL
    
    }; */
}
static constexpr int SD_ICON_ID = 1001;
static constexpr int BT_ICON_ID = 1002;


static int pmu_reg_read(uint8_t /*addr*/, uint8_t reg, uint8_t *data, uint8_t len)
{
    if (s_pmu_dev == nullptr) return -1;
    return i2c_master_transmit_receive(s_pmu_dev, &reg, 1, data, len, 100) == ESP_OK ? 0 : -1;
}

static int pmu_reg_write(uint8_t /*addr*/, uint8_t reg, uint8_t *data, uint8_t len)
{
    if (s_pmu_dev == nullptr) return -1;
    uint8_t pkt[1 + 32];
    if (len > sizeof(pkt) - 1) return -1;
    pkt[0] = reg;
    if (len > 0 && data != nullptr) memcpy(&pkt[1], data, len);
    return i2c_master_transmit(s_pmu_dev, pkt, len + 1, 100) == ESP_OK ? 0 : -1;
}

static bool pmu_open()
{
    if (s_pmu_inited) return true;

    if (s_pmu_dev == nullptr) {
        i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
        if (bus == nullptr) return false;
        i2c_device_config_t i2c_cfg = {};
        i2c_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        i2c_cfg.device_address  = 0x34;  // AXP2101
        i2c_cfg.scl_speed_hz    = 400000;
        if (i2c_master_bus_add_device(bus, &i2c_cfg, &s_pmu_dev) != ESP_OK) {
            s_pmu_dev = nullptr;
            return false;
        }
    }

    if (!s_pmu.begin(AXP2101_SLAVE_ADDRESS, pmu_reg_read, pmu_reg_write)) {
        return false;
    }
    s_pmu.enableBattVoltageMeasure();
    s_pmu.enableSystemVoltageMeasure();
    s_pmu.enableVbusVoltageMeasure();                  // Battery > "USB voltage"
    s_pmu_inited = true;
    s_pmu.setPowerKeyPressOnTime(XPOWERS_POWERON_128MS);
    s_pmu.setPowerKeyPressOffTime(XPOWERS_POWEROFF_4S);
    s_pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_400MA);
    return true;
}

// ---------------------------------------------------------------------------
// cJSON helpers: tolerant reads with defaults and clamping.
// ---------------------------------------------------------------------------
static bool json_bool(cJSON *obj, const char *key, bool def)
{
    cJSON *v = cJSON_GetObjectItem(obj, key);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : def;
}

static int json_int(cJSON *obj, const char *key, int def, int lo, int hi)
{
    cJSON *v = cJSON_GetObjectItem(obj, key);
    int r = cJSON_IsNumber(v) ? v->valueint : def;
    if (r < lo) r = lo;
    if (r > hi) r = hi;
    return r;
}

// Non-empty, shorter than max_len, no spaces or control characters. extra:
// the only punctuation allowed besides letters and digits (nullptr: any
// printable ASCII, for a POSIX TZ string).
static bool ascii_token(const char *s, size_t max_len, const char *extra)
{
    const size_t n = strlen(s);
    if (n == 0 || n >= max_len) return false;
    for (const char *p = s; *p != '\0'; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7F) return false;
        const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (extra != nullptr && !alnum && strchr(extra, c) == nullptr) return false;
    }
    return true;
}

// time.timezone / time.posix: a POSIX TZ string, or "" (not set). Missing or
// invalid: def.
static void json_tz(cJSON *obj, const char *key, char *dst, size_t dst_len, const char *def)
{
    cJSON *v = cJSON_GetObjectItem(obj, key);
    if (cJSON_IsString(v) && (v->valuestring[0] == '\0' || ascii_token(v->valuestring, dst_len, nullptr))) {
        strlcpy(dst, v->valuestring, dst_len);
        return;
    }
    if (v != nullptr) {
        ESP_UTILS_LOGW("time.%s invalid (POSIX TZ, no spaces, < %u chars): \"%s\" used", key, (unsigned)dst_len, def);
    }
    strlcpy(dst, def, dst_len);
}

// strlcpy that never cuts a UTF-8 character in half (names may have accents).
static void copy_utf8(char *dst, size_t dst_len, const char *src)
{
    size_t n = strlen(src);
    if (n >= dst_len) {
        n = dst_len - 1;
        while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--;    // src[n] is a continuation byte
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

namespace esp_brookesia::apps {

static constexpr char APP_NAME[] = "Settings";

Settings *Settings::_instance = nullptr;
Settings::AppConfig Settings::cfg{};   // default-initialized
volatile bool Settings::sleep_locked = false;
volatile bool Settings::bluetooth_running = false;
bool Settings::_bt_connected  = false;
bool Settings::_bt_icon_shown = false;
Settings::BluetoothHandler Settings::_bt_handler = nullptr;
lv_timer_t *Settings::_save_timer = nullptr;
static constexpr size_t CFG_FILE_MAX = 8192; // 10 Wi-Fi networks with 64-char keys still fit

// SD card state, written by the "settings_sd" task, read from any task.
enum : int { SD_PENDING, SD_MOUNTED, SD_ABSENT };
static std::atomic<int>   s_sd_state{SD_PENDING};
static std::once_flag     s_load_once;
static StaticEventGroup_t s_sd_events_buf;
static EventGroupHandle_t s_sd_events = nullptr;     // SD_DONE_BIT: mount ended (card or not), sync done
static constexpr EventBits_t SD_DONE_BIT   = BIT0;
static constexpr uint32_t    SD_TASK_STACK = 6144;   // FAT, cJSON, NVS, status-bar icon: internal RAM, freed on exit
static constexpr UBaseType_t SD_TASK_PRIO  = 5;      // mostly waits on the card
static constexpr BaseType_t  SD_TASK_CORE  = 0;      // SDMMC interrupt on core 0, as when app_main mounted it

// SHA-256 digest of a settings text. All zero = none / unknown (also what a
// failed hash gives; a real all-zero digest does not happen).
struct TextHash {
    uint8_t b[32] = {};
    bool empty() const
    {
        for (uint8_t v : b) if (v != 0) return false;
        return true;
    }
    bool operator==(const TextHash &o) const { return memcmp(b, o.b, sizeof(b)) == 0; }
    bool operator!=(const TextHash &o) const { return !(*this == o); }
};

// save() (LVGL task, main task) vs the SD sync: one at a time. Guards the
// three hashes below. Empty = none / unknown in all three.
static std::mutex s_store_mux;
static TextHash s_sd_hash;                   // text the SD file holds (empty: unknown, write it)
static TextHash s_flash_hash;                // text the flash copy holds (empty: no copy / unknown)
static TextHash s_sync_hash;                 // NVS CFG_NVS_SYNC_KEY: text both held at the last sync
static constexpr const char *LEGACY_SYNC_KEY = "sync_hash";   // u32 FNV-1a, before SHA-256

static bool s_sd_icon_added = false;         // LVGL lock

// ---------------------------------------------------------------------------
// Config storage: flash copy (NVS, loaded at boot) + SD file (user-editable,
// synced in the background, see ensureLoaded()).
// ---------------------------------------------------------------------------

// SHA-256 of the text (hardware SHA unit through mbedTLS). Empty on failure.
static TextHash text_hash(const char *s)
{
    TextHash h;
    if (mbedtls_sha256((const unsigned char *)s, strlen(s), h.b, /*is224=*/0) != 0) {
        ESP_UTILS_LOGE("SHA-256 of the settings text failed");
        h = TextHash{};
    }
    return h;
}

static bool nvs_ready()
{
    static bool ok = false;
    if (ok) return true;
    esp_err_t e = nvs_flash_init();                     // ESP_OK when already done (BLEMouse, Podometer)
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_UTILS_LOGW("NVS partition unusable (%s): erased", esp_err_to_name(e));
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    ok = (e == ESP_OK);
    if (!ok) ESP_UTILS_LOGE("NVS init failed (%s): no settings copy in flash", esp_err_to_name(e));
    return ok;
}

// Whole file in a heap buffer (caller frees), nullptr if missing or empty.
// Heap, not stack: 8 KB on the settings_sd task's 6 KB stack would not fit.
static char *read_sd_file(const char *path, bool *exists)
{
    *exists = false;
    FILE *f = fopen(path, "r");
    if (f == nullptr) return nullptr;
    *exists = true;
    char *buf = (char *)calloc(1, CFG_FILE_MAX);
    if (buf == nullptr) {
        fclose(f);
        return nullptr;
    }
    const size_t n = fread(buf, 1, CFG_FILE_MAX - 1, f);
    fclose(f);
    if (n == CFG_FILE_MAX - 1) ESP_UTILS_LOGW("%s is larger than %u B, truncated", path, (unsigned)CFG_FILE_MAX);
    if (n == 0) {
        free(buf);
        return nullptr;
    }
    return buf;
}

// Flash copy in a heap buffer (caller frees), nullptr if there is none.
static char *read_flash_copy()
{
    if (!nvs_ready()) return nullptr;
    nvs_handle_t h;
    if (nvs_open(Settings::CFG_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return nullptr;   // never saved
    size_t len = 0;
    char *buf = nullptr;
    if (nvs_get_blob(h, Settings::CFG_NVS_KEY, nullptr, &len) == ESP_OK && len > 0 && len < CFG_FILE_MAX) {
        buf = (char *)calloc(1, len + 1);
        if (buf != nullptr && nvs_get_blob(h, Settings::CFG_NVS_KEY, buf, &len) != ESP_OK) {
            free(buf);
            buf = nullptr;
        }
    }
    nvs_close(h);
    return buf;
}

// Writes the flash copy unless it already holds this text (flash wear).
// text_h = text_hash(text); empty (hash failed) = always written. s_store_mux held.
static bool write_flash_copy(const char *text, const TextHash &text_h)
{
    if (!text_h.empty() && text_h == s_flash_hash) return true;
    if (!nvs_ready()) return false;

    nvs_handle_t h;
    esp_err_t e = nvs_open(Settings::CFG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, Settings::CFG_NVS_KEY, text, strlen(text));   // no terminator: read_flash_copy() adds it
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_UTILS_LOGE("Settings copy to flash failed (%s)", esp_err_to_name(e));
        return false;
    }
    s_flash_hash = text_h;
    ESP_UTILS_LOGI("Settings copied to flash");
    return true;
}

// Sync hash (CFG_NVS_SYNC_KEY), empty if never stored (or the old u32 key only).
static TextHash read_sync_hash()
{
    TextHash v;
    if (!nvs_ready()) return v;
    nvs_handle_t h;
    if (nvs_open(Settings::CFG_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return v;
    size_t len = sizeof(v.b);
    if (nvs_get_blob(h, Settings::CFG_NVS_SYNC_KEY, v.b, &len) != ESP_OK || len != sizeof(v.b)) v = TextHash{};
    nvs_close(h);
    return v;
}

// SD file and flash copy both hold text_h. s_store_mux held.
static bool store_sync_hash(const TextHash &text_h)
{
    if (text_h.empty()) return false;                   // hash failed: nothing to compare with later
    if (text_h == s_sync_hash) return true;
    if (!nvs_ready()) return false;
    nvs_handle_t h;
    esp_err_t e = nvs_open(Settings::CFG_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, Settings::CFG_NVS_SYNC_KEY, text_h.b, sizeof(text_h.b));
        nvs_erase_key(h, LEGACY_SYNC_KEY);              // old u32 entry; ESP_ERR_NVS_NOT_FOUND once gone
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_UTILS_LOGE("Settings sync hash not saved (%s)", esp_err_to_name(e));
        return false;
    }
    s_sync_hash = text_h;
    return true;
}

static bool write_sd_file(const char *text)
{
    FILE *f = fopen(Settings::CFG_PATH, "w");
    if (f == nullptr) {
        ESP_UTILS_LOGW("Settings save to SD failed: cannot open %s (card removed?)", Settings::CFG_PATH);
        return false;
    }
    const bool ok = (fputs(text, f) >= 0);
    if (fclose(f) != 0 || !ok) {
        ESP_UTILS_LOGW("Settings save to SD failed: write error");
        return false;
    }
    return true;
}

// Was: mount the SD card, then load. A card that had lost power (PMU off)
// takes ~2 s to answer, and app install waited for it. Now the flash copy
// loads at once and the card is handled by sdSync() in the background.
bool Settings::ensureLoaded()
{
    std::call_once(s_load_once, [] {
        nvs_ready();
        const char *source = nullptr;
        char *text = read_flash_copy();
        if (text != nullptr && loadFromText(text)) source = "flash";
        else if (text != nullptr) ESP_UTILS_LOGE("Settings copy in flash is not valid JSON");
        s_flash_hash = (text != nullptr) ? text_hash(text) : TextHash{};
        free(text);
        if (source == nullptr) {
            ESP_UTILS_LOGW("No saved settings: defaults");
            wifiListFromJson(nullptr);
        }
        applyTimezone();                            // before ClockApp::init() reads the RTC
        s_sync_hash = read_sync_hash();
        ESP_UTILS_LOGI("Settings source: %s (SD card: background)", (source != nullptr) ? source : "defaults");

        s_sd_events = xEventGroupCreateStatic(&s_sd_events_buf);
        if (xTaskCreatePinnedToCore(&Settings::sdSyncTask, "settings_sd", SD_TASK_STACK, nullptr, SD_TASK_PRIO,
                                    nullptr, SD_TASK_CORE) != pdPASS) {
            ESP_UTILS_LOGW("SD task not created: mounting inline");
            sdSync(/*show_icon=*/false);           // the caller may hold the LVGL lock, or wait on a task that does
        }
    });
    return isSdMounted();
}

void Settings::sdSyncTask(void *)
{
    sdSync(/*show_icon=*/true);
    vTaskDelete(nullptr);
}

void Settings::sdSync(bool show_icon)
{
    if (bsp_sdcard_mount() != ESP_OK) {
        s_sd_state = SD_ABSENT;
        ESP_UTILS_LOGW("SD card not mounted: settings from the copy in flash only");
    } else {
        // Read and parse outside the lock: save() from the UI does not wait for it.
        bool exists = false;
        char *text = read_sd_file(CFG_PATH, &exists);
        bool valid = false;
        if (text != nullptr) {
            cJSON *j = cJSON_Parse(text);
            valid = (j != nullptr);
            cJSON_Delete(j);
        }

        std::lock_guard<std::mutex> lock(s_store_mux);
        bool bring_in_line = true;
        const TextHash sd_h = valid ? text_hash(text) : TextHash{};
        if (valid && sd_h.empty()) {
            // Hash failed: an outside edit cannot be told apart. Neither
            // restart (could loop) nor overwrite the file now; the next
            // save() from the watch rewrites it (s_sd_hash unknown).
            ESP_UTILS_LOGE("%s not compared (hash failed): left as is", CFG_PATH);
            s_sd_hash = TextHash{};
            bring_in_line = false;
        } else if (valid) {
            // No sync hash yet (first boot with this firmware, or the old
            // FNV-1a one): both media were written with the same text, so the
            // flash copy stands in for it.
            const TextHash &base = !s_sync_hash.empty() ? s_sync_hash : s_flash_hash;
            s_sd_hash = sd_h;
            if (sd_h != base) {
                // Edited outside the watch: it becomes the internal copy.
                if (write_flash_copy(text, sd_h) && store_sync_hash(sd_h)) {
                    ESP_UTILS_LOGW("%s changed outside the watch: internal copy updated, restarting to apply it",
                                   CFG_PATH);
                    free(text);
                    esp_restart();
                }
                // Not restarting (no loop on a failing NVS), and not writing
                // cfg over the edit: the next save() from the watch will.
                ESP_UTILS_LOGE("%s changed outside the watch, but the internal copy could not be updated", CFG_PATH);
                bring_in_line = false;
            }
        } else if (exists) {
            // Bad hand edit, or a write cut by a power loss: kept for the user.
            remove(CFG_BAD_PATH);
            const bool kept = (rename(CFG_PATH, CFG_BAD_PATH) == 0);
            ESP_UTILS_LOGE("%s is not valid JSON%s", CFG_PATH, kept ? ", renamed to .settings.bad.json" : "");
            s_sd_hash = TextHash{};
        } else {
            s_sd_hash = TextHash{};                     // no file: written below
        }
        free(text);

        s_sd_state = SD_MOUNTED;
        // Unchanged file: missing file, changes made on the watch since the
        // last sync (card out, or before this mount ended), keys added by a
        // newer firmware. Writes only what differs; updates the sync hash.
        if (bring_in_line) saveLocked();
    }
    xEventGroupSetBits(s_sd_events, SD_DONE_BIT);       // before the LVGL lock: waitSdCard() callers may hold it
    ESP_LOGI("TIMING", "t_sd=%lld us (%s)", esp_timer_get_time(), isSdMounted() ? "mounted" : "no card");

    // Before the display exists there is no lock to take (and nothing to show).
    if (show_icon && isSdMounted() && lv_display_get_default() != nullptr && bsp_display_lock(0 /*forever*/)) {
        showSdIcon();
        bsp_display_unlock();
    }
}

void Settings::showSdIcon()
{
    if (s_sd_icon_added || !isSdMounted()) return;
    auto *bar = statusBar();
    if (bar == nullptr) return;                         // Settings not installed yet: its init() calls this again
    systems::phone::StatusBarIcon::Data icon = {};
    icon.size  = gui::StyleSize::SQUARE(16);
    icon.icon.image_num = 1;
    icon.icon.images[0] = gui::StyleImage::IMAGE(&sd_card_icon);
    bar->addIcon(icon, /*area_index=*/2, SD_ICON_ID);
    s_sd_icon_added = true;
}

bool Settings::loadFromText(const char *text)
{
    cJSON *j = cJSON_Parse(text);
    if (j == nullptr) return false;

    // Items returned by cJSON_GetObjectItem() are owned by `j`; only
    // cJSON_Delete(j) at the end. Missing sections/keys keep the defaults.
    cJSON *root = cJSON_GetObjectItem(j, "settings");

    // Device name: settings.device.name, else a top-level device.name (older
    // hand-written files). save() writes it under settings.
    cJSON *name = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "device"), "name");
    if (!cJSON_IsString(name)) name = cJSON_GetObjectItem(cJSON_GetObjectItem(j, "device"), "name");
    if (cJSON_IsString(name) && name->valuestring[0] != '\0') {
        copy_utf8(cfg.device.name, sizeof(cfg.device.name), name->valuestring);
        if (strlen(name->valuestring) >= sizeof(cfg.device.name)) {
            ESP_UTILS_LOGW("device.name longer than %u bytes, cut to '%s'", (unsigned)(sizeof(cfg.device.name) - 1),
                           cfg.device.name);
        }
    }

    if (cJSON_IsObject(root)) {
        AppConfig d{};   // defaults
        cJSON *disp = cJSON_GetObjectItem(root, "display");
        if (cJSON_IsObject(disp)) {
            cfg.display.brightness              = json_int (disp, "brightness",              d.display.brightness, 1, 100);
            cfg.display.full_refresh            = json_bool(disp, "full_refresh",            d.display.full_refresh);
            cfg.display.dim_screen              = json_bool(disp, "dim_screen",              d.display.dim_screen);
            cfg.display.user_button_wake_up     = json_bool(disp, "user_button_wake_up",     d.display.user_button_wake_up);
            cfg.display.disable_sleep_on_charge = json_bool(disp, "disable_sleep_on_charge", d.display.disable_sleep_on_charge);
            cfg.display.light_sleep_brightness  = json_int (disp, "light_sleep_brightness",  d.display.light_sleep_brightness, 1, 255);
            cfg.display.light_sleep_delay_s     = json_int (disp, "light_sleep_delay_s",     d.display.light_sleep_delay_s, 5, 30);
            cfg.display.deep_sleep_delay_s      = json_int (disp, "deep_sleep_delay_s",      d.display.deep_sleep_delay_s, 10, 60);
            // Hours, 0 = off. A hand-written true / false is taken too (true = default hours).
            cJSON *ssd = cJSON_GetObjectItem(disp, "smart_shutdown");
            if (cJSON_IsBool(ssd)) {
                cfg.display.smart_shutdown_h = cJSON_IsTrue(ssd) ? d.display.smart_shutdown_h : 0;
            } else {
                cfg.display.smart_shutdown_h = json_int(disp, "smart_shutdown", d.display.smart_shutdown_h,
                                                        0, SMART_SHUTDOWN_MAX_H);
            }
        }
        cJSON *audio = cJSON_GetObjectItem(root, "audio");
        if (cJSON_IsObject(audio)) {
            cfg.audio.vibrations            = json_bool(audio, "vibrations",         d.audio.vibrations);
            cfg.audio.vibration_duration_ms = json_int (audio, "vibration_duration", d.audio.vibration_duration_ms, 1, (int)MOTOR_MAX_ON_MS);
            cfg.audio.volume                = json_int (audio, "volume",             d.audio.volume, 0, 100);
        }
        cJSON *bt = cJSON_GetObjectItem(root, "bluetooth");
        if (cJSON_IsObject(bt))   cfg.bluetooth.enabled = json_bool(bt, "enabled", d.bluetooth.enabled);
        cJSON *wifi = cJSON_GetObjectItem(root, "wifi");
        if (cJSON_IsObject(wifi)) {
            cfg.wifi.enabled          = json_bool(wifi, "enabled",          d.wifi.enabled);
            cfg.wifi.disabled_on_boot = json_bool(wifi, "disabled_on_boot", d.wifi.disabled_on_boot);
        }
        wifiListFromJson(cJSON_IsObject(wifi) ? wifi : nullptr);
        cJSON *now = cJSON_GetObjectItem(root, "espnow");
        if (cJSON_IsObject(now))  cfg.espnow.enabled = json_bool(now, "enabled", d.espnow.enabled);
        cJSON *bat = cJSON_GetObjectItem(root, "battery");
        if (cJSON_IsObject(bat))  cfg.battery.show_percentage =
                                      json_bool(bat, "show_percentage", d.battery.show_percentage);
        cJSON *up = cJSON_GetObjectItem(root, "upgrade");
        if (cJSON_IsObject(up))   cfg.upgrade.enabled = json_bool(up, "enabled", d.upgrade.enabled);
        cJSON *src = cJSON_GetObjectItem(up, "src_url");
        if (cJSON_IsString(src) && src->valuestring[0] != '\0' &&
            strlen(src->valuestring) < sizeof(cfg.upgrade.src_url)) {
            strcpy(cfg.upgrade.src_url, src->valuestring);
        } else {
            strcpy(cfg.upgrade.src_url, d.upgrade.src_url);   // save() then writes the default into the file
        }
        // Missing or invalid: default, written back by the next save().
        // time.timezone and time.posix: POSIX TZ strings with their DST
        // rules, e.g. "CET-1CEST,M3.5.0,M10.5.0/3" (UTC+1, UTC+2 from the last
        // Sunday of March 02:00 to the last Sunday of October 03:00); newlib's
        // localtime_r() applies the switch. "" = not set. Used: posix when
        // set, else timezone (applyTimezone()).
        cJSON *tm_obj = cJSON_GetObjectItem(root, "time");
        json_tz(tm_obj, "timezone", cfg.time.timezone, sizeof(cfg.time.timezone), d.time.timezone);
        json_tz(tm_obj, "posix",    cfg.time.posix,    sizeof(cfg.time.posix),    d.time.posix);
        cJSON *ntp = cJSON_GetObjectItem(tm_obj, "ntp_server");
        if (cJSON_IsString(ntp) && ascii_token(ntp->valuestring, sizeof(cfg.time.ntp_server), ".-:")) {
            strcpy(cfg.time.ntp_server, ntp->valuestring);
        } else {
            if (ntp != nullptr) ESP_UTILS_LOGW("time.ntp_server invalid (host name or IP): %s", d.time.ntp_server);
            strcpy(cfg.time.ntp_server, d.time.ntp_server);
        }
        cJSON *dev = cJSON_GetObjectItem(root, "developer");
        if (cJSON_IsObject(dev))  cfg.developer.performance_counter =
                                      json_bool(dev, "performance_counter", d.developer.performance_counter);
        cJSON *apps = cJSON_GetObjectItem(root, "apps");
        appsFromJson(cJSON_IsObject(apps) ? apps : nullptr);
    }
    cJSON_Delete(j);
    ESP_UTILS_LOGI("Settings loaded: brightness=%d dim=%d btn_wake=%d no_sleep_chg=%d ls_bri=%d ls=%ds ds=%ds "
                   "vib=%d/%dms vol=%d bt=%d wifi=%d (boot %s, %d networks) espnow=%d",
                   cfg.display.brightness, (int)cfg.display.dim_screen, (int)cfg.display.user_button_wake_up,
                   (int)cfg.display.disable_sleep_on_charge, cfg.display.light_sleep_brightness,
                   cfg.display.light_sleep_delay_s, cfg.display.deep_sleep_delay_s,
                   (int)cfg.audio.vibrations, cfg.audio.vibration_duration_ms, cfg.audio.volume,
                   (int)cfg.bluetooth.enabled, (int)cfg.wifi.enabled, cfg.wifi.disabled_on_boot ? "off" : "on",
                   wifiNetworkCount(), (int)cfg.espnow.enabled);
    return true;
}

char *Settings::buildJson()
{
    cJSON *j = cJSON_CreateObject();
    if (j == nullptr) return nullptr;
    cJSON *root = cJSON_AddObjectToObject(j, "settings");
    if (root == nullptr) { cJSON_Delete(j); return nullptr; }

    cJSON_AddStringToObject(cJSON_AddObjectToObject(root, "device"), "name", cfg.device.name);

    cJSON *disp = cJSON_AddObjectToObject(root, "display");
    cJSON_AddNumberToObject(disp, "brightness",              cfg.display.brightness);
    cJSON_AddBoolToObject  (disp, "full_refresh",            cfg.display.full_refresh);
    cJSON_AddBoolToObject  (disp, "dim_screen",              cfg.display.dim_screen);
    cJSON_AddBoolToObject  (disp, "user_button_wake_up",     cfg.display.user_button_wake_up);
    cJSON_AddBoolToObject  (disp, "disable_sleep_on_charge", cfg.display.disable_sleep_on_charge);
    cJSON_AddNumberToObject(disp, "light_sleep_brightness",  cfg.display.light_sleep_brightness);
    cJSON_AddNumberToObject(disp, "light_sleep_delay_s",     cfg.display.light_sleep_delay_s);
    cJSON_AddNumberToObject(disp, "deep_sleep_delay_s",      cfg.display.deep_sleep_delay_s);
    cJSON_AddNumberToObject(disp, "smart_shutdown",          cfg.display.smart_shutdown_h);

    cJSON *audio = cJSON_AddObjectToObject(root, "audio");
    cJSON_AddBoolToObject  (audio, "vibrations",         cfg.audio.vibrations);
    cJSON_AddNumberToObject(audio, "vibration_duration", cfg.audio.vibration_duration_ms);
    cJSON_AddNumberToObject(audio, "volume",             cfg.audio.volume);

    cJSON_AddBoolToObject(cJSON_AddObjectToObject(root, "bluetooth"), "enabled", cfg.bluetooth.enabled);
    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddBoolToObject(wifi, "enabled",          cfg.wifi.enabled);
    cJSON_AddBoolToObject(wifi, "disabled_on_boot", cfg.wifi.disabled_on_boot);
    wifiListToJson(wifi);
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(root, "espnow"),    "enabled", cfg.espnow.enabled);
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(root, "battery"),   "show_percentage", cfg.battery.show_percentage);
    cJSON *up = cJSON_AddObjectToObject(root, "upgrade");
    cJSON_AddBoolToObject(up,   "enabled", cfg.upgrade.enabled);
    cJSON_AddStringToObject(up, "src_url", cfg.upgrade.src_url);
    cJSON *tm_obj = cJSON_AddObjectToObject(root, "time");
    cJSON_AddStringToObject(tm_obj, "timezone",   cfg.time.timezone);
    cJSON_AddStringToObject(tm_obj, "posix",      cfg.time.posix);
    cJSON_AddStringToObject(tm_obj, "ntp_server", cfg.time.ntp_server);
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(root, "developer"), "performance_counter",
                          cfg.developer.performance_counter);
    appsToJson(cJSON_AddObjectToObject(root, "apps"));

    char *out = cJSON_Print(j);  // pretty-printed
    cJSON_Delete(j);
    return out;
}

bool Settings::save()
{
    std::lock_guard<std::mutex> lock(s_store_mux);
    return saveLocked();
}

// One JSON text for both media. Each is rewritten only when the text differs
// from what it holds (s_flash_hash, s_sd_hash). A failed SD write (card pulled
// out) still updates flash. When both end up holding the same text, its hash
// is the new sync hash: the next boot then only hashes the SD file.
// Before the background mount ends: flash only, sync hash untouched, so
// sdSync() sees an unchanged SD file and writes these changes to it.
bool Settings::saveLocked()
{
    char *text = buildJson();
    if (text == nullptr) {
        ESP_UTILS_LOGE("Settings save failed: out of memory");
        return false;
    }
    bool ok = true;
    const TextHash h = text_hash(text);                 // empty if the hash failed: both written, no sync hash
    const bool flash_ok = write_flash_copy(text, h);
    if (!flash_ok) ok = false;
    if (isSdMounted()) {
        if (h.empty() || h != s_sd_hash) {
            if (write_sd_file(text)) {
                s_sd_hash = h;
                ESP_UTILS_LOGI("Settings saved to SD");
            } else {
                ok = false;
            }
        }
        if (flash_ok && !h.empty() && s_sd_hash == h && !store_sync_hash(h)) ok = false;
    }
    cJSON_free(text);
    return ok;
}

// Sliders fire VALUE_CHANGED for every pixel of a drag. Collapse a burst
// into one write, SAVE_DEBOUNCE_MS after the last change.
void Settings::saveLater()
{
    if (_save_timer == nullptr) {
        _save_timer = lv_timer_create(&Settings::onSaveTimer, SAVE_DEBOUNCE_MS, nullptr);
        if (_save_timer == nullptr) { save(); return; }
    }
    lv_timer_reset(_save_timer);
    lv_timer_resume(_save_timer);
}

void Settings::onSaveTimer(lv_timer_t *t)
{
    lv_timer_pause(t);
    save();
}

// ---------------------------------------------------------------------------
// Apply helpers
// ---------------------------------------------------------------------------

void Settings::setPanelBrightness(int percent)
{
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;

    // The brightness command (0x51) goes over the same QSPI handle as the
    // LVGL flush and that handle has no locking of its own: serialise with
    // the LVGL task. The port mutex is recursive, so this is also fine from
    // the LVGL task itself. Before the display exists there is no lock to
    // take and screen_set_brightness() is a no-op (ESP_ERR_INVALID_STATE).
    const bool lvgl_up = (lv_display_get_default() != nullptr);
    bool locked = false;
    if (lvgl_up) {
        locked = bsp_display_lock(1000);
        if (!locked) ESP_UTILS_LOGW("Brightness: LVGL lock timeout, proceeding unlocked");
    }
    screen_set_brightness(percent);
    if (locked) bsp_display_unlock();
}

void Settings::applyBrightness()
{
    setPanelBrightness(cfg.display.brightness);
}

int Settings::lightSleepBrightnessPercent()
{
    int v = cfg.display.light_sleep_brightness;        // slider range 1..255
    int pct = (v * 100 + 127) / 255;
    if (pct < 1)   pct = 1;
    if (pct > 100) pct = 100;
    return pct;
}

void Settings::applyVolume()
{
    if (!bsp_extra_codec_is_init()) return;             // Recorder brings the codec up lazily
    bsp_extra_codec_volume_set(cfg.audio.volume, nullptr);
}

void Settings::setVolume(int volume)
{
    if (volume < 0)   volume = 0;
    if (volume > 100) volume = 100;
    cfg.audio.volume = volume;
    applyVolume();
    saveLater();
}

void Settings::setBluetoothHandler(BluetoothHandler handler)
{
    _bt_handler = handler;
}

bool Settings::applyBluetooth()
{
    if (_bt_handler == nullptr) {
        ESP_UTILS_LOGW("Bluetooth: no handler registered (BLE app not installed)");
        return false;
    }
    return _bt_handler(cfg.bluetooth.enabled);
}

// Display > "Enable Full Refresh". LV_EVENT_INVALIDATE_AREA hands over the area
// lv_inv_area() is about to store: widened to the whole screen, every refresh
// redraws and flushes the full 410x502 frame, in 20-line stripes through the
// internal DMA buffers. LV_DISPLAY_RENDER_MODE_FULL is not used: it needs a
// full-frame buffer (411 KB, so PSRAM), which the SPI driver copies through
// internal DMA bounce buffers on every flush (the failure main.cpp avoids).
// Registered after the port's own callback; the full screen (even x1/y1, odd
// x2/y2) also suits the SH8601 rounder.
//
// Not while rendering: get_max_row() (lv_refr.c) sends this event too, with a
// probe area (0,0)-(0,n-1), to round the strip height. Widened to the screen
// it never fits the 20-line buffer, get_max_row() returns 0 and refr_area()
// loops for ever on y2 < y1 strips ("start position must be smaller than end
// position", task watchdog). Real invalidations never come while rendering
// (lv_inv_area() asserts it).
static void full_refresh_cb(lv_event_t *e)
{
    auto *area = static_cast<lv_area_t *>(lv_event_get_param(e));
    auto *disp = static_cast<lv_display_t *>(lv_event_get_current_target(e));
    if (area == nullptr || disp == nullptr) return;
    if (disp->rendering_in_progress) return;
    area->x1 = 0;
    area->y1 = 0;
    area->x2 = lv_display_get_horizontal_resolution(disp) - 1;
    area->y2 = lv_display_get_vertical_resolution(disp) - 1;
}

void Settings::applyFullRefresh()
{
    lv_display_t *disp = lv_display_get_default();
    if (disp == nullptr) return;
    lv_display_remove_event_cb_with_user_data(disp, full_refresh_cb, nullptr);   // never twice
    if (cfg.display.full_refresh) {
        lv_display_add_event_cb(disp, full_refresh_cb, LV_EVENT_INVALIDATE_AREA, nullptr);
    }
    lv_obj_invalidate(lv_screen_active());
    ESP_UTILS_LOGI("Display refresh: %s", cfg.display.full_refresh ? "full screen" : "changed areas only");
}

void Settings::applyPerformanceCounter()
{
#if LV_USE_PERF_MONITOR
    // lv_sysmon_show_performance() creates a new label + timer on every call
    // (LVGL 9.2.2), so it must not be called again: toggle the existing one.
    lv_display_t *disp = lv_display_get_default();
    if (disp == nullptr || disp->perf_label == nullptr) return;

    // LVGL creates the label on the display's system layer when the display
    // is created. Brookesia's Display::begin() then replaces disp->sys_layer
    // with its own system screen (status bar, gestures), so the label was left
    // on a layer that is never drawn again. Move it onto the current one.
    lv_obj_t *sys = lv_display_get_layer_sys(disp);
    if (sys != nullptr && lv_obj_get_parent(disp->perf_label) != sys) {
        lv_obj_set_parent(disp->perf_label, sys);
        lv_obj_add_flag(disp->perf_label, LV_OBJ_FLAG_FLOATING);           // out of any layout / scrolling
        lv_obj_align(disp->perf_label, LV_USE_PERF_MONITOR_POS, 0, 0);
    }

    const bool on = cfg.developer.performance_counter;
    if (on) {
        lv_obj_remove_flag(disp->perf_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(disp->perf_label);                           // above the status bar & co.
    } else {
        lv_obj_add_flag(disp->perf_label, LV_OBJ_FLAG_HIDDEN);
    }
    if (disp->perf_sysmon_backend.timer != nullptr) {
        if (on) lv_timer_resume(disp->perf_sysmon_backend.timer);
        else    lv_timer_pause(disp->perf_sysmon_backend.timer);
    }
#else
    if (cfg.developer.performance_counter) {
        ESP_UTILS_LOGW("Performance counter: CONFIG_LV_USE_PERF_MONITOR is off in menuconfig");
    }
#endif
}

bool Settings::isSdMounted()
{
    return s_sd_state == SD_MOUNTED;
}

bool Settings::waitSdCard(uint32_t timeout_ms)
{
    ensureLoaded();                                     // starts the mount if nobody did yet
    if (s_sd_events != nullptr && s_sd_state == SD_PENDING) {
        const TickType_t wait = (timeout_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
        xEventGroupWaitBits(s_sd_events, SD_DONE_BIT, pdFALSE, pdTRUE, wait);
    }
    return isSdMounted();
}

bool Settings::isCharging()
{
    if (!s_pmu_inited) return false;
    return s_pmu.isVbusIn();
}

// Raw PMU readings for SettingsBattery.cpp. Register reads only (no state in
// XPowersPMU), and the I2C master driver locks the bus: callable from the
// LVGL task and ClockApp's sleep task alike.
bool Settings::readBatteryInfo(BatteryInfo &out)
{
    out = {};
    out.soc = -1;
    if (!s_pmu_inited) return false;
    out.pmu          = true;
    out.battery      = s_pmu.isBatteryConnect();
    out.vbus         = s_pmu.isVbusIn();
    out.charge_state = (uint8_t)s_pmu.getChargerStatus();
    if (out.battery) {
        const int pct = s_pmu.getBatteryPercent();     // -1 on a read error
        out.soc     = (pct < 0) ? -1 : std::min(pct, 100);
        out.vbat_mv = s_pmu.getBattVoltage();
    }
    out.vbus_mv = out.vbus ? s_pmu.getVbusVoltage() : 0;
    return true;
}

// ---------------------------------------------------------------------------
// Vibration motor (GPIO18, active high). One esp_timer turns it off; a new
// tick while one is running just extends it.
// ---------------------------------------------------------------------------
static esp_timer_handle_t s_motor_timer = nullptr;
static bool               s_motor_ready = false;

static bool motor_prepare()
{
    if (s_motor_ready) return true;

    gpio_set_level(Settings::MOTOR_GPIO, 0);           // latch low before enabling the driver
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << Settings::MOTOR_GPIO;
    io.mode         = GPIO_MODE_OUTPUT;
    io.pull_up_en   = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type    = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) {
        ESP_UTILS_LOGE("Motor GPIO%d config failed", (int)Settings::MOTOR_GPIO);
        return false;
    }
    gpio_set_level(Settings::MOTOR_GPIO, 0);

    esp_timer_create_args_t ta = {};
    ta.callback = &Settings::onMotorOff;
    ta.arg      = nullptr;
    ta.name     = "motor_off";
    if (esp_timer_create(&ta, &s_motor_timer) != ESP_OK) {
        ESP_UTILS_LOGE("Motor timer create failed");
        return false;
    }
    s_motor_ready = true;
    return true;
}

void Settings::onMotorOff(void * /*arg*/)
{
    gpio_set_level(MOTOR_GPIO, 0);
}

void Settings::vibrate(uint32_t ms)
{
    if (!cfg.audio.vibrations) return;
    if (ms == 0) ms = (uint32_t)cfg.audio.vibration_duration_ms;
    if (ms == 0) return;
    if (ms > MOTOR_MAX_ON_MS) ms = MOTOR_MAX_ON_MS;
    if (!motor_prepare()) return;

    esp_timer_stop(s_motor_timer);                     // ESP_ERR_INVALID_STATE if idle: fine
    gpio_set_level(MOTOR_GPIO, 1);
    if (esp_timer_start_once(s_motor_timer, (uint64_t)ms * 1000ULL) != ESP_OK) {
        gpio_set_level(MOTOR_GPIO, 0);                 // never leave the motor running
    }
}

// Haptic tick on press of an interactive element. Registered on the pointer
// indev, so it covers every app and the launcher without touching them.
// The pressed object arrives as the event parameter (lv_indev.c send_event()).
// Plain containers are clickable by default in LVGL, so only real widgets and
// images/labels that were made clickable on purpose (launcher icons) count.
void Settings::onIndevPressed(lv_event_t *e)
{
    lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_param(e));
    if (obj == nullptr) obj = lv_indev_get_active_obj();
    if (obj == nullptr || lv_obj_get_parent(obj) == nullptr) return;   // nothing / a screen

    static const lv_obj_class_t *const kWidgets[] = {
        &lv_button_class, &lv_switch_class, &lv_slider_class, &lv_checkbox_class,
        &lv_dropdown_class, &lv_roller_class, &lv_textarea_class, &lv_imagebutton_class,
        &lv_buttonmatrix_class, &lv_arc_class, &lv_spinbox_class, &lv_keyboard_class,
        &lv_menu_cont_class,
    };
    bool hit = false;
    for (auto *cls : kWidgets) {
        if (lv_obj_check_type(obj, cls)) { hit = true; break; }
    }
    if (!hit && (lv_obj_check_type(obj, &lv_image_class) || lv_obj_check_type(obj, &lv_label_class))) {
        hit = lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
    if (hit) vibrate();
}

Settings *Settings::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) {
        _instance = new Settings(use_status_bar, use_navigation_bar);
    }
    return _instance;
}

Settings::Settings(bool use_status_bar, bool use_navigation_bar)
    : App(APP_NAME,
          &settings_icon,
          /*use_default_screen=*/true,
          use_status_bar,
          use_navigation_bar)
{
    ESP_LOGI("Settings", "Settings created");
}

Settings::~Settings()
{
    _instance = nullptr;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool Settings::init()
{
    ESP_UTILS_LOGI("init -> open PMU, load config, start status feed");

    pmu_open();

    // SD icon now if the background mount already ended, else sdSync() adds
    // it when it does (both under the LVGL lock).
    ensureLoaded();
    showSdIcon();

    // Wi-Fi: connect now, or stand by for an app's request (wifi.disabled_on_boot).
    applyWifi();

    // Battery statistics (estimated current / life) from NVS, ready after ensureLoaded().
    batteryInit();

    // Performance counter visibility from the saved config (hidden by default).
    applyPerformanceCounter();
    applyFullRefresh();

    // Status bar: Wi-Fi icon visibility, battery percentage, clock position.
    refreshWifiIcon();
    applyBatteryPercentage();
    if (auto *bar = statusBar()) {
        for (uint8_t area : {STATUS_ICON_AREA, STATUS_CLOCK_AREA}) {
            lv_obj_t *obj = bar->getAreaObject(area);
            if (obj != nullptr) lv_obj_add_event_cb(obj, &Settings::onStatusBarLayout, LV_EVENT_LAYOUT_CHANGED, nullptr);
        }
    }

    // Long-lived LV timer that pushes battery state to the status bar.
    if (_status_timer == nullptr) {
        _status_timer = lv_timer_create(&Settings::onStatusTimer, STATUS_PERIOD_MS, this);
    }
    onStatusTimer(_status_timer);

    // Haptic feedback hook on every pointer input device.
    for (lv_indev_t *ind = lv_indev_get_next(nullptr); ind != nullptr; ind = lv_indev_get_next(ind)) {
        if (lv_indev_get_type(ind) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(ind, &Settings::onIndevPressed, LV_EVENT_PRESSED, nullptr);
        }
    }

    return true;
}

bool Settings::deinit()
{
    ESP_UTILS_LOGI("deinit");
    if (_status_timer != nullptr) {
        lv_timer_del(_status_timer);
        _status_timer = nullptr;
    }
    return true;
}

// The generated create_slider() hard-codes the initial slider values. Walk
// the screen once after creation and overwrite them with the saved config.
// Switches already read their state through the get_*_value() getters.
void Settings::syncSlidersFromCfg(lv_obj_t *root)
{
    if (root == nullptr) return;
    if (lv_obj_check_type(root, &lv_slider_class)) {
        const char *name = row_label_text(root);
        int v = -1;
        if      (strcmp(name, ROW_BRIGHTNESS) == 0)    v = cfg.display.brightness;
        else if (strcmp(name, ROW_LS_BRIGHTNESS) == 0) v = cfg.display.light_sleep_brightness;
        else if (strcmp(name, ROW_LS_DELAY) == 0)      v = cfg.display.light_sleep_delay_s;
        else if (strcmp(name, ROW_DS_DELAY) == 0)      v = cfg.display.deep_sleep_delay_s;
        else if (strcmp(name, ROW_VOLUME) == 0)        v = cfg.audio.volume;
        if (v >= 0) lv_slider_set_value(root, v, LV_ANIM_OFF);
        return;
    }
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        syncSlidersFromCfg(lv_obj_get_child(root, (int32_t)i));
    }
}

// The IP address row is a plain label built from get_wifi_ip_address() once,
// when the menu is created. Found again by its prefix after each build, then
// rewritten by the status timer when the address changes. The DELETE event
// (menu closed) drops the pointer.
static lv_obj_t *s_ip_label = nullptr;

static void ip_label_deleted_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == s_ip_label) s_ip_label = nullptr;
}

static lv_obj_t *find_label_with_prefix(lv_obj_t *root, const char *prefix)
{
    if (root == nullptr) return nullptr;
    if (lv_obj_check_type(root, &lv_label_class)) {
        const char *t = lv_label_get_text(root);
        return (t != nullptr && strncmp(t, prefix, strlen(prefix)) == 0) ? root : nullptr;
    }
    const uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = find_label_with_prefix(lv_obj_get_child(root, (int32_t)i), prefix);
        if (hit != nullptr) return hit;
    }
    return nullptr;
}

void Settings::refreshIpLabel()
{
    if (s_ip_label == nullptr) return;
    const char *now = get_wifi_ip_address();
    const char *shown = lv_label_get_text(s_ip_label);
    if (shown == nullptr || strcmp(shown, now) != 0) lv_label_set_text(s_ip_label, now);
}

// Every row label of the menu is built with LV_LABEL_LONG_SCROLL_CIRCULAR
// (ui/screens.c create_text()). A label wider than its row then scrolls for
// ever: its area is re-rendered and flushed on every refresh period (16 ms),
// for each such row on the shown page and the sidebar, which kept the LVGL
// task 50-60 % busy while the menu just sat there. Wrapped text is drawn once.
static void labels_stop_scrolling(lv_obj_t *root)
{
    if (root == nullptr) return;
    if (lv_obj_check_type(root, &lv_label_class)) {
        if (lv_label_get_long_mode(root) == LV_LABEL_LONG_SCROLL_CIRCULAR) {
            lv_label_set_long_mode(root, LV_LABEL_LONG_WRAP);     // also deletes the scroll animation
        }
        return;
    }
    const uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) labels_stop_scrolling(lv_obj_get_child(root, (int32_t)i));
}

bool Settings::run()
{
    ESP_UTILS_LOGD("Run");
    Settings_ui_init();
    labels_stop_scrolling(Settings_objects.main);
    syncSlidersFromCfg(Settings_objects.main);
    s_ip_label = find_label_with_prefix(Settings_objects.main, IP_LABEL_PREFIX);
    if (s_ip_label != nullptr) lv_obj_add_event_cb(s_ip_label, ip_label_deleted_cb, LV_EVENT_DELETE, nullptr);
    batteryBindLabels(Settings_objects.main);
    syncAppList(Settings_objects.main);
    return true;
}

bool Settings::back()
{
    ESP_UTILS_LOGD("Back");
    ESP_UTILS_CHECK_FALSE_RETURN(notifyCoreClosed(), false, "Notify core closed failed");
    return true;
}

// ---------------------------------------------------------------------------
// Timer callbacks
// ---------------------------------------------------------------------------

void Settings::onStatusTimer(lv_timer_t *t)
{
    auto *self = static_cast<Settings *>(lv_timer_get_user_data(t));
    if (self == nullptr) return;

    // Catches a BLE state change that arrived before the status bar existed.
    syncBluetoothIcon();
    refreshWifiIcon();
    refreshIpLabel();
    batteryTick();
    refreshBatteryLabels();

    if (!s_pmu_inited) return;

    int  pct        = (int)s_pmu.getBatteryPercent();
    bool charging   = s_pmu.isCharging();
    bool battery_ok = s_pmu.isBatteryConnect();

    // Push to status bar. Need the phone-system Display (has getStatusBar()),
    // which we get via getSystem() -> Phone*. base::Context::getDisplay()
    // would only return the base Display which doesn't expose the bar.
    auto *phone = self->getSystem();
    if (phone == nullptr) return;
    auto *status_bar = phone->getDisplay().getStatusBar();
    if (status_bar == nullptr) return;

    int show_pct = battery_ok ? pct : 100;
    if (show_pct < 0)   show_pct = 0;
    if (show_pct > 100) show_pct = 100;
    status_bar->setBatteryPercent(charging, show_pct);
}

// ---------------------------------------------------------------------------
// Status bar: Wi-Fi icon, battery percentage, clock position
// ---------------------------------------------------------------------------

static int s_wifi_icon_state = -2;                      // last state pushed, -1 = hidden, -2 = never set
static constexpr int32_t CLOCK_GAP_PX        = 8;       // minimum space between the clock and the icons
static constexpr int32_t CLOCK_LEFT_LIMIT_PX = 40;      // the clock never goes further left (round corner)

systems::phone::StatusBar *Settings::statusBar()
{
    if (_instance == nullptr) return nullptr;
    auto *phone = _instance->getSystem();
    if (phone == nullptr) return nullptr;
    return phone->getDisplay().getStatusBar();
}

void Settings::refreshWifiIcon()
{
    auto *bar = statusBar();
    if (bar == nullptr) return;
    using WifiState = systems::phone::StatusBar::WifiState;
    int state = -1;                                     // hidden: neither Wi-Fi nor ESP-NOW enabled
    if (cfg.wifi.enabled || cfg.espnow.enabled) {
        // Standby, connecting and failed all show the "no Wi-Fi" glyph; bars
        // only once connected, from the RSSI the Wi-Fi task samples.
        WifiState ws = WifiState::DISCONNECTED;
        if (isWifiConnected()) {
            const int rssi = wifiRssi();
            ws = (rssi >= -60) ? WifiState::SIGNAL_3 : (rssi >= -72) ? WifiState::SIGNAL_2 : WifiState::SIGNAL_1;
        }
        state = static_cast<int>(ws);
    }
    if (state == s_wifi_icon_state) return;
    if (bar->setWifiIconState(state)) s_wifi_icon_state = state;
}

// Enabled Montserrat font whose line height is closest to half of ref's.
static const lv_font_t *half_size_font(const lv_font_t *ref)
{
    static const lv_font_t *const fonts[] = {
#if LV_FONT_MONTSERRAT_8
        &lv_font_montserrat_8,
#endif
#if LV_FONT_MONTSERRAT_10
        &lv_font_montserrat_10,
#endif
#if LV_FONT_MONTSERRAT_12
        &lv_font_montserrat_12,
#endif
#if LV_FONT_MONTSERRAT_14
        &lv_font_montserrat_14,
#endif
#if LV_FONT_MONTSERRAT_16
        &lv_font_montserrat_16,
#endif
#if LV_FONT_MONTSERRAT_18
        &lv_font_montserrat_18,
#endif
#if LV_FONT_MONTSERRAT_20
        &lv_font_montserrat_20,
#endif
#if LV_FONT_MONTSERRAT_22
        &lv_font_montserrat_22,
#endif
#if LV_FONT_MONTSERRAT_24
        &lv_font_montserrat_24,
#endif
        LV_FONT_DEFAULT,
    };
    const int32_t target = ref->line_height / 2;
    const lv_font_t *best = ref;
    int32_t best_diff = INT32_MAX;
    for (const lv_font_t *f : fonts) {
        const int32_t diff = std::abs(f->line_height - target);
        if (diff < best_diff) {
            best_diff = diff;
            best = f;
        }
    }
    return best;
}

// Icon area, left to right as Brookesia builds it: [Wi-Fi][%][battery], then
// the SD and Bluetooth icons Settings adds. Put the battery first and its
// percentage right after it: [battery][%][Wi-Fi][SD][BT]. The label is the
// only text in the area and Brookesia creates the battery icon right after it
// (StatusBar::beginBattery()), which is how the icon is found. Once is enough:
// icons added later are appended on the right.
static bool s_icons_arranged = false;

void Settings::applyBatteryPercentage()
{
    auto *bar = statusBar();
    if (bar == nullptr) return;
    if (cfg.battery.show_percentage) bar->showBatteryPercent();
    else                             bar->hideBatteryPercent();

    lv_obj_t *icons = bar->getAreaObject(STATUS_ICON_AREA);
    if (icons == nullptr) return;
    lv_obj_t *label = nullptr;
    int32_t label_idx = -1;
    for (uint32_t i = 0; i < lv_obj_get_child_count(icons); i++) {
        lv_obj_t *child = lv_obj_get_child(icons, (int32_t)i);
        if (lv_obj_check_type(child, &lv_label_class)) {
            label = child;
            label_idx = (int32_t)i;
            break;
        }
    }
    if (label == nullptr) {
        ESP_UTILS_LOGW("Status bar has no battery label (stylesheet enable_battery_label = 0?)");
        return;
    }

    // Percentage text at half the clock's size (the clock uses the bar's font).
    lv_obj_t *clock_area = bar->getAreaObject(STATUS_CLOCK_AREA);
    lv_obj_t *clock      = (clock_area != nullptr) ? lv_obj_get_child(clock_area, 0) : nullptr;
    lv_obj_t *clock_text = (clock != nullptr) ? lv_obj_get_child(clock, 0) : nullptr;
    if (clock_text != nullptr) {
        lv_obj_set_style_text_font(label, half_size_font(lv_obj_get_style_text_font(clock_text, LV_PART_MAIN)),
                                   LV_PART_MAIN);
    }

    if (!s_icons_arranged) {
        lv_obj_t *battery = lv_obj_get_child(icons, label_idx + 1);
        if (battery != nullptr) {
            lv_obj_move_to_index(battery, 0);
            lv_obj_move_to_index(label, 1);
            s_icons_arranged = true;
        }
    }
}

void Settings::onStatusBarLayout(lv_event_t * /*e*/)
{
    layoutStatusBar();
}

// The icon area is right-aligned (flex END, last child rightmost) and is wide
// enough for 5 icons, so it overlaps the clock area. The clock area is moved
// with translate_x, which does not touch the icon layout. Only written when
// the value changes: setting it re-runs the clock area's layout, whose
// LV_EVENT_LAYOUT_CHANGED calls this again, and must then find nothing to do.
void Settings::layoutStatusBar()
{
    auto *bar = statusBar();
    if (bar == nullptr) return;
    lv_obj_t *icons      = bar->getAreaObject(STATUS_ICON_AREA);
    lv_obj_t *clock_area = bar->getAreaObject(STATUS_CLOCK_AREA);
    if (icons == nullptr || clock_area == nullptr) return;
    lv_obj_t *clock = lv_obj_get_child(clock_area, 0);
    if (clock == nullptr || lv_obj_has_flag(clock, LV_OBJ_FLAG_HIDDEN)) return;

    // Visible items, right to left: the group's width, and the width taken by
    // the icons beyond the first STATUS_ICONS_BEFORE_SHIFT (the % label is not an icon).
    const int32_t pad = lv_obj_get_style_pad_column(icons, LV_PART_MAIN);
    int32_t group = 0;
    int32_t extra = 0;
    int     items = 0;
    int     icon_count = 0;
    for (int32_t i = (int32_t)lv_obj_get_child_count(icons) - 1; i >= 0; i--) {
        lv_obj_t *child = lv_obj_get_child(icons, i);
        if (child == nullptr || lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) continue;
        const int32_t w = lv_obj_get_width(child) + ((items > 0) ? pad : 0);
        group += w;
        items++;
        if (!lv_obj_check_type(child, &lv_label_class) && ++icon_count > STATUS_ICONS_BEFORE_SHIFT) extra += w;
    }

    lv_area_t icons_area;
    lv_obj_get_coords(icons, &icons_area);
    const int32_t icons_left = icons_area.x2 - lv_obj_get_style_pad_right(icons, LV_PART_MAIN) - group + 1;

    // Clock position without the current shift.
    const int32_t tx_now = lv_obj_get_style_translate_x(clock_area, LV_PART_MAIN);
    lv_area_t clock_coords;
    lv_obj_get_coords(clock, &clock_coords);
    const int32_t clock_x1 = clock_coords.x1 - tx_now;
    const int32_t clock_x2 = clock_coords.x2 - tx_now;

    int32_t shift = extra;                                          // > 3 icons: room for each extra one
    if (items > 0) shift = std::max(shift, clock_x2 + CLOCK_GAP_PX - icons_left + 1);   // never touch the icons
    shift = std::max<int32_t>(shift, 0);
    shift = std::min<int32_t>(shift, std::max<int32_t>(clock_x1 - CLOCK_LEFT_LIMIT_PX, 0));
    if (tx_now != -shift) lv_obj_set_style_translate_x(clock_area, -shift, LV_PART_MAIN);
}

// ---------------------------------------------------------------------------
// Bluetooth status-bar icon
// ---------------------------------------------------------------------------

void Settings::setBluetoothConnected(bool connected)
{
    _bt_connected = connected;
    syncBluetoothIcon();
}

// Adds / removes the icon so it matches _bt_connected. Idempotent. Needs the
// LVGL lock: removeIcon() destroys the icon's LVGL objects.
void Settings::syncBluetoothIcon()
{
    if (_bt_connected == _bt_icon_shown) return;
    if (_instance == nullptr) return;

    auto *phone = _instance->getSystem();
    if (phone == nullptr) return;
    auto *bar = phone->getDisplay().getStatusBar();
    if (bar == nullptr) return;

    if (_bt_connected) {
        systems::phone::StatusBarIcon::Data icon = {};
        icon.size  = gui::StyleSize::SQUARE(16);
        icon.icon.image_num = 1;
        icon.icon.images[0] = gui::StyleImage::IMAGE(&bluetooth_icon_2);
        // Same area as the SD-card icon so the two sit side by side.
        if (bar->addIcon(icon, /*area_index=*/2, BT_ICON_ID)) {
            _bt_icon_shown = true;
        }
    } else {
        bar->removeIcon(BT_ICON_ID);
        _bt_icon_shown = false;
    }
}

// Self-register with the app registry. Phone picks it up via
// initAppFromRegistry() / installAppFromRegistry() in main.cpp.
ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, Settings, APP_NAME, []()
{
    return std::shared_ptr<Settings>(Settings::requestInstance(), [](Settings *p) {});
})

// Holds the app list itself (and the PMU, Wi-Fi, ...): not in Settings > Apps, never unloaded.
SETTINGS_APP_TAGS(APP_NAME, Settings::APP_TAG_SYSTEM);

} // namespace esp_brookesia::apps
