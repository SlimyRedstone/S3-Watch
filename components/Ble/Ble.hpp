#pragma once

#include <cstddef>
#include <cstdint>

struct ble_gatt_svc_def;   // host/ble_gatt.h

namespace esp_brookesia::apps {

// NimBLE stack shared by every app: start / stop, advertising, bonding (Just Works, LE Secure Connections),
// Battery Service (0x180F). Apps add their GATT services before the stack starts (BLEMouse: HID).
class Ble {
public:
    // The controller allocates from internal RAM only and asserts instead of failing when it runs out: checked
    // first. The host heap is in PSRAM (CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL).
    static constexpr size_t MIN_INTERNAL_FREE  = 72 * 1024;
    static constexpr size_t MIN_INTERNAL_BLOCK = 24 * 1024;
    static constexpr int    MAX_SERVICES       = 4;
    static constexpr int    MAX_LISTENERS      = 4;

    // GAP name, advertised too. Up to 31 bytes (CONFIG_BT_NIMBLE_GAP_DEVICE_NAME_MAX_LEN). Next start.
    static void setDeviceName(const char *name);
    // One 16-bit service UUID (0: none) and the appearance, advertised. Next start.
    static void setAdvertising(uint16_t service_uuid, uint16_t appearance);
    // Static table (kept). Next start. false: list full.
    static bool addServices(const ble_gatt_svc_def *services);

    // Blocking (stop: a few ms, until the host task exits). Radio lock taken. false: state not reached
    // (internal RAM).
    static bool start();
    static bool stop();
    // Boot: start() on a task (core 0), app install does not wait for the controller. The radio lock is taken
    // now when free, so a Wi-Fi start queued later comes after Bluetooth.
    static void startInBackground();
    static bool isRunning();
    static bool isConnected();
    static uint16_t connHandle();             // BLE_HS_CONN_HANDLE_NONE when not connected

    // Notification on a characteristic value handle, to the connected central. false: not sent.
    static bool notify(uint16_t value_handle, const void *data, size_t len);

    // Battery Service level, 0..100 %. Subscribed centrals are notified when it changes.
    static void sendBatteryLevel(uint8_t percent);

    // Connection changes, on the NimBLE host task (LVGL only under bsp_display_lock()).
    // stop(): one false call afterwards, on the caller of stop().
    using Listener = void (*)(bool connected, void *arg);
    static bool addListener(Listener cb, void *arg = nullptr);   // false: list full
    static void removeListener(Listener cb, void *arg = nullptr);
};

} // namespace esp_brookesia::apps
