#include "EspNow.hpp"

#include <atomic>
#include <cinttypes>
#include <cstring>
#include <mutex>

#include "Wifi.hpp"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace esp_brookesia::apps {

	namespace {

		const char *const TAG = "EspNow";

		static_assert(EspNow::MAX_DATA == ESP_NOW_MAX_DATA_LEN_V2);

		std::mutex s_lock;	// start / stop / enable
		int s_users = 0;		// under s_lock
		std::atomic<bool> s_enabled { false };
		std::atomic<bool> s_running { false };
		size_t s_max_data = ESP_NOW_MAX_DATA_LEN;	 // set by start()

		// Every peer, broadcast included. 1 Mbps default: 1470 B = ~12 ms on air.
		// 6 Mbps: ~2 ms, ~5 dB less sensitive (shorter range).
		const wifi_tx_rate_config_t PEER_RATE
				= { WIFI_PHY_MODE_11G, WIFI_PHY_RATE_6M, false, false };

		// Given: no frame in flight. Taken by sendBytes(), given by on_send().
		StaticSemaphore_t s_tx_buf;
		SemaphoreHandle_t s_tx_free = nullptr;
		std::atomic<TaskHandle_t> s_wifi_task { nullptr };	// runs the callbacks

		struct ListenerSlot {
			EspNow::Listener cb;
			void *arg;
		};
		portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
		ListenerSlot s_listeners[EspNow::MAX_LISTENERS] = {};

		void on_recv(
				const esp_now_recv_info_t *info, const uint8_t *data, int len) {
			s_wifi_task = xTaskGetCurrentTaskHandle();
			if (info == nullptr || data == nullptr || len <= 0) return;
			ListenerSlot copy[EspNow::MAX_LISTENERS];
			taskENTER_CRITICAL(&s_mux);
			memcpy(copy, s_listeners, sizeof(copy));
			taskEXIT_CRITICAL(&s_mux);
			for (const ListenerSlot &l : copy) {
				if (l.cb != nullptr) l.cb(info->src_addr, data, (size_t)len, l.arg);
			}
		}

		void on_send(const esp_now_send_info_t *, esp_now_send_status_t) {
			s_wifi_task = xTaskGetCurrentTaskHandle();
			xSemaphoreGive(s_tx_free);
		}

		esp_err_t add_peer(const uint8_t mac[6]) {
			if (esp_now_is_peer_exist(mac)) return ESP_OK;
			esp_now_peer_info_t peer = {};
			memcpy(peer.peer_addr, mac, ESP_NOW_ETH_ALEN);
			peer.channel = 0;	 // current channel
			peer.ifidx	 = WIFI_IF_STA;
			peer.encrypt = false;
			if (esp_err_t e = esp_now_add_peer(&peer); e != ESP_OK) return e;
			esp_now_rate_config_t rate = PEER_RATE;
			if (esp_now_set_peer_rate_config(mac, &rate) != ESP_OK)
				ESP_LOGW(TAG, "Peer rate not set: 1 Mbps");
			return ESP_OK;
		}

		// s_lock held.
		void shutdown_locked() {
			s_running = false;
			esp_now_unregister_recv_cb();
			esp_now_unregister_send_cb();
			esp_now_deinit();
			xSemaphoreGive(s_tx_free);	// waiting senders: fail now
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
		if (s_tx_free == nullptr) {
			s_tx_free = xSemaphoreCreateBinaryStatic(&s_tx_buf);
			xSemaphoreGive(s_tx_free);
		}
		if (!Wifi::startRadio()) return false;
		esp_err_t e = esp_now_init();
		if (e == ESP_OK) e = esp_now_register_recv_cb(on_recv);
		if (e == ESP_OK) e = esp_now_register_send_cb(on_send);
		if (e == ESP_OK) e = add_peer(BROADCAST);
		if (e != ESP_OK) {
			ESP_LOGE(TAG, "ESP-NOW start failed (%s)", esp_err_to_name(e));
			esp_now_deinit();
			Wifi::stopRadio();
			return false;
		}
		uint32_t version = 1;
		esp_now_get_version(&version);
		s_max_data = version >= 2 ? ESP_NOW_MAX_DATA_LEN_V2 : ESP_NOW_MAX_DATA_LEN;
		s_users		 = 1;
		s_running	 = true;
		ESP_LOGI(
				TAG, "ESP-NOW on (v%" PRIu32 ".0, %u B max)", version,
				(unsigned)s_max_data);
		return true;
	}

	void EspNow::stop() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_users == 0) return;
		if (--s_users == 0) shutdown_locked();
	}

	bool EspNow::isRunning() { return s_running; }

	bool EspNow::sendBytes(const uint8_t *mac, const void *data, size_t len) {
		if (!s_running || data == nullptr || len == 0 || len > s_max_data)
			return false;
		// A listener runs on the Wi-Fi task, which also runs on_send(): no wait.
		const bool listener		= xTaskGetCurrentTaskHandle() == s_wifi_task;
		const TickType_t wait = listener ? 0 : pdMS_TO_TICKS(SEND_WAIT_MS);
		const bool slot				= xSemaphoreTake(s_tx_free, wait) == pdTRUE;
		const uint8_t *to			= (mac != nullptr) ? mac : BROADCAST;
		esp_err_t e						= add_peer(to);
		if (e == ESP_OK)
			e = esp_now_send(to, static_cast<const uint8_t *>(data), len);
		if (e != ESP_OK) {
			if (slot) xSemaphoreGive(s_tx_free);
			ESP_LOGW(TAG, "Send failed (%s)", esp_err_to_name(e));
		}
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
