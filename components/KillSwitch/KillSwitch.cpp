#include "KillSwitch.hpp"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "KillSwitch"
#include "esp_lib_utils.h"

// EEZ Studio generates C code; pull its entry point in with C linkage.
extern "C" {
    #include "ui.h"
    #include "vars.h"
    #include "styles.h"
    #include "structs.h"
    #include "images.h"
    #include "fonts.h"
    #include "screens.h"
}

LV_IMG_DECLARE(esp_brookesia_image_middle_app_launcher_default_112_112);

namespace esp_brookesia::apps {

static constexpr char APP_NAME[] = "KillSwitch";

KillSwitch *KillSwitch::_instance = nullptr;

KillSwitch *KillSwitch::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) _instance = new KillSwitch(use_status_bar, use_navigation_bar);
    return _instance;
}

KillSwitch::KillSwitch(bool use_status_bar, bool use_navigation_bar)
    : App(APP_NAME,
          &esp_brookesia_image_middle_app_launcher_default_112_112,
          /*use_default_screen=*/true,
          use_status_bar,
          use_navigation_bar) {}

KillSwitch::~KillSwitch() { _instance = nullptr; }

bool KillSwitch::run()
{
    KillSwitch_ui_init();   // EEZ Studio entry. Builds widgets on the active screen.
    return true;
}

bool KillSwitch::back()
{
    notifyCoreClosed();
    return true;
}

bool KillSwitch::close()
{
    return true;
}

ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, KillSwitch, APP_NAME, []()
{
    return std::shared_ptr<KillSwitch>(KillSwitch::requestInstance(), [](KillSwitch *p) {});
})

} // namespace esp_brookesia::apps
