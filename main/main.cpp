/*
 * SPDX-FileCopyrightText: 2023-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include "boost/thread.hpp"
// #include "boost/thread/thread.hpp"
#include "bsp/esp-bsp.h"
#include "screen.h"
#include "esp_brookesia.hpp"
#include "ClockApp.hpp"
#include "Podometer.hpp"
#include "Settings.hpp"
#ifdef ESP_UTILS_LOG_TAG
	#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Main"
#include "./dark/stylesheet.hpp"
#include "esp_lib_utils.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <functional>

using namespace esp_brookesia;
using namespace esp_brookesia::gui;
using namespace esp_brookesia::systems::phone;

constexpr bool EXAMPLE_SHOW_MEM_INFO = false;

// Quiet boot log. The console is UART0 at 115200 baud and a log write
// busy-waits on the UART FIFO: ~10 ms per Brookesia line
// ("I (t) tag: [file:line](func): ..."), in whichever task logs, often with
// the LVGL lock held. true: warnings, errors and TIMING lines only while
// app_main runs, then back to CONFIG_LOG_DEFAULT_LEVEL. false: full boot log.
constexpr bool BOOT_QUIET_LOG = true;

// Scope guard: also restores the level when app_main exits early on an error.
struct BootLogQuiet {
	BootLogQuiet()
	{
		if constexpr (BOOT_QUIET_LOG) {
			esp_log_level_set("*", ESP_LOG_WARN);   // "*" clears per-tag levels: set it first
			esp_log_level_set("TIMING", ESP_LOG_INFO);
		}
	}
	~BootLogQuiet()
	{
		if constexpr (BOOT_QUIET_LOG) {
			esp_log_level_set("*", (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
		}
	}
};

// Boot work on a task pinned to a core.
//
// Peripheral drivers allocate their interrupt on the core that calls the
// init (spi_bus / i2c_new_master_bus with the default AUTO affinity). app_main
// runs on core 0, so without this the LCD DMA-done and I2C interrupts would
// fire on the radio core and wake the LVGL task on the other one. Core 0 keeps
// BT controller, NimBLE host, Wi-Fi/ESP-NOW and lwIP; core 1 keeps LVGL,
// display and touch.
//
// core_start() returns at once, so independent init steps overlap;
// core_join() waits for one. run_on_core() = start + join.
struct CoreJob {
	std::function<void()> fn;
	SemaphoreHandle_t     done = nullptr;
};

static void core_job_task(void *p)
{
	auto *job = static_cast<CoreJob *>(p);
	job->fn();
	xSemaphoreGive(job->done);
	vTaskDelete(nullptr);
}

// nullptr (and `fn` not run) if the task could not be created.
static CoreJob *core_start(BaseType_t core, const char *name, std::function<void()> fn)
{
	auto *job = new (std::nothrow) CoreJob{ std::move(fn) };
	ESP_UTILS_CHECK_NULL_RETURN(job, nullptr, "Create job '%s' failed", name);
	job->done = xSemaphoreCreateBinary();
	if (job->done != nullptr &&
	    xTaskCreatePinnedToCore(core_job_task, name, 8 * 1024, job, 5, nullptr, core) == pdPASS) {
		return job;
	}
	if (job->done != nullptr) {
		vSemaphoreDelete(job->done);
	}
	delete job;
	ESP_UTILS_LOGE("Create task '%s' failed", name);
	return nullptr;
}

static void core_join(CoreJob *job)
{
	if (job == nullptr) {
		return;
	}
	xSemaphoreTake(job->done, portMAX_DELAY);
	vSemaphoreDelete(job->done);
	delete job;
}

static void run_on_core(BaseType_t core, std::function<void()> fn)
{
	core_join(core_start(core, "core_init", std::move(fn)));
}

// Rollback (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE): a new image boots as
// PENDING_VERIFY and must confirm itself, else the bootloader returns to the
// previous one on the next reset. No-op otherwise (state not PENDING_VERIFY).
static void confirm_running_firmware()
{
	const esp_partition_t *running = esp_ota_get_running_partition();
	esp_ota_img_states_t state;
	if (running == nullptr || esp_ota_get_state_partition(running, &state) != ESP_OK ||
	    state != ESP_OTA_IMG_PENDING_VERIFY) {
		return;
	}
	const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
	if (err == ESP_OK) {
		ESP_LOGW("OTA", "New firmware %s in %s confirmed: rollback cancelled",
		         esp_brookesia::apps::Settings::getVersionText(), running->label);
	} else {
		ESP_LOGE("OTA", "Firmware confirmation failed (%s): next reset rolls back", esp_err_to_name(err));
	}
}

extern "C" void app_main(void) {
	
	
	ESP_LOGI("TIMING","t_app_main=%lld us", esp_timer_get_time());
	BootLogQuiet boot_log_quiet;   // see BOOT_QUIET_LOG


	ESP_UTILS_LOGI("Display ESP-Brookesia phone demo");

	esp_brookesia::apps::Podometer::releaseSleepPins();
	// Deep-sleep wake: the timezone of the previous boot, before the Podometer's
	// ULP path (no settings load) dates its steps with localtime_r().
	esp_brookesia::apps::Settings::restoreTimezone();

	// I2C bus (touch, PMU, IMU, RTC): interrupt on the UI core.
	run_on_core(1, []() { bsp_i2c_init(); });
	esp_brookesia::apps::Podometer::handleUlpWakeAndSleep();
	// Smart Shutdown timer wake from ClockApp's own deep sleep: power off or
	// back to sleep, no UI. Podometer's sleeps are handled just above.
	esp_brookesia::apps::ClockApp::handleSmartShutdownWake();
	{
		esp_pm_config_t pm_cfg = {
			.max_freq_mhz				= 240,
			.min_freq_mhz				= 40,
			.light_sleep_enable = false,
		};
		esp_err_t pm_err = esp_pm_configure(&pm_cfg);
		if (pm_err != ESP_OK) {
			ESP_UTILS_LOGW("DFS config failed (%s)", esp_err_to_name(pm_err));
		} else {
			ESP_UTILS_LOGI("DFS on: %d..%d MHz", pm_cfg.min_freq_mhz, pm_cfg.max_freq_mhz);
		}
	}

	esp_brookesia::apps::ClockApp::powerUpAfterUlpSleep();

	const lvgl_port_cfg_t port_cfg = {
		.task_priority		= 1,
		.task_stack			= 16 * 1024,
		.task_affinity		= 1,
		.task_max_sleep_ms 	= 5,
		.timer_period_ms	= 1,
	};
	// Two independent boot steps, started together:
	//  - core 1: display + touch (screen_start), so the LCD SPI (QSPI DMA-done)
	//    and touch interrupts are allocated there, next to the LVGL task.
	//    ~80 ms of fixed panel/touch reset delays. Driver and draw buffer
	//    height: defines at the top of components/Screen/screen.c.
	//  - core 0: settings load (Settings::ensureLoaded): flash copy in NVS, a
	//    few ms. It starts the SD card mount + settings sync on its own task
	//    ("settings_sd", TIMING t_sd), which nothing here waits for: a card
	//    that had lost power takes ~2 s to answer. Joined before the app list,
	//    the first thing that needs the settings.
	// Both after powerUpAfterUlpSleep(): the rails must be up first.
	lv_display_t *disp = nullptr;
	CoreJob *screen_job = core_start(1, "screen_init", [&]() { disp = screen_start(&port_cfg); });
	CoreJob *settings_job = core_start(0, "settings_load", []() {
		esp_brookesia::apps::Settings::ensureLoaded();
		ESP_LOGI("TIMING","t_settings=%lld us", esp_timer_get_time());
	});

	core_join(screen_job);
	ESP_UTILS_CHECK_NULL_EXIT(disp, "Start display failed");
	ESP_UTILS_LOGI("Screen driver: %s", screen_driver_name());

	ESP_LOGI("TIMING","t_display=%lld us", esp_timer_get_time());

	esp_brookesia::apps::Podometer::startBackgroundService();
	esp_brookesia::apps::ClockApp::setBacklight(false);

	LvLock::registerCallbacks(
			[](int timeout_ms) {
				if (timeout_ms < 0) {
					timeout_ms = 0;
				} else if (timeout_ms == 0) {
					timeout_ms = 1;
				}
				ESP_UTILS_CHECK_FALSE_RETURN(
						bsp_display_lock(timeout_ms), false, "Lock failed");

				return true;
			},
			[]() {
				bsp_display_unlock();

				return true;
			});

	Phone *phone = new (std::nothrow) Phone();
	ESP_UTILS_CHECK_NULL_EXIT(phone, "Create phone failed");

	if ((BSP_LCD_H_RES == 410) && (BSP_LCD_V_RES == 502)) {
		Stylesheet *stylesheet = new (std::nothrow) Stylesheet(STYLESHEET_410_502_DARK);
		ESP_UTILS_CHECK_NULL_EXIT(stylesheet, "Create stylesheet failed");

		ESP_UTILS_LOGI("Using stylesheet (%s)", stylesheet->core.name);
		ESP_UTILS_CHECK_FALSE_EXIT( phone->addStylesheet(stylesheet), "Add stylesheet failed");
		ESP_UTILS_CHECK_FALSE_EXIT( phone->activateStylesheet(stylesheet), "Activate stylesheet failed");
		delete stylesheet;
	}

	{
		LvLockGuard gui_guard;

		/* Begin the phone */
		ESP_UTILS_CHECK_FALSE_EXIT(phone->begin(), "Begin failed");
		
		ESP_LOGI("TIMING","t_phone=%lld us", esp_timer_get_time());

		// Was phone->initAppFromRegistry(), which creates every registered app.
		// Settings > Apps: an app in settings.apps.unloaded is neither created
		// nor installed (no icon, no init()). Clock and Settings always are.
		// Settings were loaded on core 0 during the display + phone bring-up
		// (flash copy; the SD card is still being handled in the background).
		// ensureLoaded() then returns at once; it loads here only if that task
		// could not be created.
		core_join(settings_job);
		esp_brookesia::apps::Settings::ensureLoaded();
		std::vector<systems::base::Manager::RegistryAppInfo> inited_apps;
		for (const auto &name : systems::base::App::Registry::listRegisteredNames()) {
			if (!esp_brookesia::apps::Settings::isAppLoadedOnBoot(name.c_str())) {
				ESP_UTILS_LOGI("App '%s' not loaded (Settings > Apps)", name.c_str());
				continue;
			}
			auto app = systems::base::App::Registry::get(name);
			if (app == nullptr) {
				ESP_UTILS_LOGE("App '%s': get instance failed", name.c_str());
				continue;
			}
			inited_apps.emplace_back(name, app);
		}
		ESP_UTILS_CHECK_FALSE_EXIT( phone->installAppFromRegistry(inited_apps), "Install app registry failed");
		ESP_LOGI("TIMING","t_apps=%lld us", esp_timer_get_time());

		{
			const char *AUTOSTART_APP_NAME = "Clock";
			if (esp_brookesia::apps::Podometer::wokeFromUlpBatch()) {
				AUTOSTART_APP_NAME = "Podometer";
			}
			int autostart_id = -1;
			for (auto &info : inited_apps) {
				auto &name = std::get<0>(info);
				auto &app  = std::get<1>(info);
				if (name == AUTOSTART_APP_NAME && app != nullptr) {
					autostart_id = app->getId();
					break;
				}
			}
			if (autostart_id >= systems::base::App::APP_ID_MIN) {
				systems::base::Context::AppEventData ev = {
					.id   = autostart_id,
					.type = systems::base::Context::AppEventType::START,
					.data = nullptr,
				};
				ESP_UTILS_LOGI("Auto-starting app '%s' (id=%d)", AUTOSTART_APP_NAME, autostart_id);
				if (!phone->sendAppEvent(&ev)) {
					ESP_LOGI("TIMING","Auto-start failed");
				}
			} else {
				ESP_LOGI("TIMING","Auto-start app '%s' not found in registry", AUTOSTART_APP_NAME);
			}
		}
	esp_brookesia::apps::ClockApp::setBacklight(true);
		/* Create a timer to update the clock */
		lv_timer_create(
				[](lv_timer_t *t) {
					time_t now;
					struct tm timeinfo;
					Phone *phone = (Phone *)t->user_data;

					ESP_UTILS_CHECK_NULL_EXIT(phone, "Invalid phone");

					time(&now);
					localtime_r(&now, &timeinfo);

					ESP_UTILS_CHECK_FALSE_EXIT(
							phone->getDisplay().getStatusBar()->setClock(
									timeinfo.tm_hour, timeinfo.tm_min),
							"Refresh status bar failed");
				},
				500, phone);
	}

	ESP_LOGI("TIMING","t_done=%lld us", esp_timer_get_time());

	// First boot after an OTA install (bootloader rollback on): display up,
	// apps installed = good enough, keep this firmware. Without this the next
	// reset or deep-sleep wake goes back to the previous one. Main task: its
	// stack is in internal RAM (otadata flash write). Outside the LVGL lock.
	confirm_running_firmware();

	if constexpr (EXAMPLE_SHOW_MEM_INFO) {
		esp_utils::thread_config_guard thread_config(
				{
						.name				= "mem_info",
						.core_id		= 1,       // UI-side helper: it only touches LVGL
						.stack_size = 4096,
						.stack_in_ext = true,  // PSRAM: no flash access, no sleep from this thread
				});
		boost::thread([=]() {
			char buffer[128]; /* Make sure buffer is enough for `sprintf` */
			size_t internal_free	= 0;
			size_t internal_total = 0;
			size_t external_free	= 0;
			size_t external_total = 0;

			while (1) {
				internal_free	 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
				internal_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
				external_free	 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
				external_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
				sprintf(
						buffer,
						"\t           Biggest /     Free /    Total\n"
						"\t  SRAM : [%8d / %8d / %8d]\n"
						"\t PSRAM : [%8d / %8d / %8d]",
						heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
						internal_free, internal_total,
						heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), external_free,
						external_total);
				ESP_UTILS_LOGI("heap: SRAM %u free / %u max block | PSRAM %u free / %u max block",
						(unsigned)internal_free, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
						(unsigned)external_free, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

				{
					LvLockGuard gui_guard;
					ESP_UTILS_CHECK_FALSE_EXIT(
							phone->getDisplay().getRecentsScreen()->setMemoryLabel(
									internal_free / 1024, internal_total / 1024,
									external_free / 1024, external_total / 1024),
							"Set memory label failed");
				}

				// Was boost::this_thread::sleep_for(5 s). Under IDF 5.5.2 that wait
				// returned without blocking: task_wdt caught this thread spinning
				// inside boost's wait loop (IDLE0 starved, LVGL lock hammered,
				// touch lag). Block in the kernel instead; this is a pthread so
				// vTaskDelay() is valid here.
				vTaskDelay(pdMS_TO_TICKS(5000));
			}
		}).detach();
	}
}
