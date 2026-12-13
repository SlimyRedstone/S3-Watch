#include "wallpaper.hpp"
#include "bsp/esp-bsp.h"
#include "Settings.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include "esp32s3/rom/tjpgd.h"
#include "miniz.h"

namespace wallpaper {

static constexpr const char *TAG = "Wallpaper";
static constexpr int W = BSP_LCD_H_RES;
static constexpr int H = BSP_LCD_V_RES;
static constexpr uint32_t MAX_SIDE   = 16384;
static constexpr size_t   FILE_BUF   = 8 * 1024;    // multi-sector SD reads
static constexpr size_t   JPEG_POOL  = 4096;
static constexpr size_t   PNG_IN_BUF = 4096;
static constexpr uint32_t SD_WAIT_MS = 10000;
static constexpr const char *NAMES[] = {"background.png", "background.jpg", "background.jpeg", "background.bmp"};

static lv_image_dsc_t s_image;

struct HeapFree {
    void operator()(void *p) const { heap_caps_free(p); }
};
template <typename T> using Buf = std::unique_ptr<T[], HeapFree>;

template <typename T> static Buf<T> alloc(size_t n, uint32_t caps = MALLOC_CAP_SPIRAM)
{
    return Buf<T>(static_cast<T *>(heap_caps_calloc(n, sizeof(T), caps)));
}

static uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

// Sample i of a row packed MSB first (1, 2, 4 or 8 bits).
static uint8_t packed(const uint8_t *d, uint32_t i, uint8_t bits)
{
    const uint32_t bit = i * bits;
    return (d[bit >> 3] >> (8 - bits - (bit & 7))) & ((1u << bits) - 1);
}

// W x H RGB565: source scaled to cover it, centred, nearest pixel.
class Canvas {
public:
    Buf<uint16_t> px;

    bool begin(uint32_t sw, uint32_t sh)
    {
        if (sw == 0 || sh == 0 || sw > MAX_SIDE || sh > MAX_SIDE) {
            ESP_LOGW(TAG, "Unsupported size %ux%u", (unsigned)sw, (unsigned)sh);
            return false;
        }
        px = alloc<uint16_t>(W * H);
        if (!px) {
            return false;
        }
        const float s = std::max(float(W) / sw, float(H) / sh);
        const float ox = (sw - W / s) / 2, oy = (sh - H / s) / 2;
        for (int x = 0; x < W; x++) {
            _col[x] = std::min(uint32_t(std::max(0.f, ox + (x + 0.5f) / s)), sw - 1);
        }
        for (int y = 0; y < H; y++) {
            _row[y] = std::min(uint32_t(std::max(0.f, oy + (y + 0.5f) / s)), sh - 1);
        }
        return true;
    }

    bool wantsRow(uint32_t y) const { return std::binary_search(_row, _row + H, y); }

    // n RGB888 source pixels of row y, from column x0.
    void put(uint32_t x0, uint32_t y, uint32_t n, const uint8_t *rgb)
    {
        const auto rows = std::equal_range(_row, _row + H, y);
        if (rows.first == rows.second) {
            return;
        }
        const int c0 = std::lower_bound(_col, _col + W, x0) - _col;
        const int c1 = std::lower_bound(_col, _col + W, x0 + n) - _col;
        uint16_t *dst = px.get() + (rows.first - _row) * W;
        for (int x = c0; x < c1; x++) {
            const uint8_t *p = rgb + (_col[x] - x0) * 3;
            dst[x] = (p[0] & 0xF8) << 8 | (p[1] & 0xFC) << 3 | p[2] >> 3;
        }
        for (auto r = rows.first + 1; r < rows.second; r++) {   // upscaled: same source row
            memcpy(px.get() + (r - _row) * W + c0, dst + c0, (c1 - c0) * sizeof(uint16_t));
        }
    }

private:
    uint32_t _col[W];
    uint32_t _row[H];
};

// ---- JPEG: ROM TJpgDec (baseline only) ----

struct JpegIo {
    FILE   *f;
    Canvas *canvas;
};

static UINT jpeg_in(JDEC *jd, BYTE *buf, UINT n)
{
    FILE *f = static_cast<JpegIo *>(jd->device)->f;
    if (buf != nullptr) {
        return fread(buf, 1, n, f);
    }
    return fseek(f, n, SEEK_CUR) == 0 ? n : 0;
}

static UINT jpeg_out(JDEC *jd, void *bitmap, JRECT *r)
{
    Canvas *c = static_cast<JpegIo *>(jd->device)->canvas;
    const uint32_t n = r->right - r->left + 1;
    const uint8_t *p = static_cast<const uint8_t *>(bitmap);
    for (uint32_t y = r->top; y <= r->bottom; y++, p += n * 3) {
        c->put(r->left, y, n, p);
    }
    return 1;
}

static bool decode_jpeg(FILE *f, Canvas &c)
{
    auto pool = alloc<uint8_t>(JPEG_POOL);
    if (!pool) {
        return false;
    }
    JpegIo io = {f, &c};
    JDEC jd;
    JRESULT res = jd_prepare(&jd, jpeg_in, pool.get(), JPEG_POOL, &io);
    if (res == JDR_OK) {
        BYTE scale = 0;   // 1/2^scale, kept at or above the screen size
        while (scale < 3 && (jd.width >> (scale + 1)) >= W && (jd.height >> (scale + 1)) >= H) {
            scale++;
        }
        if (!c.begin(jd.width >> scale, jd.height >> scale)) {
            return false;
        }
        res = jd_decomp(&jd, jpeg_out, scale);
    }
    if (res != JDR_OK) {
        ESP_LOGW(TAG, "JPEG error %d (baseline colour only: no progressive, no grayscale)", (int)res);
    }
    return res == JDR_OK;
}

// ---- PNG: ROM miniz inflate, non-interlaced ----

struct PngInfo {
    uint32_t w = 0, h = 0;
    uint8_t  depth = 0, color = 0, channels = 0;
    uint8_t  pal[256 * 3] = {};
    uint8_t  alpha[256];
};

// IDAT payload, across chunks.
struct IdatReader {
    FILE    *f;
    uint32_t left = 0;
    bool     end = false;

    size_t read(uint8_t *buf, size_t n)
    {
        size_t got = 0;
        while (got < n && !end) {
            if (left == 0) {
                uint8_t h[12];   // previous CRC, next length and type
                if (fread(h, 1, sizeof(h), f) != sizeof(h) || memcmp(h + 8, "IDAT", 4) != 0) {
                    end = true;
                } else {
                    left = be32(h + 4);
                }
                continue;
            }
            const size_t k = fread(buf + got, 1, std::min<size_t>(n - got, left), f);
            end = (k == 0);
            got += k;
            left -= k;
        }
        return got;
    }
};

static uint8_t png_channels(uint8_t color, uint8_t depth)
{
    const bool low = depth == 1 || depth == 2 || depth == 4 || depth == 8;
    const bool high = depth == 8 || depth == 16;
    switch (color) {
    case 0: return (low || depth == 16) ? 1 : 0;
    case 2: return high ? 3 : 0;
    case 3: return low ? 1 : 0;
    case 4: return high ? 2 : 0;
    case 6: return high ? 4 : 0;
    default: return 0;
    }
}

// Chunks up to the first IDAT; idat_len: its length.
static bool png_header(FILE *f, PngInfo &p, uint32_t &idat_len)
{
    memset(p.alpha, 0xFF, sizeof(p.alpha));
    uint8_t chunk[8];
    if (fseek(f, 8, SEEK_SET) != 0) {
        return false;
    }
    while (fread(chunk, 1, sizeof(chunk), f) == sizeof(chunk)) {
        const uint32_t len = be32(chunk);
        const uint8_t *type = chunk + 4;
        if (memcmp(type, "IDAT", 4) == 0) {
            idat_len = len;
            return p.channels != 0;
        }
        if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
        bool read = false;
        if (memcmp(type, "IHDR", 4) == 0 && len == 13) {
            uint8_t d[13];
            if (fread(d, 1, sizeof(d), f) != sizeof(d)) {
                return false;
            }
            p.w = be32(d);
            p.h = be32(d + 4);
            p.depth = d[8];
            p.color = d[9];
            p.channels = png_channels(p.color, p.depth);
            if (p.channels == 0 || d[10] != 0 || d[11] != 0 || d[12] != 0) {
                ESP_LOGW(TAG, "PNG: unsupported (color %u, depth %u, interlace %u)", d[9], d[8], d[12]);
                return false;
            }
            read = true;
        } else if (memcmp(type, "PLTE", 4) == 0 && len <= sizeof(p.pal)) {
            read = fread(p.pal, 1, len, f) == len;
        } else if (memcmp(type, "tRNS", 4) == 0 && p.color == 3 && len <= sizeof(p.alpha)) {
            read = fread(p.alpha, 1, len, f) == len;
        }
        if (fseek(f, (read ? 0 : len) + 4, SEEK_CUR) != 0) {   // + CRC
            return false;
        }
    }
    return false;
}

static bool png_unfilter(uint8_t *cur, const uint8_t *prev, size_t n, size_t bpp)
{
    uint8_t *c = cur + 1;
    const uint8_t *p = prev + 1;
    switch (cur[0]) {
    case 0:
        break;
    case 1:
        for (size_t i = bpp; i < n; i++) c[i] += c[i - bpp];
        break;
    case 2:
        for (size_t i = 0; i < n; i++) c[i] += p[i];
        break;
    case 3:
        for (size_t i = 0; i < n; i++) c[i] += ((i >= bpp ? c[i - bpp] : 0) + p[i]) >> 1;
        break;
    case 4:
        for (size_t i = 0; i < n; i++) {
            const int a = i >= bpp ? c[i - bpp] : 0, b = p[i], d = i >= bpp ? p[i - bpp] : 0;
            const int pa = abs(b - d), pb = abs(a - d), pc = abs(a + b - 2 * d);
            c[i] += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : d);
        }
        break;
    default:
        return false;
    }
    return true;
}

// Alpha blended over black.
static void png_row(const PngInfo &p, const uint8_t *d, uint8_t *rgb)
{
    const uint32_t step = p.depth == 16 ? 2 : 1;   // 16 bits: high byte
    for (uint32_t x = 0; x < p.w; x++, rgb += 3) {
        uint8_t r, g, b, a = 255;
        if (p.color == 3) {
            const uint8_t i = packed(d, x, p.depth);
            r = p.pal[i * 3];
            g = p.pal[i * 3 + 1];
            b = p.pal[i * 3 + 2];
            a = p.alpha[i];
        } else if (p.depth < 8) {
            r = g = b = packed(d, x, p.depth) * 255 / ((1 << p.depth) - 1);
        } else {
            const uint8_t *s = d + size_t(x) * p.channels * step;
            r = s[0];
            g = p.channels >= 3 ? s[step] : r;
            b = p.channels >= 3 ? s[2 * step] : r;
            if (p.channels == 2 || p.channels == 4) {
                a = s[(p.channels - 1) * step];
            }
        }
        rgb[0] = r * a / 255;
        rgb[1] = g * a / 255;
        rgb[2] = b * a / 255;
    }
}

static bool decode_png(FILE *f, Canvas &c)
{
    auto info = std::unique_ptr<PngInfo>(new (std::nothrow) PngInfo());
    IdatReader idat = {f};
    if (info == nullptr) {
        return false;
    }
    if (!png_header(f, *info, idat.left)) {
        ESP_LOGW(TAG, "PNG: bad header");
        return false;
    }
    const PngInfo &p = *info;
    const size_t row_bytes = (size_t(p.w) * p.channels * p.depth + 7) / 8;
    const size_t bpp = std::max<size_t>(1, p.channels * p.depth / 8);
    auto rows = alloc<uint8_t>(2 * (row_bytes + 1));
    auto rgb  = alloc<uint8_t>(size_t(p.w) * 3);
    auto inf  = alloc<tinfl_decompressor>(1);
    auto dict = alloc<uint8_t>(TINFL_LZ_DICT_SIZE);
    auto in   = alloc<uint8_t>(PNG_IN_BUF);
    if (!rows || !rgb || !inf || !dict || !in || !c.begin(p.w, p.h)) {
        return false;
    }

    uint8_t *cur = rows.get(), *prev = cur + row_bytes + 1;
    size_t in_pos = 0, in_len = 0, dict_pos = 0, fill = 0;
    uint32_t y = 0;
    tinfl_init(inf.get());
    while (y < p.h) {
        if (in_pos == in_len) {
            in_len = idat.read(in.get(), PNG_IN_BUF);
            in_pos = 0;
        }
        size_t in_n = in_len - in_pos, out_n = TINFL_LZ_DICT_SIZE - dict_pos;
        const tinfl_status st = tinfl_decompress(inf.get(), in.get() + in_pos, &in_n, dict.get(), dict.get() + dict_pos,
                                                 &out_n, TINFL_FLAG_PARSE_ZLIB_HEADER |
                                                 (idat.end ? 0 : TINFL_FLAG_HAS_MORE_INPUT));
        in_pos += in_n;
        for (size_t i = 0; i < out_n && y < p.h;) {
            const size_t k = std::min(out_n - i, row_bytes + 1 - fill);
            memcpy(cur + fill, dict.get() + dict_pos + i, k);
            fill += k;
            i += k;
            if (fill == row_bytes + 1) {
                if (!png_unfilter(cur, prev, row_bytes, bpp)) {
                    break;
                }
                if (c.wantsRow(y)) {
                    png_row(p, cur + 1, rgb.get());
                    c.put(0, y, p.w, rgb.get());
                }
                std::swap(cur, prev);
                fill = 0;
                y++;
            }
        }
        dict_pos = (dict_pos + out_n) & (TINFL_LZ_DICT_SIZE - 1);
        if (st < 0 || st == TINFL_STATUS_DONE || fill > row_bytes) {   // fill > row_bytes: bad filter
            break;
        }
    }
    if (y < p.h) {
        ESP_LOGW(TAG, "PNG: corrupt or truncated at row %u", (unsigned)y);
    }
    return y == p.h;
}

// ---- BMP: uncompressed 1/4/8/16/24/32 bits, bit fields ----

struct Field {
    uint32_t mask, shift, max;
    explicit Field(uint32_t m) : mask(m), shift(m ? __builtin_ctz(m) : 0), max(m >> shift) {}
    uint8_t operator()(uint32_t v) const { return max ? uint64_t((v & mask) >> shift) * 255 / max : 0; }
};

static bool decode_bmp(FILE *f, Canvas &c)
{
    uint8_t h[66] = {};   // file header, info header, bit field masks
    if (fread(h, 1, sizeof(h), f) < 54) {
        return false;
    }
    const uint32_t data = le32(h + 10), hdr = le32(h + 14), comp = le32(h + 30), used = le32(h + 46);
    const int32_t w = int32_t(le32(h + 18)), sh = int32_t(le32(h + 22));
    const uint16_t bits = le16(h + 28);
    const uint32_t height = sh < 0 ? uint32_t(-sh) : uint32_t(sh);
    const bool fields = (comp == 3 || comp == 6) && (bits == 16 || bits == 32);
    const bool bits_ok = bits == 1 || bits == 4 || bits == 8 || bits == 16 || bits == 24 || bits == 32;
    if (hdr < 40 || w <= 0 || height == 0 || !bits_ok || !(comp == 0 || fields)) {
        ESP_LOGW(TAG, "BMP: unsupported (compression %u, %u bits)", (unsigned)comp, bits);
        return false;
    }
    Field r(bits == 16 ? 0x7C00 : 0xFF0000), g(bits == 16 ? 0x3E0 : 0xFF00), b(bits == 16 ? 0x1F : 0xFF);
    if (fields) {
        r = Field(le32(h + 54));
        g = Field(le32(h + 58));
        b = Field(le32(h + 62));
    }
    auto pal = alloc<uint8_t>(256 * 4);   // B, G, R, x
    if (!pal) {
        return false;
    }
    if (bits <= 8) {
        const size_t n = std::min<uint32_t>(used ? used : 1u << bits, 256);
        if (fseek(f, 14 + hdr, SEEK_SET) != 0 || fread(pal.get(), 4, n, f) != n) {
            return false;
        }
    }
    const size_t stride = (size_t(w) * bits + 31) / 32 * 4;
    const size_t used_bytes = (size_t(w) * bits + 7) / 8;   // last row may lack padding
    auto row = alloc<uint8_t>(stride);
    auto rgb = alloc<uint8_t>(size_t(w) * 3);
    if (!row || !rgb || !c.begin(w, height)) {
        return false;
    }
    for (uint32_t y = 0; y < height; y++) {
        if (!c.wantsRow(y)) {
            continue;
        }
        const uint32_t fy = sh < 0 ? y : height - 1 - y;
        if (fseek(f, data + fy * stride, SEEK_SET) != 0 || fread(row.get(), 1, stride, f) < used_bytes) {
            ESP_LOGW(TAG, "BMP: truncated at row %u", (unsigned)y);
            return false;
        }
        uint8_t *o = rgb.get();
        for (int32_t x = 0; x < w; x++, o += 3) {
            if (bits == 24) {
                const uint8_t *s = row.get() + x * 3;
                o[0] = s[2];
                o[1] = s[1];
                o[2] = s[0];
            } else if (bits >= 16) {
                const uint32_t v = bits == 16 ? le16(row.get() + x * 2) : le32(row.get() + x * 4);
                o[0] = r(v);
                o[1] = g(v);
                o[2] = b(v);
            } else {
                const uint8_t *q = pal.get() + packed(row.get(), x, bits) * 4;
                o[0] = q[2];
                o[1] = q[1];
                o[2] = q[0];
            }
        }
        c.put(0, y, w, rgb.get());
    }
    return true;
}

// ----

// Owned RGB565 W x H pixels, nullptr if missing or unreadable.
static uint16_t *decode_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == nullptr) {
        return nullptr;
    }
    auto vbuf = alloc<char>(FILE_BUF, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (vbuf) {
        setvbuf(f, vbuf.get(), _IOFBF, FILE_BUF);
    }
    uint8_t magic[8] = {};
    const size_t n = fread(magic, 1, sizeof(magic), f);
    rewind(f);

    auto c = std::unique_ptr<Canvas>(new (std::nothrow) Canvas());
    bool ok = false;
    if (c == nullptr) {
        ESP_LOGW(TAG, "No memory");
    } else if (n == 8 && memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0) {
        ok = decode_png(f, *c);
    } else if (n >= 2 && magic[0] == 0xFF && magic[1] == 0xD8) {
        ok = decode_jpeg(f, *c);
    } else if (n >= 2 && magic[0] == 'B' && magic[1] == 'M') {
        ok = decode_bmp(f, *c);
    } else {
        ESP_LOGW(TAG, "%s: not a PNG, JPEG or BMP", path);
    }
    fclose(f);   // before vbuf goes
    if (!ok) {
        ESP_LOGW(TAG, "%s not used", path);
        return nullptr;
    }
    return c->px.release();
}

// SHA-256 of a file. -1: no file, 0: read error.
static int hash_file(const char *path, uint8_t sha[32])
{
    FILE *f = fopen(path, "rb");
    if (f == nullptr) {
        return -1;
    }
    setvbuf(f, nullptr, _IONBF, 0);   // freads go straight to buf
    auto buf = alloc<uint8_t>(FILE_BUF, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = buf && mbedtls_sha256_starts(&ctx, 0) == 0;
    size_t n;
    while (ok && (n = fread(buf.get(), 1, FILE_BUF, f)) > 0) {
        ok = mbedtls_sha256_update(&ctx, buf.get(), n) == 0;
    }
    ok = ok && !ferror(f) && mbedtls_sha256_finish(&ctx, sha) == 0;
    mbedtls_sha256_free(&ctx);
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "%s: read failed", path);
    }
    return ok ? 1 : 0;
}

// ---- Flash copy: partition "wallpaper", raw pixels then header ----

static constexpr const char *PART_LABEL  = "wallpaper";
static constexpr size_t   PIXELS_SIZE    = W * H * sizeof(uint16_t);
static constexpr size_t   HEADER_OFFSET  = (PIXELS_SIZE + 15) & ~size_t(15);
static constexpr uint32_t MAGIC          = 0x50415057;   // "WPAP"
static constexpr uint16_t VERSION        = 1;            // bump when the pixel layout or the scaling changes

struct Header {
    uint32_t magic;
    uint16_t version, w, h, cf;
    uint8_t  sha256[32];      // source file
    // SD card background.* when the copy was stored (zeros: none). Kept at boot while the card still has that
    // file, so a picture set from the File Explorer survives. Copies stored before this field: 0xFF, never matches.
    uint8_t  sd_sha256[32];
};

static const esp_partition_t *s_part = nullptr;
static uint16_t *s_px = nullptr;   // pixels on screen
static lv_obj_t *s_target = nullptr;
// Flash copy and screen: sync_task vs erase() / set(). Taken before the LVGL lock, never inside it.
static std::mutex s_mux;
static bool s_user = false;        // under s_mux: erase() or set() ran, sync_task shows and stores nothing more

static bool header_ok(const Header &h)
{
    return h.magic == MAGIC && h.version == VERSION && h.w == W && h.h == H && h.cf == LV_COLOR_FORMAT_RGB565;
}

static size_t header_sector()
{
    return HEADER_OFFSET / s_part->erase_size * s_part->erase_size;
}

// Valid copy: true, hdr filled, px = pixels in PSRAM (nullptr if no memory).
static bool flash_load(Header &hdr, uint16_t *&px)
{
    const void *map = nullptr;
    esp_partition_mmap_handle_t handle;
    if (s_part == nullptr ||
        esp_partition_mmap(s_part, 0, HEADER_OFFSET + sizeof(Header), ESP_PARTITION_MMAP_DATA, &map, &handle) != ESP_OK) {
        return false;
    }
    memcpy(&hdr, static_cast<const uint8_t *>(map) + HEADER_OFFSET, sizeof(hdr));
    const bool ok = header_ok(hdr);
    if (ok) {
        px = static_cast<uint16_t *>(heap_caps_malloc(PIXELS_SIZE, MALLOC_CAP_SPIRAM));
        if (px != nullptr) {
            memcpy(px, map, PIXELS_SIZE);
        }
    }
    esp_partition_munmap(handle);
    return ok;
}

// Header sector erased first, header written last: a cut write leaves no valid copy.
static esp_err_t flash_store(const uint16_t *px, const uint8_t sha[32], const uint8_t sd_sha[32])
{
    if (s_part == nullptr) {
        return ESP_ERR_NOT_FOUND;
    }
    Header hdr = {MAGIC, VERSION, W, H, LV_COLOR_FORMAT_RGB565, {}, {}};
    memcpy(hdr.sha256, sha, sizeof(hdr.sha256));
    memcpy(hdr.sd_sha256, sd_sha, sizeof(hdr.sd_sha256));
    const size_t hs = header_sector();
    esp_err_t err = esp_partition_erase_range(s_part, hs, s_part->size - hs);
    if (err == ESP_OK) {
        err = esp_partition_erase_range(s_part, 0, hs);
    }
    if (err == ESP_OK) {
        err = esp_partition_write(s_part, 0, px, PIXELS_SIZE);
    }
    if (err == ESP_OK) {
        err = esp_partition_write(s_part, HEADER_OFFSET, &hdr, sizeof(hdr));
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Flash copy failed (%s)", esp_err_to_name(err));
    }
    return err;
}

static esp_err_t flash_clear()
{
    if (s_part == nullptr) {
        return ESP_OK;
    }
    return esp_partition_erase_range(s_part, header_sector(), s_part->size - header_sector());
}

// Status bar: dark background only when the wallpaper under it is too bright for its white text.
static constexpr float    BAR_MIN_CONTRAST = 3.0f;   // WCAG AA, large text (bar text ~30 px)
static constexpr int      BAR_TILE         = 16;     // columns averaged together: isolated bright specks ignored
static constexpr lv_opa_t BAR_OPA          = 120;
static lv_obj_t *s_bar = nullptr;

static float srgb_linear(int v8)
{
    const float c = v8 / 255.0f;
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

// True when one BAR_TILE-wide column of rows [y1, y2] averages a luminance too high for white text.
static bool too_bright(const uint16_t *px, int y1, int y2)
{
    float lr[32], lg[64], lb[32];
    for (int i = 0; i < 32; i++) {
        lr[i] = 0.2126f * srgb_linear(i << 3 | i >> 2);
        lb[i] = 0.0722f * srgb_linear(i << 3 | i >> 2);
    }
    for (int i = 0; i < 64; i++) {
        lg[i] = 0.7152f * srgb_linear(i << 2 | i >> 4);
    }
    const float max_lum = 1.05f / BAR_MIN_CONTRAST - 0.05f;   // (1 + 0.05) / (L + 0.05) >= contrast
    for (int x0 = 0; x0 < W; x0 += BAR_TILE) {
        const int x1 = std::min(x0 + BAR_TILE, W);
        float sum = 0;
        for (int y = y1; y <= y2; y++) {
            for (int x = x0; x < x1; x++) {
                const uint16_t p = px[y * W + x];
                sum += lr[p >> 11] + lg[(p >> 5) & 63] + lb[p & 31];
            }
        }
        if (sum > max_lum * (x1 - x0) * (y2 - y1 + 1)) {
            return true;
        }
    }
    return false;
}

// LVGL lock held.
static void update_bar(lv_obj_t *target, const uint16_t *px)
{
    if (s_bar == nullptr) {
        return;
    }
    bool dark = false;
    if (px != nullptr) {
        lv_obj_update_layout(s_bar);
        lv_area_t b, t;
        lv_obj_get_coords(s_bar, &b);
        lv_obj_get_coords(target, &t);
        const int y1 = std::max<int>(b.y1 - t.y1, 0);
        const int y2 = std::min<int>(b.y2 - t.y1, H - 1);
        dark = y1 <= y2 && too_bright(px, y1, y2);
    }
    lv_obj_set_style_bg_opa(s_bar, dark ? BAR_OPA : lv_opa_t(LV_OPA_TRANSP), 0);
    ESP_LOGI(TAG, "Status bar background: %s", dark ? "dark" : "transparent");
}

// nullptr: back to the plain colour. Frees the previous pixels.
static void show(lv_obj_t *target, uint16_t *px)
{
    bsp_display_lock(0);
    lv_image_cache_drop(&s_image);
    if (px != nullptr) {
        s_image.header.magic  = LV_IMAGE_HEADER_MAGIC;
        s_image.header.cf     = LV_COLOR_FORMAT_RGB565;
        s_image.header.w      = W;
        s_image.header.h      = H;
        s_image.header.stride = W * sizeof(uint16_t);
        s_image.data_size     = PIXELS_SIZE;
        s_image.data          = reinterpret_cast<const uint8_t *>(px);
    }
    lv_obj_set_style_bg_image_src(target, px != nullptr ? &s_image : nullptr, 0);
    lv_obj_invalidate(target);
    update_bar(target, px);
    bsp_display_unlock();
    heap_caps_free(s_px);
    s_px = px;
}

static void sd_path(const char *name, char (&path)[48])
{
    snprintf(path, sizeof(path), BSP_SD_MOUNT_POINT "/%s", name);
}

// SHA-256 of the card's background.* file the sync looks at first. false (sha zeroed): none.
static bool sd_background(uint8_t sha[32])
{
    for (const char *name : NAMES) {
        char path[48];
        sd_path(name, path);
        if (hash_file(path, sha) > 0) {
            return true;
        }
    }
    memset(sha, 0, 32);
    return false;
}

static void sync_task(void *arg)
{
    auto *target = static_cast<lv_obj_t *>(arg);
    Header stored = {};
    uint16_t *px = nullptr;
    bool have;
    {
        std::lock_guard<std::mutex> lock(s_mux);
        have = !s_user && flash_load(stored, px);
        if (px != nullptr) {
            show(target, px);
            ESP_LOGI("TIMING", "t_wallpaper=%lld us (flash)", esp_timer_get_time());
        }
    }

    // No card, or a card without a picture: the flash copy stays (Settings > Display > Delete Wallpaper erases it).
    if (esp_brookesia::apps::Settings::waitSdCard(SD_WAIT_MS)) {
        for (const char *name : NAMES) {
            char path[48];
            sd_path(name, path);
            uint8_t sha[32];
            if (hash_file(path, sha) <= 0) {
                continue;
            }
            // Unchanged, or still the card's picture from when another one was set from the File Explorer.
            if (have && (memcmp(sha, stored.sha256, sizeof(sha)) == 0 ||
                         memcmp(sha, stored.sd_sha256, sizeof(sha)) == 0)) {
                break;
            }
            if ((px = decode_file(path)) != nullptr) {
                std::lock_guard<std::mutex> lock(s_mux);
                if (s_user) {
                    heap_caps_free(px);
                    break;
                }
                show(target, px);
                ESP_LOGI("TIMING", "t_wallpaper=%lld us (%s decoded)", esp_timer_get_time(), name);
                flash_store(px, sha, sha);
                break;
            }
        }
    }
    vTaskDelete(nullptr);
}

void load(lv_obj_t *target, lv_obj_t *status_bar)
{
    s_target = target;
    s_bar = status_bar;
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PART_LABEL);
    if (s_part != nullptr && s_part->size < HEADER_OFFSET + sizeof(Header)) {
        ESP_LOGW(TAG, "Partition '%s' too small", PART_LABEL);
        s_part = nullptr;
    } else if (s_part == nullptr) {
        ESP_LOGW(TAG, "No '%s' partition (table not flashed over USB?): SD card only", PART_LABEL);
    }
    // Core 0 at priority 1: idle time only, the SD card interrupt is there too.
    if (xTaskCreatePinnedToCore(sync_task, "wallpaper", 6 * 1024, target, 1, nullptr, 0) != pdPASS) {
        ESP_LOGW(TAG, "Task not created");
    }
}

const char *set(const char *path)
{
    uint8_t sha[32];
    if (hash_file(path, sha) <= 0) {
        return "Cannot read the file.";
    }
    uint8_t sd_sha[32];
    sd_background(sd_sha);
    uint16_t *px = decode_file(path);
    if (px == nullptr) {
        return "Cannot use this picture: PNG (not interlaced), baseline JPEG or uncompressed BMP only, "
               "or not enough memory.";
    }
    std::lock_guard<std::mutex> lock(s_mux);
    s_user = true;
    if (s_target != nullptr) {
        show(s_target, px);   // owns px from here; still valid below, only show() frees it, under s_mux
    }
    const esp_err_t err = flash_store(px, sha, sd_sha);
    if (s_target == nullptr) {
        heap_caps_free(px);
    }
    ESP_LOGI(TAG, "%s set as wallpaper (%s)", path, esp_err_to_name(err));
    if (err == ESP_ERR_NOT_FOUND) {
        return "Shown until the next restart: no 'wallpaper' partition (partition table not flashed over USB).";
    }
    return err == ESP_OK ? nullptr : "Shown, but it could not be saved to the flash.";
}

bool erase()
{
    std::lock_guard<std::mutex> lock(s_mux);
    s_user = true;
    const esp_err_t err = flash_clear();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Flash copy not erased (%s)", esp_err_to_name(err));
        return false;
    }
    if (s_target != nullptr) {
        show(s_target, nullptr);
    }
    ESP_LOGI(TAG, "Flash copy erased");
    return true;
}

} // namespace wallpaper
