#pragma once

#include <cstdint>
#include "driver/gpio.h"

namespace esp_brookesia::apps {

// BOOT button, debounced, shared by every app. An app using it claims it while
// in the foreground; ClockApp (click, flashlight) ignores it while claimed.
class UserButton {
public:
    static constexpr gpio_num_t GPIO = GPIO_NUM_0;   // active low

    enum class Event : uint8_t { PRESS, RELEASE };
    // Runs on the button task: LVGL only under bsp_display_lock().
    using Callback = void (*)(Event event, void *arg);

    static bool begin();

    static bool isPressed();
    static int64_t pressedSinceUs();    // esp_timer time, 0 when up
    static uint32_t pressCount();       // since boot: catches taps between two polls

    // Last claim wins; only the owner can release.
    static void claim(const void *owner, Callback cb = nullptr, void *arg = nullptr);
    static void release(const void *owner);
    static bool isClaimed();
    static bool isOwner(const void *owner);

    // Light / deep sleep: the pin goes to the wake-up logic, isPressed() reads it raw.
    static void suspend();
    static void resume();
};

} // namespace esp_brookesia::apps
