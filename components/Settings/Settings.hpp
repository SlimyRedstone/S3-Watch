/*
 * Settings app.
 *
 * Jobs:
 *   1. Persistent configuration (AppConfig), loaded from / saved to the SD
 *      card as JSON, with a copy in flash (NVS) used when the SD card is
 *      missing or its file is broken. Other apps read Settings::cfg directly.
 *   2. Background service: feed the Brookesia status-bar battery icon from
 *      the AXP2101 PMU, drive the vibration motor on UI touches, keep the
 *      Bluetooth status-bar icon in sync.
 *   3. Foreground UI: the EEZ-generated menu in ui/ (never edited by hand).
 *      The C getters/setters it calls live in Settings.cpp and are plain
 *      views over AppConfig; the slider/switch handlers apply the value to
 *      the hardware and schedule a save.
 *   4. Wi-Fi owner (SettingsWifi.cpp): the only code that starts, connects
 *      and stops the station. Apps ask for a connection with requestWifi().
 *   5. Battery rows and statistics (SettingsBattery.cpp): status, voltages,
 *      estimated current and battery life (awake / sleeping).
 *   6. Power (SettingsPower.cpp): AXP2101 PMU, backlight, AOD, light / deep
 *      sleep, wake-ups, user button click, power key, Smart Shutdown.
 *
 * JSON layout (/sdcard/.settings.json, same text in NVS "settings"/"json"):
 *   { "settings": {
 *       "device":    { "name" },
 *       "display":   { "brightness", "full_refresh", "dim_screen", "user_button_wake_up",
 *                      "disable_sleep_on_charge", "light_sleep_brightness",
 *                      "light_sleep_delay_s", "deep_sleep_delay_s",
 *                      "smart_shutdown" (hours, 0 = off) },
 *       "audio":     { "vibrations", "vibration_duration", "volume" },
 *       "bluetooth": { "enabled" },
 *       "wifi":      { "enabled", "disabled_on_boot",
 *                      "ssid": ["Home", "Phone"], "pass": ["password", false] },
 *       "espnow":    { "enabled" },
 *       "battery":   { "show_percentage" },
 *       "upgrade":   { "enabled", "src_url" },
 *       "time":      { "timezone", "posix" (POSIX TZ strings, posix used when set), "ntp_server" },
 *       "developer": { "performance_counter" },
 *       "apps":      { "unloaded": ["Sonometer", "RemoteNow"] } } }
 */
#pragma once

#include "esp_brookesia.hpp"
struct cJSON;                                          // cJSON.h, only in the .cpp files
#include "esp_log.h"
#include "lvgl.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include <ctime>                                       // struct tm (time / RTC API)

// Firmware update source, used when settings.upgrade.src_url is missing.
#define SETTINGS_DEFAULT_UPDATE_URL "https://api.slimyredstone.net/code/s3-watch/version"
// settings.time defaults (SettingsTime.cpp)
#define SETTINGS_DEFAULT_TZ         "UTC0"            // POSIX TZ
#define SETTINGS_DEFAULT_NTP_SERVER "pool.ntp.org"

namespace esp_brookesia::apps {

class Settings : public systems::phone::App {
public:
    static constexpr uint8_t  PMU_I2C_ADDR     = 0x34;
    static constexpr uint32_t STATUS_PERIOD_MS = 1500; // status bar update
    static constexpr uint32_t SAVE_DEBOUNCE_MS = 1000;     // slider drag -> one SD write

    // Vibration motor: GPIO18, active high, through a transistor (schematic
    // "Motor" block; same pin the Waveshare factory firmware uses).
    static constexpr gpio_num_t MOTOR_GPIO       = GPIO_NUM_18;
    static constexpr uint32_t   MOTOR_MAX_ON_MS  = 1000;   // hard cap, whatever the config says

    // settings.apps.unloaded (see "Apps loaded on boot" below)
    static constexpr int APPS_MAX     = 16;                // entries
    static constexpr int APP_NAME_MAX = 32;                // bytes per name, with the terminator

    // settings.display.smart_shutdown, hours (0 = off). The switch turns it on
    // at the last value used, else the default. Hand edits: 0..MAX.
    static constexpr int SMART_SHUTDOWN_DEFAULT_H = 4;
    static constexpr int SMART_SHUTDOWN_MAX_H     = 168;   // one week

    // ---- Persistent app config (read by other apps; saved to SD) ----
    // Defaults equal the initial values of the generated UI widgets.
    struct AppConfig {
        // settings.device.name (a top-level "device.name" is read too, then
        // saved under settings). BLE: GAP name + advertising. Wi-Fi: DHCP
        // hostname, the name routers list, as a hostname (see SettingsWifi.cpp).
        struct Device {
            char name[32] = "S3 Watch";              // up to 31 bytes (NimBLE GAP name limit)
        } device;
        struct Display {
            int  brightness               = 85;    // 1..100 %  (slider "Brightness")
            bool full_refresh             = false; // every refresh redraws the whole screen (applyFullRefresh())
            bool dim_screen               = false; // light sleep keeps the panel on at light_sleep_brightness
            bool user_button_wake_up      = false; // GPIO0 wakes from light/deep sleep
            bool disable_sleep_on_charge  = false; // no light/deep sleep while VBUS is present
            int  light_sleep_brightness   = 80;    // 1..255 (slider scale; panel takes %, see lightSleepBrightnessPercent())
            int  light_sleep_delay_s      = 15;    // 5..30 s of inactivity
            int  deep_sleep_delay_s       = 30;    // 10..60 s of inactivity (must exceed light_sleep_delay_s)
            // settings.display.smart_shutdown: hours of total inactivity before
            // the watch powers off, 0 = off (switch "Smart Shutdown").
            int  smart_shutdown_h         = SMART_SHUTDOWN_DEFAULT_H;
        } display;
        struct Audio {
            bool vibrations               = false; // haptic tick on UI elements
            int  vibration_duration_ms    = 100;   // length of one tick
            int  volume                   = 30;    // 0..100 speaker volume
        } audio;
        struct Bluetooth { bool enabled = false; } bluetooth;
        struct Wifi {
            bool enabled          = false;   // "Enable WiFi" switch: apps may use Wi-Fi
            bool disabled_on_boot = false;   // true: radio off until an app asks (requestWifi())
            // The saved networks (wifi.ssid / wifi.pass) are kept by SettingsWifi.cpp, see wifiNetworkCount().
        } wifi;
        struct Espnow    { bool enabled = false; } espnow;
        struct Battery   { bool show_percentage = false; } battery;     // "Display percentage" switch
        struct Upgrade {
            bool enabled = false;                                       // UI only, no switch in the menu yet
            char src_url[192] = SETTINGS_DEFAULT_UPDATE_URL;            // version document, see fetchLatestVersion()
        } upgrade;
        // Local time = system time (UTC) in this timezone; the RTC holds UTC.
        // Both zone fields are POSIX TZ strings, DST rules included, e.g.
        // "CET-1CEST,M3.5.0,M10.5.0/3", "UTC0". Used: posix when set, else
        // timezone, else UTC0 (applyTimezone()). "" = not set.
        struct Time {
            char timezone[64]   = SETTINGS_DEFAULT_TZ;          // "timezone"
            char posix[64]      = "";                           // "posix": wins over timezone when set
            char ntp_server[64] = SETTINGS_DEFAULT_NTP_SERVER;  // "Update Time and RTC" button
        } time;
        struct Developer { bool performance_counter = false; } developer;
        struct Apps {
            // Registered apps main.cpp does not create at boot (Settings > Apps).
            // Names not registered (app removed from the firmware) are kept.
            char    unloaded[APPS_MAX][APP_NAME_MAX] = {};
            uint8_t unloaded_count = 0;
        } apps;
    };
    static AppConfig cfg;                              // live values
    static constexpr const char *CFG_PATH     = "/sdcard/.settings.json";
    static constexpr const char *CFG_BAD_PATH = "/sdcard/.settings.bad.json";   // unreadable file, kept for the user
    static constexpr const char *CFG_NVS_NAMESPACE = "settings";                // flash copy: NVS blob
    static constexpr const char *CFG_NVS_KEY       = "json";
    // 32-byte blob: SHA-256 of the text the SD file and the flash copy both
    // held at their last sync. At boot only the SD file is hashed and compared
    // with it. Was "sync_hash" (u32 FNV-1a), erased at the first store.
    static constexpr const char *CFG_NVS_SYNC_KEY  = "sync_sha256";
    // Longest wait for the background SD mount: ESP-IDF gives a card up to 3 s
    // to finish its power-up (300 x 10 ms ACMD41 polls), plus the FAT mount.
    static constexpr uint32_t SD_WAIT_MS = 3500;

    // Load cfg once, from the flash copy (NVS, a few ms; defaults if none),
    // and start the SD card mount in the background ("settings_sd" task).
    // Idempotent, safe from any app's init(): the registry order of app inits
    // is not defined, so an app that needs a setting at init time (BLEMouse)
    // calls this first. Returns isSdMounted(), usually false this early.
    //
    // Once mounted, SHA-256(SD file) is compared with the sync hash in NVS:
    //  - equal: SD unchanged since the last sync. save() brings it in line
    //    with cfg (changes made on the watch without the card, new keys);
    //  - different: edited outside the watch. The flash copy becomes the SD
    //    text, the sync hash is updated, the watch restarts so every app
    //    starts with it (cfg is already in use, and the next save() would
    //    write the old values over the edit). Edits on both sides: SD wins;
    //  - not JSON: renamed to .settings.bad.json, rewritten from cfg;
    //  - missing: written from cfg.
    static bool ensureLoaded();
    // cfg -> flash copy + SD file (when mounted). Each is written only when
    // its content changes. Not from a task whose stack is in PSRAM (NVS write).
    static bool save();
    static void saveLater();                           // debounced save() (LVGL task only)

    // ---- Apply helpers (hardware side of each setting) ----
    // Panel brightness in percent. Takes the LVGL lock itself (the brightness
    // command shares the QSPI handle with the LVGL flush), so it is callable
    // from any task. Clamped to 0..100.
    static void setPanelBrightness(int percent);
    static void applyBrightness();                     // = setPanelBrightness(cfg.display.brightness)
    static int  lightSleepBrightnessPercent();         // cfg.display.light_sleep_brightness (1..255) -> 1..100

    // Speaker volume -> codec, if the codec has been brought up (Recorder
    // does that lazily). No-op otherwise; the codec init reads cfg itself.
    static void applyVolume();
    static void setVolume(int volume);                 // cfg + apply + saveLater()

    // One vibration tick. ms == 0 -> cfg.audio.vibration_duration_ms. Does
    // nothing while cfg.audio.vibrations is false. Non-blocking (esp_timer
    // turns the motor off). Callable from any task.
    static void vibrate(uint32_t ms = 0);

    // Bluetooth on/off is owned by the BLE app (BLEMouse). It registers a
    // handler at init; the Settings switch calls it. Settings cannot depend
    // on BLEMouse at link time (BLEMouse already depends on Settings).
    // The handler returns false if the requested state could not be reached
    // (e.g. not enough internal RAM to start the controller).
    using BluetoothHandler = bool (*)(bool enable);
    static void setBluetoothHandler(BluetoothHandler handler);
    static bool applyBluetooth();                      // handler(cfg.bluetooth.enabled)
    static volatile bool bluetooth_running;            // set by the BLE app while the stack is up

    // Display > "Delete Wallpaper" (SettingsWallpaper.cpp). The wallpaper lives in main/ (wallpaper.cpp), which
    // depends on Settings: main registers the eraser. Called after the user confirms, on a worker task with an
    // internal-RAM stack, without the LVGL lock. true: no stored copy left.
    using WallpaperEraser = bool (*)();
    static void setWallpaperEraser(WallpaperEraser eraser);
    // File Explorer > "Set as wallpaper" (set_wallpaper_from_file()), same rules as the eraser. path: fopen path.
    // nullptr: shown and stored, else the reason (static text).
    using WallpaperSetter = const char *(*)(const char *path);
    static void setWallpaperSetter(WallpaperSetter setter);

    // Radio stacks, one change at a time: Wi-Fi start (its worker task) and
    // Bluetooth start / stop (BLE app). Started together, both pass their
    // internal RAM checks, then run out, and the BT controller asserts instead
    // of failing. No LVGL inside the lock. Binary semaphore, not a mutex:
    // any task may release it (the BLE app takes it at init on the main task,
    // its boot task releases it). timeout_ms UINT32_MAX = wait forever.
    static bool radioLock(uint32_t timeout_ms = UINT32_MAX);
    static void radioUnlock();

    // LVGL performance monitor (FPS / CPU / render+flush time, bottom right)
    // shown or hidden per cfg.developer.performance_counter. LVGL creates it
    // at display creation (CONFIG_LV_USE_PERF_MONITOR); hidden, its refresh
    // timer is paused too. Needs the LVGL lock (LVGL task or LvLockGuard).
    static void applyPerformanceCounter();

    // Display refresh per cfg.display.full_refresh. On: every invalidated area
    // is widened to the whole screen, so each refresh redraws and sends the
    // full frame (still through the two 20-line DMA buffers of main.cpp). Off:
    // only the changed areas (LVGL default). Needs the LVGL lock.
    static void applyFullRefresh();

    // ---- Status bar (top-right icon area + clock) ----
    // Wi-Fi icon only while Wi-Fi or ESP-NOW is enabled: connected -> 3 bars,
    // else the "Wi-Fi off" glyph. Called on the switches and by the status timer.
    static void refreshWifiIcon();
    // Battery percentage text next to the battery icon (cfg.battery.show_percentage).
    static void applyBatteryPercentage();
    // Moves the clock left once more than STATUS_ICONS_BEFORE_SHIFT icons are
    // shown (by the width of the extra ones), and whenever the icons would
    // reach it. Runs on every layout change of the icon or clock area.
    static void layoutStatusBar();
    static constexpr int     STATUS_ICONS_BEFORE_SHIFT = 3;
    static constexpr uint8_t STATUS_CLOCK_AREA         = 1;   // main/dark/status_bar_data.hpp
    static constexpr uint8_t STATUS_ICON_AREA          = 2;

    // ---- Firmware version / update (SettingsUpgrade.cpp) ----
    struct FirmwareVersion {
        uint16_t major_num;
        uint16_t minor_num;
        uint16_t patch_num;
    };
    static constexpr FirmwareVersion FW_VERSION = {0, 7, 6};    // installed firmware: bump on every release
    static FirmwareVersion getVersion() { return FW_VERSION; }
    static const char *getVersionText();                        // "v0.7.0"

    // Latest release. GET cfg.upgrade.src_url -> {"version":"v1.2.0","url":"<release document>"},
    // then GET that url ->
    //   {"last":{"t":"v1.2.0","n":[1,2,0]}, "url":"https://.../v1.2.0.bin",
    //    "file":{"size":{"bytes":N,"str":"N"},"hash":"<64 hex digits: SHA-256 of the .bin>"},
    //    "version":{"ota":true}}
    struct UpdateInfo {
        FirmwareVersion version;                                // from "n" (or parsed from "t")
        char tag[32];                                           // "t", e.g. "v1.2.0"
        char url[256];                                          // firmware image
        int64_t size;                                           // "file.size.bytes", 0: unknown
        uint8_t sha256[32];                                     // "file.hash", valid if has_sha256
        bool has_sha256;                                        // false: missing / not 64 hex digits
        bool ota;                                               // "version.ota", false/missing: USB update only
    };
    // Two blocking HTTP(S) GETs + parse. Do not call from the LVGL task. On failure
    // returns false with a user-readable reason in err.
    static bool fetchLatestVersion(UpdateInfo &out, char *err, size_t err_len);
    // "Check for updates" button, on a worker thread, with message boxes:
    // Wi-Fi, version check, download to the SD card (/sdcard/.temp/, reused
    // when already there), SHA-256 check, Yes / No prompt, install to the
    // other OTA slot, restart. See SettingsUpgrade.cpp.
    static void checkForUpdates();
    // Update check, download or install running (not the prompt between
    // them): no sleep (deep sleep would cut the download or the flash write).
    static bool isFirmwareBusy();
    // ---- Time, timezone, RTC (SettingsTime.cpp) ----
    // System time is UTC; local time = localtime_r() with TZ =
    // cfg.time.posix, or cfg.time.timezone if posix is empty. The PCF85063A
    // RTC (coin-cell backed) holds UTC.
    static constexpr uint8_t RTC_I2C_ADDR = 0x51;
    // TZ = cfg.time.posix, else cfg.time.timezone, else UTC0 (setenv +
    // tzset), kept in RTC memory for
    // restoreTimezone(). Called by ensureLoaded().
    static void applyTimezone();
    // Top of app_main, after a deep sleep: the TZ of the previous boot, before
    // anything calls localtime_r() (Podometer's ULP wake path never loads the
    // settings). No-op on a cold boot.
    static void restoreTimezone();
    // RTC as UTC. rtcRead: false if unreachable or the oscillator stopped
    // (backup power lost). rtcWrite: tm_wday must be set (gmtime_r does).
    static bool rtcRead(struct tm &utc);
    static bool rtcWrite(const struct tm &utc);
    // Boot (init()): system time from the RTC; RTC invalid: build time,
    // written back.
    static bool timeFromRtc();
    // "Update Time and RTC" button: Yes / No prompt, then Wi-Fi + NTP
    // (cfg.time.ntp_server) on a worker thread; system time and RTC set.
    static void syncTimeNtp();
    // NTP sync worker running, after Yes (no sleep).
    static bool isTimeSyncBusy();

    // Station connected with an IP (= wifiStatus() == CONNECTED).
    static bool isWifiConnected();
    // SD card mounted (settings file, firmware downloads). False while the
    // background mount started by ensureLoaded() is still running.
    static bool isSdMounted();
    // Waits for the background mount to end (card ready or absent), then
    // isSdMounted(). For code that reads the card early (Sonometer options).
    // Blocks the caller: on the LVGL task only right after a cold power-on
    // (card power-up, ~2 s), else it returns at once.
    static bool waitSdCard(uint32_t timeout_ms = SD_WAIT_MS);

    // ---- Wi-Fi (SettingsWifi.cpp) ----
    // Settings owns the radio, any app may ask for a connection (baton):
    //   if (Settings::requestWifi()) {            // false: Wi-Fi off / no valid network saved
    //       if (Settings::waitWifi()) { ...use the network... }   // worker thread, not the LVGL task
    //       Settings::releaseWifi();               // once per successful requestWifi()
    //   }
    // An LVGL app can instead poll wifiStatus() from an lv_timer.
    //  - wifi.enabled false: nothing runs, requestWifi() returns false.
    //  - disabled_on_boot false: connects at boot and stays connected.
    //  - disabled_on_boot true: radio off until requested, off again
    //    WIFI_IDLE_STOP_MS after the last releaseWifi().
    // Connecting = each saved network in order until one gives an IP. When
    // all fail the radio is turned off; the next request tries again.
    enum class WifiStatus : uint8_t {
        DISABLED,     // settings.wifi.enabled is false
        IDLE,         // enabled, radio off, nobody asked yet
        CONNECTING,   // trying the saved networks
        CONNECTED,    // station has an IP
        FAILED,       // no saved network answered, none saved, or the list is invalid
    };
    struct WifiNetwork {
        char ssid[33];                                 // 1..32 bytes
        char pass[65];                                 // up to 64 (64 = raw hex key)
        bool has_pass;                                 // false: open network ("pass" entry is false)
    };
    static constexpr int      WIFI_MAX_NETWORKS        = 10;
    static constexpr uint32_t WIFI_ATTEMPT_TIMEOUT_MS  = 20000;   // one network: scan + auth + DHCP
    static constexpr uint32_t WIFI_IDLE_STOP_MS        = 30000;   // disabled_on_boot: radio off after the last release
    // Internal RAM needed to start the radio (estimate, like BLEMouse's): tune
    // with the "Radio on: internal RAM A -> B free" log line.
    static constexpr size_t   WIFI_MIN_INTERNAL_FREE   = 56 * 1024;
    static constexpr size_t   WIFI_MIN_INTERNAL_BLOCK  = 16 * 1024;

    static bool requestWifi();                         // registers the need and returns at once
    static void releaseWifi();
    // Blocks until connected (true), the attempt failed or Wi-Fi was turned
    // off (false). timeout_ms 0 = the time one pass over the list can take.
    static bool waitWifi(uint32_t timeout_ms = 0);
    static WifiStatus wifiStatus();
    static const char *wifiStatusText();               // user-readable, for message boxes
    static int  wifiRssi();                            // dBm while connected, else 0
    static bool wifiIpText(char *out, size_t len);     // "192.168.1.20" while connected, else false + ""
    static bool wifiInUse();                           // an app holds a request (no sleep)
    static int  wifiNetworkCount();
    // Boot and "Enable WiFi" switch: start, keep or stop the radio per cfg.wifi.
    static void applyWifi();
    static volatile bool wifi_running;                 // radio started (no forced light sleep)

    // VBUS present (USB plugged). False if the PMU is not reachable.
    static bool isCharging();

    // ---- Battery (SettingsBattery.cpp) ----
    // The AXP2101 measures no current: the battery current and life rows are
    // estimates from its fuel gauge (% change over time x capacity).
    static constexpr int BATTERY_CAPACITY_MAH = 400;
    struct BatteryInfo {
        bool    pmu;                                   // PMU answered (false: everything else is empty)
        bool    battery;                               // pack detected
        bool    vbus;                                  // USB power present
        uint8_t charge_state;                          // AXP2101 STATUS2[2:0]: 0 trickle, 1 pre, 2 CC, 3 CV, 4 done, 5 stopped
        int     soc;                                   // fuel gauge %, -1 without pack / read error
        int     vbat_mv;                               // 0 without pack
        int     vbus_mv;                               // 0 without USB
    };
    static bool readBatteryInfo(BatteryInfo &out);     // SettingsPower.cpp (owns the PMU). Any task.
    // Around light sleep (or its BLE/Wi-Fi stand-in), and before deep sleep /
    // power off (statistics -> NVS, gauge % + time for the next boot).
    static void batterySleepBegin();
    static void batterySleepEnd();
    static void batteryCommit();

    // ---- Apps loaded on boot (SettingsApps.cpp) ----
    // main.cpp creates and installs only the registered apps for which
    // isAppLoadedOnBoot() is true (call ensureLoaded() first). An app left out
    // has no icon and its init() never runs. Changes apply at the next boot.
    //
    // App tags: set by the app itself with SETTINGS_APP_TAGS() (below), at
    // static init, so they are known for apps never created.
    enum AppTag : uint32_t {
        APP_TAG_HIDDEN        = 1u << 0,               // not listed in Settings > Apps (get_applications())
        APP_TAG_ALWAYS_LOADED = 1u << 1,               // never unloaded: settings.apps.unloaded entry ignored
        APP_TAG_SYSTEM        = APP_TAG_HIDDEN | APP_TAG_ALWAYS_LOADED,   // Clock, Settings
    };
    static void     tagApp(const char *name, uint32_t tags);   // adds to the app's tags (SETTINGS_APP_TAGS())
    static uint32_t appTags(const char *name);                 // 0: none
    static bool isAppAlwaysLoaded(const char *name);   // APP_TAG_ALWAYS_LOADED
    static bool isAppLoadedOnBoot(const char *name);   // not in cfg.apps.unloaded, or always loaded
    // cfg only (the caller saves). False: refused (always-loaded app, list full, name too long).
    static bool setAppLoadedOnBoot(const char *name, bool load);

    // Wake-lock. Any app may set this true to prevent the watch from
    // entering light/deep sleep while it is in use (e.g. flashlight).
    // Polled by the sleep monitor (SettingsPower.cpp).
    static volatile bool sleep_locked;

    // ---- Power (SettingsPower.cpp) ----
    // Idle (lv_disp_get_inactive_time): home app in front AOD_IDLE_MS -> panel off,
    // light_sleep_delay_s -> light sleep, deep_sleep_delay_s -> deep sleep.
    // After a wake-up the home app is shown WAKE_SHOW_US, then deep sleep without input.
    // User button click: panel on / off (home app in front), else the home app.
    // Power key held POWERKEY_LONG_PRESS_US: deep sleep.
    static constexpr uint32_t   AOD_IDLE_MS            = 5 * 1000;
    static constexpr uint32_t   LIGHT_SLEEP_IDLE_MS    = 15 * 1000;       // light_sleep_delay_s 0
    static constexpr int64_t    WAKE_SHOW_US           = 6 * 1000 * 1000;
    static constexpr int64_t    POWERKEY_LONG_PRESS_US = 1500 * 1000;
    static constexpr gpio_num_t TOUCH_INT_GPIO         = GPIO_NUM_38;     // active low, not RTC: light sleep only

    // Shown after a wake-up and on a click from another app (ClockApp).
    static void setHomeApp(systems::base::App *app);
    static bool isHomeInFront();
    static bool showHomeApp();                         // LVGL task

    // Instead of bsp_display_backlight_on/off(): takes the LVGL lock (QSPI handle shared with the
    // flush). on: cfg.display.brightness, or the screen hold. Any task, also before the display exists.
    static void setBacklight(bool on);
    // Panel DISPOFF + SLPIN, before deep sleep (waking is a reboot). LVGL lock taken.
    static void displayEnterSleep();
    // Panel lit at percent (flashlight): no dim, no sleep, no power-key sleep.
    // 0: released, cfg brightness, idle counter restarted.
    static void holdScreen(int percent);
    // Chip kept up (recording): no light / deep sleep, the panel dims and turns off as usual. Counted.
    static void holdAwake();
    static void releaseAwake();
    // Run before every deep sleep / power off, LVGL lock held. false: list full (4).
    using SleepHook = void (*)();
    static bool addSleepHook(SleepHook hook);
    // Fuel gauge %, cached by the status timer (no I2C). -1: no pack / PMU.
    static int batteryPercent();
    // DFS (esp_pm) max CPU frequency: max_mhz (80 / 160 / 240), 0 = back to the boot value
    // (main/boot.cpp). Busy CPU and APB locks (I2S, radios) run at it. Any task.
    static bool capCpuFrequency(int max_mhz);

    // Takes over deep sleep, never returns (Podometer: ESP32-S3 deep sleep, ULP running).
    // nullptr: PMU power-off, or ESP deep sleep with GPIO0 wake (user_button_wake_up).
    using DeepSleepHandler = void (*)();
    static void setDeepSleepHandler(DeepSleepHandler handler);

    // AXP2101 rails cut for ULP sleep. Explicit allow-list, keep 0: a rail feeding the I2C
    // pull-ups or the PMU interface cannot be turned back on (power key > 4 s only).
    // DC1 (ESP32-S3, IMU, display) is never cut. The panel is put to sleep too.
    enum RailMask : uint32_t {
        RAIL_NONE    = 0,
        RAIL_DC2     = 1u << 0,
        RAIL_DC3     = 1u << 1,
        RAIL_DC4     = 1u << 2,
        RAIL_DC5     = 1u << 3,
        RAIL_ALDO1   = 1u << 4,
        RAIL_ALDO2   = 1u << 5,
        RAIL_ALDO3   = 1u << 6,
        RAIL_ALDO4   = 1u << 7,
        RAIL_BLDO1   = 1u << 8,
        RAIL_BLDO2   = 1u << 9,
        RAIL_CPUSLDO = 1u << 10,
        RAIL_DLDO1   = 1u << 11,
        RAIL_DLDO2   = 1u << 12,
    };
    static void powerDownForUlpSleep(uint32_t drop_mask);
    // app_main, after bsp_i2c_init(), before the display. No-op on a cold boot.
    static void powerUpAfterUlpSleep();

    // Smart Shutdown (cfg.display.smart_shutdown_h): PMU power-off after that long without
    // use, counted across deep sleeps (deadline in RTC memory, timer wake), on battery only.
    enum Sleeper : uint8_t {
        SLEEPER_NONE   = 0,
        SLEEPER_BUTTON = 1,   // deep sleep with GPIO0 wake
        SLEEPER_ULP    = 2,   // Podometer's deep sleep (ULP + GPIO0 wake)
    };
    // After esp_sleep_disable_wakeup_source(ALL), before esp_deep_sleep_start().
    // who: the path that sleeps again on that wake.
    static void smartShutdownArm(Sleeper who);
    static bool wokeFromSmartShutdownTimer(Sleeper who);
    // Due and on battery: power-off, no return. Else returns (next arm: 1 h).
    static void smartShutdownIfDue();
    // app_main, after Podometer::handleUlpWakeAndSleep(). Timer wake from the GPIO0 deep
    // sleep: power-off or sleep again, no return. Else clears the deadline, false.
    static bool handleSmartShutdownWake();

    // Bluetooth status-bar icon (shown next to the SD-card icon while a BLE
    // central is connected). Called by BLEMouse from its connection callback.
    // Caller must hold the LVGL lock. Safe to call before the status bar
    // exists: the state is remembered and applied by the status timer.
    static void setBluetoothConnected(bool connected);

    // esp_timer callback that stops the motor (public: registered by a
    // file-scope helper in Settings.cpp).
    static void onMotorOff(void *arg);

    static Settings *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~Settings();

    bool run()  override;
    bool back() override;
    bool init() override;
    bool deinit() override;

protected:
    Settings(bool use_status_bar, bool use_navigation_bar);

private:
    static bool loadFromText(const char *text);       // JSON -> cfg; false if not JSON
    static char *buildJson();                          // cfg -> JSON text (cJSON_free())
    static bool saveLocked();                          // save(), storage lock held
    static void sdSync(bool show_icon);                // mount + compare + sync (see ensureLoaded())
    static void sdSyncTask(void *arg);                 // sdSync() on the "settings_sd" task
    static void showSdIcon();                          // status-bar SD icon once mounted (LVGL lock held)
    // settings.wifi.ssid / pass <-> the network list (SettingsWifi.cpp).
    static void wifiListFromJson(cJSON *wifi);
    static void wifiListToJson(cJSON *wifi);
    // settings.apps.unloaded <-> cfg.apps (SettingsApps.cpp). nullptr: none unloaded.
    static void appsFromJson(cJSON *apps);
    static void appsToJson(cJSON *apps);
    static void syncAppList(lv_obj_t *root);           // run(): app list checkboxes <- cfg, always-loaded rows disabled
    static void onStatusTimer(lv_timer_t *t);
    static void refreshIpLabel();                      // WiFi > IP address row, while the menu is open
    static void batteryInit();                         // statistics <- NVS (init, after ensureLoaded())
    static void batteryTick();                         // status timer: gauge sample every 10 s, periodic save
    static void batteryBindLabels(lv_obj_t *root);     // run(): find the Battery rows
    static bool pmuOpen();                             // init(): measures, power key, charger, IRQs
    static bool statusBattery(int &pct, bool &charging, bool &battery);   // status timer, caches batteryPercent()
    static void powerInit();                           // init(): poll timer, sleep monitor, click
    static void powerDeinit();
    static void refreshBatteryLabels();                // status timer, while the menu is open
    static void onSaveTimer(lv_timer_t *t);
    static void onIndevPressed(lv_event_t *e);
    static void onStatusBarLayout(lv_event_t *e);
    static systems::phone::StatusBar *statusBar();
    static void syncSlidersFromCfg(lv_obj_t *root);

    static Settings *_instance;

    // Bluetooth icon state (see setBluetoothConnected()).
    static bool _bt_connected;
    static bool _bt_icon_shown;
    static void syncBluetoothIcon();
    static BluetoothHandler _bt_handler;

    // Background status-bar update timer (always alive after init()).
    lv_timer_t *_status_timer = nullptr;
    static lv_timer_t *_save_timer;   // debounced save, one-shot
};

} // namespace esp_brookesia::apps

// Tags an app by its registry name (the name given to
// ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR), at static init. In the app's .cpp:
//     SETTINGS_APP_TAGS(APP_NAME, Settings::APP_TAG_SYSTEM);
#define SETTINGS_APP_TAGS_CAT2(a, b) a##b
#define SETTINGS_APP_TAGS_CAT(a, b)  SETTINGS_APP_TAGS_CAT2(a, b)
#define SETTINGS_APP_TAGS(name, tags)                                                  \
    [[maybe_unused]] static const bool SETTINGS_APP_TAGS_CAT(s_settings_app_tags_, __LINE__) = \
        (::esp_brookesia::apps::Settings::tagApp((name), (tags)), true)
