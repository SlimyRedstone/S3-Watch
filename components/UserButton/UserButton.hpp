#pragma once

#include <cstdint>
#include "driver/gpio.h"

namespace esp_brookesia::apps {

// BOOT button, debounced, shared by every app. An app using it claims it while
// in the foreground; no SEQUENCE / HOLD is reported while it is claimed.
//
// Press sequences: presses less than SEQ_GAP_US apart (release -> next press),
// reported SEQ_GAP_US after the last release, so a 4-press never reports a
// 2-press. quick: first to last press within SEQ_WINDOW_US.
// Hold: the first press of a sequence held HOLD_US; that sequence is then not reported.
class UserButton {
public:
    static constexpr gpio_num_t GPIO = GPIO_NUM_0;   // active low

    static constexpr int64_t SEQ_GAP_US    = 350 * 1000;
    static constexpr int64_t SEQ_WINDOW_US = 1000 * 1000;
    static constexpr int64_t HOLD_US       = 600 * 1000;

    enum class Event : uint8_t { PRESS, RELEASE, SEQUENCE, HOLD };
    // Claim owner: PRESS / RELEASE only. Runs on the button task: LVGL only under bsp_display_lock().
    using Callback = void (*)(Event event, void *arg);
    // Every event; presses and quick: SEQUENCE only. Runs on the button task (4 KB stack): defer
    // LVGL work with lv_async_call() under bsp_display_lock().
    using Listener = void (*)(Event event, int presses, bool quick, void *arg);
    static constexpr int MAX_LISTENERS = 4;

    static bool begin();

    static bool isPressed();
    static int64_t pressedSinceUs();    // esp_timer time, 0 when up
    static uint32_t pressCount();       // since boot: catches taps between two polls

    // Last claim wins; only the owner can release. Drops the sequence in progress.
    static void claim(const void *owner, Callback cb = nullptr, void *arg = nullptr);
    static void release(const void *owner);
    static bool isClaimed();
    static bool isOwner(const void *owner);

    // false: list full.
    static bool listen(Listener cb, void *arg = nullptr);
    static void unlisten(Listener cb, void *arg = nullptr);
    // The sequence in progress is not reported, its hold neither. From a PRESS listener: that press's sequence.
    static void cancelSequence();

    // Light / deep sleep: the pin goes to the wake-up logic, isPressed() reads it raw.
    // resume(): a held wake press is no PRESS, but may still give a HOLD.
    static void suspend();
    static void resume();
};

} // namespace esp_brookesia::apps
