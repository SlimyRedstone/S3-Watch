/*
 * Settings > Upgrade: firmware update check, download and install.
 *
 * "Check for updates" (BUTTON_CHECK_UPDATES) -> Settings::checkForUpdates():
 *   1. Wi-Fi: Wifi::start() (connects to the saved networks, see the Wifi
 *      component), then wait for the connection. Wi-Fi disabled or no
 *      usable network saved: the user is told why, nothing else happens.
 *   2. GET cfg.upgrade.src_url: {"version":"v1.2.0","url":"<release document>"},
 *      then GET that url:
 *        {"last":{"t":"v1.2.0","n":[1,2,0]}, "url":"https://.../v1.2.0.bin",
 *         "file":{"size":{"bytes":N,"str":"N"},"hash":"<64 hex digits: SHA-256 of the .bin>"},
 *         "version":{"ota":true}}
 *   3. Installed version (Settings::getVersion()) >= latest: "up to date".
 *   4. Older: version.ota must be true (false/missing: "update from a
 *      computer", nothing downloaded). file.hash and an SD card are mandatory
 *      (no hash = not downloaded: it could not be verified). file.size, when
 *      given, must fit the OTA slot.
 *   5. /sdcard/.temp/<name> already there, of file.size bytes, and its SHA-256
 *      matches: used as is. Else (missing, another release, damaged): deleted,
 *      downloaded again (text + progress bar, size checked against file.size),
 *      then its SHA-256 checked; a mismatch deletes it.
 *   6. Wi-Fi released, worker ended. create_confirm_prompt() (Yes / No) with
 *      the warning: do not switch the watch off, plug it in. No keeps the file
 *      for the next check. The watch may sleep while the prompt waits.
 *   7. Yes: install, on its own task (stack in internal RAM: flash writes),
 *      which also drives the progress box. The file is read once; each block
 *      is hashed and written to the other OTA slot (esp_ota_write, erased as it
 *      goes). The SHA-256 of exactly what was written must equal the published
 *      one, else esp_ota_abort() and nothing changes. esp_ota_end() validates
 *      the image, the boot slot is switched, the file deleted, settings saved,
 *      restart.
 *
 * Power loss during step 7 before the slot switch: the running slot was never
 * written, the old firmware boots. The switch itself is the otadata write,
 * which the bootloader keeps in two copies.
 *
 * Network, SD and hash work runs on a short-lived pthread (stack in PSRAM: it
 * never touches the SPI flash), so the LVGL task stays responsive. Message
 * boxes are created under the LVGL lock from that thread.
 *
 * Sound::Tune::SUCCESS: up to date, install prompt (step 6), installed.
 * Sound::Tune::FAILURE: every error box. Cancel and progress boxes: silent.
 */
#include "Settings.hpp"
#include "SettingsDialog.hpp"
#include "Config.hpp"
#include "Sound.hpp"
#include "Wifi.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sys/stat.h>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_pthread.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Upgrade"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps {

namespace {

constexpr int      VERSION_JSON_MAX   = 2048;          // the version document is a few hundred bytes
constexpr int      IO_CHUNK           = 4096;          // download, hash and install block
constexpr uint32_t WORKER_STACK       = 12 * 1024;     // TLS handshake + cJSON + stdio
constexpr uint32_t INSTALL_STACK      = 8 * 1024;      // internal RAM: FAT read + flash write + settings save
constexpr int64_t  PROGRESS_EVERY_US  = 500 * 1000;    // message box refresh
constexpr uint32_t RESTART_DELAY_MS   = 3000;          // "installed" message on screen before the restart
constexpr size_t   SHA256_LEN         = 32;
constexpr const char *TEMP_DIR        = BSP_SD_MOUNT_POINT "/.temp";

// One check/download/install at a time. True for the whole worker and the
// install, not while the install prompt waits: the watch does not sleep
// meanwhile (Settings::isFirmwareBusy()). Stays true after a successful
// install, until the restart.
std::atomic<bool> s_busy{false};

// ---------------------------------------------------------------------------
// Message box: shared with the NTP time sync (SettingsDialog.cpp).
// ---------------------------------------------------------------------------
using dialog::BOX_BAR;
using dialog::BOX_CLOSE;

bool ui_box(const char *title, const char *text, unsigned flags)
{
    return dialog::show(title, text, flags);
}

void ui_message(const char *title, const char *text)
{
    dialog::message(title, text);
}

void ui_progress(const char *text, int percent)
{
    dialog::progress(text, percent);
}

// Outcome boxes: with a tune, the watch is often not looked at meanwhile.
void ui_success(const char *title, const char *text)
{
    ui_message(title, text);
    Sound::playTune(Sound::Tune::SUCCESS);
}

void ui_failure(const char *title, const char *text)
{
    ui_message(title, text);
    Sound::playTune(Sound::Tune::FAILURE);
}

int percent_of(int64_t done, int64_t total)
{
    if (total <= 0) return -1;
    const int64_t p = done * 100 / total;
    return (int)(p > 100 ? 100 : p);
}

// ---------------------------------------------------------------------------
// Versions and hashes
// ---------------------------------------------------------------------------
int compare_versions(const Settings::FirmwareVersion &a, const Settings::FirmwareVersion &b)
{
    if (a.major_num != b.major_num) return (a.major_num < b.major_num) ? -1 : 1;
    if (a.minor_num != b.minor_num) return (a.minor_num < b.minor_num) ? -1 : 1;
    if (a.patch_num != b.patch_num) return (a.patch_num < b.patch_num) ? -1 : 1;
    return 0;
}

// "v1.2.0" / "1.2.0" -> {1, 2, 0}
bool parse_tag(const char *tag, Settings::FirmwareVersion &out)
{
    if (tag == nullptr) return false;
    if (*tag == 'v' || *tag == 'V') tag++;
    unsigned a = 0, b = 0, c = 0;
    if (sscanf(tag, "%u.%u.%u", &a, &b, &c) != 3 || a > 0xFFFF || b > 0xFFFF || c > 0xFFFF) return false;
    out = {(uint16_t)a, (uint16_t)b, (uint16_t)c};
    return true;
}

int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// 64 hex digits (either case) -> 32 bytes
bool parse_sha256(const char *hex, uint8_t out[SHA256_LEN])
{
    if (hex == nullptr || strlen(hex) != SHA256_LEN * 2) return false;
    for (size_t i = 0; i < SHA256_LEN; i++) {
        const int hi = hex_nibble(hex[2 * i]);
        const int lo = hex_nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

void sha256_hex(const uint8_t d[SHA256_LEN], char out[SHA256_LEN * 2 + 1])
{
    for (size_t i = 0; i < SHA256_LEN; i++) snprintf(out + 2 * i, 3, "%02x", d[i]);
}

// Internal DMA-capable when available: the SD driver then reads/writes it
// directly instead of bouncing every sector, and flash writes need no copy.
uint8_t *io_buf_alloc()
{
    void *b = heap_caps_malloc(IO_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (b == nullptr) b = heap_caps_malloc(IO_CHUNK, MALLOC_CAP_8BIT);
    return (uint8_t *)b;
}

const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return (s != nullptr) ? s + 1 : path;
}

// SHA-256 of a file, progress in the current box (text + bar).
// false + err on a read error.
bool hash_file(const char *path, const char *tag, uint8_t out[SHA256_LEN], char *err, size_t err_len)
{
    struct stat st = {};
    const int64_t size = (stat(path, &st) == 0) ? (int64_t)st.st_size : 0;
    FILE *f = fopen(path, "rb");
    if (f == nullptr) {
        snprintf(err, err_len, "Cannot open .temp/%.63s on the SD card.", base_name(path));
        return false;
    }
    uint8_t *buf = io_buf_alloc();
    if (buf == nullptr) {
        fclose(f);
        snprintf(err, err_len, "Out of memory.");
        return false;
    }

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = (mbedtls_sha256_starts(&ctx, /*is224=*/0) == 0);
    int64_t done = 0;
    int64_t last_ui = 0;
    char text[96];
    while (ok) {
        const size_t n = fread(buf, 1, IO_CHUNK, f);
        if (n == 0) break;
        ok = (mbedtls_sha256_update(&ctx, buf, n) == 0);
        done += (int64_t)n;
        const int64_t now = esp_timer_get_time();
        if (now - last_ui >= PROGRESS_EVERY_US) {
            last_ui = now;
            const int p = percent_of(done, size);
            snprintf(text, sizeof(text), "Verifying %s (SHA-256)\n%d %%", tag, (p < 0) ? 0 : p);
            ui_progress(text, p);
        }
    }
    const bool read_err = (ferror(f) != 0);
    fclose(f);
    if (ok) ok = (mbedtls_sha256_finish(&ctx, out) == 0);
    mbedtls_sha256_free(&ctx);
    heap_caps_free(buf);

    if (read_err) {
        snprintf(err, err_len, "SD card read error in .temp/%.63s.", base_name(path));
        return false;
    }
    if (!ok) {
        snprintf(err, err_len, "SHA-256 computation failed.");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// HTTP(S): Wifi component
// ---------------------------------------------------------------------------
// GET url, body (VERSION_JSON_MAX max) parsed as JSON. nullptr + err on failure, else the caller cJSON_Delete()s it.
cJSON *http_get_json(const char *url, const char *what, char *err, size_t err_len)
{
    Wifi::HttpResult r = {};
    const char *body = Wifi::sendGetRequest(url, &r, VERSION_JSON_MAX);
    cJSON *j = nullptr;
    if (r.status < 0) {
        snprintf(err, err_len, "%s", r.error);
    } else if (r.status != 200) {
        snprintf(err, err_len, "%s: the update server answered HTTP %d.", what, r.status);
    } else if (body == nullptr && strcmp(r.error, "Out of memory.") == 0) {
        snprintf(err, err_len, "%s", r.error);
    } else if (body == nullptr || r.length == 0) {
        snprintf(err, err_len, "%s: empty or broken answer from the update server.", what);
    } else if ((j = cJSON_Parse(body)) == nullptr) {
        snprintf(err, err_len, "%s: the update server did not answer JSON.", what);
    }
    Wifi::freeText(body);
    return j;
}

// Last path segment of the URL, safe for FAT: [A-Za-z0-9._-], else "firmware.bin".
void file_name_from_url(const char *url, char *out, size_t out_len)
{
    const char *end = url + strcspn(url, "?#");
    const char *start = end;
    while (start > url && start[-1] != '/') start--;
    size_t n = 0;
    for (const char *p = start; p < end && n + 1 < out_len; p++) {
        const char ch = *p;
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                        ch == '.' || ch == '_' || ch == '-';
        if (ok) out[n++] = ch;
    }
    out[n] = '\0';
    if (n == 0 || strcmp(out, ".") == 0 || strcmp(out, "..") == 0) snprintf(out, out_len, "firmware.bin");
}

// Downloads info.url to path through a ".part" file. Progress in the current
// box: text with the percentage, bar below it (hidden if the size is unknown).
struct DownloadUi {
    const char *tag;
    int64_t     last_ui;
};

void download_progress(int64_t done, int64_t total, void *arg)
{
    auto *ui = static_cast<DownloadUi *>(arg);
    const int64_t now = esp_timer_get_time();
    if (now - ui->last_ui < PROGRESS_EVERY_US) return;
    ui->last_ui = now;
    char text[160];                                   // tag (31) + 3 numbers, worst case ~110
    const int p = percent_of(done, total);
    if (p >= 0) {
        snprintf(text, sizeof(text), "Downloading %s\n%d %%  (%lld / %lld KB)", ui->tag, p,
                 (long long)(done / 1024), (long long)(total / 1024));
    } else {
        snprintf(text, sizeof(text), "Downloading %s\n%lld KB", ui->tag, (long long)(done / 1024));
    }
    ui_progress(text, p);
}

bool download_firmware(const Settings::UpdateInfo &info, const char *path, char *err, size_t err_len)
{
    DownloadUi ui = {info.tag, 0};
    Wifi::HttpResult r = {};
    if (!Wifi::downloadFile(info.url, path, info.size, &download_progress, &ui, &r)) {
        if (r.status > 0 && r.status != 200) {
            snprintf(err, err_len, "Firmware download refused: HTTP %d.", r.status);
        } else {
            snprintf(err, err_len, "%s", r.error);
        }
        return false;
    }
    ESP_UTILS_LOGI("Firmware %s saved to %s (%u bytes)", info.tag, path, (unsigned)r.length);
    return true;
}

// ---------------------------------------------------------------------------
// Install (own task: its stack must be in internal RAM, flash is written)
// ---------------------------------------------------------------------------
// Verified file, set by the worker before the install prompt.
struct Install {
    char    path[160];
    char    name[64];                                 // in TEMP_DIR
    char    tag[sizeof(Settings::UpdateInfo::tag)];
    uint8_t sha256[SHA256_LEN];                       // published hash
};
Install s_install;

void install_text(char *out, size_t len, int percent)
{
    snprintf(out, len, "Installing %s\n%d %%\n\nDo NOT switch the watch off.", s_install.tag, percent);
}

bool install_image(char *err, size_t err_len)
{
    const esp_partition_t *slot = esp_ota_get_next_update_partition(nullptr);
    if (slot == nullptr) {
        snprintf(err, err_len, "No OTA slot to install to (partition table).");
        return false;
    }
    struct stat st = {};
    if (stat(s_install.path, &st) != 0 || st.st_size <= 0) {
        snprintf(err, err_len, "The firmware file is gone from the SD card.");
        return false;
    }
    const int64_t size = (int64_t)st.st_size;
    if (size > (int64_t)slot->size) {
        snprintf(err, err_len, "Firmware too large: %lld KB, the slot holds %lu KB.",
                 (long long)(size / 1024), (unsigned long)(slot->size / 1024));
        return false;
    }
    FILE *f = fopen(s_install.path, "rb");
    if (f == nullptr) {
        snprintf(err, err_len, "Cannot open the firmware file on the SD card.");
        return false;
    }
    uint8_t *buf = io_buf_alloc();
    if (buf == nullptr) {
        fclose(f);
        snprintf(err, err_len, "Out of memory.");
        return false;
    }
    esp_ota_handle_t ota = 0;
    esp_err_t e = esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &ota);   // erases block by block
    if (e != ESP_OK) {
        fclose(f);
        heap_caps_free(buf);
        snprintf(err, err_len, "Cannot start the install (%s).", esp_err_to_name(e));
        return false;
    }
    ESP_UTILS_LOGI("Installing %s (%lld bytes) to %s", s_install.path, (long long)size, slot->label);

    // Hash exactly the bytes written: the file is not trusted between the
    // check and here.
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = (mbedtls_sha256_starts(&ctx, /*is224=*/0) == 0);
    if (!ok) snprintf(err, err_len, "SHA-256 computation failed.");
    int64_t done = 0;
    int shown = 0;
    char text[128];
    while (ok) {
        const size_t n = fread(buf, 1, IO_CHUNK, f);
        if (n == 0) break;
        if (mbedtls_sha256_update(&ctx, buf, n) != 0) {
            snprintf(err, err_len, "SHA-256 computation failed.");
            ok = false;
            break;
        }
        e = esp_ota_write(ota, buf, n);
        if (e != ESP_OK) {
            if (e == ESP_ERR_OTA_VALIDATE_FAILED) {
                snprintf(err, err_len, "The file is not a firmware image for this watch.");
            } else {
                snprintf(err, err_len, "Flash write failed (%s).", esp_err_to_name(e));
            }
            ok = false;
            break;
        }
        done += (int64_t)n;
        const int p = percent_of(done, size);
        if (p != shown) {
            shown = p;
            install_text(text, sizeof(text), p);
            ui_progress(text, p);
        }
    }
    const bool read_err = (ferror(f) != 0);
    fclose(f);
    heap_caps_free(buf);
    uint8_t digest[SHA256_LEN] = {0};
    if (ok && mbedtls_sha256_finish(&ctx, digest) != 0) {
        snprintf(err, err_len, "SHA-256 computation failed.");
        ok = false;
    }
    mbedtls_sha256_free(&ctx);
    if (ok && (read_err || done != size)) {
        snprintf(err, err_len, "SD card read error (%lld of %lld bytes).", (long long)done, (long long)size);
        ok = false;
    }
    if (ok && memcmp(digest, s_install.sha256, SHA256_LEN) != 0) {
        snprintf(err, err_len, "The file changed since it was verified (SHA-256 mismatch).");
        ok = false;
    }
    if (!ok) {
        esp_ota_abort(ota);
        return false;
    }

    e = esp_ota_end(ota);                             // validates the whole image (header, segments, appended hash)
    if (e != ESP_OK) {
        snprintf(err, err_len, "The firmware image is not valid (%s).", esp_err_to_name(e));
        return false;
    }
    e = esp_ota_set_boot_partition(slot);
    if (e != ESP_OK) {
        snprintf(err, err_len, "Cannot select the new firmware (%s).", esp_err_to_name(e));
        return false;
    }
    ESP_UTILS_LOGI("New firmware in %s, selected for the next boot", slot->label);
    return true;
}

void install_task(void *)
{
    char err[160] = {0};
    char text[256];
    if (install_image(err, sizeof(err))) {
        remove(s_install.path);                       // installed: frees the SD card
        Settings::save();                             // a change still waiting for its debounce timer
        snprintf(text, sizeof(text), "Firmware %s installed.\nRestarting...", s_install.tag);
        ui_box("Update installed", text, 0);
        Sound::playTune(Sound::Tune::SUCCESS);
        vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS));
        esp_restart();
    }
    snprintf(text, sizeof(text), "%s\n\nThe current firmware (%s) is unchanged.", err, Settings::getVersionText());
    ui_failure("Install failed", text);
    s_busy = false;
    vTaskDelete(nullptr);
}

void install_confirmed()
{
    if (s_busy.exchange(true)) {
        ESP_UTILS_LOGW("Firmware task already running: install ignored");
        return;
    }
    char text[128];
    install_text(text, sizeof(text), 0);
    ui_box("Installing update", text, BOX_BAR);       // no close button: it runs to the end
    if (xTaskCreatePinnedToCore(&install_task, "fw_install", INSTALL_STACK, nullptr, 4, nullptr, 0) != pdPASS) {
        s_busy = false;
        ui_failure("Install failed", "Could not start the install task (internal RAM). Nothing was installed.");
    }
}

void install_cancelled()
{
    char text[256];
    snprintf(text, sizeof(text),
             "Nothing was installed.\n\n"
             "%s stays on the SD card (.temp/%s): the next check installs it without downloading it again.",
             s_install.tag, s_install.name);
    ui_message("Update cancelled", text);
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------
void release_wifi(bool &wifi_held)
{
    if (wifi_held) {
        Wifi::stop();
        wifi_held = false;
    }
}

// true: install prompt shown (s_busy released just before it); its answer goes on from there.
bool run_update(bool &wifi_held)
{
    char err[160] = {0};
    char text[512];
    Settings::UpdateInfo info = {};

    if (!Wifi::isConnected()) {
        ui_message("Firmware update", "Connecting to Wi-Fi...");
        if (!Wifi::wait()) {
            ui_failure("Wi-Fi not connected", Wifi::statusText());
            return false;
        }
    }
    ui_message("Firmware update", "Checking for updates...");
    if (!Settings::fetchLatestVersion(info, err, sizeof(err))) {
        ui_failure("Update check failed", err);
        return false;
    }

    if (compare_versions(Settings::getVersion(), info.version) >= 0) {
        snprintf(text, sizeof(text), "Firmware %s is up to date.\nLatest release: %s",
                 Settings::getVersionText(), info.tag);
        ui_success("Up to date", text);
        return false;
    }

    if (!info.ota) {
        snprintf(text, sizeof(text),
                 "Firmware %s is available (installed: %s), but it cannot be installed over the air.\n\n"
                 "Update the watch from a computer, over USB.",
                 info.tag, Settings::getVersionText());
        ui_failure("USB update required", text);
        return false;
    }

    if (!info.has_sha256) {
        snprintf(text, sizeof(text),
                 "Firmware %s is available, but the update server gives no SHA-256 for it (file.hash).\n\n"
                 "It cannot be verified, so it is not downloaded.",
                 info.tag);
        ui_failure("Update refused", text);
        return false;
    }

    const esp_partition_t *slot = esp_ota_get_next_update_partition(nullptr);
    if (slot != nullptr && info.size > (int64_t)slot->size) {
        snprintf(text, sizeof(text),
                 "Firmware %s is %lld KB, the update slot holds %lu KB.\n\n"
                 "Update the watch from a computer, over USB.",
                 info.tag, (long long)(info.size / 1024), (unsigned long)(slot->size / 1024));
        ui_failure("Update refused", text);
        return false;
    }

    if (!Config::waitSdCard()) {                       // worker thread: may wait for the boot-time mount
        snprintf(text, sizeof(text),
                 "Firmware %s is available (installed: %s).\n\n"
                 "An SD card is mandatory to download it: insert one, restart the watch and check again.",
                 info.tag, Settings::getVersionText());
        ui_failure("SD card required", text);
        return false;
    }
    if (mkdir(TEMP_DIR, 0775) != 0 && errno != EEXIST) {
        snprintf(text, sizeof(text), "Cannot create %s on the SD card (errno %d).", TEMP_DIR, errno);
        ui_failure("Download failed", text);
        return false;
    }
    char name[64];
    file_name_from_url(info.url, name, sizeof(name));
    char path[160];
    snprintf(path, sizeof(path), "%s/%s", TEMP_DIR, name);

    // Already downloaded: used if its hash is the published one.
    uint8_t digest[SHA256_LEN];
    char hex[SHA256_LEN * 2 + 1];
    bool have_file = false;
    struct stat st = {};
    const bool exists = (stat(path, &st) == 0);
    if (exists && info.size > 0 && (int64_t)st.st_size != info.size) {
        ESP_UTILS_LOGW("%s: %lld bytes, expected %lld: downloading again", path, (long long)st.st_size,
                       (long long)info.size);
        remove(path);
    } else if (exists) {
        snprintf(text, sizeof(text), "Verifying %s (SHA-256)\n0 %%", info.tag);
        ui_box("Firmware update", text, BOX_CLOSE | BOX_BAR);
        if (hash_file(path, info.tag, digest, err, sizeof(err)) && memcmp(digest, info.sha256, SHA256_LEN) == 0) {
            have_file = true;
            ESP_UTILS_LOGI("%s already downloaded, SHA-256 matches: no download", path);
        } else {
            ESP_UTILS_LOGW("%s: another release or damaged, downloading again", path);
            remove(path);
        }
    }

    if (!have_file) {
        snprintf(text, sizeof(text), "Downloading %s...", info.tag);
        ui_box("Firmware update", text, BOX_CLOSE | BOX_BAR);
        if (!download_firmware(info, path, err, sizeof(err))) {
            ui_failure("Download failed", err);
            return false;
        }
        if (!hash_file(path, info.tag, digest, err, sizeof(err))) {
            ui_failure("Verification failed", err);
            return false;
        }
        if (memcmp(digest, info.sha256, SHA256_LEN) != 0) {
            sha256_hex(digest, hex);
            ESP_UTILS_LOGE("SHA-256 mismatch for %s: got %s", path, hex);
            remove(path);
            snprintf(text, sizeof(text),
                     "The downloaded %s does not match the published SHA-256 hash.\n\n"
                     "The file was deleted, nothing was installed. Check again to retry.",
                     info.tag);
            ui_failure("Download corrupted", text);
            return false;
        }
    }
    // Network no longer needed: the radio can stop (disabled_on_boot), and its
    // internal RAM is back for the install task.
    release_wifi(wifi_held);

    // Confirmation, with the power state.
    Settings::BatteryInfo bat = {};
    const bool pmu = Settings::readBatteryInfo(bat) && bat.pmu;
    char power[96];
    if (pmu && bat.vbus) {
        snprintf(power, sizeof(power), "USB power: connected.");
    } else if (pmu && bat.soc >= 0) {
        snprintf(power, sizeof(power), "On battery (%d %%): plug the watch in first.", bat.soc);
    } else {
        snprintf(power, sizeof(power), "Plug the watch in first.");
    }
    snprintf(text, sizeof(text),
             "Install firmware %s?\n\n"
             "Downloaded and verified (installed: %s). Installing takes about a minute, then the watch restarts.\n\n"
             "Do NOT switch the watch off during the installation.\n"
             "Recommended: keep it plugged in. %s",
             info.tag, Settings::getVersionText(), power);
    strlcpy(s_install.path, path, sizeof(s_install.path));
    strlcpy(s_install.name, name, sizeof(s_install.name));
    strlcpy(s_install.tag, info.tag, sizeof(s_install.tag));
    memcpy(s_install.sha256, info.sha256, SHA256_LEN);
    s_busy = false;                                   // until the answer: install_confirmed() takes it again
    create_confirm_prompt(text, install_confirmed, install_cancelled);
    Sound::playTune(Sound::Tune::SUCCESS);            // downloaded and verified
    return true;
}

void *update_worker(void *)
{
    bool wifi_held = true;                            // the request made by checkForUpdates()
    const bool prompted = run_update(wifi_held);
    release_wifi(wifi_held);
    if (!prompted) s_busy = false;                    // prompted: released before the prompt
    return nullptr;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool Settings::isFirmwareBusy()
{
    return s_busy.load();
}

const char *Settings::getVersionText()
{
    static char text[32] = {0};                       // "v65535.65535.65535" fits
    if (text[0] == '\0') {
        snprintf(text, sizeof(text), "v%u.%u.%u", (unsigned)FW_VERSION.major_num, (unsigned)FW_VERSION.minor_num,
                 (unsigned)FW_VERSION.patch_num);
    }
    return text;
}

bool Settings::fetchLatestVersion(UpdateInfo &out, char *err, size_t err_len)
{
    out = {};
    const char *src = cfg.upgrade.src_url;
    if (src[0] == '\0') {
        snprintf(err, err_len, "No update URL set (settings.upgrade.src_url).");
        return false;
    }

    // 1. {"version":"v1.2.0","url":"<release document>"}
    cJSON *j = http_get_json(src, "Version check", err, err_len);
    if (j == nullptr) return false;
    char doc_url[sizeof(out.url)] = {0};
    cJSON *doc = cJSON_GetObjectItem(j, "url");
    cJSON *ver = cJSON_GetObjectItem(j, "version");
    const bool have_doc = cJSON_IsString(doc) && doc->valuestring[0] != '\0' &&
                          strlen(doc->valuestring) < sizeof(doc_url);
    if (have_doc) {
        strcpy(doc_url, doc->valuestring);
        ESP_UTILS_LOGI("Server version %s, release document %s", cJSON_IsString(ver) ? ver->valuestring : "?", doc_url);
    }
    cJSON_Delete(j);
    if (!have_doc) {
        snprintf(err, err_len, "Version check: no valid release URL in the server answer.");
        return false;
    }

    // 2. Release document
    j = http_get_json(doc_url, "Release info", err, err_len);
    if (j == nullptr) return false;
    cJSON *last = cJSON_GetObjectItem(j, "last");
    cJSON *n    = cJSON_GetObjectItem(last, "n");
    cJSON *t    = cJSON_GetObjectItem(last, "t");
    cJSON *fw   = cJSON_GetObjectItem(j, "url");
    cJSON *file = cJSON_GetObjectItem(j, "file");
    cJSON *sha  = cJSON_GetObjectItem(file, "hash");
    cJSON *size = cJSON_GetObjectItem(file, "size");
    cJSON *ota  = cJSON_GetObjectItem(cJSON_GetObjectItem(j, "version"), "ota");

    bool have_version = false;
    if (cJSON_IsArray(n) && cJSON_GetArraySize(n) >= 3) {
        cJSON *a = cJSON_GetArrayItem(n, 0), *b = cJSON_GetArrayItem(n, 1), *c = cJSON_GetArrayItem(n, 2);
        if (cJSON_IsNumber(a) && cJSON_IsNumber(b) && cJSON_IsNumber(c) &&
            a->valueint >= 0 && b->valueint >= 0 && c->valueint >= 0 &&
            a->valueint <= 0xFFFF && b->valueint <= 0xFFFF && c->valueint <= 0xFFFF) {
            out.version = {(uint16_t)a->valueint, (uint16_t)b->valueint, (uint16_t)c->valueint};
            have_version = true;
        }
    }
    if (!have_version && cJSON_IsString(t)) have_version = parse_tag(t->valuestring, out.version);

    bool ok = false;
    if (!have_version) {
        snprintf(err, err_len, "Release info: no version number in the server answer.");
    } else if (!cJSON_IsString(fw) || fw->valuestring[0] == '\0') {
        snprintf(err, err_len, "Release info: no firmware URL in the server answer.");
    } else if (strlen(fw->valuestring) >= sizeof(out.url)) {
        snprintf(err, err_len, "Release info: firmware URL too long.");
    } else {
        strcpy(out.url, fw->valuestring);
        if (cJSON_IsString(t) && strlen(t->valuestring) < sizeof(out.tag)) {
            strcpy(out.tag, t->valuestring);
        } else {
            snprintf(out.tag, sizeof(out.tag), "v%u.%u.%u", (unsigned)out.version.major_num,
                     (unsigned)out.version.minor_num, (unsigned)out.version.patch_num);
        }
        cJSON *bytes = cJSON_GetObjectItem(size, "bytes");
        cJSON *str   = cJSON_GetObjectItem(size, "str");
        if (cJSON_IsNumber(bytes)) {
            out.size = (int64_t)bytes->valuedouble;
        } else if (cJSON_IsString(str)) {
            out.size = strtoll(str->valuestring, nullptr, 10);
        }
        if (out.size < 0) out.size = 0;
        out.ota = cJSON_IsTrue(ota);
        // Optional here (the "up to date" answer does not need it);
        // run_update() refuses to download without it.
        out.has_sha256 = cJSON_IsString(sha) && parse_sha256(sha->valuestring, out.sha256);
        if (cJSON_IsString(sha) && !out.has_sha256) {
            ESP_UTILS_LOGW("file.hash in the server answer is not 64 hex digits: ignored");
        }
        ok = true;
    }
    cJSON_Delete(j);
    if (ok) {
        ESP_UTILS_LOGI("Latest firmware %s at %s (%lld bytes, sha256: %s, ota: %s)", out.tag, out.url,
                       (long long)out.size, out.has_sha256 ? "yes" : "no", out.ota ? "yes" : "no");
    }
    return ok;
}

void Settings::checkForUpdates()
{
    if (isTimeSyncBusy()) {                           // one message box for both
        ui_failure("Firmware update", "The time update is running: try again when it ends.");
        return;
    }
    if (s_busy.exchange(true)) {
        ESP_UTILS_LOGW("Update check already running");
        return;
    }
    // Wifi connects (or is already connected); the worker waits for it.
    if (!Wifi::start()) {
        s_busy = false;
        ui_failure("Wi-Fi required", Wifi::statusText());   // off, no network saved, or list invalid
        return;
    }

    esp_pthread_cfg_t pc = esp_pthread_get_default_config();
    pc.stack_size       = WORKER_STACK;
    pc.prio             = 4;
    pc.pin_to_core      = 0;                          // next to lwIP / the radio
    pc.thread_name      = "fw_update";
    pc.inherit_cfg      = false;
    pc.stack_alloc_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;   // no flash access from this thread (install: own task)
    esp_pthread_set_cfg(&pc);
    pthread_t thread;
    const int rc = pthread_create(&thread, nullptr, update_worker, nullptr);
    esp_pthread_cfg_t def = esp_pthread_get_default_config();
    esp_pthread_set_cfg(&def);                        // the LVGL task's later pthreads get defaults again

    if (rc != 0) {
        Wifi::stop();
        s_busy = false;
        ui_failure("Update check failed", "Could not start the update task (memory).");
        return;
    }
    pthread_detach(thread);
}

} // namespace esp_brookesia::apps
