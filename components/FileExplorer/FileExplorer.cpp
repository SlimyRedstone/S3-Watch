#include "FileExplorer.hpp"
#include "Settings.hpp"
#include "Sound.hpp"
#include "file_explorer_bridge.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "FileExplorer"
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

LV_IMG_DECLARE(folder_icon);

namespace esp_brookesia::apps {

static constexpr char APP_NAME[] = "FileExplorer";

FileExplorer *FileExplorer::_instance = nullptr;

FileExplorer *FileExplorer::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) _instance = new FileExplorer(use_status_bar, use_navigation_bar);
    return _instance;
}

FileExplorer::FileExplorer(bool use_status_bar, bool use_navigation_bar)
    : App(APP_NAME,
          &folder_icon,
          /*use_default_screen=*/true,
          use_status_bar,
          use_navigation_bar) {}

FileExplorer::~FileExplorer() { _instance = nullptr; }

bool FileExplorer::run()
{
    FileExplorer_ui_init();   // EEZ Studio entry. Builds widgets on the active screen.
    return true;
}

bool FileExplorer::back()
{
    if (!FileExplorer_ui_back()) {
        notifyCoreClosed();
    }
    return true;
}

bool FileExplorer::close()
{
    return true;
}

extern "C" bool FileExplorer_audio_supported(const char *name)
{
    return Sound::canPlay(name);
}

extern "C" bool FileExplorer_audio_play(const char *path)
{
    return Sound::playFile(path);
}

extern "C" void FileExplorer_audio_stop(void)
{
    Sound::stop();
}

extern "C" bool FileExplorer_audio_playing(void)
{
    return Sound::isPlaying();
}

ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, FileExplorer, APP_NAME, []()
{
    return std::shared_ptr<FileExplorer>(FileExplorer::requestInstance(), [](FileExplorer *p) {});
})

SETTINGS_APP_TAGS(APP_NAME, Settings::APP_TAG_SYSTEM);
} // namespace esp_brookesia::apps
