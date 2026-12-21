#pragma once

#include <cstdint>
#include "driver/gpio.h"

namespace esp_brookesia::apps {

// BOOT button and power key, debounced, shared by every app. Every method takes the button last, BOOT by default.
// An app using a button claims it while in the foreground; no SEQUENCE / HOLD is reported for it while claimed.
//
// Press sequences: presses less than SEQ_GAP_US apart (release -> next press),
// reported SEQ_GAP_US after the last release, so a 4-press never reports a
// 2-press. quick: first to last press within SEQ_WINDOW_US.
// Hold: the first press of a sequence held HOLD_US (power key: POWER_HOLD_US); that sequence is then not reported.
class UserButton {
public:
    enum class Button : uint8_t { BOOT, POWER };
    static constexpr int BUTTON_COUNT = 2;

    static constexpr gpio_num_t GPIO = GPIO_NUM_0;   // BOOT, active low

    // Power key (AXP2101 PWRON): its IRQ line reaches no GPIO, so the PMU's press / release flags are polled over
    // I2C. Presses are seen up to POWER_POLL_MS late; a tap shorter than that is still one press.
    static constexpr uint8_t  PMU_I2C_ADDR  = 0x34;
    static constexpr uint32_t POWER_POLL_MS = 200;

    static constexpr int64_t SEQ_GAP_US    = 350 * 1000;
    static constexpr int64_t SEQ_WINDOW_US = 1000 * 1000;
    static constexpr int64_t HOLD_US       = 600 * 1000;
    static constexpr int64_t POWER_HOLD_US = 1500 * 1000;

    enum class Event : uint8_t { PRESS, RELEASE, SEQUENCE, HOLD };
    // Claim owner: PRESS / RELEASE only. Runs on the button task: LVGL only under bsp_display_lock().
    using Callback = void (*)(Event event, void *arg);
    // Every event; presses and quick: SEQUENCE only. Runs on the button task (4 KB stack): defer
    // LVGL work with lv_async_call() under bsp_display_lock().
    using Listener = void (*)(Event event, int presses, bool quick, void *arg);
    static constexpr int MAX_LISTENERS = 4;   // per button

    static bool begin();

    static bool isPressed(Button button = Button::BOOT);
    static int64_t pressedSinceUs(Button button = Button::BOOT);   // esp_timer time, 0 when up
    static uint32_t pressCount(Button button = Button::BOOT);      // since boot: catches taps between two polls
    // esp_timer time of the first press of the last SEQUENCE reported, 0: none yet.
    static int64_t sequenceStartUs(Button button = Button::BOOT);

    // Last claim wins; only the owner can release. Drops the sequence in progress.
    static void claim(const void *owner, Callback cb = nullptr, void *arg = nullptr, Button button = Button::BOOT);
    static void release(const void *owner, Button button = Button::BOOT);
    static bool isClaimed(Button button = Button::BOOT);
    static bool isOwner(const void *owner, Button button = Button::BOOT);

    // false: list full.
    static bool listen(Listener cb, void *arg = nullptr, Button button = Button::BOOT);
    static void unlisten(Listener cb, void *arg = nullptr, Button button = Button::BOOT);
    // The sequence in progress is not reported, its hold neither. From a PRESS listener: that press's sequence.
    static void cancelSequence(Button button = Button::BOOT);

    // Light / deep sleep, BOOT only: the pin goes to the wake-up logic, isPressed() reads it raw.
    // resume(): a held wake press is no PRESS, but may still give a HOLD.
    // The power key keeps being polled (the CPU stops in a real light sleep anyway).
    static void suspend();
    static void resume();
};

} // namespace esp_brookesia::apps
