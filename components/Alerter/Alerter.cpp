#include "Alerter.hpp"

#ifdef ESP_UTILS_LOG_TAG
	#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Alerter"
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

LV_IMG_DECLARE(alerter_icon);

namespace esp_brookesia::apps {

	static constexpr char APP_NAME[] = "Alerter";

	Alerter *Alerter::_instance = nullptr;

	Alerter *Alerter::requestInstance(
			bool use_status_bar, bool use_navigation_bar) {
		if (_instance == nullptr)
			_instance = new Alerter(use_status_bar, use_navigation_bar);
		return _instance;
	}

	Alerter::Alerter(bool use_status_bar, bool use_navigation_bar)
			: App(APP_NAME, &alerter_icon,
						/*use_default_screen=*/true, use_status_bar, use_navigation_bar) {}

	Alerter::~Alerter() { _instance = nullptr; }

	bool Alerter::run() {
		Alerter_ui_init();	// EEZ Studio entry. Builds widgets on the active
												// screen.
		return true;
	}

	bool Alerter::back() {
		notifyCoreClosed();
		return true;
	}

	bool Alerter::close() { return true; }

	ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(
			systems::base::App, Alerter, APP_NAME, []() {
				return std::shared_ptr<Alerter>(
						Alerter::requestInstance(), [](Alerter *p) {});
			})

}	 // namespace esp_brookesia::apps
