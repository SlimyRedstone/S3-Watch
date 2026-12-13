#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class Calculator : public systems::phone::App {
public:
    static Calculator *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~Calculator();

    bool run()  override;
    bool back() override;
    bool close() override;

protected:
    Calculator(bool use_status_bar, bool use_navigation_bar);

private:
    static Calculator *_instance;
};

} // namespace esp_brookesia::apps
