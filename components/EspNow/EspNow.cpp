#include "EspNow.hpp"

#include <atomic>
#include <cstring>
#include <mutex>

#include "Wifi.hpp"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"

namespace esp_brookesia::apps {

	namespace {

		const char *const TAG = "EspNow";

		std::mutex s_lock;	// start / stop / enable
		int s_users = 0;		// under s_lock
		std::atomic<bool> s_enabled { false };
		std::atomic<bool> s_running { false };

		struct ListenerSlot {
			EspNow::Listener cb;
			void *arg;
		};
		portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
		ListenerSlot s_listeners[EspNow::MAX_LISTENERS] = {};

		void on_recv(
				const esp_now_recv_info_t *info, const uint8_t *data, int len) {
			if (info == nullptr || data == nullptr || len <= 0) return;
			ListenerSlot copy[EspNow::MAX_LISTENERS];
			taskENTER_CRITICAL(&s_mux);
			memcpy(copy, s_listeners, sizeof(copy));
			taskEXIT_CRITICAL(&s_mux);
			for (const ListenerSlot &l : copy) {
				if (l.cb != nullptr) l.cb(info->src_addr, data, (size_t)len, l.arg);
			}
		}

		esp_err_t add_peer(const uint8_t mac[6]) {
			if (esp_now_is_peer_exist(mac)) return ESP_OK;
			esp_now_peer_info_t peer = {};
			memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);
			peer.channel = 0;	 // current channel
			peer.ifidx	 = WIFI_IF_STA;
			peer.encrypt = false;
			return esp_now_add_peer(&peer);
		}

		// s_lock held.
		void shutdown_locked() {
			s_running = false;
			esp_now_unregister_recv_cb();
			esp_now_deinit();
			Wifi::stopRadio();
			ESP_LOGI(TAG, "ESP-NOW off");
		}

	}	 // namespace

	void EspNow::setEnabled(bool enabled) {
		std::lock_guard<std::mutex> lock(s_lock);
		s_enabled = enabled;
		if (!enabled && s_users > 0) {
			s_users = 0;
			shutdown_locked();
		}
	}

	bool EspNow::isEnabled() { return s_enabled; }

	bool EspNow::start() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (!s_enabled) {
			ESP_LOGW(TAG, "ESP-NOW disabled (Settings > ESP-Now)");
			return false;
		}
		if (s_users > 0) {
			s_users++;
			return true;
		}
		if (!Wifi::startRadio()) return false;
		esp_err_t e = esp_now_init();
		if (e == ESP_OK) e = esp_now_register_recv_cb(on_recv);
		if (e == ESP_OK) e = add_peer(BROADCAST);
		if (e != ESP_OK) {
			ESP_LOGE(TAG, "ESP-NOW start failed (%s)", esp_err_to_name(e));
			esp_now_deinit();
			Wifi::stopRadio();
			return false;
		}
		s_users		= 1;
		s_running = true;
		ESP_LOGI(TAG, "ESP-NOW on");
		return true;
	}

	void EspNow::stop() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_users == 0) return;
		if (--s_users == 0) shutdown_locked();
	}

	bool EspNow::isRunning() { return s_running; }

	bool EspNow::sendBytes(const uint8_t *mac, const void *data, size_t len) {
		if (!s_running || data == nullptr || len == 0 || len > MAX_DATA)
			return false;
		const uint8_t *to = (mac != nullptr) ? mac : BROADCAST;
		esp_err_t e				= add_peer(to);
		if (e == ESP_OK)
			e = esp_now_send(to, static_cast<const uint8_t *>(data), len);
		if (e != ESP_OK) ESP_LOGW(TAG, "Send failed (%s)", esp_err_to_name(e));
		return e == ESP_OK;
	}

	bool EspNow::addListener(Listener cb, void *arg) {
		bool added = false;
		taskENTER_CRITICAL(&s_mux);
		for (ListenerSlot &l : s_listeners) {
			if (l.cb == nullptr) {
				l			= { cb, arg };
				added = true;
				break;
			}
		}
		taskEXIT_CRITICAL(&s_mux);
		if (!added) ESP_LOGE(TAG, "Listener list full");
		return added;
	}

	void EspNow::removeListener(Listener cb, void *arg) {
		taskENTER_CRITICAL(&s_mux);
		for (ListenerSlot &l : s_listeners) {
			if (l.cb == cb && l.arg == arg) l = {};
		}
		taskEXIT_CRITICAL(&s_mux);
	}

}	 // namespace esp_brookesia::apps
