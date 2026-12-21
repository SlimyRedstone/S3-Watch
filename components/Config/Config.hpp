#pragma once

#include <cstddef>
#include <cstdint>

struct cJSON;   // cJSON.h (json component, public requirement)

namespace esp_brookesia::apps {

// JSON config files and the SD card, for every app.
// getConfig() result: owned by the caller (cJSON_Delete()). Lookups return items owned by their parent.
// Keys are case-insensitive (cJSON_GetObjectItem()).
// Inside a systems::phone::App member, write apps::Config: App::Config (Brookesia) hides this name.
class Config {
public:
    static constexpr size_t   FILE_MAX   = 8192;   // longest file getConfig() reads by default
    static constexpr uint32_t SD_WAIT_MS = 3500;   // card power-up (up to 3 s of ACMD41 polls) + FAT mount

    // ---- SD card ----
    // Mounted once by Settings at boot (background task). after(mounted) runs on the mounting task before
    // waitSdCard() returns. Blocking.
    using MountedHook = void (*)(bool mounted);
    static bool mountSdCard(MountedHook after = nullptr);
    static bool isSdMounted();
    // Waits for mountSdCard() to end. false: no card, or not mounted within timeout_ms (UINT32_MAX = forever).
    // On the LVGL task only right after a cold power-on (~2 s), else it returns at once.
    static bool waitSdCard(uint32_t timeout_ms = SD_WAIT_MS);
    // "/sdcard/apps/x.json" -> "apps/x.json", for messages. Other paths unchanged.
    static const char *sdRelativePath(const char *path);

    // ---- Files ----
    // nullptr on failure. error (optional): 0, errno of the failing file call (ENOENT: missing),
    // EINVAL (empty or not JSON), ENOMEM, EIO. Longer than max_len - 1 bytes: cut, so not JSON.
    static cJSON *getConfig(const char *path, int *error = nullptr, size_t max_len = FILE_MAX);
    // Pretty-printed. A missing folder (one level) is created. 0, or the errno of the failing file call.
    static int setConfig(const char *path, const cJSON *json);

    // ---- Lookups ----
    static cJSON *getValueFromKey(const cJSON *json, const char *key);     // top level only. nullptr: missing
    static cJSON *getValueFromArray(const cJSON *array, const char *key);  // first element holding key. nullptr: none
    static int getIndexFromArray(const cJSON *array, const char *key);     // -1: none

    // ---- Typed reads ----
    static bool getBool(const cJSON *json, const char *key, bool def);                  // not a bool: def
    static int getInt(const cJSON *json, const char *key, int def, int min, int max);   // not a number: def, clamped
};

} // namespace esp_brookesia::apps
