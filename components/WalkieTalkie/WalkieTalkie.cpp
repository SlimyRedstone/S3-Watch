#include "WalkieTalkie.hpp"

#ifdef ESP_UTILS_LOG_TAG
	#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "WalkieTalkie"
#include "esp_lib_utils.h"

// EEZ Studio generates C code; pull its entry point in with C linkage.
extern "C" {
#include "fonts.h"
#include "images.h"
#include "screens.h"
#include "structs.h"
#include "styles.h"
#include "ui.h"
#include "vars.h"
}

LV_IMG_DECLARE(walkie_talkie_icon);

namespace esp_brookesia::apps {

	static constexpr char APP_NAME[] = "WalkieTalkie";

	WalkieTalkie *WalkieTalkie::_instance = nullptr;

	WalkieTalkie *WalkieTalkie::requestInstance(
			bool use_status_bar, bool use_navigation_bar) {
		if (_instance == nullptr)
			_instance = new WalkieTalkie(use_status_bar, use_navigation_bar);
		return _instance;
	}

	WalkieTalkie::WalkieTalkie(bool use_status_bar, bool use_navigation_bar)
			: App(APP_NAME, &walkie_talkie_icon,
						/*use_default_screen=*/true, use_status_bar, use_navigation_bar) {}

	WalkieTalkie::~WalkieTalkie() { _instance = nullptr; }

	bool WalkieTalkie::run() {
		WalkieTalkie_ui_init();	 // EEZ Studio entry. Builds widgets on the active
														 // screen.
		return true;
	}

	bool WalkieTalkie::back() {
		notifyCoreClosed();
		return true;
	}

	bool WalkieTalkie::close() { return true; }

	ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(
			systems::base::App, WalkieTalkie, APP_NAME, []() {
				return std::shared_ptr<WalkieTalkie>(
						WalkieTalkie::requestInstance(), [](WalkieTalkie *p) {});
			})

}	 // namespace esp_brookesia::apps
