#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class Recorder : public systems::phone::App {
public:
    static Recorder *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~Recorder();

    bool run()  override;
    bool back() override;
    bool close() override;

    // Recording without the app's screen (ClockApp: BOOT 4-press), same file as the Record button
    // (/sdcard/recordings/rec_*.wav). LVGL task. false: no SD card or file error.
    // A recording keeps the chip awake (Settings::holdAwake()), deep sleep stops it first.
    // discrete (Clock 4-press): no spectrum (FFT skipped), CPU capped at DISCRETE_CPU_MHZ until it stops,
    // its first DISCRETE_SKIP_MS dropped (codec start-up pop).
    static constexpr int DISCRETE_CPU_MHZ = 80;
    static constexpr int DISCRETE_SKIP_MS = 300;
    static bool startRecording(bool discrete = false);
    // cut_from_us (esp_timer time, e.g. UserButton::sequenceStartUs()): the audio from CUT_MARGIN_MS before it is
    // dropped (button clicks), CUT_MAX_MS at most.
    static constexpr int CUT_MARGIN_MS = 100;
    static constexpr int CUT_MAX_MS    = 3000;
    static void stopRecording(int64_t cut_from_us = 0);
    static bool isRecording();

protected:
    Recorder(bool use_status_bar, bool use_navigation_bar);

private:
    static Recorder *_instance;
};

} // namespace esp_brookesia::apps
