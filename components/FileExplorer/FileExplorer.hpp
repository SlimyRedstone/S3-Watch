#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class FileExplorer : public systems::phone::App {
public:
    static FileExplorer *requestInstance(
        bool use_status_bar = true, bool use_navigation_bar = false);
    ~FileExplorer();

    bool run()  override;
    bool back() override;
    bool close() override;

protected:
    FileExplorer(bool use_status_bar, bool use_navigation_bar);

private:
    static FileExplorer *_instance;
};

} // namespace esp_brookesia::apps
