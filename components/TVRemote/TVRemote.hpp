#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class TVRemote : public systems::phone::App {
public:
    static TVRemote *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~TVRemote();

    bool run()  override;
    bool back() override;
    bool pause() override;     // Wi-Fi released, buttons disabled
    bool resume() override;    // Wi-Fi requested again
    bool close() override;

protected:
    TVRemote(bool use_status_bar, bool use_navigation_bar);

private:
    static TVRemote *_instance;
};

} // namespace esp_brookesia::apps
