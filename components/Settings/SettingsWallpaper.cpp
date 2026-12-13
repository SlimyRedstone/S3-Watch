/*
 * Wallpaper actions, both on main/'s wallpaper.cpp through hooks it registers:
 *   - Settings > Display > "Delete Wallpaper": confirmation, then the flash copy is erased (SD card not touched).
 *   - File Explorer > picture > "Set as wallpaper": confirmation, then the picture is decoded, shown and stored.
 * One at a time: both write the same flash copy.
 */
#include "Settings.hpp"
#include "SettingsDialog.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Settings"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps {

namespace {

constexpr const char *DELETE_TITLE = "Delete Wallpaper";
constexpr const char *SET_TITLE    = "Set Wallpaper";
constexpr uint32_t    TASK_STACK   = 6 * 1024;            // internal RAM: decode + flash write (wallpaper.cpp)

Settings::WallpaperEraser s_eraser = nullptr;
Settings::WallpaperSetter s_setter = nullptr;
std::atomic<bool>         s_busy{false};
char                      s_path[160];                     // picture waiting for "Yes"

// The hooks take the wallpaper lock before the LVGL lock: not on the LVGL task.
bool start_task(TaskFunction_t fn, const char *name, const char *title)
{
    if (s_busy.exchange(true)) {
        dialog::message(title, "Another wallpaper change is running.");
        return false;
    }
    if (xTaskCreatePinnedToCore(fn, name, TASK_STACK, nullptr, 3, nullptr, 0) != pdPASS) {
        s_busy = false;
        dialog::message(title, "Could not start the task (memory).");
        return false;
    }
    return true;
}

void delete_task(void *)
{
    const bool ok = s_eraser();
    ESP_UTILS_LOGI("Wallpaper %s", ok ? "deleted" : "not deleted");
    dialog::message(DELETE_TITLE, ok ? "Wallpaper deleted." : "Could not erase the wallpaper from the flash.");
    s_busy = false;
    vTaskDelete(nullptr);
}

void delete_confirmed()
{
    start_task(delete_task, "wp_delete", DELETE_TITLE);
}

void set_task(void *)
{
    const char *err = s_setter(s_path);
    dialog::message(SET_TITLE, err == nullptr ? "Wallpaper set." : err);
    s_busy = false;
    vTaskDelete(nullptr);
}

void set_confirmed()
{
    dialog::show(SET_TITLE, "Applying the picture...", 0);   // no close button: the task's result replaces it
    start_task(set_task, "wp_set", SET_TITLE);
}

} // namespace

void Settings::setWallpaperEraser(WallpaperEraser eraser)
{
    s_eraser = eraser;
}

void Settings::setWallpaperSetter(WallpaperSetter setter)
{
    s_setter = setter;
}

} // namespace esp_brookesia::apps

void delete_wallpaper_button(lv_event_t *e)
{
    using namespace esp_brookesia::apps;
    (void)e;
    if (s_eraser == nullptr) {
        dialog::message(DELETE_TITLE, "Not available in this firmware.");
        return;
    }
    create_confirm_prompt("Delete the wallpaper stored in the watch?\n\n"
                          "A background picture still on the SD card is loaded again at the next boot.",
                          delete_confirmed, nullptr);
}

void set_wallpaper_from_file(const char *path)
{
    using namespace esp_brookesia::apps;
    if (s_setter == nullptr) {
        dialog::message(SET_TITLE, "Not available in this firmware.");
        return;
    }
    if (s_busy.load()) {
        dialog::message(SET_TITLE, "Another wallpaper change is running.");
        return;
    }
    if (path == nullptr || strlen(path) >= sizeof(s_path)) {
        dialog::message(SET_TITLE, "File path too long.");
        return;
    }
    strcpy(s_path, path);
    const char *name = strrchr(s_path, '/');
    char text[sizeof(s_path) + 96];
    snprintf(text, sizeof(text), "Set %s as the wallpaper?\n\nIt replaces the wallpaper stored in the watch.",
             name != nullptr ? name + 1 : s_path);
    create_confirm_prompt(text, set_confirmed, nullptr);
}
