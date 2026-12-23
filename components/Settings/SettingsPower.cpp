/*
 * Settings: power. AXP2101 PMU, panel backlight, idle ladder, wake-ups,
 * user button click, power key, ULP-sleep rails, Smart Shutdown.
 *
 * Idle ladder (lv_disp_get_inactive_time):
 *   home app in front, AOD_IDLE_MS -> panel off; touch / click: on
 *   light_sleep_delay_s            -> light sleep (touch INT, user button if enabled). BLE, Wi-Fi
 *                                     or an awake hold: CPU kept up, input polled (stand-in)
 *   deep_sleep_delay_s             -> deep sleep: deep sleep handler (Podometer), else PMU power-off,
 *                                     or ESP deep sleep with GPIO0 wake (user_button_wake_up)
 * Wake-up (light sleep, boot by power key / button): home app shown WAKE_SHOW_US,
 * then deep sleep without touch / button press.
 * Wake sources: light sleep GPIO0 + touch INT (GPIO38), deep sleep GPIO0 only
 * (GPIO38 is not RTC-capable on the S3).
 */
#include "Settings.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include "bsp/esp-bsp.h"
#include "screen.h"
#include "UserButton.hpp"
#include "Ble.hpp"
#include "Wifi.hpp"
#include "esp_attr.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_rtc_time.h"
#include "driver/rtc_io.h"
#include "esp32s3/rom/rtc.h"    // RTC_DISABLE_ROM_LOG
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Power"
#include "esp_lib_utils.h"

#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"

static XPowersPMU              s_pmu;
static i2c_master_dev_handle_t s_pmu_dev   = nullptr;
static bool                    s_pmu_begun = false;   // begin() done: early boot, ULP wake path
static bool                    s_pmu_ready = false;   // configured by Settings::init()

static int pmu_reg_read(uint8_t /*addr*/, uint8_t reg, uint8_t *data, uint8_t len)
{
    if (s_pmu_dev == nullptr) return -1;
    return i2c_master_transmit_receive(s_pmu_dev, &reg, 1, data, len, 100) == ESP_OK ? 0 : -1;
}

static int pmu_reg_write(uint8_t /*addr*/, uint8_t reg, uint8_t *data, uint8_t len)
{
    if (s_pmu_dev == nullptr) return -1;
    uint8_t pkt[1 + 32];
    if (len > sizeof(pkt) - 1) return -1;
    pkt[0] = reg;
    if (len > 0 && data != nullptr) memcpy(&pkt[1], data, len);
    return i2c_master_transmit(s_pmu_dev, pkt, len + 1, 100) == ESP_OK ? 0 : -1;
}

static bool pmu_begin()
{
    if (s_pmu_begun) return true;
    if (s_pmu_dev == nullptr) {
        i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
        if (bus == nullptr) return false;
        i2c_device_config_t i2c_cfg = {};
        i2c_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        i2c_cfg.device_address  = esp_brookesia::apps::Settings::PMU_I2C_ADDR;
        i2c_cfg.scl_speed_hz    = 400000;
        if (i2c_master_bus_add_device(bus, &i2c_cfg, &s_pmu_dev) != ESP_OK) {
            s_pmu_dev = nullptr;
            return false;
        }
    }
    s_pmu_begun = s_pmu.begin(AXP2101_SLAVE_ADDRESS, pmu_reg_read, pmu_reg_write);
    return s_pmu_begun;
}

namespace esp_brookesia::apps {

enum class PowerState : uint8_t { ACTIVE, DIMMED, LIGHT_SLEEP };

static volatile PowerState s_state = PowerState::ACTIVE;
static systems::base::App *s_home = nullptr;
static volatile int s_screen_hold = 0;                 // percent, 0 = none
static std::atomic<int> s_awake_holds{0};
static Settings::SleepHook s_sleep_hooks[4] = {};
static Settings::DeepSleepHandler s_deep_sleep_handler = nullptr;
static std::atomic<int> s_battery_pct{-1};

// LVGL task (poll timer); the flags are read by the sleep monitor
static lv_timer_t *s_poll = nullptr;
static int64_t s_wake_until_us = 0;
static volatile bool s_wake_window = false;
static bool s_boot_window = false;                     // boot by a wake-up: window once the home app is in front
static uint32_t s_btn_presses = 0;
static lv_indev_t *s_touch = nullptr;
static bool s_touch_down = false;
static std::atomic<int> s_clicks{0};                   // button task -> poll
static int64_t s_pkey_done_us = 0;                     // power key press already acted on

static TaskHandle_t s_sleep_task = nullptr;
static volatile bool s_stop = false;

static constexpr uint32_t POLL_MS = 50;

// An app's wake-lock, the screen hold, Wi-Fi in use, a firmware check / download / install, a time sync,
// charging with "no sleep on charge".
static bool sleep_locked()
{
    if (Settings::sleep_locked || s_screen_hold > 0 || Wifi::inUse() || Settings::isFirmwareBusy() ||
        Settings::isTimeSyncBusy()) {
        return true;
    }
    return Settings::cfg.display.disable_sleep_on_charge && Settings::isCharging();
}

static void screen_dim()
{
    ESP_UTILS_LOGI("AOD: panel off");
    s_state = PowerState::DIMMED;
    Settings::setBacklight(false);
}

// Panel on, idle counter restarted. LVGL task.
static void screen_wake()
{
    lv_disp_trig_activity(NULL);
    if (s_state != PowerState::DIMMED) return;
    ESP_UTILS_LOGI("AOD: panel on");
    s_state = PowerState::ACTIVE;
    Settings::setBacklight(true);
}

static bool touch_down()
{
    return s_touch != nullptr && lv_indev_get_state(s_touch) == LV_INDEV_STATE_PRESSED;
}

static void start_wake_window()
{
    ESP_UTILS_LOGI("Wake: home app shown %d s, then deep sleep without input", (int)(Settings::WAKE_SHOW_US / 1000000));
    s_wake_until_us = esp_timer_get_time() + Settings::WAKE_SHOW_US;
    s_wake_window   = true;
    lv_disp_trig_activity(NULL);
}

// ---------------------------------------------------------------------------
// PMU
// ---------------------------------------------------------------------------
bool Settings::pmuOpen()
{
    if (s_pmu_ready) return true;
    if (!pmu_begin()) return false;
    s_pmu.enableBattVoltageMeasure();
    s_pmu.enableSystemVoltageMeasure();
    s_pmu.enableVbusVoltageMeasure();                  // Battery > "USB voltage"
    s_pmu.setPowerKeyPressOnTime(XPOWERS_POWERON_128MS);
    s_pmu.setPowerKeyPressOffTime(XPOWERS_POWEROFF_4S);
    s_pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_400MA);
    // Power key IRQ flags: owned by UserButton (Button::POWER), not cleared here.
    s_pmu_ready = true;
    return true;
}

bool Settings::isCharging()
{
    if (!s_pmu_ready) return false;
    return s_pmu.isVbusIn();
}

// Register reads only, the I2C master driver locks the bus: any task.
bool Settings::readBatteryInfo(BatteryInfo &out)
{
    out = {};
    out.soc = -1;
    if (!s_pmu_ready) return false;
    out.pmu          = true;
    out.battery      = s_pmu.isBatteryConnect();
    out.vbus         = s_pmu.isVbusIn();
    out.charge_state = (uint8_t)s_pmu.getChargerStatus();
    if (out.battery) {
        const int pct = s_pmu.getBatteryPercent();     // -1 on a read error
        out.soc     = (pct < 0) ? -1 : std::min(pct, 100);
        out.vbat_mv = s_pmu.getBattVoltage();
    }
    out.vbus_mv = out.vbus ? s_pmu.getVbusVoltage() : 0;
    return true;
}

bool Settings::statusBattery(int &pct, bool &charging, bool &battery)
{
    if (!s_pmu_ready) return false;
    pct      = (int)s_pmu.getBatteryPercent();
    charging = s_pmu.isCharging();
    battery  = s_pmu.isBatteryConnect();
    s_battery_pct = (battery && pct >= 0) ? std::min(pct, 100) : -1;
    return true;
}

int Settings::batteryPercent()
{
    return s_battery_pct.load();
}

bool Settings::capCpuFrequency(int max_mhz)
{
    static int s_boot_max_mhz = 0;
    esp_pm_config_t pm = {};
    if (esp_pm_get_configuration(&pm) != ESP_OK) return false;
    if (s_boot_max_mhz == 0) s_boot_max_mhz = pm.max_freq_mhz;
    const int want = (max_mhz > 0) ? max_mhz : s_boot_max_mhz;
    if (pm.max_freq_mhz == want) return true;
    pm.max_freq_mhz = want;
    const esp_err_t err = esp_pm_configure(&pm);
    if (err != ESP_OK) {
        ESP_UTILS_LOGW("CPU max %d MHz refused (%s)", want, esp_err_to_name(err));
        return false;
    }
    ESP_UTILS_LOGI("CPU max %d MHz", want);
    return true;
}

// ---------------------------------------------------------------------------
// Panel
// ---------------------------------------------------------------------------
void Settings::setBacklight(bool on)
{
    // Before screen_start() there is no lock (lvgl_port_lock() would assert) and screen_*() no-op.
    const bool lvgl_up = (lv_display_get_default() != nullptr);
    const bool locked = lvgl_up && bsp_display_lock(1000);
    if (lvgl_up && !locked) ESP_UTILS_LOGW("Backlight: LVGL lock timeout, proceeding unlocked");
    const int hold = s_screen_hold;
    if (on) {
        screen_set_brightness(hold > 0 ? hold : cfg.display.brightness);
    } else if (hold == 0) {
        screen_backlight_off();
    }
    if (locked) bsp_display_unlock();
}

void Settings::displayEnterSleep()
{
    const bool lvgl_up = (lv_display_get_default() != nullptr);
    const bool locked = lvgl_up && bsp_display_lock(1000);
    if (lvgl_up && !locked) ESP_UTILS_LOGW("Panel sleep: LVGL lock timeout, proceeding unlocked");
    screen_enter_sleep();
    if (locked) bsp_display_unlock();
}

void Settings::holdScreen(int percent)
{
    percent = std::clamp(percent, 0, 100);
    if (percent == s_screen_hold) return;
    s_screen_hold = percent;
    const bool locked = bsp_display_lock(1000);
    lv_disp_trig_activity(NULL);                       // the held time is no idle time
    if (percent > 0 && s_state == PowerState::DIMMED) s_state = PowerState::ACTIVE;
    if (locked) bsp_display_unlock();
    setBacklight(true);
}

void Settings::holdAwake()
{
    s_awake_holds++;
}

void Settings::releaseAwake()
{
    if (s_awake_holds.fetch_sub(1) <= 0) s_awake_holds = 0;
}

bool Settings::addSleepHook(SleepHook hook)
{
    for (SleepHook &h : s_sleep_hooks) {
        if (h == nullptr || h == hook) {
            h = hook;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Home app
// ---------------------------------------------------------------------------
void Settings::setHomeApp(systems::base::App *app)
{
    s_home = app;
}

bool Settings::isHomeInFront()
{
    auto *ctx = (s_home != nullptr) ? s_home->getSystemContext() : nullptr;
    return ctx != nullptr && ctx->getManager().getActiveApp() == s_home;
}

bool Settings::showHomeApp()
{
    auto *ctx = (s_home != nullptr) ? s_home->getSystemContext() : nullptr;
    if (ctx == nullptr || s_home->getId() < systems::base::App::APP_ID_MIN) return false;
    systems::base::Context::AppEventData ev = {
        .id   = s_home->getId(),
        .type = systems::base::Context::AppEventType::START,
        .data = nullptr,
    };
    if (!ctx->sendAppEvent(&ev)) {
        ESP_UTILS_LOGW("Home app: start event failed");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ULP-sleep rails. Snapshot in RTC memory: survives deep sleep, zeroed by a
// power cycle (the PMU is back to its defaults then).
// ---------------------------------------------------------------------------
RTC_DATA_ATTR static uint32_t s_rail_snapshot = 0;
static constexpr uint32_t RAIL_SNAP_VALID = 1u << 31;

void Settings::powerUpAfterUlpSleep()
{
    if (!(s_rail_snapshot & RAIL_SNAP_VALID)) return;
    if (!pmu_begin()) {
        ESP_UTILS_LOGE("PMU unreachable, cannot restore rails after sleep");
        return;
    }
    const uint32_t s = s_rail_snapshot;
    if (s & RAIL_DC2)     s_pmu.enableDC2();
    if (s & RAIL_DC3)     s_pmu.enableDC3();
    if (s & RAIL_DC4)     s_pmu.enableDC4();
    if (s & RAIL_DC5)     s_pmu.enableDC5();
    if (s & RAIL_ALDO1)   s_pmu.enableALDO1();
    if (s & RAIL_ALDO2)   s_pmu.enableALDO2();
    if (s & RAIL_ALDO3)   s_pmu.enableALDO3();
    if (s & RAIL_ALDO4)   s_pmu.enableALDO4();
    if (s & RAIL_BLDO1)   s_pmu.enableBLDO1();
    if (s & RAIL_BLDO2)   s_pmu.enableBLDO2();
    if (s & RAIL_CPUSLDO) s_pmu.enableCPUSLDO();
    if (s & RAIL_DLDO1)   s_pmu.enableDLDO1();
    if (s & RAIL_DLDO2)   s_pmu.enableDLDO2();
    s_pmu.enableBattVoltageMeasure();
    s_pmu.enableSystemVoltageMeasure();
    s_rail_snapshot = 0;
    vTaskDelay(pdMS_TO_TICKS(20));                     // rails up before the panel is talked to
    ESP_UTILS_LOGI("Rails restored after ULP sleep (0x%03X)", (unsigned)(s & 0x3FF));
}

void Settings::powerDownForUlpSleep(uint32_t drop_mask)
{
    displayEnterSleep();                               // DISPOFF + SLPIN: brightness 0 still drives the matrix
#ifdef BSP_POWER_AMP_IO
    gpio_set_direction(BSP_POWER_AMP_IO, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_POWER_AMP_IO, 0);
#endif
    if (drop_mask == RAIL_NONE) {
        s_rail_snapshot = 0;
        ESP_UTILS_LOGI("Sleep with all rails up (drop_mask=0)");
        return;
    }
    if (!s_pmu_begun) {
        ESP_UTILS_LOGW("PMU not up, cannot drop rails for sleep");
        s_rail_snapshot = 0;
        return;
    }
    uint32_t snap = RAIL_SNAP_VALID;
    if (s_pmu.isEnableDC2())     snap |= RAIL_DC2;
    if (s_pmu.isEnableDC3())     snap |= RAIL_DC3;
    if (s_pmu.isEnableDC4())     snap |= RAIL_DC4;
    if (s_pmu.isEnableDC5())     snap |= RAIL_DC5;
    if (s_pmu.isEnableALDO1())   snap |= RAIL_ALDO1;
    if (s_pmu.isEnableALDO2())   snap |= RAIL_ALDO2;
    if (s_pmu.isEnableALDO3())   snap |= RAIL_ALDO3;
    if (s_pmu.isEnableALDO4())   snap |= RAIL_ALDO4;
    if (s_pmu.isEnableBLDO1())   snap |= RAIL_BLDO1;
    if (s_pmu.isEnableBLDO2())   snap |= RAIL_BLDO2;
    if (s_pmu.isEnableCPUSLDO()) snap |= RAIL_CPUSLDO;
    if (s_pmu.isEnableDLDO1())   snap |= RAIL_DLDO1;
    if (s_pmu.isEnableDLDO2())   snap |= RAIL_DLDO2;
    s_rail_snapshot = snap;

    if (drop_mask & RAIL_DC2)     s_pmu.disableDC2();
    if (drop_mask & RAIL_DC3)     s_pmu.disableDC3();
    if (drop_mask & RAIL_DC4)     s_pmu.disableDC4();
    if (drop_mask & RAIL_DC5)     s_pmu.disableDC5();
    if (drop_mask & RAIL_ALDO1)   s_pmu.disableALDO1();
    if (drop_mask & RAIL_ALDO2)   s_pmu.disableALDO2();
    if (drop_mask & RAIL_ALDO3)   s_pmu.disableALDO3();
    if (drop_mask & RAIL_ALDO4)   s_pmu.disableALDO4();
    if (drop_mask & RAIL_BLDO1)   s_pmu.disableBLDO1();
    if (drop_mask & RAIL_BLDO2)   s_pmu.disableBLDO2();
    if (drop_mask & RAIL_CPUSLDO) s_pmu.disableCPUSLDO();
    if (drop_mask & RAIL_DLDO1)   s_pmu.disableDLDO1();
    if (drop_mask & RAIL_DLDO2)   s_pmu.disableDLDO2();
    // No gpio_hold_en() on the I2C pads: a held pad stops the ULP bit-banging.
    ESP_UTILS_LOGI("Rails down for ULP sleep (drop=0x%04X, was=0x%04X)",
                   (unsigned)drop_mask, (unsigned)(snap & 0x1FFF));
}

// ---------------------------------------------------------------------------
// Deep sleep / power off
// ---------------------------------------------------------------------------
void Settings::setDeepSleepHandler(DeepSleepHandler handler)
{
    s_deep_sleep_handler = handler;
}

// Returns false when the power is still on 2 s later.
static bool pmu_power_off()
{
    if (!pmu_begin()) {
        ESP_UTILS_LOGE("PMU unreachable, cannot power off");
        return false;
    }
    s_pmu.setPowerKeyPressOnTime(XPOWERS_POWERON_128MS);
    s_pmu.setPowerKeyPressOffTime(XPOWERS_POWEROFF_4S);
    s_pmu.clearIrqStatus();
    s_pmu.shutdown();
    vTaskDelay(pdMS_TO_TICKS(2000));
    ESP_UTILS_LOGE("PMU shutdown did not cut the power");
    return false;
}

// ESP32-S3 deep sleep, GPIO0 (ext1) wake + Smart Shutdown timer. Does not return.
static void deep_sleep_on_button()
{
    const gpio_num_t btn = UserButton::GPIO;
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    rtc_gpio_deinit(btn);
    rtc_gpio_init(btn);
    rtc_gpio_set_direction(btn, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_set_direction_in_sleep(btn, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pulldown_dis(btn);
    rtc_gpio_pullup_en(btn);
    rtc_gpio_hold_en(btn);
    esp_sleep_enable_ext1_wakeup(1ULL << btn, ESP_EXT1_WAKEUP_ANY_LOW);
    Settings::smartShutdownArm(Settings::SLEEPER_BUTTON);
    Settings::romLogBeforeDeepSleep(Settings::SLEEPER_BUTTON);
    gpio_deep_sleep_hold_en();
    esp_deep_sleep_start();
}

static void smart_shutdown_begin(uint32_t idle_ms);

// Any task. Does not return.
static void enter_deep_sleep()
{
    ESP_UTILS_LOGI("Enter DEEP SLEEP");
    const bool locked = bsp_display_lock(1000);
    for (Settings::SleepHook hook : s_sleep_hooks) {
        if (hook != nullptr) hook();
    }
    if (locked) bsp_display_unlock();

    UserButton::suspend();                             // GPIO0 goes to the RTC wake-up logic
    Settings::setBacklight(false);
    Settings::batteryCommit();                         // deep sleep / power off is a reboot
    // Smart Shutdown counts from the last activity: the deep-sleep delay ago from light sleep, now otherwise.
    smart_shutdown_begin(s_state == PowerState::LIGHT_SLEEP
                             ? (uint32_t)Settings::cfg.display.deep_sleep_delay_s * 1000U
                             : 0U);

    if (s_deep_sleep_handler != nullptr) {             // keeps the RTC domain up (Podometer ULP)
        s_deep_sleep_handler();
        ESP_UTILS_LOGW("Deep-sleep handler returned, falling back to PMU off");
    }
    // PMU power-off cuts the ESP32-S3 rail too: only the power key wakes it, so not with user_button_wake_up.
    if (s_pmu_begun && !Settings::cfg.display.user_button_wake_up) {
        ESP_UTILS_LOGI("PMU shutdown -> power key will reboot the watch");
        pmu_power_off();
    }
    ESP_UTILS_LOGI("ESP deep sleep -> user button (GPIO0) will reboot the watch");
    deep_sleep_on_button();
}

// ---------------------------------------------------------------------------
// Smart Shutdown. RTC memory: survives deep sleep, reset on any other boot.
// Times: esp_rtc_get_time_us(), keeps counting in deep sleep (esp_timer does not).
// ---------------------------------------------------------------------------
RTC_DATA_ATTR static uint64_t s_ss_deadline_us = 0;   // 0 = off
RTC_DATA_ATTR static uint8_t  s_ss_sleeper     = Settings::SLEEPER_NONE;
static constexpr uint64_t SS_SLACK_US = 60ULL * 1000 * 1000;     // RTC drift: up to 1 min early is due
static constexpr uint64_t SS_RETRY_US = 3600ULL * 1000 * 1000;   // due on USB / PMU unreachable

static void smart_shutdown_begin(uint32_t idle_ms)
{
    const int h = Settings::cfg.display.smart_shutdown_h;
    if (h <= 0) {
        s_ss_deadline_us = 0;
        return;
    }
    const uint64_t limit_us = (uint64_t)h * 3600ULL * 1000000ULL;
    const uint64_t idle_us = std::min<uint64_t>((uint64_t)idle_ms * 1000ULL, limit_us);
    s_ss_deadline_us = esp_rtc_get_time_us() + (limit_us - idle_us);
    ESP_UTILS_LOGI("Smart Shutdown: power off in %llu min without use",
                   (unsigned long long)((limit_us - idle_us) / 60000000ULL));
}

void Settings::smartShutdownArm(Sleeper who)
{
    s_ss_sleeper = (uint8_t)who;
    if (s_ss_deadline_us == 0) return;
    const uint64_t now = esp_rtc_get_time_us();
    const uint64_t wait_us = (s_ss_deadline_us > now + SS_SLACK_US) ? (s_ss_deadline_us - now) : SS_RETRY_US;
    esp_sleep_enable_timer_wakeup(wait_us);
    ESP_UTILS_LOGI("Smart Shutdown: timer wake in %llu min", (unsigned long long)(wait_us / 60000000ULL));
}

bool Settings::wokeFromSmartShutdownTimer(Sleeper who)
{
    return esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER && s_ss_deadline_us != 0 &&
           s_ss_sleeper == (uint8_t)who;
}

void Settings::smartShutdownIfDue()
{
    if (s_ss_deadline_us == 0) return;
    if (esp_rtc_get_time_us() + SS_SLACK_US < s_ss_deadline_us) return;
    if (!pmu_begin()) {
        ESP_UTILS_LOGE("Smart Shutdown: PMU unreachable, retry in 1 h");
        return;
    }
    if (s_pmu.isVbusIn()) {
        ESP_UTILS_LOGI("Smart Shutdown: on USB power, retry in 1 h");
        return;
    }
    ESP_UTILS_LOGW("Smart Shutdown: no use since the deadline -> PMU power off");
    pmu_power_off();
}

bool Settings::handleSmartShutdownWake()
{
    // Button held at the timer wake = the user wants the UI.
    if (!wokeFromSmartShutdownTimer(SLEEPER_BUTTON) || gpio_get_level(UserButton::GPIO) == 0) {
        s_ss_deadline_us = 0;                          // boot to the UI = activity
        return false;
    }
    smartShutdownIfDue();
    deep_sleep_on_button();                            // not due / on USB: timer re-armed
    return true;
}

// ---------------------------------------------------------------------------
// ROM boot log (Developer > "Enable ROM logging on boot")
// ---------------------------------------------------------------------------
RTC_DATA_ATTR static bool s_rom_log_quiet = false;    // sleep-loop wakes do not load the config

// Undoes esp_deep_sleep_disable_rom_logging() (no IDF call for it): XTAL value kept in both halves.
static void rom_log_enable()
{
    REG_CLR_BIT(RTC_CNTL_STORE4_REG, RTC_DISABLE_ROM_LOG);
}

void Settings::applyRomLogging()
{
    s_rom_log_quiet = !cfg.developer.rom_logging;
    rom_log_enable();                                  // the next deep sleep decides again
}

void Settings::romLogBeforeDeepSleep(Sleeper who)
{
    // Sleep loop: periodic wakes that sleep again without the UI (ULP batch, Smart Shutdown timer).
    const bool loop = who == SLEEPER_ULP || (who == SLEEPER_BUTTON && s_ss_deadline_us != 0);
    if (loop && s_rom_log_quiet) {
        esp_deep_sleep_disable_rom_logging();
    } else {
        rom_log_enable();
    }
}

// ---------------------------------------------------------------------------
// Light sleep (sleep monitor task)
// ---------------------------------------------------------------------------
static uint32_t inactive_ms(uint32_t fallback)
{
    uint32_t idle = fallback;
    if (bsp_display_lock(100)) {
        idle = lv_disp_get_inactive_time(NULL);
        bsp_display_unlock();
    }
    return idle;
}

// Stand-in for light sleep: true = touch (idle counter restarted) or user button (if enabled), false = timeout.
static bool wait_for_input(uint32_t timeout_ms)
{
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    uint32_t last_idle = UINT32_MAX;
    while (esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (s_stop) return true;
        if (Settings::cfg.display.user_button_wake_up && UserButton::isPressed()) return true;
        const uint32_t idle = inactive_ms(last_idle);
        if (idle < last_idle && last_idle != UINT32_MAX) return true;
        last_idle = idle;
    }
    return false;
}

static void on_light_sleep_wake(void *)
{
    s_touch_down = touch_down();                       // the wake touch is no input
    Settings::setBacklight(true);
    if (!Settings::isHomeInFront()) Settings::showHomeApp();
    start_wake_window();
    s_state = PowerState::ACTIVE;
}

static void enter_light_sleep()
{
    const auto &d = Settings::cfg.display;
    const bool held = s_awake_holds > 0;
    ESP_UTILS_LOGI("Enter LIGHT SLEEP (dim=%d btn_wake=%d ble=%d wifi=%d hold=%d)", (int)d.dim_screen,
                   (int)d.user_button_wake_up, (int)Ble::isRunning(), (int)Wifi::isRunning(), (int)held);
    s_state = PowerState::LIGHT_SLEEP;

    // Dimmed: the SH8601 keeps showing its frame RAM while the chip sleeps.
    if (d.dim_screen) {
        Settings::setPanelBrightness(Settings::lightSleepBrightnessPercent());
    } else {
        Settings::setBacklight(false);
    }

    UserButton::suspend();
    gpio_wakeup_enable(Settings::TOUCH_INT_GPIO, GPIO_INTR_LOW_LEVEL);
    if (d.user_button_wake_up) {
        gpio_wakeup_enable(UserButton::GPIO, GPIO_INTR_LOW_LEVEL);
    } else {
        gpio_wakeup_disable(UserButton::GPIO);
    }
    esp_sleep_enable_gpio_wakeup();

    // Timer wake = what is left of the deep-sleep delay.
    const uint32_t light_ms = (uint32_t)d.light_sleep_delay_s * 1000U;
    uint32_t deep_ms = (uint32_t)d.deep_sleep_delay_s * 1000U;
    if (deep_ms <= light_ms) deep_ms = light_ms + 1000U;
    const uint32_t already_idle = inactive_ms(0);
    const uint32_t remain_ms = (deep_ms > already_idle) ? (deep_ms - already_idle) : 1000U;

    Settings::batterySleepBegin();
    bool timed_out;
    if (Ble::isRunning() || Wifi::isRunning() || held) {
        // BLE controller and Wi-Fi link do not survive a forced light sleep; a recording needs its I2S capture.
        timed_out = !wait_for_input(remain_ms);
        // No deep sleep while held: at most one light -> deep gap after the release.
        while (timed_out && s_awake_holds > 0 && !s_stop) {
            timed_out = !wait_for_input(deep_ms - light_ms);
        }
    } else {
        esp_sleep_enable_timer_wakeup((uint64_t)remain_ms * 1000ULL);
        esp_light_sleep_start();
        const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
        ESP_UTILS_LOGI("Light sleep wake cause=%d", (int)cause);
        timed_out = (cause == ESP_SLEEP_WAKEUP_TIMER);
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    }
    UserButton::resume();
    Settings::batterySleepEnd();

    if (timed_out) {
        enter_deep_sleep();                            // does not return
    }
    ESP_UTILS_LOGI("Exit LIGHT SLEEP");
    Settings::setBacklight(true);
    if (bsp_display_lock(1000)) {
        lv_disp_trig_activity(NULL);
        lv_async_call(on_light_sleep_wake, nullptr);
        bsp_display_unlock();
    } else {
        ESP_UTILS_LOGW("Light sleep exit: LVGL lock timeout, UI not restored");
        s_state = PowerState::ACTIVE;                  // else the monitor would wait for it forever
    }
}

static void sleep_monitor(void *)
{
    while (!s_stop) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (s_stop) break;
        if (s_state == PowerState::LIGHT_SLEEP) continue;   // wake still on its way to the LVGL task
        if (!bsp_display_lock(100)) continue;
        const uint32_t idle = lv_disp_get_inactive_time(NULL);
        bsp_display_unlock();
        if (sleep_locked() || s_wake_window) continue;      // the wake window ends in deep sleep by itself

        uint32_t light_ms = (uint32_t)Settings::cfg.display.light_sleep_delay_s * 1000U;
        if (light_ms == 0) light_ms = Settings::LIGHT_SLEEP_IDLE_MS;
        if (idle >= light_ms) enter_light_sleep();     // returns on input, else deep sleep
    }
    s_sleep_task = nullptr;
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Poll (LVGL task): click, touch, power key, wake window, AOD
// ---------------------------------------------------------------------------
static void on_button(UserButton::Event event, int presses, bool, void *)
{
    if (event == UserButton::Event::SEQUENCE && presses == 1) s_clicks++;
}

static void on_click()
{
    if (!Settings::isHomeInFront()) {
        Settings::showHomeApp();
    } else if (s_state == PowerState::ACTIVE) {
        lv_disp_trig_activity(NULL);
        screen_dim();
    } else {
        screen_wake();
    }
}

static void power_key(int64_t now)
{
    if (!s_pmu_ready) return;
    const int64_t since = UserButton::pressedSinceUs(UserButton::Button::POWER);   // polled every 200 ms
    // The AXP2101's own 4 s power-off still works when this is blocked.
    if (since != 0 && since != s_pkey_done_us && now - since >= Settings::POWERKEY_LONG_PRESS_US &&
        !Settings::sleep_locked && s_screen_hold == 0 && !Settings::isFirmwareBusy()) {
        ESP_UTILS_LOGI("Power key long press -> deep sleep");
        s_pkey_done_us = since;
        enter_deep_sleep();
    }
}

static void power_poll(lv_timer_t *)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t presses = UserButton::pressCount();
    const bool button_press = (presses != s_btn_presses);
    s_btn_presses = presses;

    const bool down = touch_down();
    const bool touch = down && !s_touch_down && s_screen_hold == 0;   // flashlight: touches wake nothing
    s_touch_down = down;

    const bool home = Settings::isHomeInFront();
    if (s_boot_window && home) {
        s_boot_window = false;
        start_wake_window();
    }

    power_key(now);

    if (s_wake_window) {
        if (button_press || touch) {
            ESP_UTILS_LOGI("Wake: input, usual delays");
            s_wake_window = false;
        } else if (now >= s_wake_until_us) {
            s_wake_window = false;
            if (!sleep_locked() && s_awake_holds == 0) {
                ESP_UTILS_LOGI("Wake: no input in %d s -> deep sleep", (int)(Settings::WAKE_SHOW_US / 1000000));
                enter_deep_sleep();
            }
        }
    }

    if (s_clicks.exchange(0) > 0) on_click();

    if (s_state == PowerState::DIMMED) {
        if (!home || touch) screen_wake();             // another app shows, or a touch on the home app
    } else if (s_state == PowerState::ACTIVE && home && !Settings::sleep_locked && s_screen_hold == 0 &&
               !s_wake_window && lv_disp_get_inactive_time(NULL) >= Settings::AOD_IDLE_MS) {
        screen_dim();
    }
}

void Settings::powerInit()
{
    const esp_reset_reason_t reset = esp_reset_reason();
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    s_boot_window = reset == ESP_RST_POWERON ||
                    (reset == ESP_RST_DEEPSLEEP && (cause == ESP_SLEEP_WAKEUP_EXT0 || cause == ESP_SLEEP_WAKEUP_EXT1 ||
                                                    cause == ESP_SLEEP_WAKEUP_GPIO));
    s_btn_presses = UserButton::pressCount();
    for (lv_indev_t *ind = lv_indev_get_next(nullptr); ind != nullptr; ind = lv_indev_get_next(ind)) {
        if (lv_indev_get_type(ind) == LV_INDEV_TYPE_POINTER) {
            s_touch = ind;
            break;
        }
    }
    s_stop = false;
    if (s_poll == nullptr) {
        UserButton::listen(&on_button);
        s_poll = lv_timer_create(power_poll, POLL_MS, nullptr);
    }
    if (s_sleep_task == nullptr) {
        // Core 1 = UI core: mostly LVGL lock + inactivity time.
        xTaskCreatePinnedToCore(sleep_monitor, "sleep_mon", 4096, nullptr, 5, &s_sleep_task, 1);
    }
}

void Settings::powerDeinit()
{
    s_stop = true;
    if (s_poll != nullptr) {
        UserButton::unlisten(&on_button);
        lv_timer_del(s_poll);
        s_poll = nullptr;
    }
}

} // namespace esp_brookesia::apps
