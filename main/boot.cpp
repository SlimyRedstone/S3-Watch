#include "boot.hpp"
#include "boost/thread.hpp"
#include "bsp/esp-bsp.h"
#include "screen.h"
#include "Podometer.hpp"
#include "Settings.hpp"
#include "UserButton.hpp"
#include "wallpaper.hpp"
#include "./dark/stylesheet.hpp"
#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Boot"
#include "esp_lib_utils.h"
#include "draw/lv_image_decoder_private.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <cstring>
#include <ctime>
#include <functional>

using namespace esp_brookesia;
using namespace esp_brookesia::gui;
using namespace esp_brookesia::systems::phone;

namespace boot {

constexpr bool SHOW_MEM_INFO = false;
constexpr bool QUIET_LOG = true;   // a UART log line blocks its task ~10 ms

QuietLog::QuietLog()
{
    if constexpr (QUIET_LOG) {
        esp_log_level_set("*", ESP_LOG_WARN);   // first: "*" clears per-tag levels
        esp_log_level_set("TIMING", ESP_LOG_INFO);
    }
}

QuietLog::~QuietLog()
{
    if constexpr (QUIET_LOG) {
        esp_log_level_set("*", (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
    }
}

// Init on a pinned core: drivers put their interrupt on the calling core.
// Core 0: radio stacks. Core 1: LVGL, display, touch.
struct CoreJob {
    std::function<void()> fn;
    SemaphoreHandle_t     done = nullptr;
};

static void core_job_task(void *p)
{
    auto *job = static_cast<CoreJob *>(p);
    job->fn();
    xSemaphoreGive(job->done);
    vTaskDelete(nullptr);
}

// nullptr (fn not run) on failure.
static CoreJob *core_start(BaseType_t core, const char *name, std::function<void()> fn)
{
    auto *job = new (std::nothrow) CoreJob{ std::move(fn) };
    ESP_UTILS_CHECK_NULL_RETURN(job, nullptr, "Create job '%s' failed", name);
    job->done = xSemaphoreCreateBinary();
    if (job->done != nullptr &&
        xTaskCreatePinnedToCore(core_job_task, name, 8 * 1024, job, 5, nullptr, core) == pdPASS) {
        return job;
    }
    if (job->done != nullptr) {
        vSemaphoreDelete(job->done);
    }
    delete job;
    ESP_UTILS_LOGE("Create task '%s' failed", name);
    return nullptr;
}

static void core_join(CoreJob *job)
{
    if (job == nullptr) {
        return;
    }
    xSemaphoreTake(job->done, portMAX_DELAY);
    vSemaphoreDelete(job->done);
    delete job;
}

static void run_on_core(BaseType_t core, std::function<void()> fn)
{
    core_join(core_start(core, "core_init", std::move(fn)));
}

static CoreJob *s_settings_job = nullptr;

// Rollback: a new OTA image must confirm itself, else the next reset reverts it.
static void confirm_running_firmware()
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running == nullptr || esp_ota_get_state_partition(running, &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGW("OTA", "New firmware %s in %s confirmed: rollback cancelled",
                 apps::Settings::getVersionText(), running->label);
    } else {
        ESP_LOGE("OTA", "Firmware confirmation failed (%s): next reset rolls back", esp_err_to_name(err));
    }
}

static void configure_pm()
{
    esp_pm_config_t cfg = {
        .max_freq_mhz       = 240,
        .min_freq_mhz       = 40,
        .light_sleep_enable = false,   // needs CONFIG_FREERTOS_USE_TICKLESS_IDLE, else nothing applies
    };
    const esp_err_t err = esp_pm_configure(&cfg);
    if (err != ESP_OK) {
        ESP_UTILS_LOGW("DFS config failed (%s)", esp_err_to_name(err));
    }
}

// LVGL's TJPGD info callback keeps a 4 KB work buffer on the stack and is asked about every image first
// (C arrays included): the 3.5 KB main task overflowed in phone->begin(). It only ever accepts JPEG files.
static lv_image_decoder_info_f_t s_tjpgd_info = nullptr;

static lv_result_t tjpgd_info_files_only(lv_image_decoder_t *dec, lv_image_decoder_dsc_t *dsc,
                                         lv_image_header_t *header)
{
    if (dsc->src_type != LV_IMAGE_SRC_FILE) {
        return LV_RESULT_INVALID;
    }
    const char *ext = lv_fs_get_ext(static_cast<const char *>(dsc->src));
    if (strcmp(ext, "jpg") != 0 && strcmp(ext, "jpeg") != 0) {
        return LV_RESULT_INVALID;
    }
    return s_tjpgd_info(dec, dsc, header);
}

// LVGL lock held.
static void limit_tjpgd()
{
    for (lv_image_decoder_t *dec = lv_image_decoder_get_next(nullptr); dec != nullptr;
         dec = lv_image_decoder_get_next(dec)) {
        if (dec->name != nullptr && strcmp(dec->name, "TJPGD") == 0 && dec->info_cb != tjpgd_info_files_only) {
            s_tjpgd_info = dec->info_cb;
            lv_image_decoder_set_info_cb(dec, tjpgd_info_files_only);
            return;
        }
    }
}

static bool lvgl_lock(int timeout_ms)
{
    if (timeout_ms < 0) {
        timeout_ms = 0;
    } else if (timeout_ms == 0) {
        timeout_ms = 1;
    }
    ESP_UTILS_CHECK_FALSE_RETURN(bsp_display_lock(timeout_ms), false, "Lock failed");
    return true;
}

Phone *start()
{
    ESP_LOGI("TIMING", "t_app_main=%lld us", esp_timer_get_time());

    apps::Podometer::releaseSleepPins();
    apps::Settings::restoreTimezone();             // before the ULP path dates its steps
    run_on_core(1, []() { bsp_i2c_init(); });
    apps::Podometer::handleUlpWakeAndSleep();      // ULP batch: back to sleep, no return
    apps::Settings::handleSmartShutdownWake();     // Smart Shutdown timer: no return
    configure_pm();
    apps::Settings::powerUpAfterUlpSleep();        // rails up before display and touch
    apps::UserButton::begin();

    const lvgl_port_cfg_t port_cfg = {
        .task_priority     = 1,
        .task_stack        = 16 * 1024,
        .task_affinity     = 1,
        .task_max_sleep_ms = 5,
        .timer_period_ms   = 1,
    };
    // Display + touch (core 1) while the settings load (core 0, NVS; SD card in background).
    lv_display_t *disp = nullptr;
    CoreJob *screen_job = core_start(1, "screen_init", [&]() { disp = screen_start(&port_cfg); });
    s_settings_job = core_start(0, "settings_load", []() {
        apps::Settings::ensureLoaded();
        ESP_LOGI("TIMING", "t_settings=%lld us", esp_timer_get_time());
    });
    core_join(screen_job);
    ESP_UTILS_CHECK_NULL_RETURN(disp, nullptr, "Start display failed");
    bsp_display_lock(0);
    limit_tjpgd();   // before any image is created
    bsp_display_unlock();
    ESP_UTILS_LOGI("Screen driver: %s", screen_driver_name());
    ESP_LOGI("TIMING", "t_display=%lld us", esp_timer_get_time());

    apps::Podometer::startBackgroundService();
    apps::Settings::setBacklight(false);
    LvLock::registerCallbacks(lvgl_lock, []() {
        bsp_display_unlock();
        return true;
    });

    Phone *phone = new (std::nothrow) Phone();
    ESP_UTILS_CHECK_NULL_RETURN(phone, nullptr, "Create phone failed");
    if ((BSP_LCD_H_RES == 410) && (BSP_LCD_V_RES == 502)) {
        Stylesheet *stylesheet = new (std::nothrow) Stylesheet(STYLESHEET_410_502_DARK);
        ESP_UTILS_CHECK_NULL_RETURN(stylesheet, nullptr, "Create stylesheet failed");
        ESP_UTILS_LOGI("Using stylesheet (%s)", stylesheet->core.name);
        ESP_UTILS_CHECK_FALSE_RETURN(phone->addStylesheet(stylesheet), nullptr, "Add stylesheet failed");
        ESP_UTILS_CHECK_FALSE_RETURN(phone->activateStylesheet(stylesheet), nullptr, "Activate stylesheet failed");
        delete stylesheet;
    }
    return phone;
}

void waitSettings()
{
    core_join(s_settings_job);
    s_settings_job = nullptr;
    apps::Settings::ensureLoaded();   // loads here only if the job could not start
}

static void status_bar_clock(lv_timer_t *t)
{
    auto *phone = static_cast<Phone *>(lv_timer_get_user_data(t));
    ESP_UTILS_CHECK_NULL_EXIT(phone, "Invalid phone");
    time_t now;
    struct tm ti;
    time(&now);
    localtime_r(&now, &ti);
    ESP_UTILS_CHECK_FALSE_EXIT(phone->getDisplay().getStatusBar()->setClock(ti.tm_hour, ti.tm_min),
                               "Refresh status bar failed");
}

void uiReady(Phone *phone)
{
    apps::Settings::setBacklight(true);
    lv_timer_create(status_bar_clock, 500, phone);
    auto &display = phone->getDisplay();
    lv_obj_t *area = display.getStatusBar()->getAreaObject(0);   // the bar's main object has no getter
    wallpaper::load(display.getMainScreenObject(), area != nullptr ? lv_obj_get_parent(area) : nullptr);
    apps::Settings::setWallpaperEraser(&wallpaper::erase);
    apps::Settings::setWallpaperSetter(&wallpaper::set);
}

static void start_mem_info(Phone *phone)
{
    esp_utils::thread_config_guard thread_config({
        .name         = "mem_info",
        .core_id      = 1,
        .stack_size   = 4096,
        .stack_in_ext = true,   // PSRAM stack: no flash access, no sleep
    });
    boost::thread([=]() {
        while (true) {
            const size_t int_free  = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            const size_t int_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
            const size_t ext_free  = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            const size_t ext_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
            ESP_UTILS_LOGI("heap: SRAM %u free / %u max block | PSRAM %u free / %u max block",
                           (unsigned)int_free, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                           (unsigned)ext_free, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
            {
                LvLockGuard gui_guard;
                ESP_UTILS_CHECK_FALSE_EXIT(phone->getDisplay().getRecentsScreen()->setMemoryLabel(
                                               int_free / 1024, int_total / 1024, ext_free / 1024, ext_total / 1024),
                                           "Set memory label failed");
            }
            vTaskDelay(pdMS_TO_TICKS(5000));   // not boost sleep_for: returned at once under IDF 5.5.2
        }
    }).detach();
}

void finish(Phone *phone)
{
    ESP_LOGI("TIMING", "t_done=%lld us", esp_timer_get_time());
    confirm_running_firmware();   // internal-RAM stack (otadata flash write)
    if constexpr (SHOW_MEM_INFO) {
        start_mem_info(phone);
    }
}

} // namespace boot
