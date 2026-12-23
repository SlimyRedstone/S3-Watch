#pragma once

#include "esp_brookesia.hpp"
#include "esp_log.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

	class WalkieTalkie: public systems::phone::App {
	 public:
		static WalkieTalkie *requestInstance(
				bool use_status_bar = true, bool use_navigation_bar = false);
		~WalkieTalkie();

		bool run() override;
		bool back() override;
		bool close() override;

	 protected:
		WalkieTalkie(bool use_status_bar, bool use_navigation_bar);

	 private:
		static WalkieTalkie *_instance;
	};

}	 // namespace esp_brookesia::apps
