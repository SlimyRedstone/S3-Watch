/*
 * BSP driver: esp_lcd + the SH8601 driver + esp_lvgl_port, set up here with
 * the Waveshare BSP's pins, init table and LVGL settings (BSP 1.0.6,
 * bsp_display_start_with_config()). managed_components/ is not modified.
 *
 * Differences with the BSP:
 *   - no {0x51, 0xFF} at the end of the init table, and a black frame before
 *     the first brightness: after power-up the GRAM holds random data, which
 *     showed as a green flash;
 *   - shorter delays: reset 5 / 15 ms (driver: 10 / 150), SLPOUT 20 ms
 *     (BSP: 120), the others 5 ms (BSP: 10);
 *   - lvgl_port_add_disp() (SPI / QSPI panel) instead of
 *     lvgl_port_add_disp_rgb(): the RGB variant registers RGB-panel callbacks
 *     on the SH8601 handle, written past the end of its allocation, and
 *     reports each flush done before its DMA transfer;
 *   - two internal DMA draw buffers (screen_alloc_draw_buffers());
 *   - touch failure: warning, the display still starts;
 *   - DISPOFF + SLPIN for deep sleep.
 */
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_sh8601.h"
#include "esp_lcd_touch.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "bsp/touch.h"
#include "screen_priv.h"

static const char *TAG = "Screen";

#define LCD_GAP_X     0x16   // panel columns 22..431 of the controller
#define BLACK_LINES   32
#define CMD_SLPIN     0x10
#define CMD_WRDISBV   0x51

static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t    s_panel;

// The BSP's lcd_init_cmds[], shorter delays, without the final {0x51, 0xFF}.
static const sh8601_lcd_init_cmd_t s_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 20},                    // SLPOUT
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x44, (uint8_t[]){0x01, 0xD1}, 2, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 5},
    {0x63, (uint8_t[]){0xFF}, 1, 5},
    {0x51, (uint8_t[]){0x00}, 1, 5},                     // brightness 0
    {0x2A, (uint8_t[]){0x00, 0x16, 0x01, 0xAF}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xF5}, 4, 0},
    {0x29, (uint8_t[]){0x00}, 0, 5},                     // DISPON
};

// QSPI command framing, as the BSP's bsp_display_brightness_set().
static esp_err_t send_cmd(uint8_t cmd, const void *param, size_t len)
{
    if (s_io == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | ((uint32_t)cmd << 8), param, len);
}

static void panel_reset(void)
{
    const gpio_config_t rst = {
        .pin_bit_mask = 1ULL << BSP_LCD_RST,
        .mode         = GPIO_MODE_OUTPUT,
    };
    gpio_config(&rst);
    gpio_set_level(BSP_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(BSP_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(15));
}

static esp_err_t panel_new(void)
{
    const spi_bus_config_t bus = SH8601_PANEL_BUS_QSPI_CONFIG(
        BSP_LCD_PCLK, BSP_LCD_DATA0, BSP_LCD_DATA1, BSP_LCD_DATA2, BSP_LCD_DATA3,
        BSP_LCD_H_RES * BSP_LCD_V_RES * BSP_LCD_BITS_PER_PIXEL / 8);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_LCD_SPI_NUM, &bus, SPI_DMA_CH_AUTO), TAG, "SPI bus");

    const esp_lcd_panel_io_spi_config_t io_cfg = SH8601_PANEL_IO_QSPI_CONFIG(BSP_LCD_CS, NULL, NULL);
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_SPI_NUM, &io_cfg, &s_io),
                        TAG, "panel IO");

    sh8601_vendor_config_t vendor = {
        .init_cmds      = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    const esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = -1,   // panel_reset() instead of the driver's
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = BSP_LCD_BITS_PER_PIXEL,
        .vendor_config  = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_sh8601(s_io, &dev, &s_panel), TAG, "SH8601 panel");

    panel_reset();
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, 0);
    esp_lcd_panel_disp_on_off(s_panel, true);
    return ESP_OK;
}

// Brightness is still 0 here.
static void fill_black(void)
{
    const size_t bytes = BSP_LCD_H_RES * BLACK_LINES * BSP_LCD_BITS_PER_PIXEL / 8;
    void *black = heap_caps_calloc(1, bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (black == NULL) {
        ESP_LOGW(TAG, "No DMA RAM for the black frame");
        return;
    }
    for (int y = 0; y < BSP_LCD_V_RES; y += BLACK_LINES) {
        const int y_end = (y + BLACK_LINES < BSP_LCD_V_RES) ? y + BLACK_LINES : BSP_LCD_V_RES;
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, BSP_LCD_H_RES, y_end, black);
    }
    send_cmd(CMD_WRDISBV, (uint8_t[]){0x00}, 1);   // a command waits for the queued pixel transfers
    heap_caps_free(black);
}

// The SH8601 takes areas from an even row / column to an odd one.
static void rounder_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    area->x1 = (area->x1 >> 1) << 1;
    area->y1 = (area->y1 >> 1) << 1;
    area->x2 = ((area->x2 >> 1) << 1) + 1;
    area->y2 = ((area->y2 >> 1) << 1) + 1;
}

static void touch_start(lv_display_t *disp)
{
    esp_lcd_touch_handle_t tp = NULL;
    if (bsp_touch_new(NULL, &tp) != ESP_OK || tp == NULL) {
        ESP_LOGW(TAG, "Touch init failed");
        return;
    }
    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp   = disp,
        .handle = tp,
    };
    if (lvgl_port_add_touch(&touch_cfg) == NULL) {
        ESP_LOGW(TAG, "Touch: lvgl_port_add_touch failed");
    }
}

static esp_err_t bsp_set_brightness(int percent)
{
    if (percent < 0 || percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t level = (uint8_t)(percent * 255 / 100);
    return send_cmd(CMD_WRDISBV, &level, 1);
}

static esp_err_t bsp_backlight_off(void)
{
    return bsp_set_brightness(0);
}

// No exit: waking from deep sleep is a reboot, and panel_new() resets the panel.
static esp_err_t bsp_enter_sleep(void)
{
    if (s_panel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, "Panel to sleep (DISPOFF + SLPIN)");
    bsp_set_brightness(0);   // first, so the last frame does not flash
    esp_lcd_panel_disp_on_off(s_panel, false);
    return send_cmd(CMD_SLPIN, NULL, 0);
}

static lv_display_t *bsp_start(const lvgl_port_cfg_t *port_cfg, const screen_options_t *opt)
{
    if (s_panel != NULL) {
        return NULL;
    }

    esp_err_t err = lvgl_port_init(port_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "lvgl_port_init failed (%s)", esp_err_to_name(err));
        return NULL;
    }
    err = panel_new();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Panel init failed (%s)", esp_err_to_name(err));
        return NULL;
    }
    fill_black();

    // Internal DMA draw buffers: the SPI master cannot DMA from PSRAM, and a
    // PSRAM buffer made esp_lcd allocate + copy a bounce buffer per stripe.
    // The port's own buffers (draw + rotation, same size) then sit unused in PSRAM.
    void  *buf1  = NULL;
    void  *buf2  = NULL;
    size_t bytes = 0;
    const bool own_buffers = screen_alloc_draw_buffers(opt->draw_lines, &buf1, &buf2, &bytes);

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle    = s_io,
        .panel_handle = s_panel,
        .buffer_size  = BSP_LCD_H_RES * (own_buffers ? opt->draw_lines : LVGL_BUFFER_HEIGHT),
        .monochrome   = false,
        .hres         = BSP_LCD_H_RES,
        .vres         = BSP_LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_spiram = own_buffers,
            .sw_rotate   = true,   // as the BSP: no MADCTL writes from the port
            .swap_bytes  = true,
        },
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (disp == NULL) {
        ESP_LOGE(TAG, "lvgl_port_add_disp failed");
        return NULL;
    }

    lvgl_port_lock(0);
    lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    if (own_buffers) {
        lv_display_set_buffers(disp, buf1, buf2, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    }
    lvgl_port_unlock();
    if (own_buffers) {
        ESP_LOGI(TAG, "BSP driver: 2 x %u B internal DMA draw buffers (%d lines)",
                 (unsigned)bytes, opt->draw_lines);
    } else {
        ESP_LOGW(TAG, "BSP driver: internal DMA draw buffers unavailable, %d-line buffer from the port",
                 LVGL_BUFFER_HEIGHT);
    }

    touch_start(disp);
    bsp_set_brightness(100);   // as bsp_display_brightness_init()
    return disp;
}

const screen_driver_t screen_driver_bsp = {
    .name           = "bsp",
    .start          = bsp_start,
    .set_brightness = bsp_set_brightness,
    .backlight_off  = bsp_backlight_off,
    .enter_sleep    = bsp_enter_sleep,
};
