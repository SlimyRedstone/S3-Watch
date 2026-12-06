/*
 * Settings > Display > "Delete Wallpaper": confirmation prompt, then the eraser registered by main/ (wallpaper.cpp).
 * Only the flash copy is erased, the SD card is not touched.
 */
#include "Settings.hpp"
#include "SettingsDialog.hpp"

#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Settings"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps {

namespace {

constexpr const char *TITLE      = "Delete Wallpaper";
constexpr uint32_t    TASK_STACK = 6 * 1024;              // internal RAM: the eraser writes to flash

Settings::WallpaperEraser s_eraser = nullptr;
std::atomic<bool>         s_busy{false};

void delete_task(void *)
{
    const bool ok = s_eraser();
    ESP_UTILS_LOGI("Wallpaper %s", ok ? "deleted" : "not deleted");
    dialog::message(TITLE, ok ? "Wallpaper deleted." : "Could not erase the wallpaper from the flash.");
    s_busy = false;
    vTaskDelete(nullptr);
}

// The eraser takes the wallpaper lock before the LVGL lock: not on the LVGL task.
void delete_confirmed()
{
    if (s_busy.exchange(true)) {
        return;
    }
    if (xTaskCreatePinnedToCore(delete_task, "wp_delete", TASK_STACK, nullptr, 3, nullptr, 0) != pdPASS) {
        s_busy = false;
        dialog::message(TITLE, "Could not start the task (memory).");
    }
}

} // namespace

void Settings::setWallpaperEraser(WallpaperEraser eraser)
{
    s_eraser = eraser;
}

} // namespace esp_brookesia::apps

void delete_wallpaper_button(lv_event_t *e)
{
    using namespace esp_brookesia::apps;
    (void)e;
    if (s_eraser == nullptr) {
        dialog::message(TITLE, "Not available in this firmware.");
        return;
    }
    create_confirm_prompt("Delete the wallpaper stored in the watch?\n\n"
                          "A background picture still on the SD card is loaded again at the next boot.",
                          delete_confirmed, nullptr);
}
