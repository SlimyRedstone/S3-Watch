#include "UserButton.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace esp_brookesia::apps {

	static const char *TAG								= "UserButton";
	static constexpr uint32_t DEBOUNCE_MS = 20;	 // pin quiet this long = stable

	// AXP2101 power key: IRQ enable (INTEN2) and latched flags (INTSTS2, write 1
	// to clear)
	static constexpr uint8_t PMU_INTEN2		= 0x41;
	static constexpr uint8_t PMU_INTSTS2	= 0x49;
	static constexpr uint8_t PKEY_RELEASE = 1u << 0;	// positive edge
	static constexpr uint8_t PKEY_PRESS		= 1u << 1;	// negative edge
	static constexpr uint8_t PKEY_BOTH		= PKEY_PRESS | PKEY_RELEASE;

	using Button = UserButton::Button;
	using Event	 = UserButton::Event;

	struct ListenerSlot {
		UserButton::Listener cb;
		void *arg;
	};

	struct ButtonState {
		volatile bool pressed;
		volatile int64_t down_us;
		volatile uint32_t presses;
		const void *owner;
		UserButton::Callback cb;
		void *cb_arg;
		ListenerSlot listeners[UserButton::MAX_LISTENERS];
		// Sequence, s_mux held
		int seq_count;
		int64_t seq_first_us;
		int64_t seq_last_us;
		int64_t seq_up_us;	// released, end pending; 0 = none
		int64_t seq_reported_first_us;
		bool seq_ignore;		// cancelled or held: not reported
		bool hold_ok;				// the press down may still give a HOLD
	};

	static TaskHandle_t s_task			 = nullptr;
	static portMUX_TYPE s_mux				 = portMUX_INITIALIZER_UNLOCKED;
	static volatile bool s_suspended = false;	 // BOOT only
	static ButtonState s_buttons[UserButton::BUTTON_COUNT] = {};

	// Power key, button task only
	static i2c_master_dev_handle_t s_pmu = nullptr;
	static bool s_pmu_armed	 = false;	 // IRQ flags enabled, stale ones dropped
	static bool s_pmu_warned = false;
	static int64_t s_power_next_us = 0;

	struct Report {
		Button button;
		Event event;
		int presses;
		bool quick;
	};
	static constexpr int MAX_REPORTS = 8;

	static ButtonState &state(Button b) { return s_buttons[(int)b]; }

	static int64_t hold_us(Button b) {
		return (b == Button::POWER) ? UserButton::POWER_HOLD_US :
																	UserButton::HOLD_US;
	}

	static bool raw_pressed() { return gpio_get_level(UserButton::GPIO) == 0; }

	static void IRAM_ATTR edge_isr(void *) {
		BaseType_t woken = pdFALSE;
		vTaskNotifyGiveFromISR(s_task, &woken);
		portYIELD_FROM_ISR(woken);
	}

	static void arm() {
		gpio_set_intr_type(UserButton::GPIO, GPIO_INTR_ANYEDGE);
		gpio_isr_handler_add(
				UserButton::GPIO, edge_isr, nullptr);	 // enables the interrupt
	}

	static void reset_sequence(ButtonState &s) {
		s.seq_count	 = 0;
		s.seq_up_us	 = 0;
		s.seq_ignore = false;
		s.hold_ok		 = false;
	}

	static void sequence_press(ButtonState &s, int64_t now) {
		s.seq_up_us = 0;
		if (s.owner != nullptr) {
			reset_sequence(s);
			return;
		}
		if (!s.seq_ignore) {
			if (s.seq_count == 0) s.seq_first_us = now;
			s.seq_count++;
			s.seq_last_us = now;
		}
		s.hold_ok = !s.seq_ignore && s.seq_count == 1;
	}

	static void sequence_release(ButtonState &s, int64_t now) {
		s.hold_ok = false;
		if (s.seq_count > 0 || s.seq_ignore) s.seq_up_us = now;
	}

	// s_mux held
	static void apply_edge(
			Button b, bool down, int64_t now, Report *reports, int &n) {
		ButtonState &s = state(b);
		s.pressed			 = down;
		s.down_us			 = down ? now : 0;
		reports[n++]	 = { b, down ? Event::PRESS : Event::RELEASE, 0, false };
		if (down) {
			s.presses = s.presses + 1;
			sequence_press(s, now);
		} else {
			sequence_release(s, now);
		}
	}

	// Hold / sequence end, s_mux held
	static void check_timers(Button b, int64_t now, Report *reports, int &n) {
		ButtonState &s = state(b);
		if (s.pressed && s.hold_ok && now - s.down_us >= hold_us(b)) {
			s.hold_ok		 = false;
			s.seq_ignore = true;	// its release is no press
			reports[n++] = { b, Event::HOLD, 0, false };
		} else if (
				!s.pressed && s.seq_up_us != 0
				&& now - s.seq_up_us >= UserButton::SEQ_GAP_US) {
			const int count = s.seq_ignore ? 0 : s.seq_count;
			const bool quick
					= (s.seq_last_us - s.seq_first_us) <= UserButton::SEQ_WINDOW_US;
			reset_sequence(s);
			if (count > 0) {
				s.seq_reported_first_us = s.seq_first_us;
				reports[n++]						= { b, Event::SEQUENCE, count, quick };
			}
		}
	}

	// Next hold / sequence end, s_mux held. INT64_MAX: none.
	static int64_t next_due(Button b) {
		const ButtonState &s = state(b);
		if (s.pressed && s.hold_ok) return s.down_us + hold_us(b);
		if (!s.pressed && s.seq_up_us != 0)
			return s.seq_up_us + UserButton::SEQ_GAP_US;
		return INT64_MAX;
	}

	static TickType_t ticks_until(int64_t due, int64_t now) {
		if (due == INT64_MAX) return portMAX_DELAY;
		if (due <= now) return 0;
		return pdMS_TO_TICKS((uint32_t)((due - now + 999) / 1000)) + 1;
	}

	// Power key flags latched since the last poll (PKEY_PRESS / PKEY_RELEASE). 0:
	// none, or PMU not reachable.
	static uint8_t power_poll() {
		if (s_pmu == nullptr) {
			i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
			if (bus == nullptr) return 0;
			i2c_device_config_t cfg = {};
			cfg.dev_addr_length			= I2C_ADDR_BIT_LEN_7;
			cfg.device_address			= UserButton::PMU_I2C_ADDR;
			cfg.scl_speed_hz				= 400000;
			if (i2c_master_bus_add_device(bus, &cfg, &s_pmu) != ESP_OK) {
				s_pmu = nullptr;
				return 0;
			}
		}
		uint8_t reg = PMU_INTEN2;
		uint8_t val = 0;
		if (!s_pmu_armed) {
			// Flags latched before (the press that powered the watch on) are dropped
			if (i2c_master_transmit_receive(s_pmu, &reg, 1, &val, 1, 50) != ESP_OK) {
				if (!s_pmu_warned) ESP_LOGW(TAG, "Power key: PMU not reachable");
				s_pmu_warned = true;
				return 0;
			}
			if ((val & PKEY_BOTH) != PKEY_BOTH) {
				const uint8_t en[2] = { PMU_INTEN2, (uint8_t)(val | PKEY_BOTH) };
				if (i2c_master_transmit(s_pmu, en, sizeof(en), 50) != ESP_OK) return 0;
			}
			const uint8_t clr[2] = { PMU_INTSTS2, PKEY_BOTH };
			if (i2c_master_transmit(s_pmu, clr, sizeof(clr), 50) != ESP_OK) return 0;
			s_pmu_armed = true;
			return 0;
		}
		reg = PMU_INTSTS2;
		if (i2c_master_transmit_receive(s_pmu, &reg, 1, &val, 1, 50) != ESP_OK)
			return 0;
		const uint8_t bits = val & PKEY_BOTH;
		if (bits != 0) {
			const uint8_t clr[2] = { PMU_INTSTS2, bits };
			i2c_master_transmit(s_pmu, clr, sizeof(clr), 50);
		}
		return bits;
	}

	// Both flags in one poll: down before = release then a new press, up before =
	// a tap. s_mux held.
	static void power_edges(uint8_t bits, int64_t now, Report *reports, int &n) {
		const bool was_down = state(Button::POWER).pressed;
		if (bits == PKEY_BOTH) {
			apply_edge(Button::POWER, !was_down, now, reports, n);
			apply_edge(Button::POWER, was_down, now, reports, n);
		} else if ((bits & PKEY_PRESS) && !was_down) {
			apply_edge(Button::POWER, true, now, reports, n);
		} else if ((bits & PKEY_RELEASE) && was_down) {
			apply_edge(Button::POWER, false, now, reports, n);
		}
	}

	static void button_task(void *) {
		for (;;) {
			int64_t now = esp_timer_get_time();
			taskENTER_CRITICAL(&s_mux);
			int64_t due = next_due(Button::POWER);
			if (!s_suspended) due = std::min(due, next_due(Button::BOOT));
			taskEXIT_CRITICAL(&s_mux);
			due = std::min(due, s_power_next_us);

			const bool notified = ulTaskNotifyTake(pdTRUE, ticks_until(due, now)) > 0;
			if (notified) {
				do {
					vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
				} while (ulTaskNotifyTake(pdTRUE, 0) > 0);
			}

			uint8_t power_bits = 0;
			if (esp_timer_get_time() >= s_power_next_us) {
				power_bits = power_poll();
				s_power_next_us
						= esp_timer_get_time() + (int64_t)UserButton::POWER_POLL_MS * 1000;
			}

			const bool down = raw_pressed();
			now							= esp_timer_get_time();
			Report reports[MAX_REPORTS];
			int n = 0;
			UserButton::Callback cbs[UserButton::BUTTON_COUNT];
			void *cb_args[UserButton::BUTTON_COUNT];
			ListenerSlot listeners[UserButton::BUTTON_COUNT]
														[UserButton::MAX_LISTENERS];
			taskENTER_CRITICAL(&s_mux);
			if (!s_suspended) {
				if (notified && down != state(Button::BOOT).pressed)
					apply_edge(Button::BOOT, down, now, reports, n);
				check_timers(Button::BOOT, now, reports, n);
			}
			if (power_bits != 0) power_edges(power_bits, now, reports, n);
			check_timers(Button::POWER, now, reports, n);
			for (int b = 0; b < UserButton::BUTTON_COUNT; b++) {
				cbs[b]		 = s_buttons[b].cb;
				cb_args[b] = s_buttons[b].cb_arg;
				memcpy(listeners[b], s_buttons[b].listeners, sizeof(listeners[b]));
			}
			taskEXIT_CRITICAL(&s_mux);

			for (int r = 0; r < n; r++) {
				const Report &rep = reports[r];
				const int b				= (int)rep.button;
				const bool edge
						= rep.event == Event::PRESS || rep.event == Event::RELEASE;
				if (edge && cbs[b] != nullptr) cbs[b](rep.event, cb_args[b]);
				for (const ListenerSlot &l : listeners[b]) {
					if (l.cb != nullptr) l.cb(rep.event, rep.presses, rep.quick, l.arg);
				}
			}
		}
	}

	bool UserButton::begin() {
		if (s_task != nullptr) return true;

		gpio_config_t io = {};
		io.pin_bit_mask	 = 1ULL << GPIO;
		io.mode					 = GPIO_MODE_INPUT;
		io.pull_up_en		 = GPIO_PULLUP_ENABLE;
		io.intr_type		 = GPIO_INTR_DISABLE;
		if (gpio_config(&io) != ESP_OK) return false;

		const esp_err_t err = gpio_install_isr_service(0);
		if (err != ESP_OK
				&& err != ESP_ERR_INVALID_STATE) {	// INVALID_STATE: already installed
			ESP_LOGE(TAG, "GPIO ISR service: %s", esp_err_to_name(err));
			return false;
		}
		ButtonState &boot = state(Button::BOOT);
		boot.pressed = raw_pressed();	 // a press held at boot is no PRESS, no HOLD
		boot.down_us = boot.pressed ? esp_timer_get_time() : 0;
		// Stack in internal RAM: the I2C buffers of the power key live on it
		if (xTaskCreatePinnedToCore(
						button_task, "user_btn", 4 * 1024, nullptr, 5, &s_task, 0)
				!= pdPASS) {
			s_task = nullptr;
			ESP_LOGE(TAG, "Task creation failed");
			return false;
		}
		arm();
		return true;
	}

	bool UserButton::isPressed(Button button) {
		if (button == Button::BOOT && (s_suspended || s_task == nullptr))
			return raw_pressed();
		return state(button).pressed;
	}

	int64_t UserButton::pressedSinceUs(Button button) {
		taskENTER_CRITICAL(&s_mux);	 // 64-bit read
		const int64_t t = state(button).down_us;
		taskEXIT_CRITICAL(&s_mux);
		return t;
	}

	uint32_t UserButton::pressCount(Button button) {
		return state(button).presses;
	}

	int64_t UserButton::sequenceStartUs(Button button) {
		taskENTER_CRITICAL(&s_mux);	 // 64-bit read
		const int64_t t = state(button).seq_reported_first_us;
		taskEXIT_CRITICAL(&s_mux);
		return t;
	}

	void UserButton::claim(
			const void *owner, Callback cb, void *arg, Button button) {
		ButtonState &s = state(button);
		taskENTER_CRITICAL(&s_mux);
		s.owner	 = owner;
		s.cb		 = cb;
		s.cb_arg = arg;
		reset_sequence(s);
		taskEXIT_CRITICAL(&s_mux);
	}

	void UserButton::release(const void *owner, Button button) {
		ButtonState &s = state(button);
		taskENTER_CRITICAL(&s_mux);
		if (s.owner == owner) {
			s.owner	 = nullptr;
			s.cb		 = nullptr;
			s.cb_arg = nullptr;
		}
		taskEXIT_CRITICAL(&s_mux);
	}

	bool UserButton::isClaimed(Button button) {
		return state(button).owner != nullptr;
	}

	bool UserButton::isOwner(const void *owner, Button button) {
		return owner != nullptr && state(button).owner == owner;
	}

	bool UserButton::listen(Listener cb, void *arg, Button button) {
		bool added = false;
		taskENTER_CRITICAL(&s_mux);
		for (ListenerSlot &l : state(button).listeners) {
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

	void UserButton::unlisten(Listener cb, void *arg, Button button) {
		taskENTER_CRITICAL(&s_mux);
		for (ListenerSlot &l : state(button).listeners) {
			if (l.cb == cb && l.arg == arg) l = {};
		}
		taskEXIT_CRITICAL(&s_mux);
	}

	void UserButton::cancelSequence(Button button) {
		ButtonState &s = state(button);
		taskENTER_CRITICAL(&s_mux);
		if (s.pressed
				|| s.seq_up_us != 0) {	// else no sequence: the next one must count
			s.seq_ignore = true;
			s.hold_ok		 = false;
		}
		taskEXIT_CRITICAL(&s_mux);
	}

	void UserButton::suspend() {
		s_suspended = true;
		if (s_task != nullptr)
			gpio_isr_handler_remove(GPIO);	// also disables the interrupt
	}

	void UserButton::resume() {
		if (s_task == nullptr) {
			s_suspended = false;
			return;
		}
		gpio_wakeup_disable(GPIO);	// light sleep left a LOW_LEVEL type on the pin
		const bool down		= raw_pressed();
		const int64_t now = esp_timer_get_time();
		ButtonState &boot = state(Button::BOOT);
		taskENTER_CRITICAL(&s_mux);
		boot.pressed = down;	// a held wake press is no PRESS event
		boot.down_us = down ? now : 0;
		reset_sequence(boot);
		boot.hold_ok = down && boot.owner == nullptr;
		s_suspended	 = false;
		taskEXIT_CRITICAL(&s_mux);
		arm();
		xTaskNotifyGive(s_task);	// wait for the hold deadline
	}

}	 // namespace esp_brookesia::apps
