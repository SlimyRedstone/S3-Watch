#include "TVRemote.hpp"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Config.hpp"
#include "Wifi.hpp"

#ifdef ESP_UTILS_LOG_TAG
	#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "TVRemote"
#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "esp_lib_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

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

LV_IMG_DECLARE(remote_icon);

using esp_brookesia::apps::Config;
using esp_brookesia::apps::Wifi;

namespace {

	// SD card config, e.g.
	// {"ip_address":"192.168.1.10","port":8080,"delay_between_executions_ms":100}
	constexpr const char *CONFIG_PATH = BSP_SD_MOUNT_POINT "/apps/tv_remote.json";
	constexpr size_t CONFIG_FILE_MAX	= 512;
	constexpr size_t HOST_MAX					= 64;	 // ip_address, with the terminator
	constexpr int DEFAULT_PORT				= 8080;
	constexpr int DEFAULT_DELAY_MS		= 100;
	constexpr int DELAY_MIN_MS				= 10;
	constexpr int DELAY_MAX_MS				= 10000;

	constexpr uint32_t HTTP_TIMEOUT_MS = 2000;
	constexpr size_t HTTP_ANSWER_MAX	 = 64;	// answer read, then dropped
	constexpr uint32_t UI_TICK_MS
			= 200;	// Wi-Fi state -> disabled_state, EEZ tick
	constexpr UBaseType_t QUEUE_LEN = 8;		 // presses waiting for their request
	constexpr uint32_t TASK_STACK		= 6144;	 // internal RAM (lwIP sockets)
	constexpr UBaseType_t TASK_PRIO = 5;

	// remoteActions (remote_control.js)
	enum Key : uint16_t {
		KEY_NONE			= 0,
		KEY_VOL_UP		= 115,
		KEY_VOL_DOWN	= 114,
		KEY_VOL_MUTE	= 113,
		KEY_CHAN_UP		= 402,
		KEY_CHAN_DOWN = 403,
		KEY_POWER			= 116,
		KEY_UP				= 103,
		KEY_DOWN			= 108,
		KEY_LEFT			= 105,
		KEY_RIGHT			= 106,
		KEY_OK				= 352,
		KEY_BACK			= 158,
		KEY_MENU			= 139,
	};

	// EEZ action arguments (ui/screens.c)
	constexpr intptr_t ARG_POWER = 0, ARG_MENU = 1,
										 ARG_BACK			= 2;	// action_button_handler
	constexpr intptr_t ARG_CHANNELS = 0, ARG_DIRECTIONS = 1,
										 ARG_VOLUME = 2;	// action_matrix_handler

	struct MatrixKey {
		const char *text;	 // button matrix label
		uint16_t key;
	};
	constexpr MatrixKey CHANNEL_KEYS[]
			= { { "+", KEY_CHAN_UP }, { "-", KEY_CHAN_DOWN } };
	constexpr MatrixKey DIRECTION_KEYS[] = { { "▲", KEY_UP },
																					 { "▼", KEY_DOWN },
																					 { "◀", KEY_LEFT },
																					 { "▶", KEY_RIGHT },
																					 { "OK", KEY_OK } };
	constexpr MatrixKey VOLUME_KEYS[]		 = { { "+", KEY_VOL_UP },
																					 { "-", KEY_VOL_DOWN },
																					 { "Mute", KEY_VOL_MUTE } };

	// LVGL task only
	bool s_disabled				 = true;			// EEZ disabled_state
	bool s_config_ok			 = false;			// CONFIG_PATH read
	bool s_active					 = false;			// config read and sender task running
	bool s_wifi_held			 = false;			// one Wifi::start() to stop
	uint16_t s_held_key		 = KEY_NONE;	// pressed, repeatable
	lv_timer_t *s_ui_timer = nullptr;

	// Shared with the sender task
	portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
	char s_url_base[HOST_MAX + 64]
			= "";													// under s_lock, the parameters are appended
	TaskHandle_t s_task		= nullptr;	// under s_lock
	bool s_task_stop			= false;		// under s_lock
	QueueHandle_t s_queue = nullptr;
	std::atomic<uint32_t> s_delay_ms { DEFAULT_DELAY_MS };
	std::atomic<uint16_t> s_repeat_key {
		KEY_NONE
	};	// held past the long press time

	// ---------------------------------------------------------------------------
	// Config
	// ---------------------------------------------------------------------------
	bool host_valid(const char *s) {
		const size_t n = strlen(s);
		if (n == 0 || n >= HOST_MAX) return false;
		for (size_t i = 0; i < n; i++) {
			if (!isalnum((unsigned char)s[i]) && s[i] != '.' && s[i] != '-')
				return false;
		}
		return true;
	}

	// Missing key: def. Wrong type or out of range: def + warning.
	int json_int(cJSON *j, const char *key, int def, int min, int max) {
		cJSON *v = Config::getValueFromKey(j, key);
		if (v == nullptr) return def;
		if (!cJSON_IsNumber(v) || v->valuedouble < min || v->valuedouble > max) {
			ESP_UTILS_LOGW(
					"%s: \"%s\" must be a number from %d to %d, %d used", CONFIG_PATH,
					key, min, max, def);
			return def;
		}
		return v->valueint;
	}

	// CONFIG_PATH -> URL base and repeat delay. false: the buttons stay disabled.
	bool config_load() {
		if (!Config::waitSdCard()) {
			ESP_UTILS_LOGW("No SD card: %s not read", CONFIG_PATH);
			return false;
		}
		int err	 = 0;
		cJSON *j = Config::getConfig(CONFIG_PATH, &err, CONFIG_FILE_MAX);
		if (j == nullptr) {
			if (err == ENOENT) {
				ESP_UTILS_LOGW("%s not found", CONFIG_PATH);
			} else if (err == EINVAL) {
				ESP_UTILS_LOGE("%s is not valid JSON", CONFIG_PATH);
			} else {
				ESP_UTILS_LOGE("%s not read (errno %d)", CONFIG_PATH, err);
			}
			return false;
		}

		cJSON *ip			= Config::getValueFromKey(j, "ip_address");
		const bool ok = cJSON_IsString(ip) && host_valid(ip->valuestring);
		if (ok) {
			const int port	= json_int(j, "port", DEFAULT_PORT, 1, 65535);
			const int delay = json_int(
					j, "delay_between_executions_ms", DEFAULT_DELAY_MS, DELAY_MIN_MS,
					DELAY_MAX_MS);
			char base[sizeof(s_url_base)];
			snprintf(
					base, sizeof(base), "http://%s:%d/remoteControl/cmd?",
					ip->valuestring, port);
			taskENTER_CRITICAL(&s_lock);
			memcpy(s_url_base, base, sizeof(base));
			taskEXIT_CRITICAL(&s_lock);
			s_delay_ms = (uint32_t)delay;
			ESP_UTILS_LOGI(
					"TV at %s:%d, held keys repeated every %d ms", ip->valuestring, port,
					delay);
		} else {
			ESP_UTILS_LOGE("%s: \"ip_address\" missing or invalid", CONFIG_PATH);
		}
		cJSON_Delete(j);
		return ok;
	}

	// ---------------------------------------------------------------------------
	// Sender task: the HTTP requests, off the LVGL task
	// ---------------------------------------------------------------------------
	void send_key(uint16_t key) {
		// operation=01&mode=1&key=<key>
		cJSON *params			= cJSON_CreateObject();
		const char *query = nullptr;
		if (params != nullptr
				&& cJSON_AddStringToObject(params, "operation", "01") != nullptr
				&& cJSON_AddNumberToObject(params, "mode", 0) != nullptr
				&& cJSON_AddNumberToObject(params, "key", key) != nullptr) {
			query = Wifi::makeGetParams(params);
		}
		cJSON_Delete(params);
		if (query == nullptr) {
			ESP_UTILS_LOGE("Key %u: out of memory", (unsigned)key);
			return;
		}
		char url[sizeof(s_url_base) + 48];
		taskENTER_CRITICAL(&s_lock);
		memcpy(url, s_url_base, sizeof(s_url_base));
		taskEXIT_CRITICAL(&s_lock);
		strlcat(url, query, sizeof(url));
		Wifi::freeText(query);

		Wifi::HttpResult r = {};
		Wifi::freeText(
				Wifi::sendGetRequest(url, &r, HTTP_ANSWER_MAX, HTTP_TIMEOUT_MS));
		if (r.status < 0) {
			ESP_UTILS_LOGW("Key %u: %s", (unsigned)key, r.error);
		} else if (r.status != 200) {
			ESP_UTILS_LOGW("Key %u: HTTP %d", (unsigned)key, r.status);
		}
	}

	// One GET per queued key; while a key is held, that key again s_delay_ms
	// after each request.
	void sender_task(void *) {
		for (;;) {
			uint16_t key					= KEY_NONE;
			const TickType_t wait = (s_repeat_key != KEY_NONE) ?
																	pdMS_TO_TICKS(s_delay_ms.load()) :
																	portMAX_DELAY;
			const bool queued			= (xQueueReceive(s_queue, &key, wait) == pdTRUE);
			taskENTER_CRITICAL(&s_lock);
			const bool stop = s_task_stop;
			if (stop) s_task = nullptr;
			taskEXIT_CRITICAL(&s_lock);
			if (stop) break;
			if (!queued) key = s_repeat_key;
			if (key != KEY_NONE) send_key(key);
		}
		vTaskDelete(nullptr);
	}

	bool sender_start() {
		if (s_queue == nullptr) s_queue = xQueueCreate(QUEUE_LEN, sizeof(uint16_t));
		if (s_queue == nullptr) {
			ESP_UTILS_LOGE("Key queue: out of memory");
			return false;
		}
		xQueueReset(s_queue);
		taskENTER_CRITICAL(&s_lock);
		s_task_stop = false;
		const bool running
				= (s_task != nullptr);	// stopped, still finishing a request: kept
		taskEXIT_CRITICAL(&s_lock);
		if (running) return true;
		if (xTaskCreate(
						sender_task, "tv_remote", TASK_STACK, nullptr, TASK_PRIO, &s_task)
				!= pdPASS) {
			s_task = nullptr;
			ESP_UTILS_LOGE("Sender task: out of memory");
			return false;
		}
		return true;
	}

	// Pending keys dropped; the task ends after its current request.
	void sender_stop() {
		if (s_queue == nullptr) return;
		taskENTER_CRITICAL(&s_lock);
		const bool running = (s_task != nullptr);
		if (running) s_task_stop = true;
		taskEXIT_CRITICAL(&s_lock);
		xQueueReset(s_queue);
		if (running) {
			const uint16_t wake = KEY_NONE;
			xQueueSend(s_queue, &wake, 0);
		}
	}

	// ---------------------------------------------------------------------------
	// Buttons (LVGL task)
	// ---------------------------------------------------------------------------
	void stop_hold() {
		s_held_key	 = KEY_NONE;
		s_repeat_key = KEY_NONE;
	}

	void press_key(uint16_t key, bool repeatable) {
		stop_hold();
		if (s_disabled || !s_active) return;
		if (repeatable) s_held_key = key;
		if (xQueueSend(s_queue, &key, 0) != pdTRUE) {
			ESP_UTILS_LOGW(
					"Key %u dropped: earlier requests still pending", (unsigned)key);
		}
	}

	template<size_t N>
	uint16_t find_key(const MatrixKey (&keys)[N], const char *text) {
		for (const MatrixKey &k : keys) {
			if (strcmp(text, k.text) == 0) return k.key;
		}
		return KEY_NONE;
	}

	// lv_buttonmatrix_get_button_text() skips one "\n" only: wrong after an empty
	// row.
	const char *button_text(const lv_obj_t *matrix, uint32_t id) {
		const char *const *map = lv_buttonmatrix_get_map(matrix);
		for (uint32_t i = 0, n = 0;
				 map != nullptr && map[i] != nullptr && map[i][0] != '\0'; i++) {
			if (strcmp(map[i], "\n") != 0 && n++ == id) return map[i];
		}
		return nullptr;
	}

	uint16_t matrix_key(intptr_t arg, const char *text) {
		if (text == nullptr) return KEY_NONE;
		switch (arg) {
			case ARG_CHANNELS:
				return find_key(CHANNEL_KEYS, text);
			case ARG_DIRECTIONS:
				return find_key(DIRECTION_KEYS, text);
			case ARG_VOLUME:
				return find_key(VOLUME_KEYS, text);
			default:
				return KEY_NONE;
		}
	}

	// Long press: the pressed key repeats until released (sender_task spaces the
	// requests).
	void hold_event_cb(lv_event_t *e) {
		switch (lv_event_get_code(e)) {
			case LV_EVENT_LONG_PRESSED:
				if (s_held_key != KEY_NONE && s_active && !s_disabled) {
					s_repeat_key = s_held_key;
					xQueueSend(s_queue, &s_held_key, 0);
				}
				break;
			case LV_EVENT_PRESSING:	 // button matrix: slid off the pressed button
				if (lv_buttonmatrix_get_selected_button(lv_event_get_target_obj(e))
						== LV_BUTTONMATRIX_BUTTON_NONE) {
					stop_hold();
				}
				break;
			case LV_EVENT_RELEASED:
			case LV_EVENT_PRESS_LOST:
				stop_hold();
				break;
			default:
				break;
		}
	}

	// Every button but power (its action only runs on long press).
	void hook_hold_events() {
		lv_obj_t *const objs[]
				= { TVRemote_objects.channels_matrix, TVRemote_objects.obj1,
						TVRemote_objects.volume_matrix, TVRemote_objects.menu_button,
						TVRemote_objects.back_button };
		for (lv_obj_t *obj : objs) {
			lv_obj_add_event_cb(obj, hold_event_cb, LV_EVENT_LONG_PRESSED, nullptr);
			lv_obj_add_event_cb(obj, hold_event_cb, LV_EVENT_RELEASED, nullptr);
			lv_obj_add_event_cb(obj, hold_event_cb, LV_EVENT_PRESS_LOST, nullptr);
			if (lv_obj_check_type(obj, &lv_buttonmatrix_class)) {
				lv_obj_add_event_cb(obj, hold_event_cb, LV_EVENT_PRESSING, nullptr);
			}
		}
	}

	// Layout containers: clickable, they take the touches of the buttons they
	// overlap (center_container over Menu / Back).
	void let_touches_through(lv_obj_t *parent) {
		const uint32_t n = lv_obj_get_child_count(parent);
		for (uint32_t i = 0; i < n; i++) {
			lv_obj_t *child = lv_obj_get_child(parent, (int32_t)i);
			if (!lv_obj_check_type(child, &lv_obj_class)) continue;
			lv_obj_remove_flag(child, LV_OBJ_FLAG_CLICKABLE);
			let_touches_through(child);
		}
	}

	// Buttons enabled only with a config, the sender task and a Wi-Fi connection.
	void ui_timer_cb(lv_timer_t *) {
		if (s_wifi_held) {
			const Wifi::Status st = Wifi::status();
			if (st == Wifi::Status::FAILED || st == Wifi::Status::DISABLED) {
				// Radio off: request dropped so the watch may sleep. Resume / reopen
				// tries again.
				ESP_UTILS_LOGW("Wi-Fi: %s", Wifi::statusText());
				Wifi::stop();
				s_wifi_held = false;
			}
		}
		const bool ready = s_active && s_wifi_held && Wifi::isConnected();
		if (!ready) stop_hold();
		s_disabled = !ready;
		TVRemote_ui_tick();
	}

	// run() / resume()
	void remote_start() {
		if (!s_config_ok) return;
		s_active = sender_start();
		if (!s_active || s_wifi_held) return;
		s_wifi_held = Wifi::start();
		if (!s_wifi_held)
			ESP_UTILS_LOGW("Wi-Fi unavailable: %s", Wifi::statusText());
	}

	// pause() / close(): buttons disabled, Wi-Fi released (a held request keeps
	// the watch awake).
	void remote_stop() {
		stop_hold();
		sender_stop();
		s_active = false;
		if (s_wifi_held) {
			Wifi::stop();
			s_wifi_held = false;
		}
		s_disabled = true;
	}

}	 // namespace

// ---------------------------------------------------------------------------
// EEZ native variable and actions (ui/vars.h, ui/actions.h)
// ---------------------------------------------------------------------------
extern "C" bool get_var_disabled_state() { return s_disabled; }

extern "C" void set_var_disabled_state(bool value) { s_disabled = value; }

extern "C" void action_button_handler(lv_event_t *e) {
	const lv_event_code_t code = lv_event_get_code(e);
	switch ((intptr_t)lv_event_get_user_data(e)) {
		case ARG_POWER:
			if (code == LV_EVENT_LONG_PRESSED) press_key(KEY_POWER, false);
			break;
		case ARG_MENU:
			if (code == LV_EVENT_PRESSED) press_key(KEY_MENU, true);
			break;
		case ARG_BACK:
			if (code == LV_EVENT_PRESSED) press_key(KEY_BACK, true);
			break;
		default:
			break;
	}
}

// LV_EVENT_LONG_PRESSED_REPEAT ignored: hold_event_cb repeats at
// delay_between_executions_ms.
extern "C" void action_matrix_handler(lv_event_t *e) {
	if (lv_event_get_code(e) != LV_EVENT_PRESSED) return;
	lv_obj_t *matrix	= lv_event_get_target_obj(e);
	const uint32_t id = lv_buttonmatrix_get_selected_button(matrix);
	if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
	const char *text	 = button_text(matrix, id);
	const uint16_t key = matrix_key((intptr_t)lv_event_get_user_data(e), text);
	if (key == KEY_NONE) {
		ESP_UTILS_LOGW(
				"No action for button \"%s\"", (text != nullptr) ? text : "");
		return;
	}
	press_key(key, true);
}

namespace esp_brookesia::apps {

	static constexpr char APP_NAME[] = "TVRemote";

	// Button matrix items share one font; "Mute" gets a smaller one at draw time,
	// re-centered vertically.
	static void volume_label_font_cb(lv_event_t *e) {
		lv_draw_task_t *task		 = lv_event_get_draw_task(e);
		lv_draw_label_dsc_t *dsc = lv_draw_task_get_label_dsc(task);
		if (dsc == nullptr || dsc->text == nullptr
				|| strcmp(dsc->text, "Mute") != 0)
			return;

		lv_area_t area;
		lv_draw_task_get_area(task, &area);
		dsc->font	 = &lv_font_montserrat_14;
		dsc->align = LV_TEXT_ALIGN_CENTER;
		dsc->ofs_y
				= (lv_area_get_height(&area) - lv_font_get_line_height(dsc->font)) / 2;
	}

	TVRemote *TVRemote::_instance = nullptr;

	TVRemote *TVRemote::requestInstance(
			bool use_status_bar, bool use_navigation_bar) {
		if (_instance == nullptr)
			_instance = new TVRemote(use_status_bar, use_navigation_bar);
		return _instance;
	}

	TVRemote::TVRemote(bool use_status_bar, bool use_navigation_bar)
			: App(APP_NAME, &remote_icon,
						/*use_default_screen=*/true, use_status_bar, use_navigation_bar) {}

	TVRemote::~TVRemote() { _instance = nullptr; }

	bool TVRemote::run() {
		s_disabled = true;	 // until Wi-Fi is connected (read by the EEZ tick while
												 // the widgets are built)
		TVRemote_ui_init();	 // EEZ Studio entry. Builds widgets on the active
												 // screen.

		lv_obj_add_flag(
				TVRemote_objects.volume_matrix, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
		lv_obj_add_event_cb(
				TVRemote_objects.volume_matrix, volume_label_font_cb,
				LV_EVENT_DRAW_TASK_ADDED, nullptr);
		hook_hold_events();
		let_touches_through(TVRemote_objects.main);

		s_config_ok = config_load();
		remote_start();
		s_ui_timer = lv_timer_create(ui_timer_cb, UI_TICK_MS, nullptr);
		return true;
	}

	bool TVRemote::back() {
		notifyCoreClosed();
		return true;
	}

	bool TVRemote::pause() {
		remote_stop();
		if (s_ui_timer != nullptr) lv_timer_pause(s_ui_timer);
		return true;
	}

	bool TVRemote::resume() {
		remote_start();
		if (s_ui_timer != nullptr) lv_timer_resume(s_ui_timer);
		return true;
	}

	// Screens deleted by the system after this.
	bool TVRemote::close() {
		remote_stop();
		if (s_ui_timer != nullptr) {
			lv_timer_delete(s_ui_timer);
			s_ui_timer = nullptr;
		}
		return true;
	}

	ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(
			systems::base::App, TVRemote, APP_NAME, []() {
				return std::shared_ptr<TVRemote>(
						TVRemote::requestInstance(), [](TVRemote *p) {});
			})

}	 // namespace esp_brookesia::apps
