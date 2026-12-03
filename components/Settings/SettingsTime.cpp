/*
 * Settings: time, timezone, RTC, NTP.
 *
 * System time (time(), gettimeofday()) is UTC. Local time = localtime_r()
 * with TZ = settings.time.posix, or settings.time.timezone when posix is
 * empty (both POSIX TZ strings with their DST rules, e.g.
 * "CET-1CEST,M3.5.0,M10.5.0/3" (Paris), "EST5EDT,M3.2.0,M11.1.0" (New York));
 * both empty: "UTC0". applyTimezone() sets it once the settings are loaded.
 * POSIX sign: the offset is west of UTC, "UTC-1" = UTC+1.
 *
 * PCF85063A RTC (I2C 0x51, coin-cell backed) holds UTC. ClockApp::init()
 * sets the system time from it (timeFromRtc()); the Set Clock panel and the
 * NTP sync write it. Before this file it held local time with no TZ: a watch
 * set by hand before is off by its UTC offset until the next NTP sync or Set
 * Clock.
 *
 * "Update Time and RTC" (BUTTON_UPDATE_TIME_RTC) -> Settings::syncTimeNtp():
 *   worker pthread (stack in PSRAM: no flash access; the RTC I2C buffers are
 *   static, never on that stack):
 *   1. confirmation box (Update / Cancel), no answer in 60 s = cancel;
 *   2. requestWifi(), wait for the connection;
 *   3. SNTP (esp_netif_sntp) to settings.time.ntp_server: it sets the system
 *      time itself; up to NTP_TIMEOUT_MS;
 *   4. Wi-Fi released, RTC written (UTC) at the start of the next second;
 *   5. result box with the new local time.
 * Not while a firmware update check runs (one message box for both).
 */
#include "Settings.hpp"
#include "SettingsDialog.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <pthread.h>
#include <sys/time.h>

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_attr.h"
#include "esp_netif_sntp.h"
#include "esp_pthread.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Time"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps {

namespace {

constexpr uint32_t NTP_TIMEOUT_MS     = 20000;     // SNTP start delay (CONFIG_LWIP_SNTP_MAXIMUM_STARTUP_DELAY, 5 s) + DNS + answer
constexpr uint32_t WORKER_STACK       = 6 * 1024;  // SNTP calls, LVGL text, stdio
constexpr int64_t  CONFIRM_TIMEOUT_US = 60LL * 1000 * 1000;
constexpr time_t   VALID_AFTER        = 1704067200;   // 2024-01-01 00:00 UTC: anything earlier is not a real time

std::atomic<bool> s_busy{false};                    // NTP sync worker running

// TZ of this boot, for restoreTimezone() after a deep sleep. RTC memory:
// survives deep sleep, re-initialised (empty) by the bootloader on any other reset.
RTC_DATA_ATTR char s_rtc_tz[64];

// ---------------------------------------------------------------------------
// PCF85063A. Registers 0x04..0x0A, read / written as one block, BCD:
//   0x04 Seconds (bit 7 OS = oscillator stopped: time lost), 0x05 Minutes,
//   0x06 Hours (24 h), 0x07 Days, 0x08 Weekdays 0..6, 0x09 Months 1..12,
//   0x0A Years 0..99 (= 2000..2099).
// The transfer buffers are static (internal RAM): callers may run on a PSRAM
// stack, and the I2C ISR must never read PSRAM. s_rtc_mux guards them.
// ---------------------------------------------------------------------------
std::mutex s_rtc_mux;
uint8_t    s_rtc_buf[8];

inline uint8_t bcd_to_bin(uint8_t v) { return (uint8_t)((v & 0x0F) + ((v >> 4) & 0x0F) * 10); }
inline uint8_t bin_to_bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

bool rtc_open(i2c_master_dev_handle_t &dev)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == nullptr) return false;
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address  = Settings::RTC_I2C_ADDR;
    cfg.scl_speed_hz    = 100000;
    return i2c_master_bus_add_device(bus, &cfg, &dev) == ESP_OK;
}

// UTC broken-down time -> time_t, TZ ignored (newlib has no timegm()).
// Days from the civil date, H. Hinnant's algorithm.
time_t utc_to_time(const struct tm &t)
{
    const int m = t.tm_mon + 1;
    const int y = t.tm_year + 1900 - (m <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.tm_mday - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = (int64_t)era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec);
}

// "14:05:09\nThu 03 Dec 2026 (CET)"
void local_text(time_t t, char *out, size_t len)
{
    struct tm l;
    localtime_r(&t, &l);
    if (strftime(out, len, "%H:%M:%S\n%a %d %b %Y (%Z)", &l) == 0) out[0] = '\0';
}

// ---------------------------------------------------------------------------
// NTP sync worker
// ---------------------------------------------------------------------------
bool ntp_sync(const char *server, char *err, size_t err_len)
{
    esp_sntp_config_t c = {};
    c.smooth_sync                = false;            // step the clock at once
    c.server_from_dhcp           = false;
    c.wait_for_sync              = true;
    c.start                      = true;
    c.sync_cb                    = nullptr;
    c.renew_servers_after_new_IP = false;
    c.ip_event_to_renew          = IP_EVENT_STA_GOT_IP;
    c.index_of_first_server      = 0;
    c.num_of_servers             = 1;
    c.servers[0]                 = server;
    esp_err_t e = esp_netif_sntp_init(&c);
    if (e != ESP_OK) {
        snprintf(err, err_len, "SNTP start failed (%s).", esp_err_to_name(e));
        return false;
    }
    e = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(NTP_TIMEOUT_MS));
    esp_netif_sntp_deinit();
    if (e != ESP_OK) {
        snprintf(err, err_len, "No answer from %.63s (%s).", server,
                 (e == ESP_ERR_TIMEOUT) ? "timeout" : esp_err_to_name(e));
        return false;
    }
    if (time(nullptr) < VALID_AFTER) {
        snprintf(err, err_len, "%.63s sent an invalid time.", server);
        return false;
    }
    return true;
}

void run_time_sync()
{
    char server[sizeof(Settings::cfg.time.ntp_server)];
    strlcpy(server, Settings::cfg.time.ntp_server, sizeof(server));
    const char *tz = getenv("TZ");
    char err[128] = {0};
    char text[320];

    snprintf(text, sizeof(text),
             "Set the time from the internet?\n\n"
             "The watch connects to Wi-Fi, asks %s (NTP) for the time and stores it in the RTC.\n\n"
             "Timezone: %s",
             server, (tz != nullptr) ? tz : SETTINGS_DEFAULT_TZ);
    if (!dialog::show("Update time", text, dialog::BOX_CONFIRM | dialog::BOX_CLOSE, "Update") ||
        dialog::waitChoice(CONFIRM_TIMEOUT_US) != dialog::CHOICE_OK) {
        dialog::close();
        ESP_UTILS_LOGI("NTP sync cancelled");
        return;
    }

    if (!Settings::requestWifi()) {
        dialog::message("Wi-Fi required", Settings::wifiStatusText());   // off, no network saved, or list invalid
        return;
    }
    if (!Settings::isWifiConnected()) {
        dialog::show("Update time", "Connecting to Wi-Fi...", dialog::BOX_CLOSE);
        if (!Settings::waitWifi()) {
            Settings::releaseWifi();
            dialog::message("Wi-Fi not connected", Settings::wifiStatusText());
            return;
        }
    }
    snprintf(text, sizeof(text), "Asking %s for the time...", server);
    dialog::show("Update time", text, dialog::BOX_CLOSE);
    // Correction = clock after the sync - (clock before + time elapsed, esp_timer).
    struct timeval t0;
    gettimeofday(&t0, nullptr);
    const int64_t m0 = esp_timer_get_time();
    const bool synced = ntp_sync(server, err, sizeof(err));
    struct timeval t1;
    gettimeofday(&t1, nullptr);
    const int64_t m1 = esp_timer_get_time();
    Settings::releaseWifi();
    if (!synced) {
        dialog::message("Time update failed", err);
        return;
    }
    const int64_t corr_us = ((int64_t)t1.tv_sec * 1000000 + t1.tv_usec) -
                            ((int64_t)t0.tv_sec * 1000000 + t0.tv_usec + (m1 - m0));

    // RTC at the start of the next second: it counts whole seconds from the write.
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    vTaskDelay(pdMS_TO_TICKS((1000000 - tv.tv_usec) / 1000 + 1));
    const time_t now = time(nullptr);
    struct tm utc;
    gmtime_r(&now, &utc);
    const bool rtc_ok = Settings::rtcWrite(utc);

    char when[64];
    local_text(now, when, sizeof(when));
    snprintf(text, sizeof(text), "%s\n\nCorrection: %+.1f s.\n%s", when, (double)corr_us / 1e6,
             rtc_ok ? "Stored in the RTC." : "RTC write failed: the time is lost at the next power cut.");
    dialog::message(rtc_ok ? "Time updated" : "Time updated, RTC failed", text);
    ESP_UTILS_LOGI("NTP sync from %s: %lld, RTC %s", server, (long long)now, rtc_ok ? "written" : "write failed");
}

void *time_worker(void *)
{
    run_time_sync();
    s_busy = false;
    return nullptr;
}

} // namespace

// ---------------------------------------------------------------------------
// Timezone
// ---------------------------------------------------------------------------
void Settings::applyTimezone()
{
    // posix when set, else timezone, else UTC0.
    const char *tz   = SETTINGS_DEFAULT_TZ;
    const char *from = "default";
    if (cfg.time.posix[0] != '\0') {
        tz   = cfg.time.posix;
        from = "time.posix";
    } else if (cfg.time.timezone[0] != '\0') {
        tz   = cfg.time.timezone;
        from = "time.timezone";
    }
    setenv("TZ", tz, 1);
    tzset();
    strlcpy(s_rtc_tz, tz, sizeof(s_rtc_tz));
    ESP_UTILS_LOGI("Timezone: %s (%s)", tz, from);
}

void Settings::restoreTimezone()
{
    if (s_rtc_tz[0] == '\0' || memchr(s_rtc_tz, '\0', sizeof(s_rtc_tz)) == nullptr) return;   // cold boot
    setenv("TZ", s_rtc_tz, 1);
    tzset();
}

// ---------------------------------------------------------------------------
// RTC
// ---------------------------------------------------------------------------
bool Settings::rtcRead(struct tm &utc)
{
    std::lock_guard<std::mutex> lock(s_rtc_mux);
    i2c_master_dev_handle_t dev = nullptr;
    if (!rtc_open(dev)) {
        ESP_UTILS_LOGW("RTC: open device failed");
        return false;
    }
    s_rtc_buf[0] = 0x04;
    const esp_err_t err = i2c_master_transmit_receive(dev, &s_rtc_buf[0], 1, &s_rtc_buf[1], 7, 100);
    i2c_master_bus_rm_device(dev);
    if (err != ESP_OK) {
        ESP_UTILS_LOGW("RTC: I2C read failed (%s)", esp_err_to_name(err));
        return false;
    }
    const uint8_t *b = &s_rtc_buf[1];
    if (b[0] & 0x80) {
        ESP_UTILS_LOGW("RTC: oscillator-stop flag set, time lost");
        return false;
    }
    utc = {};
    utc.tm_sec   = bcd_to_bin(b[0] & 0x7F);
    utc.tm_min   = bcd_to_bin(b[1] & 0x7F);
    utc.tm_hour  = bcd_to_bin(b[2] & 0x3F);
    utc.tm_mday  = bcd_to_bin(b[3] & 0x3F);
    utc.tm_wday  = b[4] & 0x07;
    utc.tm_mon   = bcd_to_bin(b[5] & 0x1F) - 1;     // tm_mon 0..11
    utc.tm_year  = bcd_to_bin(b[6]) + 100;          // since 1900; PCF85063 years are 2000+
    utc.tm_isdst = 0;
    return true;
}

bool Settings::rtcWrite(const struct tm &utc)
{
    std::lock_guard<std::mutex> lock(s_rtc_mux);
    i2c_master_dev_handle_t dev = nullptr;
    if (!rtc_open(dev)) {
        ESP_UTILS_LOGW("RTC: open device failed");
        return false;
    }
    int year2k = utc.tm_year - 100;
    if (year2k < 0)  year2k = 0;
    if (year2k > 99) year2k = 99;
    s_rtc_buf[0] = 0x04;
    s_rtc_buf[1] = bin_to_bcd((uint8_t)utc.tm_sec) & 0x7F;   // clears OS
    s_rtc_buf[2] = bin_to_bcd((uint8_t)utc.tm_min) & 0x7F;
    s_rtc_buf[3] = bin_to_bcd((uint8_t)utc.tm_hour) & 0x3F;
    s_rtc_buf[4] = bin_to_bcd((uint8_t)utc.tm_mday) & 0x3F;
    s_rtc_buf[5] = (uint8_t)(utc.tm_wday & 0x07);
    s_rtc_buf[6] = bin_to_bcd((uint8_t)(utc.tm_mon + 1)) & 0x1F;
    s_rtc_buf[7] = bin_to_bcd((uint8_t)year2k);
    const esp_err_t err = i2c_master_transmit(dev, s_rtc_buf, sizeof(s_rtc_buf), 100);
    i2c_master_bus_rm_device(dev);
    if (err != ESP_OK) {
        ESP_UTILS_LOGW("RTC: I2C write failed (%s)", esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Settings::timeFromRtc()
{
    struct tm utc;
    time_t t;
    if (rtcRead(utc)) {
        t = utc_to_time(utc);
    } else {
        // Never set, or its backup power was lost: build time (local), written back.
        struct tm seed = {};
        char mon_str[4] = {};
        int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
        sscanf(__DATE__, "%3s %d %d", mon_str, &day, &year);     // "Mmm dd yyyy"
        sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss);
        const char *mons = "JanFebMarAprMayJunJulAugSepOctNovDec";
        const char *p = strstr(mons, mon_str);
        seed.tm_year  = year - 1900;
        seed.tm_mon   = (p != nullptr) ? (int)((p - mons) / 3) : 0;
        seed.tm_mday  = day;
        seed.tm_hour  = hh;
        seed.tm_min   = mm;
        seed.tm_sec   = ss;
        seed.tm_isdst = -1;
        t = mktime(&seed);                              // local (TZ) -> UTC
        if (t < 0) return false;
        struct tm g;
        gmtime_r(&t, &g);
        rtcWrite(g);                                    // best effort
        ESP_UTILS_LOGW("RTC: invalid -> build time, written back");
    }
    struct timeval tv = {};
    tv.tv_sec = t;
    settimeofday(&tv, nullptr);

    char when[64];
    local_text(t, when, sizeof(when));
    for (char *c = when; *c != '\0'; c++) if (*c == '\n') *c = ' ';
    ESP_UTILS_LOGI("System time from the RTC: %s", when);
    return true;
}

bool Settings::setLocalTime(const struct tm &local)
{
    struct tm l = local;
    l.tm_isdst = -1;                                    // DST from the TZ rules
    const time_t t = mktime(&l);                        // local -> UTC; also fixes tm_wday
    if (t < 0) return false;
    struct timeval tv = {};
    tv.tv_sec = t;
    settimeofday(&tv, nullptr);
    struct tm g;
    gmtime_r(&t, &g);
    return rtcWrite(g);
}

// ---------------------------------------------------------------------------
// NTP
// ---------------------------------------------------------------------------
bool Settings::isTimeSyncBusy()
{
    return s_busy.load();
}

void Settings::syncTimeNtp()
{
    if (isFirmwareBusy()) {
        dialog::message("Update time", "A firmware update check is running: try again when it ends.");
        return;
    }
    if (s_busy.exchange(true)) {
        ESP_UTILS_LOGW("NTP sync already running");
        return;
    }
    esp_pthread_cfg_t pc = esp_pthread_get_default_config();
    pc.stack_size       = WORKER_STACK;
    pc.prio             = 4;
    pc.pin_to_core      = 0;                            // next to lwIP / the radio
    pc.thread_name      = "time_sync";
    pc.inherit_cfg      = false;
    pc.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;   // no flash access from this thread
    esp_pthread_set_cfg(&pc);
    pthread_t thread;
    const int rc = pthread_create(&thread, nullptr, time_worker, nullptr);
    esp_pthread_cfg_t def = esp_pthread_get_default_config();
    esp_pthread_set_cfg(&def);                          // the LVGL task's later pthreads get defaults again

    if (rc != 0) {
        s_busy = false;
        dialog::message("Update time", "Could not start the time sync task (memory).");
        return;
    }
    pthread_detach(thread);
}

} // namespace esp_brookesia::apps
