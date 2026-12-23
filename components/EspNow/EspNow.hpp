#pragma once

#include <cstddef>
#include <cstdint>

namespace esp_brookesia::apps {

// ESP-NOW on the Wi-Fi radio (Wifi::startRadio()): works with Wi-Fi off; on the router's channel while connected.
// Unencrypted. Unicast peers are added on their first send. start() / stop() are counted.
// Every peer (broadcast included) is sent at 6 Mbps (11g), not 1 Mbps: faster, shorter range.
class EspNow {
public:
    // ESP-NOW v2 (IDF >= 5.4). > 250 B: a v1 peer (IDF <= 5.3) keeps 250 B or drops it
    static constexpr size_t   MAX_DATA      = 1470;
    static constexpr uint32_t SEND_WAIT_MS  = 100;   // sendBytes(): max wait for the previous frame
    static constexpr int      MAX_LISTENERS = 4;
    static constexpr uint8_t  BROADCAST[6]  = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    // Settings > "Enable ESP-Now". false: start() refused, a running session stopped.
    static void setEnabled(bool enabled);
    static bool isEnabled();

    // Blocking (radio start). false: disabled, or the radio could not start (internal RAM).
    static bool start();
    static void stop();
    static bool isRunning();

    // mac nullptr: broadcast. Waits (<= SEND_WAIT_MS) until the previous frame is sent; no wait
    // from a listener. Queued, not acknowledged.
    // false: not running, too long (> MAX_DATA, > 250 B on a v1 stack), or refused.
    static bool sendBytes(const uint8_t *mac, const void *data, size_t len);

    // Received frames, on the Wi-Fi task: copy and return quickly, LVGL only under bsp_display_lock().
    using Listener = void (*)(const uint8_t mac[6], const uint8_t *data, size_t len, void *arg);
    static bool addListener(Listener cb, void *arg = nullptr);   // false: list full
    static void removeListener(Listener cb, void *arg = nullptr);
};

} // namespace esp_brookesia::apps
