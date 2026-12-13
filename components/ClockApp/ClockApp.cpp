/*
 * ClockApp - watch face.
 *
 * UI: EEZ Studio (ui/, generated): main page (time_value, date_value,
 * battery_value, recording_led) and flashlight page (white).
 *
 * User button (UserButton sequences; the click is Settings'):
 *   2-press (<1 s) or hold      -> flashlight page (from another app: Clock to the front)
 *   any press, flashlight on    -> main page, rest of the sequence ignored
 *   4-press (<1 s), Clock shown -> recording on (Recorder), recording_led red.
 *                                  The panel dims and sleeps as usual, the chip stays up at 80 MHz,
 *                                  no spectrum computed.
 *   2-press (<1 s), Clock shown, recording started here -> recording off, LED black (no flashlight).
 *   4-press, Clock shown, recording started in the Recorder app -> recording off (as before).
 * Burn-in: the main page moves by 4 px every minute.
 */
#include "ClockApp.hpp"
#include <cstdio>
#include <cstring>
#include <ctime>
#include "bsp/esp-bsp.h"
#include "Settings.hpp"
#include "Recorder.hpp"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "ClockApp"
#include "esp_lib_utils.h"

extern "C" {
    #include "ui.h"
    #include "screens.h"
    #include "vars.h"
    LV_IMG_DECLARE(clock_icon);
}

// EEZ native variables, pushed to the main page labels by ClockApp_tick_screen_main().
static char s_time_value[8]    = "--:--";
static char s_date_value[32]   = "";
static char s_battery_value[8] = "--%";

extern "C" {
const char *get_var_time_value() { return s_time_value; }
void set_var_time_value(const char *value) { strlcpy(s_time_value, value, sizeof(s_time_value)); }
const char *get_var_date_value() { return s_date_value; }
void set_var_date_value(const char *value) { strlcpy(s_date_value, value, sizeof(s_date_value)); }
const char *get_var_battery_value() { return s_battery_value; }
void set_var_battery_value(const char *value) { strlcpy(s_battery_value, value, sizeof(s_battery_value)); }
}

namespace esp_brookesia::apps {

static constexpr char APP_NAME[] = "Clock";

ClockApp *ClockApp::_instance = nullptr;

ClockApp *ClockApp::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) {
        _instance = new ClockApp(use_status_bar, use_navigation_bar);
    }
    return _instance;
}

ClockApp::ClockApp(bool use_status_bar, bool use_navigation_bar)
    : App(APP_NAME, &clock_icon, /*use_default_screen=*/true, use_status_bar, use_navigation_bar)
{
}

ClockApp::~ClockApp()
{
    _instance = nullptr;
}

bool ClockApp::init()
{
    Settings::setHomeApp(this);
    UserButton::listen(&ClockApp::onButton, this);
    return true;
}

bool ClockApp::deinit()
{
    UserButton::unlisten(&ClockApp::onButton, this);
    Settings::setHomeApp(nullptr);
    return true;
}

bool ClockApp::run()
{
    ClockApp_ui_init();   // main + flashlight pages, main page loaded
    _ui_ready = true;
    _led_rec  = -1;
    lv_obj_clear_flag(ClockApp_objects.main, LV_OBJ_FLAG_SCROLLABLE);
    refreshTime();
    _tick = lv_timer_create(&ClockApp::onTick, 1000, this);
    return true;
}

bool ClockApp::back()
{
    if (_flashlight_on) {
        flashlightOff();
        return true;
    }
    ESP_UTILS_CHECK_FALSE_RETURN(notifyCoreClosed(), false, "Notify core closed failed");
    return true;
}

// Brookesia then records the main page as the one to resume.
bool ClockApp::pause()
{
    flashlightOff();
    return true;
}

bool ClockApp::resume()
{
    refreshTime();
    if (_flashlight_pending) {   // flashlightOn() from another app
        _flashlight_pending = false;
        if (_flashlight_on) showPage(ClockApp_objects.flashlight);
    }
    return true;
}

// Screens and timer deleted by the system after this.
bool ClockApp::close()
{
    _ui_ready = false;
    flashlightOff();
    _tick = nullptr;
    return true;
}

void ClockApp::onTick(lv_timer_t *t)
{
    static_cast<ClockApp *>(lv_timer_get_user_data(t))->refreshTime();
}

void ClockApp::onButton(UserButton::Event event, int presses, bool quick, void *arg)
{
    auto *self = static_cast<ClockApp *>(arg);
    Action action = ACTION_NONE;
    if (event == UserButton::Event::PRESS && self->_flashlight_on) {
        UserButton::cancelSequence();
        action = ACTION_FLASHLIGHT_OFF;
    } else if (event == UserButton::Event::HOLD) {
        action = ACTION_FLASHLIGHT_ON;
    } else if (event == UserButton::Event::SEQUENCE && presses == 2 && quick) {
        action = ACTION_PRESS_2;
    } else if (event == UserButton::Event::SEQUENCE && presses == 4 && quick) {
        action = ACTION_PRESS_4;
    }
    if (action == ACTION_NONE || !bsp_display_lock(1000)) return;
    lv_async_call(&ClockApp::onAction, reinterpret_cast<void *>(action));
    bsp_display_unlock();
}

void ClockApp::onAction(void *action)
{
    ClockApp *self = _instance;
    if (self == nullptr || !self->_ui_ready) return;
    switch (reinterpret_cast<uintptr_t>(action)) {
    case ACTION_FLASHLIGHT_ON:
        self->flashlightOn();
        break;
    case ACTION_FLASHLIGHT_OFF:
        self->flashlightOff();
        break;
    case ACTION_PRESS_2:
        if (self->_rec_by_clock && Recorder::isRecording() && Settings::isHomeInFront()) {
            self->stopRecording();
        } else {
            self->flashlightOn();
        }
        break;
    case ACTION_PRESS_4:
        if (!Settings::isHomeInFront()) break;
        if (!Recorder::isRecording()) {
            self->startRecording();
        } else if (!self->_rec_by_clock) {
            self->stopRecording();
        }
        break;
    default:
        break;
    }
}

void ClockApp::flashlightOn()
{
    if (_flashlight_on) return;
    ESP_UTILS_LOGI("Flashlight on");
    _flashlight_on = true;
    Settings::holdScreen(100);
    if (Settings::isHomeInFront()) {
        showPage(ClockApp_objects.flashlight);
        return;
    }
    _flashlight_pending = true;
    if (!Settings::showHomeApp()) flashlightOff();
}

void ClockApp::flashlightOff()
{
    _flashlight_pending = false;
    if (!_flashlight_on) return;
    ESP_UTILS_LOGI("Flashlight off");
    _flashlight_on = false;
    Settings::holdScreen(0);
    showPage(ClockApp_objects.main);
}

// No animation: pause() relies on the main page being active when it returns.
void ClockApp::showPage(lv_obj_t *screen)
{
    if (!_ui_ready || screen == nullptr || lv_scr_act() == screen) return;
    lv_scr_load(screen);
}

void ClockApp::refreshTime()
{
    if (!_ui_ready) return;

    time_t now;
    struct tm ti;
    time(&now);
    localtime_r(&now, &ti);

    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d", ti.tm_hour, ti.tm_min);   // 16:53
    set_var_time_value(buf);
    strftime(buf, sizeof(buf), "%a, %d %b %Y", &ti);                  // Mon, 01 Jan 2026
    set_var_date_value(buf);
    const int pct = Settings::batteryPercent();
    if (pct < 0) {
        set_var_battery_value("--%");
    } else {
        snprintf(buf, sizeof(buf), "%d%%", pct);                       // 69%
        set_var_battery_value(buf);
    }
    ClockApp_tick_screen_main();
    updateRecordingLed();   // also a recording stopped elsewhere (Recorder app)

    if (ti.tm_sec == 0) shiftPixels();
}

// Translate: the EEZ layout is untouched.
void ClockApp::shiftPixels()
{
    static const int dx[4] = { 0, 4, 4, 0 };
    static const int dy[4] = { 0, 0, 4, 4 };
    _shift_step = (_shift_step + 1) & 0x03;
    const uint32_t n = lv_obj_get_child_count(ClockApp_objects.main);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *child = lv_obj_get_child(ClockApp_objects.main, i);
        lv_obj_set_style_translate_x(child, dx[_shift_step], 0);
        lv_obj_set_style_translate_y(child, dy[_shift_step], 0);
    }
}

void ClockApp::startRecording()
{
    _rec_by_clock = Recorder::startRecording(true);
    if (_rec_by_clock) {
        ESP_UTILS_LOGI("4-press: recording started");
    } else {
        ESP_UTILS_LOGW("4-press: recording not started (SD card?)");
    }
    updateRecordingLed();
}

void ClockApp::stopRecording()
{
    ESP_UTILS_LOGI("Recording stopped");
    Recorder::stopRecording();
    updateRecordingLed();
}

void ClockApp::updateRecordingLed()
{
    if (!Recorder::isRecording()) _rec_by_clock = false;   // also stopped elsewhere
    if (!_ui_ready || ClockApp_objects.recording_led == nullptr) return;
    const int8_t rec = Recorder::isRecording() ? 1 : 0;
    if (rec == _led_rec) return;
    _led_rec = rec;
    lv_led_set_color(ClockApp_objects.recording_led, lv_color_hex(rec ? 0xFF0000 : 0x000000));
}

// Self-register with the app registry.
ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, ClockApp, APP_NAME, []()
{
    return std::shared_ptr<ClockApp>(ClockApp::requestInstance(), [](ClockApp *p) {});
})

// Home app and auto-start: not in Settings > Apps, never unloaded.
SETTINGS_APP_TAGS(APP_NAME, Settings::APP_TAG_SYSTEM);

} // namespace esp_brookesia::apps
