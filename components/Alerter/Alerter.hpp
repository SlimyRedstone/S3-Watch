#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class Alerter : public systems::phone::App {
public:
    static Alerter *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~Alerter();

    bool run()  override;
    bool back() override;
    bool close() override;

protected:
    Alerter(bool use_status_bar, bool use_navigation_bar);

private:
    static Alerter *_instance;
};

} // namespace esp_brookesia::apps
