/*
 * Settings > Upgrade: firmware update check, download and install.
 *
 * "Check for updates" (BUTTON_CHECK_UPDATES) -> Settings::checkForUpdates():
 *   1. Wi-Fi: requestWifi() (Settings connects to the saved networks, see
 *      SettingsWifi.cpp), then wait for the connection. Wi-Fi disabled or no
 *      usable network saved: the user is told why, nothing else happens.
 *   2. GET cfg.upgrade.src_url, expected answer:
 *        {"last":{"t":"v1.2.0","n":[1,2,0]}, "url":"https://.../v1.2.0.bin",
 *         "file":{"hash":"<64 hex digits: SHA-256 of the .bin>"}}
 *   3. Installed version (Settings::getVersion()) >= latest: "up to date".
 *   4. Older: an SD card and file.hash are mandatory (no hash = not
 *      downloaded: it could not be verified).
 *   5. /sdcard/.temp/<name> already there and its SHA-256 matches: used as is.
 *      Else (missing, another release, damaged): deleted, downloaded again
 *      (text + progress bar), then its SHA-256 checked; a mismatch deletes it.
 *   6. Wi-Fi released. Confirmation box (Install / Cancel) with the warning:
 *      do not switch the watch off, plug it in. No answer within
 *      CONFIRM_TIMEOUT_US = cancel. Cancel keeps the file for the next check.
 *   7. Install, on its own task (stack in internal RAM: flash writes). The
 *      file is read once; each block is hashed and written to the other OTA
 *      slot (esp_ota_write, erased as it goes). The SHA-256 of exactly what was
 *      written must equal the published one, else esp_ota_abort() and nothing
 *      changes. esp_ota_end() validates the image, the boot slot is switched,
 *      the file deleted, settings saved, restart.
 *
 * Power loss during step 7 before the slot switch: the running slot was never
 * written, the old firmware boots. The switch itself is the otadata write,
 * which the bootloader keeps in two copies.
 *
 * Network, SD and hash work runs on a short-lived pthread (stack in PSRAM: it
 * never touches the SPI flash), so the LVGL task stays responsive. Message
 * boxes are created under the LVGL lock from that thread.
 */
#include "Settings.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>
#include <pthread.h>
#include <sys/stat.h>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_pthread.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Upgrade"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps {

namespace {

constexpr int      HTTP_TIMEOUT_MS    = 15000;
constexpr int      MAX_REDIRECTS      = 5;
constexpr int      VERSION_JSON_MAX   = 2048;          // the version document is a few hundred bytes
constexpr int      IO_CHUNK           = 4096;          // download, hash and install block
constexpr uint32_t WORKER_STACK       = 12 * 1024;     // TLS handshake + cJSON + stdio
constexpr uint32_t INSTALL_STACK      = 8 * 1024;      // internal RAM: FAT read + flash write + settings save
constexpr int64_t  PROGRESS_EVERY_US  = 500 * 1000;    // message box refresh
constexpr int64_t  CONFIRM_TIMEOUT_US = 120LL * 1000 * 1000;   // no answer = cancel (the watch does not sleep meanwhile)
constexpr uint32_t RESTART_DELAY_MS   = 3000;          // "installed" message on screen before the restart
constexpr size_t   SHA256_LEN         = 32;
constexpr const char *TEMP_DIR        = BSP_SD_MOUNT_POINT "/.temp";

// One check/download/install at a time. True for the whole worker: ClockApp
// does not sleep meanwhile (Settings::isFirmwareBusy()). Stays true after a
// successful install, until the restart.
std::atomic<bool> s_busy{false};

// ---------------------------------------------------------------------------
// Message box (one at a time). All access under the LVGL lock.
// ---------------------------------------------------------------------------
enum : unsigned {
    BOX_CLOSE   = 1u << 0,                            // header close button
    BOX_BAR     = 1u << 1,                            // progress bar below the text
    BOX_CONFIRM = 1u << 2,                            // footer "Install" / "Cancel"
};
enum : int { CHOICE_NONE, CHOICE_INSTALL, CHOICE_CANCEL };

lv_obj_t *s_box  = nullptr;                           // nullptr once the user closed it
lv_obj_t *s_text = nullptr;                           // its text label
lv_obj_t *s_bar  = nullptr;                           // its progress bar (BOX_BAR)
std::atomic<int> s_choice{CHOICE_NONE};               // confirmation answer, read by the worker

void box_deleted_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == s_box) {
        s_box  = nullptr;
        s_text = nullptr;
        s_bar  = nullptr;
        int none = CHOICE_NONE;
        s_choice.compare_exchange_strong(none, CHOICE_CANCEL);   // closed without an answer = cancel
    }
}

// The box is not deleted here (inside its own event): the worker replaces it.
void confirm_cb(lv_event_t *e)
{
    int none = CHOICE_NONE;
    s_choice.compare_exchange_strong(none, (int)(intptr_t)lv_event_get_user_data(e));
}

// Replaces the current message box. Callable from any task (takes the lock;
// the lvgl_port mutex is recursive, so also fine from the LVGL task).
// false: not shown (lock timeout, memory).
bool ui_box(const char *title, const char *text, unsigned flags)
{
    ESP_UTILS_LOGI("%s: %s", title, text);
    if (!bsp_display_lock(2000)) {
        ESP_UTILS_LOGW("LVGL lock timeout, message not shown");
        return false;
    }
    if (s_box != nullptr) {
        lv_msgbox_close(s_box);                       // LV_EVENT_DELETE clears s_box / s_text / s_bar
    }
    s_choice = CHOICE_NONE;                           // after the close, which may have set CANCEL
    lv_obj_t *box = lv_msgbox_create(nullptr);        // modal, on the top layer
    if (box != nullptr) {
        lv_obj_set_width(box, lv_pct(86));
        lv_msgbox_add_title(box, title);
        s_text = lv_msgbox_add_text(box, text);
        if (flags & BOX_BAR) {
            s_bar = lv_bar_create(lv_msgbox_get_content(box));   // content is a flex column: below the text
            if (s_bar != nullptr) {
                lv_obj_set_size(s_bar, lv_pct(100), 16);
                lv_bar_set_range(s_bar, 0, 100);
                lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
            }
        }
        if (flags & BOX_CONFIRM) {
            lv_obj_t *b = lv_msgbox_add_footer_button(box, "Install");
            if (b != nullptr) lv_obj_add_event_cb(b, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)CHOICE_INSTALL);
            b = lv_msgbox_add_footer_button(box, "Cancel");
            if (b != nullptr) lv_obj_add_event_cb(b, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)CHOICE_CANCEL);
        }
        if (flags & BOX_CLOSE) lv_msgbox_add_close_button(box);
        lv_obj_add_event_cb(box, box_deleted_cb, LV_EVENT_DELETE, nullptr);
        s_box = box;
    }
    bsp_display_unlock();
    return box != nullptr;
}

void ui_message(const char *title, const char *text)
{
    ui_box(title, text, BOX_CLOSE);
}

// Text and bar of the current box, if the user has not closed it.
// percent < 0: size unknown, bar hidden.
void ui_progress(const char *text, int percent)
{
    if (!bsp_display_lock(500)) return;
    if (s_text != nullptr) lv_label_set_text(s_text, text);
    if (s_bar != nullptr) {
        if (percent < 0) {
            lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
            lv_bar_set_value(s_bar, percent, LV_ANIM_OFF);
        }
    }
    bsp_display_unlock();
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
// HTTP(S)
// ---------------------------------------------------------------------------
esp_http_client_handle_t http_new(const char *url)
{
    esp_http_client_config_t c = {};
    c.url               = url;
    c.timeout_ms        = HTTP_TIMEOUT_MS;
    c.crt_bundle_attach = esp_crt_bundle_attach;      // HTTPS: Mozilla CA bundle (CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
    c.user_agent        = "S3-Watch";
    c.buffer_size       = 2048;
    c.buffer_size_tx    = 1024;
    return esp_http_client_init(&c);
}

// Sends the GET and reads the headers, following redirects (open/read mode
// does not follow them by itself). Returns the HTTP status, or -1 with err set.
int http_open(esp_http_client_handle_t client, int64_t *length, char *err, size_t err_len)
{
    for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
        esp_err_t e = esp_http_client_open(client, 0);
        if (e != ESP_OK) {
            snprintf(err, err_len, "Cannot reach the server (%s).", esp_err_to_name(e));
            return -1;
        }
        const int64_t len    = esp_http_client_fetch_headers(client);
        const int     status = esp_http_client_get_status_code(client);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            esp_http_client_set_redirection(client);
            esp_http_client_close(client);
            continue;
        }
        if (len < 0) {
            snprintf(err, err_len, "No answer from the server (timeout).");
            return -1;
        }
        *length = len;                                // 0 = unknown (chunked)
        return status;
    }
    snprintf(err, err_len, "Too many redirections.");
    return -1;
}

void http_free(esp_http_client_handle_t client)
{
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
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
bool download_firmware(const Settings::UpdateInfo &info, const char *path, char *err, size_t err_len)
{
    const char *name = base_name(path);
    char part[200];
    snprintf(part, sizeof(part), "%s.part", path);

    esp_http_client_handle_t client = http_new(info.url);
    if (client == nullptr) {
        snprintf(err, err_len, "HTTP client init failed (memory).");
        return false;
    }
    int64_t length = 0;
    const int status = http_open(client, &length, err, err_len);
    if (status != 200) {
        if (status > 0) snprintf(err, err_len, "Firmware download refused: HTTP %d.", status);
        http_free(client);
        return false;
    }

    FILE *f = fopen(part, "wb");
    if (f == nullptr) {
        snprintf(err, err_len, "Cannot write .temp/%.63s on the SD card (removed?).", name);
        http_free(client);
        return false;
    }
    uint8_t *buf = io_buf_alloc();
    if (buf == nullptr) {
        snprintf(err, err_len, "Out of memory.");
        fclose(f);
        remove(part);
        http_free(client);
        return false;
    }

    bool ok = true;
    int64_t total = 0;
    int64_t last_ui = 0;
    char text[160];                                   // tag (31) + 3 numbers, worst case ~110
    for (;;) {
        const int r = esp_http_client_read(client, (char *)buf, IO_CHUNK);
        if (r < 0) {
            snprintf(err, err_len, "Connection lost after %lld KB.", (long long)(total / 1024));
            ok = false;
            break;
        }
        if (r == 0) break;                            // end of the body
        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) {
            snprintf(err, err_len, "SD card write failed (card full?).");
            ok = false;
            break;
        }
        total += r;
        const int64_t now = esp_timer_get_time();
        if (now - last_ui >= PROGRESS_EVERY_US) {
            last_ui = now;
            const int p = percent_of(total, length);
            if (p >= 0) {
                snprintf(text, sizeof(text), "Downloading %s\n%d %%  (%lld / %lld KB)", info.tag, p,
                         (long long)(total / 1024), (long long)(length / 1024));
            } else {
                snprintf(text, sizeof(text), "Downloading %s\n%lld KB", info.tag, (long long)(total / 1024));
            }
            ui_progress(text, p);
        }
    }
    if (ok && ((length > 0 && total != length) || !esp_http_client_is_complete_data_received(client))) {
        snprintf(err, err_len, "Incomplete download (%lld of %lld bytes).", (long long)total, (long long)length);
        ok = false;
    }
    if (fclose(f) != 0 && ok) {
        snprintf(err, err_len, "SD card write failed while closing the file.");
        ok = false;
    }
    heap_caps_free(buf);
    http_free(client);

    if (!ok) {
        remove(part);
        return false;
    }
    remove(path);                                     // an older download of the same name
    if (rename(part, path) != 0) {
        snprintf(err, err_len, "Cannot rename .temp/%.63s.part (errno %d).", name, errno);
        remove(part);
        return false;
    }
    ESP_UTILS_LOGI("Firmware %s saved to %s (%lld bytes)", info.tag, path, (long long)total);
    return true;
}

// ---------------------------------------------------------------------------
// Install (own task: its stack must be in internal RAM, flash is written)
// ---------------------------------------------------------------------------
struct InstallJob {
    char              path[160];
    uint8_t           sha256[SHA256_LEN];             // published hash
    std::atomic<int>  percent{0};                     // read by the worker for the progress bar
    char              err[160] = {0};
    bool              ok = false;
    SemaphoreHandle_t done = nullptr;                 // given once, then the job belongs to the worker
};

bool install_image(InstallJob &job)
{
    const esp_partition_t *slot = esp_ota_get_next_update_partition(nullptr);
    if (slot == nullptr) {
        snprintf(job.err, sizeof(job.err), "No OTA slot to install to (partition table).");
        return false;
    }
    struct stat st = {};
    if (stat(job.path, &st) != 0 || st.st_size <= 0) {
        snprintf(job.err, sizeof(job.err), "The firmware file is gone from the SD card.");
        return false;
    }
    const int64_t size = (int64_t)st.st_size;
    if (size > (int64_t)slot->size) {
        snprintf(job.err, sizeof(job.err), "Firmware too large: %lld KB, the slot holds %lu KB.",
                 (long long)(size / 1024), (unsigned long)(slot->size / 1024));
        return false;
    }
    FILE *f = fopen(job.path, "rb");
    if (f == nullptr) {
        snprintf(job.err, sizeof(job.err), "Cannot open the firmware file on the SD card.");
        return false;
    }
    uint8_t *buf = io_buf_alloc();
    if (buf == nullptr) {
        fclose(f);
        snprintf(job.err, sizeof(job.err), "Out of memory.");
        return false;
    }
    esp_ota_handle_t ota = 0;
    esp_err_t e = esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &ota);   // erases block by block
    if (e != ESP_OK) {
        fclose(f);
        heap_caps_free(buf);
        snprintf(job.err, sizeof(job.err), "Cannot start the install (%s).", esp_err_to_name(e));
        return false;
    }
    ESP_UTILS_LOGI("Installing %s (%lld bytes) to %s", job.path, (long long)size, slot->label);

    // Hash exactly the bytes written: the file is not trusted between the
    // check and here.
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = (mbedtls_sha256_starts(&ctx, /*is224=*/0) == 0);
    if (!ok) snprintf(job.err, sizeof(job.err), "SHA-256 computation failed.");
    int64_t done = 0;
    while (ok) {
        const size_t n = fread(buf, 1, IO_CHUNK, f);
        if (n == 0) break;
        if (mbedtls_sha256_update(&ctx, buf, n) != 0) {
            snprintf(job.err, sizeof(job.err), "SHA-256 computation failed.");
            ok = false;
            break;
        }
        e = esp_ota_write(ota, buf, n);
        if (e != ESP_OK) {
            if (e == ESP_ERR_OTA_VALIDATE_FAILED) {
                snprintf(job.err, sizeof(job.err), "The file is not a firmware image for this watch.");
            } else {
                snprintf(job.err, sizeof(job.err), "Flash write failed (%s).", esp_err_to_name(e));
            }
            ok = false;
            break;
        }
        done += (int64_t)n;
        job.percent = percent_of(done, size);
    }
    const bool read_err = (ferror(f) != 0);
    fclose(f);
    heap_caps_free(buf);
    uint8_t digest[SHA256_LEN] = {0};
    if (ok && mbedtls_sha256_finish(&ctx, digest) != 0) {
        snprintf(job.err, sizeof(job.err), "SHA-256 computation failed.");
        ok = false;
    }
    mbedtls_sha256_free(&ctx);
    if (ok && (read_err || done != size)) {
        snprintf(job.err, sizeof(job.err), "SD card read error (%lld of %lld bytes).", (long long)done,
                 (long long)size);
        ok = false;
    }
    if (ok && memcmp(digest, job.sha256, SHA256_LEN) != 0) {
        snprintf(job.err, sizeof(job.err), "The file changed since it was verified (SHA-256 mismatch).");
        ok = false;
    }
    if (!ok) {
        esp_ota_abort(ota);
        return false;
    }

    e = esp_ota_end(ota);                             // validates the whole image (header, segments, appended hash)
    if (e != ESP_OK) {
        snprintf(job.err, sizeof(job.err), "The firmware image is not valid (%s).", esp_err_to_name(e));
        return false;
    }
    e = esp_ota_set_boot_partition(slot);
    if (e != ESP_OK) {
        snprintf(job.err, sizeof(job.err), "Cannot select the new firmware (%s).", esp_err_to_name(e));
        return false;
    }
    ESP_UTILS_LOGI("New firmware in %s, selected for the next boot", slot->label);
    return true;
}

void install_task(void *arg)
{
    auto *job = static_cast<InstallJob *>(arg);
    job->ok = install_image(*job);
    const bool ok = job->ok;
    if (ok) {
        remove(job->path);                            // installed: frees the SD card
        Settings::save();                             // a change still waiting for its debounce timer
    }
    xSemaphoreGive(job->done);                        // job belongs to the worker from here
    if (ok) {
        vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS));
        esp_restart();
    }
    vTaskDelete(nullptr);
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------
void release_wifi(bool &wifi_held)
{
    if (wifi_held) {
        Settings::releaseWifi();
        wifi_held = false;
    }
}

// true: installed, the install task restarts the watch.
bool run_update(bool &wifi_held)
{
    char err[160] = {0};
    char text[512];
    Settings::UpdateInfo info = {};

    if (!Settings::isWifiConnected()) {
        ui_message("Firmware update", "Connecting to Wi-Fi...");
        if (!Settings::waitWifi()) {
            ui_message("Wi-Fi not connected", Settings::wifiStatusText());
            return false;
        }
    }
    ui_message("Firmware update", "Checking for updates...");
    if (!Settings::fetchLatestVersion(info, err, sizeof(err))) {
        ui_message("Update check failed", err);
        return false;
    }

    if (compare_versions(Settings::getVersion(), info.version) >= 0) {
        snprintf(text, sizeof(text), "Firmware %s is up to date.\nLatest release: %s",
                 Settings::getVersionText(), info.tag);
        ui_message("Up to date", text);
        return false;
    }

    if (!info.has_sha256) {
        snprintf(text, sizeof(text),
                 "Firmware %s is available, but the update server gives no SHA-256 for it (file.hash).\n\n"
                 "It cannot be verified, so it is not downloaded.",
                 info.tag);
        ui_message("Update refused", text);
        return false;
    }

    if (!Settings::waitSdCard()) {                     // worker thread: may wait for the boot-time mount
        snprintf(text, sizeof(text),
                 "Firmware %s is available (installed: %s).\n\n"
                 "An SD card is mandatory to download it: insert one, restart the watch and check again.",
                 info.tag, Settings::getVersionText());
        ui_message("SD card required", text);
        return false;
    }
    if (mkdir(TEMP_DIR, 0775) != 0 && errno != EEXIST) {
        snprintf(text, sizeof(text), "Cannot create %s on the SD card (errno %d).", TEMP_DIR, errno);
        ui_message("Download failed", text);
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
    if (stat(path, &st) == 0) {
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
            ui_message("Download failed", err);
            return false;
        }
        if (!hash_file(path, info.tag, digest, err, sizeof(err))) {
            ui_message("Verification failed", err);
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
            ui_message("Download corrupted", text);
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
             "Firmware %s is downloaded and verified (installed: %s).\n\n"
             "Installing takes about a minute, then the watch restarts.\n\n"
             "Do NOT switch the watch off during the installation.\n"
             "Recommended: keep it plugged in. %s",
             info.tag, Settings::getVersionText(), power);
    int choice = CHOICE_CANCEL;
    if (ui_box("Install update?", text, BOX_CONFIRM | BOX_CLOSE)) {
        const int64_t deadline = esp_timer_get_time() + CONFIRM_TIMEOUT_US;
        while ((choice = s_choice.load()) == CHOICE_NONE && esp_timer_get_time() < deadline) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    if (choice != CHOICE_INSTALL) {
        snprintf(text, sizeof(text),
                 "Nothing was installed.\n\n"
                 "%s stays on the SD card (.temp/%s): the next check installs it without downloading it again.",
                 info.tag, name);
        ui_message("Update cancelled", text);
        return false;
    }

    // Install.
    auto *job = new (std::nothrow) InstallJob();
    if (job != nullptr) job->done = xSemaphoreCreateBinary();
    if (job == nullptr || job->done == nullptr) {
        delete job;
        ui_message("Install failed", "Out of memory. Nothing was installed.");
        return false;
    }
    strlcpy(job->path, path, sizeof(job->path));
    memcpy(job->sha256, info.sha256, SHA256_LEN);

    snprintf(text, sizeof(text), "Installing %s\n0 %%\n\nDo NOT switch the watch off.", info.tag);
    ui_box("Installing update", text, BOX_BAR);       // no close button: it runs to the end
    if (xTaskCreatePinnedToCore(&install_task, "fw_install", INSTALL_STACK, job, 4, nullptr, 0) != pdPASS) {
        vSemaphoreDelete(job->done);
        delete job;
        ui_message("Install failed", "Could not start the install task (internal RAM). Nothing was installed.");
        return false;
    }
    int shown = 0;
    while (xSemaphoreTake(job->done, pdMS_TO_TICKS(200)) != pdTRUE) {
        const int p = job->percent.load();
        if (p != shown) {
            shown = p;
            snprintf(text, sizeof(text), "Installing %s\n%d %%\n\nDo NOT switch the watch off.", info.tag, p);
            ui_progress(text, p);
        }
    }
    const bool ok = job->ok;
    if (ok) {
        snprintf(text, sizeof(text), "Firmware %s installed.\nRestarting...", info.tag);
        ui_box("Update installed", text, 0);
    } else {
        snprintf(text, sizeof(text), "%s\n\nThe current firmware (%s) is unchanged.", job->err,
                 Settings::getVersionText());
        ui_message("Install failed", text);
    }
    vSemaphoreDelete(job->done);
    delete job;
    return ok;
}

void *update_worker(void *)
{
    bool wifi_held = true;                            // the request made by checkForUpdates()
    const bool restarting = run_update(wifi_held);
    release_wifi(wifi_held);
    if (!restarting) s_busy = false;                  // installed: no sleep until the restart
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
    const char *url = cfg.upgrade.src_url;
    if (url[0] == '\0') {
        snprintf(err, err_len, "No update URL set (settings.upgrade.src_url).");
        return false;
    }
    esp_http_client_handle_t client = http_new(url);
    if (client == nullptr) {
        snprintf(err, err_len, "HTTP client init failed (memory).");
        return false;
    }
    char *body = (char *)heap_caps_calloc(1, VERSION_JSON_MAX + 1, MALLOC_CAP_8BIT);
    if (body == nullptr) {
        snprintf(err, err_len, "Out of memory.");
        http_free(client);
        return false;
    }

    bool ok = false;
    int64_t length = 0;
    const int status = http_open(client, &length, err, err_len);
    if (status == 200) {
        int total = 0;
        bool read_ok = true;
        while (total < VERSION_JSON_MAX) {
            const int r = esp_http_client_read(client, body + total, VERSION_JSON_MAX - total);
            if (r < 0) { read_ok = false; break; }
            if (r == 0) break;
            total += r;
        }
        if (!read_ok || total == 0) {
            snprintf(err, err_len, "Empty or broken answer from the update server.");
        } else {
            cJSON *j = cJSON_Parse(body);
            cJSON *last = cJSON_GetObjectItem(j, "last");
            cJSON *n    = cJSON_GetObjectItem(last, "n");
            cJSON *t    = cJSON_GetObjectItem(last, "t");
            cJSON *fw   = cJSON_GetObjectItem(j, "url");
            cJSON *sha  = cJSON_GetObjectItem(cJSON_GetObjectItem(j, "file"), "hash");   // file.hash (NULL-safe)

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

            if (j == nullptr) {
                snprintf(err, err_len, "The update server did not answer JSON.");
            } else if (!have_version) {
                snprintf(err, err_len, "No version number in the server answer.");
            } else if (!cJSON_IsString(fw) || fw->valuestring[0] == '\0') {
                snprintf(err, err_len, "No firmware URL in the server answer.");
            } else if (strlen(fw->valuestring) >= sizeof(out.url)) {
                snprintf(err, err_len, "Firmware URL too long.");
            } else {
                strcpy(out.url, fw->valuestring);
                if (cJSON_IsString(t) && strlen(t->valuestring) < sizeof(out.tag)) {
                    strcpy(out.tag, t->valuestring);
                } else {
                    snprintf(out.tag, sizeof(out.tag), "v%u.%u.%u", (unsigned)out.version.major_num,
                             (unsigned)out.version.minor_num, (unsigned)out.version.patch_num);
                }
                // Optional here (the "up to date" answer does not need it);
                // run_update() refuses to download without it.
                out.has_sha256 = cJSON_IsString(sha) && parse_sha256(sha->valuestring, out.sha256);
                if (cJSON_IsString(sha) && !out.has_sha256) {
                    ESP_UTILS_LOGW("file.hash in the server answer is not 64 hex digits: ignored");
                }
                ok = true;
            }
            cJSON_Delete(j);
        }
    } else if (status > 0) {
        snprintf(err, err_len, "Update server answered HTTP %d.", status);
    }

    heap_caps_free(body);
    http_free(client);
    if (ok) ESP_UTILS_LOGI("Latest firmware %s at %s (sha256: %s)", out.tag, out.url, out.has_sha256 ? "yes" : "no");
    return ok;
}

void Settings::checkForUpdates()
{
    if (s_busy.exchange(true)) {
        ESP_UTILS_LOGW("Update check already running");
        return;
    }
    // Settings connects (or is already connected); the worker waits for it.
    if (!requestWifi()) {
        s_busy = false;
        ui_message("Wi-Fi required", wifiStatusText());   // off, no network saved, or list invalid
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
        releaseWifi();
        s_busy = false;
        ui_message("Update check failed", "Could not start the update task (memory).");
        return;
    }
    pthread_detach(thread);
}

} // namespace esp_brookesia::apps
