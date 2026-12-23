#pragma once

#include "esp_brookesia.hpp"

namespace boot {

	using Phone = esp_brookesia::systems::phone::Phone;

	// Warnings, errors and TIMING lines only, while in scope.
	struct QuietLog {
		QuietLog();
		~QuietLog();
	};

	// Hardware, user button, display, phone system (not begun). nullptr on
	// failure.
	Phone *start();
	void waitSettings();
	// LVGL lock held: backlight on, status bar clock, SD card wallpaper.
	void uiReady(Phone *phone);
	// Outside the LVGL lock: OTA image confirmation, optional memory log.
	void finish(Phone *phone);

}	 // namespace boot
