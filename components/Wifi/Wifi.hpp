#pragma once

#include <cstddef>
#include <cstdint>

struct cJSON;   // cJSON.h

namespace esp_brookesia::apps {

// Wi-Fi station shared by every app, and HTTP(S) on top of it.
//
// Connection users (baton):
//   if (Wifi::start()) {                       // false: Wi-Fi off / no valid network saved
//       if (Wifi::wait()) { ...use the network... }   // worker thread, not the LVGL task
//       Wifi::stop();                          // once per successful start()
//   }
// An LVGL app can instead poll status() from an lv_timer.
//  - enabled false: nothing runs, start() returns false.
//  - disabled_on_boot false: connects at configure() and stays connected.
//  - disabled_on_boot true: radio off until start(), off again IDLE_STOP_MS after the last stop().
// Connecting = each saved network in order until one gives an IP. When all fail the connection is given up;
// the next start() tries again. The radio is fully de-initialised when off: its RAM goes back to BLE & co.
// Radio users (EspNow) keep the radio on without a connection, Wi-Fi enabled or not.
class Wifi {
public:
    enum class Status : uint8_t {
        DISABLED,     // Wi-Fi switched off
        IDLE,         // enabled, radio off, nobody asked yet
        CONNECTING,   // trying the saved networks
        CONNECTED,    // station has an IP
        FAILED,       // no saved network answered, none saved, or the list is invalid
    };
    static constexpr int      MAX_NETWORKS       = 10;
    static constexpr uint32_t ATTEMPT_TIMEOUT_MS = 20000;   // one network: scan + auth + DHCP
    static constexpr uint32_t IDLE_STOP_MS       = 30000;   // disabled_on_boot: radio off after the last stop()
    // Internal RAM needed to start the radio (estimate): tune with the "Radio on: internal RAM A -> B free" log line.
    static constexpr size_t   MIN_INTERNAL_FREE  = 56 * 1024;
    static constexpr size_t   MIN_INTERNAL_BLOCK = 16 * 1024;
    static constexpr uint32_t HTTP_TIMEOUT_MS    = 15000;
    static constexpr size_t   HTTP_BODY_MAX      = 4096;    // sendGetRequest() / sendPostRequest() default

    // ---- Configuration (Settings: settings.wifi, settings.device.name) ----
    // Switches: starts, keeps or stops the radio.
    static void configure(bool enabled, bool disabled_on_boot);
    // {"ssid": ["Home", "Phone"], "pass": ["password", false]}: tried in order, false = open network. nullptr: none.
    // Arrays of different lengths or a bad entry reject the whole list (status FAILED with the reason); it is
    // kept as written for networksToJson(), so the user can fix it.
    static void setNetworks(const cJSON *wifi);
    static void networksToJson(cJSON *wifi);
    static int  networkCount();
    // DHCP hostname from a display name (RFC 1123): "SlimyRedstone's Watch" -> "SlimyRedstones-Watch".
    static void setHostname(const char *device_name);

    // ---- Connection ----
    static bool start();                      // registers the need, returns at once
    static void stop();
    // Blocks until connected (true), the attempt failed or Wi-Fi was turned off (false).
    // timeout_ms 0 = the time one pass over the list can take.
    static bool wait(uint32_t timeout_ms = 0);
    static Status status();
    static const char *statusText();          // user-readable, for message boxes
    static bool isConnected();
    static bool isRunning();                  // radio on (no forced light sleep)
    static bool inUse();                      // a start() not stopped yet (no sleep)
    static int  rssi();                       // dBm while connected, else 0
    static const char *getIp();               // "192.168.1.20" while connected, else ""
    static const char *getNetworkName();      // SSID joined, else ""
    static const char *getNetworkUserName();  // the watch's hostname

    // ---- Radio without a connection (EspNow), counted ----
    // Blocking. true: radio up, esp_wifi / esp_now calls allowed.
    static bool startRadio(uint32_t timeout_ms = 5000);
    static void stopRadio();

    // ---- Radio stacks, one start / stop at a time (Wi-Fi task, Ble) ----
    // Started together, both pass their internal RAM checks, then run out, and the BT controller asserts instead
    // of failing. No LVGL inside. Binary semaphore: any task may release it. UINT32_MAX = wait forever.
    static bool radioLock(uint32_t timeout_ms = UINT32_MAX);
    static void radioUnlock();

    // ---- HTTP(S), blocking: not on the LVGL task. HTTPS: Mozilla CA bundle. Redirects followed. ----
    struct HttpResult {
        int    status;      // HTTP status, -1: no answer
        size_t length;      // body bytes
        bool   truncated;   // body longer than max_len: cut
        char   error[128];  // why it failed, user-readable
    };
    // Body of a 2xx answer, NUL-terminated, freed with freeText(). nullptr: see result.
    static const char *sendGetRequest(const char *url, HttpResult *result = nullptr, size_t max_len = HTTP_BODY_MAX,
                                      uint32_t timeout_ms = HTTP_TIMEOUT_MS);
    // content_type nullptr: "application/x-www-form-urlencoded" (makePostParams()).
    static const char *sendPostRequest(const char *url, const char *body, const char *content_type = nullptr,
                                       HttpResult *result = nullptr, size_t max_len = HTTP_BODY_MAX,
                                       uint32_t timeout_ms = HTTP_TIMEOUT_MS);
    // GET url into path, through "<path>.part". expected_size > 0: checked. progress after each block
    // (total 0 = unknown).
    using Progress = void (*)(int64_t done, int64_t total, void *arg);
    static bool downloadFile(const char *url, const char *path, int64_t expected_size = 0, Progress progress = nullptr,
                             void *arg = nullptr, HttpResult *result = nullptr, uint32_t timeout_ms = HTTP_TIMEOUT_MS);
    // {"key": 352, "mode": "a b"} -> "key=352&mode=a%20b" (GET) / "key=352&mode=a+b" (POST form).
    // Freed with freeText(). nullptr: not an object, or out of memory.
    static const char *makeGetParams(const cJSON *params);
    static const char *makePostParams(const cJSON *params);
    static void freeText(const char *text);
};

} // namespace esp_brookesia::apps
