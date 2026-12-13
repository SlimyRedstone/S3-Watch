/*
 * ClockApp - watch face: time, date, battery level (EEZ ui/), flashlight
 * page, discrete recording. The home app of Settings' power manager
 * (SettingsPower.cpp: AOD, sleep, wake-ups, button click).
 */
#pragma once

#include "esp_brookesia.hpp"
#include "UserButton.hpp"
#include "lvgl.h"

namespace esp_brookesia::apps {

class ClockApp : public systems::phone::App {
public:
    static ClockApp *requestInstance(
        bool use_status_bar = false, bool use_navigation_bar = false);
    ~ClockApp();

    bool init()   override;
    bool deinit() override;
    bool run()    override;
    bool back()   override;
    bool pause()  override;
    bool resume() override;
    bool close()  override;

protected:
    ClockApp(bool use_status_bar, bool use_navigation_bar);

private:
    enum Action : uintptr_t {
        ACTION_NONE = 0,
        ACTION_FLASHLIGHT_ON,
        ACTION_FLASHLIGHT_OFF,
        ACTION_PRESS_2,                          // recording started here: stop, else flashlight
        ACTION_PRESS_4,                          // recording on; one from the Recorder app: off
    };

    static void onTick(lv_timer_t *t);
    // Button task: the action goes to the LVGL task (onAction()).
    static void onButton(UserButton::Event event, int presses, bool quick, void *arg);
    static void onAction(void *action);

    void refreshTime();
    void shiftPixels();

    // White page, panel held at 100 % (Settings::holdScreen()); from another app the Clock comes to
    // the front first. Off: main page, the user's brightness. Leaving the Clock turns it off.
    void flashlightOn();
    void flashlightOff();
    void showPage(lv_obj_t *screen);

    void startRecording();
    void stopRecording();
    void updateRecordingLed();

    static ClockApp *_instance;

    bool          _ui_ready           = false;   // EEZ screens alive: run() .. close()
    lv_timer_t   *_tick               = nullptr; // 1 s
    volatile bool _flashlight_on      = false;   // read by the button task
    bool          _flashlight_pending = false;   // page shown by resume()
    int8_t        _led_rec            = -1;      // recording LED shown, -1 = not set on this screen
    bool          _rec_by_clock       = false;   // the running recording was started by the 4-press
    uint8_t       _shift_step         = 0;       // burn-in shift
};

} // namespace esp_brookesia::apps
