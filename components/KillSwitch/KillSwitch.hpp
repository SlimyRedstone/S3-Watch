#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class KillSwitch : public systems::phone::App {
public:
    static KillSwitch *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~KillSwitch();

    bool run()  override;
    bool back() override;
    bool close() override;

protected:
    KillSwitch(bool use_status_bar, bool use_navigation_bar);

private:
    static KillSwitch *_instance;
};

} // namespace esp_brookesia::apps
