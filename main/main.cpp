#include "boot.hpp"
#include "Podometer.hpp"
#include "Settings.hpp"
#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Main"
#include "esp_lib_utils.h"
#include "esp_timer.h"
#include <vector>

using namespace esp_brookesia;
using AppList = std::vector<systems::base::Manager::RegistryAppInfo>;

// Registered apps minus Settings > Apps "unloaded" (Clock and Settings always load).
static AppList enabled_apps()
{
    AppList list;
    for (const auto &name : systems::base::App::Registry::listRegisteredNames()) {
        if (!apps::Settings::isAppLoadedOnBoot(name.c_str())) {
            ESP_UTILS_LOGI("App '%s' not loaded (Settings > Apps)", name.c_str());
            continue;
        }
        auto app = systems::base::App::Registry::get(name);
        if (app == nullptr) {
            ESP_UTILS_LOGE("App '%s': get instance failed", name.c_str());
            continue;
        }
        list.emplace_back(name, app);
    }
    return list;
}

// Clock, or Podometer after a ULP step batch.
static void start_first_app(boot::Phone *phone, const AppList &list)
{
    const char *first = apps::Podometer::wokeFromUlpBatch() ? "Podometer" : "Clock";
    for (const auto &[name, app] : list) {
        if (name != first || app == nullptr || app->getId() < systems::base::App::APP_ID_MIN) {
            continue;
        }
        systems::base::Context::AppEventData ev = {
            .id   = app->getId(),
            .type = systems::base::Context::AppEventType::START,
            .data = nullptr,
        };
        if (!phone->sendAppEvent(&ev)) {
            ESP_LOGI("TIMING", "Auto-start failed");
        }
        return;
    }
    ESP_LOGI("TIMING", "Auto-start app '%s' not found", first);
}

extern "C" void app_main(void)
{
    boot::QuietLog quiet_log;
    boot::Phone *phone = boot::start();
    ESP_UTILS_CHECK_NULL_EXIT(phone, "Boot failed");
    {
        gui::LvLockGuard gui_guard;
        ESP_UTILS_CHECK_FALSE_EXIT(phone->begin(), "Begin failed");
        ESP_LOGI("TIMING", "t_phone=%lld us", esp_timer_get_time());

        boot::waitSettings();
        AppList list = enabled_apps();
        ESP_UTILS_CHECK_FALSE_EXIT(phone->installAppFromRegistry(list), "Install app registry failed");
        ESP_LOGI("TIMING", "t_apps=%lld us", esp_timer_get_time());
        start_first_app(phone, list);
        boot::uiReady(phone);
    }
    boot::finish(phone);
}
