/*
 * Wi-Fi station, owned by no app, used by every app.
 *
 * One task ("wifi_mgr", core 0) makes every esp_wifi call, so apps never race
 * each other on the driver. It is created the first time Wi-Fi is needed: with
 * Wi-Fi disabled, or on standby (disabled_on_boot), it costs no RAM. Apps only
 * touch counters and flags, then post an EVAL message: start()       -> users +
 * 1, retry after a failed pass, EVAL stop()        -> users - 1, EVAL
 *   configure()   -> EVAL (boot, Settings switches)
 *   startRadio()  -> radio users + 1, EVAL, waits for it
 * EVAL connects when it is wanted (disabled_on_boot false, or a user holds a
 * request) and disconnects otherwise (at once when Wi-Fi is disabled,
 * IDLE_STOP_MS after the last stop() on standby). The radio stays on while a
 * connection or a radio user needs it.
 *
 * Connecting: WIFI_EVENT_STA_START -> network 0; each failure (disconnect
 * event, or no IP after ATTEMPT_TIMEOUT_MS) -> next network; an IP ->
 * CONNECTED. After the last network: FAILED, connection given up until the next
 * start() or switch toggle. A connection lost later -> one new pass over the
 * list.
 */
#include "Wifi.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "Config.hpp"
#include "cJSON.h"
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace esp_brookesia::apps {

	namespace {

		using Status = Wifi::Status;

		const char *const TAG = "Wifi";

		struct Network {
			char ssid[33];	// 1..32 bytes
			char pass[65];	// up to 64 (64 = raw hex key)
			bool has_pass;	// false: open network ("pass" entry is false)
		};

		constexpr uint32_t TASK_STACK
				= 4096;	 // esp_wifi_init/start (PHY, NVS) run here: internal RAM
		constexpr UBaseType_t TASK_PRIO			= 5;
		constexpr BaseType_t TASK_CORE			= 0;			// radio core (main.cpp)
		constexpr uint32_t RSSI_PERIOD_MS		= 10000;	// status-bar bars
		constexpr int QUEUE_LEN							= 8;
		constexpr EventBits_t BIT_CONNECTED = BIT0;
		constexpr EventBits_t BIT_FAILED
				= BIT1;	 // pass ended without an IP, or Wi-Fi turned off
		constexpr int MAX_REDIRECTS = 5;
		constexpr int IO_CHUNK			= 4096;	 // download block

		// ---- Saved networks: written at load, read-only afterwards ----
		EXT_RAM_BSS_ATTR Network s_nets[Wifi::MAX_NETWORKS];
		int s_net_count				 = 0;
		char s_list_error[160] = "";	// non-empty: wifi.ssid / wifi.pass rejected
		cJSON *s_raw_ssid			 = nullptr;	 // rejected arrays, saved back untouched
		cJSON *s_raw_pass			 = nullptr;
		char s_hostname[33]		 = "S3-Watch";	// before the radio starts

		// ---- Shared between the app tasks and the Wi-Fi task ----
		std::atomic<bool> s_enabled { false };
		std::atomic<bool> s_boot_off { false };	 // disabled_on_boot
		std::atomic<Status> s_status { Status::DISABLED };
		std::atomic<int> s_users { 0 };
		std::atomic<int> s_radio_users { 0 };
		std::atomic<bool> s_retry {
			false
		};	// a request arrived after a failed pass
		std::atomic<bool> s_running { false };	// = s_radio
		std::atomic<int> s_rssi { 0 };
		std::atomic<uint32_t> s_eval_posted {
			0
		};	// EVAL sequence: startRadio() waits for its own
		std::atomic<uint32_t> s_eval_done { 0 };
		char s_fail_text[160] = "";	 // written before s_status becomes FAILED
		char s_ip_text[16]		= "";	 // written before s_status becomes CONNECTED
		char s_ssid_now[33]		= "";

		QueueHandle_t s_queue			= nullptr;
		EventGroupHandle_t s_bits = nullptr;
		std::once_flag s_infra_once;
		std::atomic<bool> s_infra_ok { false };

		// ---- Wi-Fi task only ----
		esp_netif_t *s_sta = nullptr;
		bool s_radio			 = false;	 // esp_wifi initialised and started
		bool s_conn = false;	// a connection is wanted: pass running, or connected
		int s_idx		= -1;			// network being tried / connected
		bool s_attempt_armed			= false;
		TickType_t s_attempt_end	= 0;
		bool s_idle_armed					= false;
		TickType_t s_idle_end			= 0;
		TickType_t s_rssi_next		= 0;
		const char *s_last_reason = "";
		size_t s_free_at_start
				= 0;	// internal RAM before radio_start, for the session low point
		bool s_monitoring = false;	// heap local-minimum monitor running

		enum class Cmd : uint8_t { EVAL, STA_START, DISCONNECTED, GOT_IP };
		struct Msg {
			Cmd cmd;
			uint8_t reason;		 // DISCONNECTED
			uint8_t ssid_len;	 // DISCONNECTED
			uint8_t ssid[32];
			uint32_t ip;	 // GOT_IP
			uint32_t seq;	 // EVAL
		};

		bool keep_on() { return s_enabled && !s_boot_off; }
		bool list_usable() { return s_list_error[0] == '\0' && s_net_count > 0; }

		bool expired(TickType_t end) {
			return (int32_t)(xTaskGetTickCount() - end) >= 0;
		}

		__attribute__((format(printf, 1, 2))) void set_failed(
				const char *fmt, ...) {
			va_list ap;
			va_start(ap, fmt);
			vsnprintf(s_fail_text, sizeof(s_fail_text), fmt, ap);
			va_end(ap);
			s_status = Status::FAILED;
			if (s_bits != nullptr) {
				xEventGroupClearBits(s_bits, BIT_CONNECTED);
				xEventGroupSetBits(s_bits, BIT_FAILED);
			}
		}

		// Reason of a failed attempt, for the log and the failure text.
		const char *reason_text(uint8_t r) {
			switch (r) {
				case WIFI_REASON_NO_AP_FOUND:
					return "not in range";
				case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
				case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
					return "security mismatch (password given for an open network?)";
				case WIFI_REASON_AUTH_FAIL:
				case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
				case WIFI_REASON_HANDSHAKE_TIMEOUT:
					return "wrong password";
				case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
					return "signal too weak";
				default:
					return "connection refused";
			}
		}

		void post(const Msg &m) {
			if (s_queue == nullptr) return;
			if (xQueueSend(s_queue, &m, pdMS_TO_TICKS(500)) != pdTRUE) {
				ESP_LOGW(TAG, "Wi-Fi task queue full, message %d dropped", (int)m.cmd);
			}
		}

		uint32_t post_eval() {
			Msg m = {};
			m.cmd = Cmd::EVAL;
			m.seq = s_eval_posted.fetch_add(1) + 1;
			post(m);
			return m.seq;
		}

		// Runs in the default event loop task: forward to the Wi-Fi task.
		void on_event(
				void * /*arg*/, esp_event_base_t base, int32_t id, void *data) {
			Msg m = {};
			if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
				m.cmd = Cmd::STA_START;
			} else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
				const auto *d
						= static_cast<const wifi_event_sta_disconnected_t *>(data);
				m.cmd			 = Cmd::DISCONNECTED;
				m.reason	 = d->reason;
				m.ssid_len = std::min<uint8_t>(d->ssid_len, sizeof(m.ssid));
				memcpy(m.ssid, d->ssid, m.ssid_len);
			} else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
				m.cmd = Cmd::GOT_IP;
				m.ip	= static_cast<const ip_event_got_ip_t *>(data)->ip_info.ip.addr;
			} else {
				return;
			}
			if (s_queue != nullptr && xQueueSend(s_queue, &m, 0) != pdTRUE) {
				ESP_LOGW(TAG, "Wi-Fi event %d dropped (queue full)", (int)id);
			}
		}

		// Letters, digits, '-', no '-' at the ends. Spaces, '_' and '.' become '-',
		// anything else is dropped.
		void hostname_from(const char *name, char *out, size_t out_len) {
			size_t n = 0;
			for (const char *p = name; *p != '\0' && n + 1 < out_len; p++) {
				const char c = *p;
				if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
						|| (c >= '0' && c <= '9')) {
					out[n++] = c;
				} else if (
						(c == ' ' || c == '-' || c == '_' || c == '.') && n > 0
						&& out[n - 1] != '-') {
					out[n++] = '-';
				}
			}
			while (n > 0 && out[n - 1] == '-') n--;
			out[n] = '\0';
			if (n == 0) snprintf(out, out_len, "S3-Watch");
		}

		// ---------------------------------------------------------------------------
		// Radio and connection (Wi-Fi task)
		// ---------------------------------------------------------------------------
		void radio_stop() {
			s_attempt_armed = false;
			s_idle_armed		= false;
			s_idx						= -1;
			s_conn					= false;
			if (s_radio) {
				esp_wifi_disconnect();
				esp_wifi_stop();
				esp_wifi_deinit();
				s_radio = false;
			}
			if (s_sta != nullptr) {
				esp_netif_destroy_default_wifi(s_sta);
				s_sta = nullptr;
			}
			s_running = false;
			s_rssi		= 0;
			xEventGroupClearBits(s_bits, BIT_CONNECTED);
			if (s_monitoring) {
				// Whole-system low point while the radio was on: calibrates
				// MIN_INTERNAL_FREE.
				const size_t low = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
				heap_caps_monitor_local_minimum_free_size_stop();
				s_monitoring = false;
				ESP_LOGI(
						TAG,
						"Wi-Fi session: internal RAM %u at start, lowest %u (peak use %u)",
						(unsigned)s_free_at_start, (unsigned)low,
						(unsigned)(s_free_at_start > low ? s_free_at_start - low : 0));
			}
			ESP_LOGI(
					TAG, "Radio off (internal RAM free %u)",
					(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
		}

		// conn: connect once started (WIFI_EVENT_STA_START), else radio only.
		bool radio_start(bool conn) {
			if (conn) {
				s_retry				= false;
				s_last_reason = "";
			}
			// Same idea as Ble's start check: the driver's buffers and task are
			// internal RAM, and the BT controller asserts when it runs out of it.
			const size_t free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
			const size_t block
					= heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
			if (free_before < Wifi::MIN_INTERNAL_FREE
					|| block < Wifi::MIN_INTERNAL_BLOCK) {
				ESP_LOGE(
						TAG,
						"Wi-Fi not started: internal RAM %u free / %u max block (need %u / "
						"%u)",
						(unsigned)free_before, (unsigned)block,
						(unsigned)Wifi::MIN_INTERNAL_FREE,
						(unsigned)Wifi::MIN_INTERNAL_BLOCK);
				if (conn) {
					set_failed(
							"Not enough memory to start Wi-Fi (%u KB free). Turn Bluetooth "
							"off and try again.",
							(unsigned)(free_before / 1024));
				}
				return false;
			}
			s_free_at_start = free_before;
			if (!s_monitoring)
				s_monitoring
						= heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
			if (s_sta == nullptr) s_sta = esp_netif_create_default_wifi_sta();
			if (s_sta != nullptr) {
				// Name the router shows for the watch (DHCP option 12), before DHCP
				// starts.
				if (esp_netif_set_hostname(s_sta, s_hostname) == ESP_OK)
					ESP_LOGI(TAG, "Hostname '%s'", s_hostname);
			}

			wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
			esp_err_t e						= esp_wifi_init(&ic);
			if (e == ESP_OK) {
				e = esp_wifi_set_storage(
						WIFI_STORAGE_RAM);	// networks live in the settings, not in the
																// driver's NVS
				if (e == ESP_OK) e = esp_wifi_set_mode(WIFI_MODE_STA);
				if (e == ESP_OK)
					e = esp_wifi_start();	 // -> WIFI_EVENT_STA_START -> first network
				if (e != ESP_OK) esp_wifi_deinit();
			}
			if (e != ESP_OK) {
				ESP_LOGE(
						TAG, "Wi-Fi start failed: %s (internal RAM free %u)",
						esp_err_to_name(e), (unsigned)free_before);
				if (s_sta != nullptr) {
					esp_netif_destroy_default_wifi(s_sta);
					s_sta = nullptr;
				}
				if (s_monitoring) {
					heap_caps_monitor_local_minimum_free_size_stop();
					s_monitoring = false;
				}
				if (!conn) {
				} else if (e == ESP_ERR_NO_MEM) {
					set_failed(
							"Not enough memory to start Wi-Fi (%u KB free). Turn Bluetooth "
							"off and try again.",
							(unsigned)(free_before / 1024));
				} else {
					set_failed("Wi-Fi could not start (%s).", esp_err_to_name(e));
				}
				return false;
			}
			s_radio		= true;
			s_running = true;
			s_idx			= -1;
			s_conn		= conn;
			if (conn) {
				s_status = Status::CONNECTING;
				xEventGroupClearBits(s_bits, BIT_CONNECTED | BIT_FAILED);
			}
			ESP_LOGI(
					TAG, "Radio on%s: internal RAM %u -> %u free, %d saved network(s)",
					conn ? "" : " (no connection)", (unsigned)free_before,
					(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), s_net_count);
			return true;
		}

		// Locked against a Bluetooth start / stop.
		void radio_start_locked(bool conn) {
			Wifi::radioLock();
			radio_start(conn);
			Wifi::radioUnlock();
		}

		// Radio kept for the radio users: connection dropped only.
		void connection_end() {
			s_attempt_armed = false;
			s_idle_armed		= false;
			s_idx						= -1;
			s_conn					= false;
			esp_wifi_disconnect();	// its disconnect event: s_idx < 0, ignored
			s_rssi = 0;
			xEventGroupClearBits(s_bits, BIT_CONNECTED);
		}

		// Radio off when nobody else needs it, else the connection only.
		void drop_connection() {
			if (s_radio_users > 0) {
				if (s_radio) connection_end();
			} else if (s_radio || s_sta != nullptr) {
				radio_stop();
			}
		}

		void try_next();

		// Radio already on (radio users): a new pass over the list.
		void connection_begin() {
			s_retry				= false;
			s_last_reason = "";
			s_conn				= true;
			s_idx					= -1;
			s_status			= Status::CONNECTING;
			xEventGroupClearBits(s_bits, BIT_CONNECTED | BIT_FAILED);
			try_next();
		}

		// Next saved network, or FAILED once the list is exhausted.
		void try_next() {
			while (++s_idx < s_net_count) {
				const Network &n = s_nets[s_idx];
				wifi_config_t wc = {};
				memcpy(
						wc.sta.ssid, n.ssid,
						strnlen(
								n.ssid,
								sizeof(wc.sta.ssid)));	// 32 bytes, no terminator needed
				if (n.has_pass)
					memcpy(
							wc.sta.password, n.pass,
							strnlen(n.pass, sizeof(wc.sta.password)));
				wc.sta.threshold.authmode = n.has_pass ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
				wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;	 // several APs with this
																										 // name: the strongest one
				wc.sta.sort_method			 = WIFI_CONNECT_AP_BY_SIGNAL;
				wc.sta.failure_retry_cnt = 1;
				wc.sta.sae_pwe_h2e			 = WPA3_SAE_PWE_BOTH;
				esp_err_t e							 = esp_wifi_set_config(WIFI_IF_STA, &wc);
				if (e == ESP_OK) e = esp_wifi_connect();
				if (e != ESP_OK) {
					ESP_LOGW(TAG, "'%s': %s", n.ssid, esp_err_to_name(e));
					s_last_reason = "driver error";
					continue;
				}
				ESP_LOGI(TAG, "Trying '%s' (%d/%d)", n.ssid, s_idx + 1, s_net_count);
				s_attempt_armed = true;
				s_attempt_end
						= xTaskGetTickCount() + pdMS_TO_TICKS(Wifi::ATTEMPT_TIMEOUT_MS);
				return;
			}

			s_attempt_armed = false;
			ESP_LOGE(
					TAG,
					"None of the %d saved network(s) could be joined: connection given "
					"up",
					s_net_count);
			const char *only = (s_net_count == 1) ? s_nets[0].ssid : nullptr;
			const char *why	 = s_last_reason;
			drop_connection();
			if (only != nullptr)
				set_failed("Could not connect to Wi-Fi '%s': %s.", only, why);
			else
				set_failed(
						"Could not connect to any of the %d saved Wi-Fi networks.",
						s_net_count);
		}

		void on_disconnected(const Msg &m) {
			if (!s_radio || !s_conn || s_idx < 0 || s_idx >= s_net_count)
				return;	 // radio restarted, or not trying
			const Network &n = s_nets[s_idx];
			if (m.ssid_len != strlen(n.ssid)
					|| memcmp(m.ssid, n.ssid, m.ssid_len) != 0)
				return;	 // aborted attempt

			if (s_status == Status::CONNECTED) {
				ESP_LOGW(
						TAG, "Lost '%s' (reason %u): trying the saved networks again",
						n.ssid, (unsigned)m.reason);
				s_status = Status::CONNECTING;
				xEventGroupClearBits(s_bits, BIT_CONNECTED);
				s_rssi				= 0;
				s_idx					= -1;
				s_last_reason = "";
				try_next();
				return;
			}
			s_last_reason = reason_text(m.reason);
			ESP_LOGW(
					TAG, "'%s': %s (reason %u)", n.ssid, s_last_reason,
					(unsigned)m.reason);
			s_attempt_armed = false;
			try_next();
		}

		void on_got_ip(const Msg &m) {
			if (!s_radio || !s_conn || s_idx < 0 || s_idx >= s_net_count) return;
			s_attempt_armed			= false;
			wifi_ap_record_t ap = {};
			s_rssi			= (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : -70;
			s_rssi_next = xTaskGetTickCount() + pdMS_TO_TICKS(RSSI_PERIOD_MS);
			esp_ip4_addr_t ip = {};
			ip.addr						= m.ip;
			snprintf(s_ip_text, sizeof(s_ip_text), IPSTR, IP2STR(&ip));
			strlcpy(s_ssid_now, s_nets[s_idx].ssid, sizeof(s_ssid_now));
			ESP_LOGI(
					TAG, "Connected to '%s', IP %s, %d dBm", s_ssid_now, s_ip_text,
					s_rssi.load());
			s_status = Status::CONNECTED;
			xEventGroupClearBits(s_bits, BIT_FAILED);
			xEventGroupSetBits(s_bits, BIT_CONNECTED);
		}

		// Connection and radio, from the switches and the users.
		void evaluate() {
			if (!s_enabled) {
				drop_connection();
				s_status = Status::DISABLED;
				xEventGroupSetBits(
						s_bits, BIT_FAILED);	// wake waiters: no connection coming
			} else if (!list_usable()) {
				drop_connection();
				if (s_list_error[0] != '\0')
					set_failed("%s", s_list_error);
				else
					set_failed(
							"No Wi-Fi network saved: add one to settings.wifi.ssid / "
							"settings.wifi.pass.");
			} else if (keep_on() || s_users > 0) {
				s_idle_armed = false;
				// After a failed pass, only a new request (s_retry) starts another one.
				if (!s_conn
						&& (s_status != Status::FAILED || s_retry.exchange(false))) {
					if (s_radio)
						connection_begin();
					else
						radio_start_locked(true);
				}
			} else if (s_conn) {
				// Standby (disabled_on_boot) and nobody needs it: off after a grace
				// period, so back-to-back requests reuse the connection.
				if (!s_idle_armed) {
					s_idle_armed = true;
					s_idle_end = xTaskGetTickCount() + pdMS_TO_TICKS(Wifi::IDLE_STOP_MS);
				}
			} else if (s_status != Status::FAILED) {
				s_status = Status::IDLE;
			}

			if (s_radio_users > 0 && !s_radio) {
				radio_start_locked(false);
			} else if (s_radio_users == 0 && s_radio && !s_conn) {
				radio_stop();
			}
		}

		void wifi_task(void *) {
			for (;;) {
				TickType_t wait = portMAX_DELAY;
				auto until			= [&wait](bool armed, TickType_t end) {
					if (!armed) return;
					const int32_t left = (int32_t)(end - xTaskGetTickCount());
					wait = std::min<TickType_t>(wait, (left > 0) ? (TickType_t)left : 0);
				};
				until(s_attempt_armed, s_attempt_end);
				until(s_idle_armed, s_idle_end);
				until(s_radio && s_status == Status::CONNECTED, s_rssi_next);

				Msg m;
				if (xQueueReceive(s_queue, &m, wait) == pdTRUE) {
					switch (m.cmd) {
						case Cmd::EVAL:
							evaluate();
							if (m.seq != 0) s_eval_done = m.seq;
							break;
						case Cmd::STA_START:
							if (s_radio && s_conn && s_idx < 0) try_next();
							break;
						case Cmd::DISCONNECTED:
							on_disconnected(m);
							break;
						case Cmd::GOT_IP:
							on_got_ip(m);
							break;
					}
				}

				if (s_attempt_armed && expired(s_attempt_end)) {
					s_attempt_armed = false;
					s_last_reason		= "no answer";
					ESP_LOGW(
							TAG, "'%s': no IP after %u s", s_nets[s_idx].ssid,
							(unsigned)(Wifi::ATTEMPT_TIMEOUT_MS / 1000));
					esp_wifi_disconnect();	// its disconnect event names this SSID:
																	// ignored
					try_next();
				}
				if (s_idle_armed && expired(s_idle_end)) {
					s_idle_armed = false;
					if (s_users == 0 && !keep_on() && s_conn) {
						ESP_LOGI(TAG, "No app needs Wi-Fi any more");
						drop_connection();
						s_status = Status::IDLE;
					}
				}
				if (s_radio && s_status == Status::CONNECTED && expired(s_rssi_next)) {
					wifi_ap_record_t ap = {};
					if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) s_rssi = ap.rssi;
					s_rssi_next = xTaskGetTickCount() + pdMS_TO_TICKS(RSSI_PERIOD_MS);
				}
			}
		}

		// lwIP, default event loop, handlers and the Wi-Fi task: once, on first
		// need.
		void infra_init() {
			s_queue = xQueueCreate(QUEUE_LEN, sizeof(Msg));
			s_bits	= xEventGroupCreate();
			if (s_queue == nullptr || s_bits == nullptr) {
				ESP_LOGE(TAG, "Wi-Fi: out of memory");
				return;
			}
			esp_err_t e = esp_netif_init();
			if (e == ESP_OK) {
				e = esp_event_loop_create_default();
				if (e == ESP_ERR_INVALID_STATE)
					e = ESP_OK;	 // already created by someone else
			}
			if (e == ESP_OK)
				e = esp_event_handler_instance_register(
						WIFI_EVENT, ESP_EVENT_ANY_ID, &on_event, nullptr, nullptr);
			if (e == ESP_OK)
				e = esp_event_handler_instance_register(
						IP_EVENT, IP_EVENT_STA_GOT_IP, &on_event, nullptr, nullptr);
			if (e != ESP_OK) {
				ESP_LOGE(
						TAG, "Wi-Fi: network stack init failed (%s)", esp_err_to_name(e));
				return;
			}
			if (xTaskCreatePinnedToCore(
							&wifi_task, "wifi_mgr", TASK_STACK, nullptr, TASK_PRIO, nullptr,
							TASK_CORE)
					!= pdPASS) {
				ESP_LOGE(TAG, "Wi-Fi: task create failed");
				return;
			}
			s_infra_ok = true;
		}

		bool infra() {
			std::call_once(s_infra_once, infra_init);
			if (!s_infra_ok) set_failed("Wi-Fi could not start (out of memory).");
			return s_infra_ok;
		}

		// A new pass over the list unless one is running or connected.
		void kick() {
			const Status st = s_status.load();
			if (st != Status::CONNECTED && st != Status::CONNECTING) {
				s_retry = true;
				xEventGroupClearBits(s_bits, BIT_FAILED);
				s_status = Status::CONNECTING;
			}
			post_eval();
		}

		// Function-local static: created on first use, from whichever task gets
		// there first (C++ guarded init).
		SemaphoreHandle_t radio_sem() {
			static StaticSemaphore_t buf;
			static SemaphoreHandle_t sem = [] {
				SemaphoreHandle_t s = xSemaphoreCreateBinaryStatic(&buf);
				xSemaphoreGive(s);	// created taken: start free
				return s;
			}();
			return sem;
		}

		// ---------------------------------------------------------------------------
		// HTTP
		// ---------------------------------------------------------------------------
		__attribute__((format(printf, 2, 3))) void fail(
				Wifi::HttpResult &r, const char *fmt, ...) {
			va_list ap;
			va_start(ap, fmt);
			vsnprintf(r.error, sizeof(r.error), fmt, ap);
			va_end(ap);
		}

		esp_http_client_handle_t http_new(
				const char *url, esp_http_client_method_t method, uint32_t timeout_ms) {
			esp_http_client_config_t c = {};
			c.url											 = url;
			c.method									 = method;
			c.timeout_ms							 = (int)timeout_ms;
			c.crt_bundle_attach
					= esp_crt_bundle_attach;	// HTTPS: Mozilla CA bundle
																		// (CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
			c.user_agent		 = "S3-Watch";
			c.buffer_size		 = 2048;
			c.buffer_size_tx = 1024;
			return esp_http_client_init(&c);
		}

		void http_free(esp_http_client_handle_t client) {
			esp_http_client_close(client);
			esp_http_client_cleanup(client);
		}

		// Sends the request (and body) and reads the headers, following redirects
		// (open/read mode does not follow them by itself; 301/302/303 turn a POST
		// into a GET). Returns the HTTP status, or -1 with the error set.
		int http_open(
				esp_http_client_handle_t client, const char *body, int64_t *length,
				Wifi::HttpResult &r) {
			int body_len = (body != nullptr) ? (int)strlen(body) : 0;
			for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
				esp_err_t e = esp_http_client_open(client, body_len);
				if (e != ESP_OK) {
					fail(r, "Cannot reach the server (%s).", esp_err_to_name(e));
					return -1;
				}
				if (body_len > 0
						&& esp_http_client_write(client, body, body_len) != body_len) {
					fail(r, "Request not sent (connection lost).");
					return -1;
				}
				const int64_t len = esp_http_client_fetch_headers(client);
				const int status	= esp_http_client_get_status_code(client);
				if (status == 301 || status == 302 || status == 303 || status == 307
						|| status == 308) {
					esp_http_client_set_redirection(client);
					esp_http_client_close(client);
					if (body_len > 0 && status <= 303) {
						esp_http_client_set_method(client, HTTP_METHOD_GET);
						esp_http_client_delete_header(client, "Content-Type");
						body_len = 0;
					}
					continue;
				}
				if (len < 0) {
					fail(r, "No answer from the server (timeout).");
					return -1;
				}
				*length = len;	// 0 = unknown (chunked)
				return status;
			}
			fail(r, "Too many redirections.");
			return -1;
		}

		const char *request(
				esp_http_client_method_t method, const char *url, const char *body,
				const char *content_type, Wifi::HttpResult *out, size_t max_len,
				uint32_t timeout_ms) {
			Wifi::HttpResult r = {};
			r.status					 = -1;
			char *text				 = nullptr;
			esp_http_client_handle_t client
					= (url != nullptr) ? http_new(url, method, timeout_ms) : nullptr;
			if (client == nullptr) {
				fail(r, "HTTP client init failed (memory).");
			} else {
				if (body != nullptr) {
					esp_http_client_set_header(
							client, "Content-Type",
							(content_type != nullptr) ? content_type :
																					"application/x-www-form-urlencoded");
				}
				int64_t length = 0;
				r.status			 = http_open(client, body, &length, r);
				if (r.status >= 200 && r.status < 300) {
					text = (char *)heap_caps_calloc(1, max_len + 1, MALLOC_CAP_8BIT);
					if (text == nullptr) {
						fail(r, "Out of memory.");
					} else {
						size_t total = 0;
						bool ok			 = true;
						while (total < max_len) {
							const int n = esp_http_client_read(
									client, text + total, (int)(max_len - total));
							if (n < 0) {
								ok = false;
								break;
							}
							if (n == 0) break;
							total += (size_t)n;
						}
						char extra;
						if (ok && total == max_len
								&& esp_http_client_read(client, &extra, 1) > 0)
							r.truncated = true;
						r.length = total;
						if (!ok) {
							fail(r, "Connection lost after %u bytes.", (unsigned)total);
							heap_caps_free(text);
							text = nullptr;
						}
					}
				} else if (r.status > 0) {
					fail(r, "The server answered HTTP %d.", r.status);
				}
				http_free(client);
			}
			if (out != nullptr) *out = r;
			return text;
		}

		// Internal DMA-capable when available: the SD driver then reads/writes it
		// directly instead of bouncing every sector.
		uint8_t *io_buf_alloc() {
			void *b
					= heap_caps_malloc(IO_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
			if (b == nullptr) b = heap_caps_malloc(IO_CHUNK, MALLOC_CAP_8BIT);
			return (uint8_t *)b;
		}

		bool download(
				const char *url, const char *path, int64_t expected_size,
				Wifi::Progress progress, void *arg, Wifi::HttpResult &r,
				uint32_t timeout_ms) {
			const char *name = Config::sdRelativePath(path);
			char part[200];
			if (snprintf(part, sizeof(part), "%s.part", path) >= (int)sizeof(part)) {
				fail(r, "File path too long.");
				return false;
			}
			esp_http_client_handle_t client
					= http_new(url, HTTP_METHOD_GET, timeout_ms);
			if (client == nullptr) {
				fail(r, "HTTP client init failed (memory).");
				return false;
			}
			int64_t length = 0;
			r.status			 = http_open(client, nullptr, &length, r);
			if (r.status != 200) {
				if (r.status > 0) fail(r, "Download refused: HTTP %d.", r.status);
				http_free(client);
				return false;
			}
			if (length > 0 && expected_size > 0 && length != expected_size) {
				fail(
						r, "The server sends %lld bytes, %lld expected.", (long long)length,
						(long long)expected_size);
				http_free(client);
				return false;
			}
			if (length <= 0)
				length = expected_size;	 // chunked answer: expected size for the
																 // progress and the check

			FILE *f = fopen(part, "wb");
			if (f == nullptr) {
				fail(r, "Cannot write %.63s on the SD card (removed?).", name);
				http_free(client);
				return false;
			}
			uint8_t *buf = io_buf_alloc();
			if (buf == nullptr) {
				fail(r, "Out of memory.");
				fclose(f);
				remove(part);
				http_free(client);
				return false;
			}

			bool ok				= true;
			int64_t total = 0;
			for (;;) {
				const int n = esp_http_client_read(client, (char *)buf, IO_CHUNK);
				if (n < 0) {
					fail(r, "Connection lost after %lld KB.", (long long)(total / 1024));
					ok = false;
					break;
				}
				if (n == 0) break;	// end of the body
				if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
					fail(r, "SD card write failed (card full?).");
					ok = false;
					break;
				}
				total += n;
				if (progress != nullptr)
					progress(total, (length > 0) ? length : 0, arg);
			}
			if (ok
					&& ((length > 0 && total != length)
							|| !esp_http_client_is_complete_data_received(client))) {
				fail(
						r, "Incomplete download (%lld of %lld bytes).", (long long)total,
						(long long)length);
				ok = false;
			}
			if (fclose(f) != 0 && ok) {
				fail(r, "SD card write failed while closing the file.");
				ok = false;
			}
			heap_caps_free(buf);
			http_free(client);
			r.length = (size_t)total;

			if (!ok) {
				remove(part);
				return false;
			}
			remove(path);	 // an older download of the same name
			if (rename(part, path) != 0) {
				fail(r, "Cannot rename %.63s.part (errno %d).", name, errno);
				remove(part);
				return false;
			}
			ESP_LOGI(TAG, "%s saved (%lld bytes)", path, (long long)total);
			return true;
		}

		// Counts when out is nullptr (first pass), writes otherwise.
		struct TextWriter {
			char *out;
			size_t len;
			void put(char c) {
				if (out != nullptr) out[len] = c;
				len++;
			}
		};

		// RFC 3986 unreserved characters kept, the rest %XX. form: space as '+'.
		void url_encode(TextWriter &w, const char *s, bool form) {
			static const char HEX[] = "0123456789ABCDEF";
			for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
				const unsigned char c = *p;
				if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
						|| (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'
						|| c == '~') {
					w.put((char)c);
				} else if (c == ' ' && form) {
					w.put('+');
				} else {
					w.put('%');
					w.put(HEX[c >> 4]);
					w.put(HEX[c & 0x0F]);
				}
			}
		}

		bool write_params(TextWriter &w, const cJSON *params, bool form) {
			const cJSON *item = nullptr;
			cJSON_ArrayForEach(item, params) {
				if (item->string == nullptr) continue;
				if (w.len > 0) w.put('&');
				url_encode(w, item->string, form);
				w.put('=');
				if (cJSON_IsString(item)) {
					url_encode(w, item->valuestring, form);
				} else if (cJSON_IsBool(item)) {
					url_encode(w, cJSON_IsTrue(item) ? "true" : "false", form);
				} else if (!cJSON_IsNull(item)) {
					char *text
							= cJSON_PrintUnformatted(item);	 // numbers, arrays, objects
					if (text == nullptr) return false;
					url_encode(w, text, form);
					cJSON_free(text);
				}
			}
			return true;
		}

		const char *make_params(const cJSON *params, bool form) {
			if (!cJSON_IsObject(params)) return nullptr;
			TextWriter count = { nullptr, 0 };
			if (!write_params(count, params, form)) return nullptr;
			TextWriter w = { (char *)malloc(count.len + 1), 0 };
			if (w.out == nullptr) return nullptr;
			if (!write_params(w, params, form)) {
				free(w.out);
				return nullptr;
			}
			w.out[w.len] = '\0';
			return w.out;
		}

	}	 // namespace

	// ---------------------------------------------------------------------------
	// Configuration
	// ---------------------------------------------------------------------------
	void Wifi::configure(bool enabled, bool disabled_on_boot) {
		s_enabled	 = enabled;
		s_boot_off = disabled_on_boot;
		if (!enabled) {
			if (s_infra_ok)
				post_eval();	// the task stops the connection
			else
				s_status = Status::DISABLED;
			return;
		}
		if (!list_usable()) {
			if (s_infra_ok) {
				post_eval();
			} else if (s_list_error[0] != '\0') {
				set_failed("%s", s_list_error);
			} else {
				set_failed(
						"No Wi-Fi network saved: add one to settings.wifi.ssid / "
						"settings.wifi.pass.");
			}
			return;
		}
		if (keep_on() || s_users > 0) {
			if (infra()) kick();	// connect now
			return;
		}
		// Standby: the task (and its RAM) waits for the first start().
		if (s_infra_ok)
			post_eval();
		else
			s_status = Status::IDLE;
	}

	void Wifi::setNetworks(const cJSON *wifi) {
		s_net_count			= 0;
		s_list_error[0] = '\0';
		cJSON_Delete(s_raw_ssid);
		cJSON_Delete(s_raw_pass);
		s_raw_ssid = nullptr;
		s_raw_pass = nullptr;

		const cJSON *ssid = Config::getValueFromKey(wifi, "ssid");
		const cJSON *pass = Config::getValueFromKey(wifi, "pass");
		if (ssid == nullptr && pass == nullptr) return;	 // nothing saved yet

		const int ns				 = cJSON_IsArray(ssid) ? cJSON_GetArraySize(ssid) : -1;
		const int np				 = cJSON_IsArray(pass) ? cJSON_GetArraySize(pass) : -1;
		char *err						 = s_list_error;
		const size_t err_len = sizeof(s_list_error);
		if (ns < 0 || np < 0) {
			snprintf(
					err, err_len,
					"settings.wifi.ssid and settings.wifi.pass must both be arrays.");
		} else if (ns != np) {
			snprintf(
					err, err_len,
					"settings.wifi.ssid has %d entries but settings.wifi.pass has %d: "
					"they must have the same length (false for an open network).",
					ns, np);
		} else if (ns > MAX_NETWORKS) {
			snprintf(
					err, err_len, "settings.wifi.ssid has %d entries, the maximum is %d.",
					ns, MAX_NETWORKS);
		} else {
			for (int i = 0; i < ns && err[0] == '\0'; i++) {
				const cJSON *s	= cJSON_GetArrayItem(ssid, i);
				const cJSON *p	= cJSON_GetArrayItem(pass, i);
				Network &n			= s_nets[i];
				n								= {};
				const size_t sl = cJSON_IsString(s) ? strlen(s->valuestring) : 0;
				if (sl == 0 || sl >= sizeof(n.ssid)) {
					snprintf(
							err, err_len,
							"settings.wifi.ssid[%d] must be a name of 1 to 32 characters.",
							i);
				} else if (cJSON_IsFalse(p)) {
					memcpy(n.ssid, s->valuestring, sl);
				} else if (
						cJSON_IsString(p) && strlen(p->valuestring) < sizeof(n.pass)) {
					memcpy(n.ssid, s->valuestring, sl);
					strcpy(n.pass, p->valuestring);
					n.has_pass = (n.pass[0] != '\0');
				} else {
					snprintf(
							err, err_len,
							"settings.wifi.pass[%d] must be a password of up to 64 "
							"characters, "
							"or false for an open network.",
							i);
				}
			}
		}

		if (err[0] != '\0') {
			ESP_LOGE(
					TAG, "Wi-Fi networks ignored: %s",
					err);	 // status FAILED with this text: configure()
			if (ssid != nullptr) s_raw_ssid = cJSON_Duplicate(ssid, true);
			if (pass != nullptr) s_raw_pass = cJSON_Duplicate(pass, true);
			return;
		}
		s_net_count = ns;
	}

	void Wifi::networksToJson(cJSON *wifi) {
		if (wifi == nullptr) return;
		if (s_raw_ssid != nullptr || s_raw_pass != nullptr) {
			if (s_raw_ssid != nullptr)
				cJSON_AddItemToObject(wifi, "ssid", cJSON_Duplicate(s_raw_ssid, true));
			if (s_raw_pass != nullptr)
				cJSON_AddItemToObject(wifi, "pass", cJSON_Duplicate(s_raw_pass, true));
			return;
		}
		// Written even when empty, so the keys show up in the file.
		cJSON *ssid = cJSON_AddArrayToObject(wifi, "ssid");
		cJSON *pass = cJSON_AddArrayToObject(wifi, "pass");
		for (int i = 0; i < s_net_count; i++) {
			cJSON_AddItemToArray(ssid, cJSON_CreateString(s_nets[i].ssid));
			cJSON_AddItemToArray(
					pass, s_nets[i].has_pass ? cJSON_CreateString(s_nets[i].pass) :
																		 cJSON_CreateFalse());
		}
	}

	int Wifi::networkCount() { return s_net_count; }

	void Wifi::setHostname(const char *device_name) {
		hostname_from(
				(device_name != nullptr) ? device_name : "", s_hostname,
				sizeof(s_hostname));
	}

	// ---------------------------------------------------------------------------
	// Connection
	// ---------------------------------------------------------------------------
	bool Wifi::start() {
		if (!s_enabled) {
			s_status = Status::DISABLED;
			return false;
		}
		if (!list_usable()) {
			configure(s_enabled, s_boot_off);	 // sets FAILED with the reason
			return false;
		}
		if (!infra()) return false;
		s_users++;
		kick();
		return true;
	}

	void Wifi::stop() {
		int n = s_users.load();
		do {
			if (n <= 0) {
				ESP_LOGW(TAG, "Wifi::stop() without a matching Wifi::start()");
				return;
			}
		} while (!s_users.compare_exchange_weak(n, n - 1));
		if (n == 1) post_eval();
	}

	bool Wifi::wait(uint32_t timeout_ms) {
		if (!s_infra_ok) return false;
		if (timeout_ms == 0) {
			timeout_ms = (uint32_t)std::max(s_net_count, 1) * ATTEMPT_TIMEOUT_MS
									 + 10000;	 // whole list + start
		}
		const EventBits_t b = xEventGroupWaitBits(
				s_bits, BIT_CONNECTED | BIT_FAILED, pdFALSE, pdFALSE,
				pdMS_TO_TICKS(timeout_ms));
		return (b & BIT_CONNECTED) != 0;
	}

	Wifi::Status Wifi::status() { return s_status.load(); }

	const char *Wifi::statusText() {
		switch (s_status.load()) {
			case Status::DISABLED:
				return "Wi-Fi is off.\nEnable it in Settings > WiFi.";
			case Status::IDLE:
				return "Wi-Fi is on standby: it connects when an app needs it.";
			case Status::CONNECTING:
				return "Connecting to Wi-Fi...";
			case Status::CONNECTED:
				return "Wi-Fi connected.";
			case Status::FAILED:
			default:
				return (s_fail_text[0] != '\0') ? s_fail_text :
																					"Wi-Fi connection failed.";
		}
	}

	bool Wifi::isConnected() { return s_status.load() == Status::CONNECTED; }

	bool Wifi::isRunning() { return s_running.load(); }

	bool Wifi::inUse() { return s_users.load() > 0; }

	int Wifi::rssi() { return isConnected() ? s_rssi.load() : 0; }

	const char *Wifi::getIp() { return isConnected() ? s_ip_text : ""; }

	const char *Wifi::getNetworkName() { return isConnected() ? s_ssid_now : ""; }

	const char *Wifi::getNetworkUserName() { return s_hostname; }

	// ---------------------------------------------------------------------------
	// Radio users
	// ---------------------------------------------------------------------------
	bool Wifi::startRadio(uint32_t timeout_ms) {
		if (!infra()) return false;
		s_radio_users++;
		const uint32_t seq	 = post_eval();
		const TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
		while ((int32_t)(s_eval_done.load() - seq) < 0 && !expired(end))
			vTaskDelay(pdMS_TO_TICKS(10));
		if ((int32_t)(s_eval_done.load() - seq) >= 0 && s_running) return true;
		ESP_LOGE(
				TAG, "Radio not started (internal RAM %u free)",
				(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
		stopRadio();
		return false;
	}

	void Wifi::stopRadio() {
		int n = s_radio_users.load();
		do {
			if (n <= 0) {
				ESP_LOGW(
						TAG, "Wifi::stopRadio() without a matching Wifi::startRadio()");
				return;
			}
		} while (!s_radio_users.compare_exchange_weak(n, n - 1));
		if (n == 1) post_eval();
	}

	bool Wifi::radioLock(uint32_t timeout_ms) {
		const TickType_t wait = (timeout_ms == UINT32_MAX) ?
																portMAX_DELAY :
																pdMS_TO_TICKS(timeout_ms);
		return xSemaphoreTake(radio_sem(), wait) == pdTRUE;
	}

	void Wifi::radioUnlock() { xSemaphoreGive(radio_sem()); }

	// ---------------------------------------------------------------------------
	// HTTP
	// ---------------------------------------------------------------------------
	const char *Wifi::sendGetRequest(
			const char *url, HttpResult *result, size_t max_len,
			uint32_t timeout_ms) {
		return request(
				HTTP_METHOD_GET, url, nullptr, nullptr, result, max_len, timeout_ms);
	}

	const char *Wifi::sendPostRequest(
			const char *url, const char *body, const char *content_type,
			HttpResult *result, size_t max_len, uint32_t timeout_ms) {
		return request(
				HTTP_METHOD_POST, url, (body != nullptr) ? body : "", content_type,
				result, max_len, timeout_ms);
	}

	bool Wifi::downloadFile(
			const char *url, const char *path, int64_t expected_size,
			Progress progress, void *arg, HttpResult *result, uint32_t timeout_ms) {
		HttpResult r = {};
		r.status		 = -1;
		bool ok			 = false;
		if (url == nullptr || path == nullptr)
			fail(r, "No URL or file path.");
		else
			ok = download(url, path, expected_size, progress, arg, r, timeout_ms);
		if (result != nullptr) *result = r;
		return ok;
	}

	const char *Wifi::makeGetParams(const cJSON *params) {
		return make_params(params, false);
	}

	const char *Wifi::makePostParams(const cJSON *params) {
		return make_params(params, true);
	}

	void Wifi::freeText(const char *text) { free(const_cast<char *>(text)); }

}	 // namespace esp_brookesia::apps
