#include "Ble.hpp"

#include <atomic>
#include <cstring>

#include "Wifi.hpp"	 // radio lock
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

extern "C" {
void ble_store_config_init(void);
int ble_store_util_delete_peer(const ble_addr_t *peer_id_addr);
}

namespace esp_brookesia::apps {

	namespace {

		const char *const TAG = "Ble";

		constexpr uint16_t APPEARANCE_WATCH = 0x00C0;

		// ---- Set before start ----
		char s_name[32]																				= "S3 Watch";
		uint16_t s_adv_uuid																		= 0;
		uint16_t s_appearance																	= APPEARANCE_WATCH;
		const ble_gatt_svc_def *s_services[Ble::MAX_SERVICES] = {};

		// ---- Stack state ----
		volatile uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
		volatile bool s_connected				= false;
		volatile bool s_up							= false;
		volatile bool s_stopping
				= false;	// stop() in progress: no listener calls from gap_event()
		uint8_t s_addr_type = 0;
		size_t s_free_before
				= 0;	// internal RAM before the start, logged once the host is up

		// Held by start / stop and by battery notifications: no host call on a
		// stack going down.
		SemaphoreHandle_t state_mutex() {
			static StaticSemaphore_t buf;
			static SemaphoreHandle_t m = xSemaphoreCreateMutexStatic(&buf);
			return m;
		}

		// ---- Listeners ----
		struct ListenerSlot {
			Ble::Listener cb;
			void *arg;
		};
		portMUX_TYPE s_mux													 = portMUX_INITIALIZER_UNLOCKED;
		ListenerSlot s_listeners[Ble::MAX_LISTENERS] = {};

		void notify_listeners(bool connected) {
			if (s_stopping)
				return;	 // stop() calls them itself once the stack is down
			ListenerSlot copy[Ble::MAX_LISTENERS];
			taskENTER_CRITICAL(&s_mux);
			memcpy(copy, s_listeners, sizeof(copy));
			taskEXIT_CRITICAL(&s_mux);
			for (const ListenerSlot &l : copy) {
				if (l.cb != nullptr) l.cb(connected, l.arg);
			}
		}

		// ---- Battery Service ----
		std::atomic<uint8_t> s_battery { 100 };
		uint16_t s_battery_h = 0;

		int battery_access(
				uint16_t, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *) {
			if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;
			const uint8_t level = s_battery.load();
			return (os_mbuf_append(ctxt->om, &level, 1) == 0) ?
								 0 :
								 BLE_ATT_ERR_INSUFFICIENT_RES;
		}

		const ble_uuid16_t UUID_BATTERY				= BLE_UUID16_INIT(0x180F);
		const ble_uuid16_t UUID_BATTERY_LEVEL = BLE_UUID16_INIT(0x2A19);

		const struct ble_gatt_chr_def battery_chrs[] = {
			{ .uuid				= &UUID_BATTERY_LEVEL.u,
				.access_cb	= battery_access,
				.flags			= BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
				.val_handle = &s_battery_h },
			{ 0 },
		};

		const struct ble_gatt_svc_def battery_svcs[] = {
			{ .type						 = BLE_GATT_SVC_TYPE_PRIMARY,
				.uuid						 = &UUID_BATTERY.u,
				.characteristics = battery_chrs },
			{ 0 },
		};

		// ---- GAP ----
		void start_advertising();

		int gap_event(struct ble_gap_event *event, void *) {
			switch (event->type) {
				case BLE_GAP_EVENT_CONNECT:
					if (event->connect.status == 0) {
						s_conn_handle = event->connect.conn_handle;
						s_connected		= true;
						notify_listeners(true);
						// Some hosts (Windows) need us to start security right away.
						ble_gap_security_initiate(event->connect.conn_handle);
					} else {
						start_advertising();
					}
					return 0;
				case BLE_GAP_EVENT_DISCONNECT:
					s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
					s_connected		= false;
					notify_listeners(false);
					start_advertising();
					return 0;
				case BLE_GAP_EVENT_ADV_COMPLETE:
					start_advertising();
					return 0;
				case BLE_GAP_EVENT_ENC_CHANGE:
					// Encryption result; nothing to do, but keep connection alive.
					return 0;
				case BLE_GAP_EVENT_PASSKEY_ACTION: {
					struct ble_sm_io pk = {};
					pk.action						= event->passkey.params.action;
					if (event->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
						pk.numcmp_accept = 1;
						ble_sm_inject_io(event->passkey.conn_handle, &pk);
					} else if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
						pk.passkey = 0;
						ble_sm_inject_io(event->passkey.conn_handle, &pk);
					}
					return 0;
				}
				case BLE_GAP_EVENT_REPEAT_PAIRING: {
					// Host has a stale bond; drop our copy and let pairing restart.
					struct ble_gap_conn_desc desc;
					if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc)
							== 0) {
						ble_store_util_delete_peer(&desc.peer_id_addr);
					}
					return BLE_GAP_REPEAT_PAIRING_RETRY;
				}
				default:
					return 0;
			}
		}

		// Length of s cut to max bytes without splitting a UTF-8 character.
		size_t utf8_cut(const char *s, size_t max) {
			size_t n = strlen(s);
			if (n <= max) return n;
			n = max;
			while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
			return n;
		}

		// Advertising packet: 31 bytes. Flags (3) + TX power (3) + service UUID (4,
		// optional) + appearance (4) leave the rest for the name (2-byte field
		// header). A longer name goes shortened in the advertisement and complete
		// in the scan response (29 bytes); hosts list the scan-response name.
		void start_advertising() {
			const size_t adv_name_room
					= 31 - 3 - 3 - ((s_adv_uuid != 0) ? 4 : 0) - 4 - 2;
			constexpr size_t RSP_NAME_ROOM = 31 - 2;

			struct ble_hs_adv_fields fields = {};
			const char *name								= ble_svc_gap_device_name();
			const size_t name_len						= strlen(name);
			fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
			fields.tx_pwr_lvl_is_present = 1;
			fields.tx_pwr_lvl						 = BLE_HS_ADV_TX_PWR_LVL_AUTO;
			fields.name									 = (uint8_t *)name;
			fields.name_len							 = (uint8_t)utf8_cut(name, adv_name_room);
			fields.name_is_complete			 = (fields.name_len == name_len);
			static ble_uuid16_t adv_uuid;
			if (s_adv_uuid != 0) {
				adv_uuid.u.type						 = BLE_UUID_TYPE_16;
				adv_uuid.value						 = s_adv_uuid;
				fields.uuids16						 = &adv_uuid;
				fields.num_uuids16				 = 1;
				fields.uuids16_is_complete = 1;
			}
			fields.appearance						 = s_appearance;
			fields.appearance_is_present = 1;
			int rc											 = ble_gap_adv_set_fields(&fields);
			if (rc != 0) ESP_LOGW(TAG, "Advertising data rejected (rc=%d)", rc);

			struct ble_hs_adv_fields rsp = {};	// empty when the name fits above
			if (!fields.name_is_complete) {
				rsp.name						 = (uint8_t *)name;
				rsp.name_len				 = (uint8_t)utf8_cut(name, RSP_NAME_ROOM);
				rsp.name_is_complete = (rsp.name_len == name_len);
			}
			rc = ble_gap_adv_rsp_set_fields(&rsp);
			if (rc != 0) ESP_LOGW(TAG, "Scan response rejected (rc=%d)", rc);

			struct ble_gap_adv_params adv_params = {};
			adv_params.conn_mode								 = BLE_GAP_CONN_MODE_UND;
			adv_params.disc_mode								 = BLE_GAP_DISC_MODE_GEN;
			ble_gap_adv_start(
					s_addr_type, NULL, BLE_HS_FOREVER, &adv_params, gap_event, NULL);
		}

		void on_sync() {
			ble_hs_id_infer_auto(0, &s_addr_type);
			start_advertising();
			if (s_free_before != 0) {
				const size_t now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
				ESP_LOGI(
						TAG,
						"BLE up: internal RAM %u -> %u free, stack took %u B (min block "
						"now %u)",
						(unsigned)s_free_before, (unsigned)now,
						(unsigned)(s_free_before > now ? s_free_before - now : 0),
						(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
				s_free_before = 0;
			}
		}

		void on_reset(int reason) { (void)reason; }

		void host_task(void *) {
			nimble_port_run();
			nimble_port_freertos_deinit();
		}

		bool stack_init() {
			esp_err_t r = nvs_flash_init();
			if (r == ESP_ERR_NVS_NO_FREE_PAGES
					|| r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
				nvs_flash_erase();
				nvs_flash_init();
			}
			r = nimble_port_init();
			if (r != ESP_OK) {
				ESP_LOGE(TAG, "nimble_port_init failed (%s)", esp_err_to_name(r));
				return false;
			}

			ble_hs_cfg.sync_cb		= on_sync;
			ble_hs_cfg.reset_cb		= on_reset;
			ble_hs_cfg.sm_io_cap	= BLE_SM_IO_CAP_NO_IO;
			ble_hs_cfg.sm_bonding = 1;
			ble_hs_cfg.sm_sc			= 1;
			ble_hs_cfg.sm_our_key_dist
					= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
			ble_hs_cfg.sm_their_key_dist
					= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

			ble_svc_gap_init();
			ble_svc_gatt_init();
			// Apps' services first: their handles stay what bonded hosts cached
			// before the Battery Service existed.
			for (const ble_gatt_svc_def *svcs : s_services) {
				if (svcs == nullptr) continue;
				ble_gatts_count_cfg(svcs);
				ble_gatts_add_svcs(svcs);
			}
			ble_gatts_count_cfg(battery_svcs);
			ble_gatts_add_svcs(battery_svcs);

			ble_svc_gap_device_name_set(s_name);
			ble_store_config_init();
			nimble_port_freertos_init(host_task);
			return true;
		}

		// Caller holds the radio lock: one start / stop at a time, and no Wi-Fi
		// start between the RAM check and the controller allocation.
		bool set_enabled_locked(bool enable) {
			xSemaphoreTake(state_mutex(), portMAX_DELAY);
			if (enable) {
				bool ok = s_up;
				if (!ok) {
					const size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
					const size_t block_b
							= heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
					if (free_b < Ble::MIN_INTERNAL_FREE
							|| block_b < Ble::MIN_INTERNAL_BLOCK) {
						ESP_LOGE(
								TAG,
								"Bluetooth not started: internal RAM %u free / %u max block "
								"(need %u / %u)",
								(unsigned)free_b, (unsigned)block_b,
								(unsigned)Ble::MIN_INTERNAL_FREE,
								(unsigned)Ble::MIN_INTERNAL_BLOCK);
					} else {
						s_free_before = free_b;
						ok						= stack_init();
						if (ok) {
							s_up = true;
							ESP_LOGI(
									TAG, "Bluetooth on (internal RAM was %u free)",
									(unsigned)free_b);
						} else {
							ESP_LOGE(TAG, "Bluetooth init failed");
						}
					}
				}
				xSemaphoreGive(state_mutex());
				return ok;
			}
			if (!s_up) {
				xSemaphoreGive(state_mutex());
				return true;
			}

			s_stopping
					= true;	 // gap_event() must not call the listeners from here on
			const int rc
					= nimble_port_stop();	 // drops links, waits for the host to stop
			if (rc == 0) {
				nimble_port_deinit();	 // host + HCI + controller down (memory kept for
															 // restart)
				s_up = false;
				ESP_LOGI(TAG, "Bluetooth off");
			} else {
				ESP_LOGW(TAG, "nimble_port_stop failed: %d", rc);
			}
			s_stopping		 = false;
			s_connected		 = false;
			s_conn_handle	 = BLE_HS_CONN_HANDLE_NONE;
			s_battery_h		 = 0;
			const bool off = !s_up;
			xSemaphoreGive(state_mutex());
			notify_listeners(false);	// status-bar icon, app labels
			return off;
		}

		bool set_enabled(bool enable) {
			Wifi::radioLock();
			const bool ok = set_enabled_locked(enable);
			Wifi::radioUnlock();
			return ok;
		}

		// arg != nullptr: startInBackground() already holds the radio lock for us.
		void boot_task(void *arg) {
			if (arg == nullptr) Wifi::radioLock();
			if (!set_enabled_locked(true))
				ESP_LOGW(TAG, "Bluetooth enabled but could not start");
			Wifi::radioUnlock();
			vTaskDelete(nullptr);
		}

	}	 // namespace

	void Ble::setDeviceName(const char *name) {
		if (name == nullptr || name[0] == '\0') return;
		const size_t n = utf8_cut(name, sizeof(s_name) - 1);
		memcpy(s_name, name, n);
		s_name[n] = '\0';
	}

	void Ble::setAdvertising(uint16_t service_uuid, uint16_t appearance) {
		s_adv_uuid	 = service_uuid;
		s_appearance = appearance;
	}

	bool Ble::addServices(const ble_gatt_svc_def *services) {
		for (const ble_gatt_svc_def *&slot : s_services) {
			if (slot == services) return true;
			if (slot == nullptr) {
				slot = services;
				return true;
			}
		}
		ESP_LOGE(TAG, "Service list full");
		return false;
	}

	bool Ble::start() { return set_enabled(true); }

	bool Ble::stop() { return set_enabled(false); }

	// Core 0, as before: radio core (main.cpp), so the controller interrupt stays
	// there. Priority 1 = app_main's: shares core 0 with the rest of the boot
	// instead of preempting it.
	void Ble::startInBackground() {
		const bool locked = Wifi::radioLock(0);
		void *handover = reinterpret_cast<void *>(static_cast<uintptr_t>(locked));
		if (xTaskCreatePinnedToCore(
						&boot_task, "ble_boot", 4096, handover, 1, nullptr, 0)
				!= pdPASS) {
			ESP_LOGW(TAG, "BLE boot task not created: starting inline");
			if (!locked) Wifi::radioLock();
			if (!set_enabled_locked(true))
				ESP_LOGW(TAG, "Bluetooth enabled but could not start");
			Wifi::radioUnlock();
		}
	}

	bool Ble::isRunning() { return s_up; }

	bool Ble::isConnected() { return s_connected; }

	uint16_t Ble::connHandle() { return s_conn_handle; }

	bool Ble::notify(uint16_t value_handle, const void *data, size_t len) {
		if (!s_connected || value_handle == 0) return false;
		struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
		if (om == nullptr) return false;
		return ble_gatts_notify_custom(s_conn_handle, value_handle, om) == 0;
	}

	void Ble::sendBatteryLevel(uint8_t percent) {
		if (percent > 100) percent = 100;
		if (s_battery.exchange(percent) == percent) return;
		if (xSemaphoreTake(state_mutex(), 0) != pdTRUE)
			return;	 // starting / stopping: read fresh by the next read
		if (s_up && s_battery_h != 0) ble_gatts_chr_updated(s_battery_h);
		xSemaphoreGive(state_mutex());
	}

	bool Ble::addListener(Listener cb, void *arg) {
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

	void Ble::removeListener(Listener cb, void *arg) {
		taskENTER_CRITICAL(&s_mux);
		for (ListenerSlot &l : s_listeners) {
			if (l.cb == cb && l.arg == arg) l = {};
		}
		taskEXIT_CRITICAL(&s_mux);
	}

}	 // namespace esp_brookesia::apps
