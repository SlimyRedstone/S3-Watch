/*
 * Custom driver: own QSPI transport for the AMOLED (SH8601/CO5300-class
 * controller), own LVGL display. esp_lvgl_port is kept for the LVGL task,
 * tick, lock and touch.
 *
 * Differences from the BSP path (esp_lcd panel IO + sh8601 + esp_lvgl_port):
 *   - QSPI clock from screen.c (BSP: fixed 40 MHz).
 *   - One queued transaction per command (opcode + address + data). esp_lcd
 *     sends every command as 2 polling transactions, each one first waiting
 *     for all queued DMA to finish: 5 blocking transfers per stripe.
 *   - LVGL sleeps on a semaphore while a stripe is on the wire. Without a
 *     flush-wait callback (esp_lvgl_port sets none) LVGL spins on
 *     `while(disp->flushing);`.
 *   - Optional sync to the panel's TE pin.
 *
 * Wire format (same bytes as esp_lcd in quad mode):
 *   command: [0x02][0x00 cmd 0x00][params]   everything on 1 line
 *   pixels : [0x32][0x00 2C  0x00][RGB565]   opcode/address 1 line, data 4 lines
 */
#include <string.h>
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "esp_lcd_touch.h"
#include "esp_lvgl_port.h"
#include "bsp/esp-bsp.h"   // pins, resolution
#include "bsp/touch.h"     // bsp_touch_new()
#include "screen_priv.h"

static const char *TAG = "Screen";

#define H_RES               BSP_LCD_H_RES
#define V_RES               BSP_LCD_V_RES
#define X_GAP               0x16    // panel RAM column of the first visible pixel (BSP: set_gap(0x16, 0))
#define POOL                8       // SPI transactions in flight; a flush uses 3
#define MIN_DRAW_LINES      4
#define FLUSH_TIMEOUT_MS    500
#define TE_TIMEOUT_MS       40      // ~2 panel frames at 60 Hz
#define TE_MAX_MISSES       3       // then TE sync turns itself off

#define OP_WRITE_CMD        0x02
#define OP_WRITE_PIXELS     0x32

#define CMD_SLPIN           0x10
#define CMD_SLPOUT          0x11
#define CMD_DISPOFF         0x28
#define CMD_DISPON          0x29
#define CMD_CASET           0x2A
#define CMD_RASET           0x2B
#define CMD_RAMWR           0x2C
#define CMD_TEON            0x35
#define CMD_MADCTL          0x36
#define CMD_COLMOD          0x3A
#define CMD_TE_SCANLINE     0x44
#define CMD_WRDISBV         0x51
#define CMD_WRCTRLD         0x53
#define CMD_SPI_MODE        0xC4

typedef struct {
    uint8_t  cmd;
    uint8_t  len;
    uint8_t  data[4];
    uint16_t delay_ms;
} init_cmd_t;

// MADCTL/COLMOD as sent by the sh8601 driver, then the BSP's lcd_init_cmds[].
static const init_cmd_t s_init_cmds[] = {
    {CMD_MADCTL,      1, {0x00},                   0},  // RGB order, no mirror
    {CMD_COLMOD,      1, {0x55},                   0},  // RGB565
    {CMD_SLPOUT,      0, {0},                      20},
    {CMD_SPI_MODE,    1, {0x80},                   0},
    {CMD_TE_SCANLINE, 2, {0x01, 0xD1},             0},  // TE at line 465
    {CMD_TEON,        1, {0x00},                   0},  // TE on, V-blank only
    {CMD_WRCTRLD,     1, {0x20},                   5},  // brightness control on
    {0x63,            1, {0xFF},                   5},
    {CMD_WRDISBV,     1, {0x00},                   5},
    {CMD_CASET,       4, {0x00, 0x16, 0x01, 0xAF}, 0},  // columns 22..431
    {CMD_RASET,       4, {0x00, 0x00, 0x01, 0xF5}, 0},  // rows 0..501
    {CMD_DISPON,      0, {0},                      5},
    {CMD_WRDISBV,     1, {0xFF},                   0},
};

static spi_device_handle_t s_dev;
static SemaphoreHandle_t   s_mux;          // SPI pool + queue, shared by flush and commands
static SemaphoreHandle_t   s_flush_done;   // given by the DMA-done ISR of a pixel transfer
static spi_transaction_t   s_pool[POOL];
static int                 s_head;         // next pool slot
static int                 s_inflight;     // queued, result not taken back yet
static bool                s_ready;

static SemaphoreHandle_t   s_te;
static gpio_num_t          s_te_gpio = GPIO_NUM_NC;
static bool                s_te_on;
static bool                s_frame_open;
static int                 s_te_misses;

/* ---------------------------------------------------------------------------
 * SPI transaction pool
 *
 * Transactions finish in queue order, so the in-flight slots are always the
 * last `s_inflight` ones before `s_head`: the slot at `s_head` is free as long
 * as s_inflight < POOL. Caller holds s_mux.
 * ------------------------------------------------------------------------- */

static void pool_reclaim(int need)
{
    spi_transaction_t *done;
    while (s_inflight > 0 && spi_device_get_trans_result(s_dev, &done, 0) == ESP_OK) {
        s_inflight--;
    }
    while (s_inflight > POOL - need) {
        if (spi_device_get_trans_result(s_dev, &done, portMAX_DELAY) == ESP_OK) {
            s_inflight--;
        }
    }
}

static spi_transaction_t *pool_next(void)
{
    spi_transaction_t *t = &s_pool[s_head];
    s_head = (s_head + 1) % POOL;
    memset(t, 0, sizeof(*t));
    return t;
}

static esp_err_t pool_queue(spi_transaction_t *t)
{
    esp_err_t err = spi_device_queue_trans(s_dev, t, portMAX_DELAY);
    if (err == ESP_OK) {
        s_inflight++;
    } else {
        s_head = (s_head + POOL - 1) % POOL;   // slot not used, hand it back
    }
    return err;
}

static void fill_cmd(spi_transaction_t *t, uint8_t cmd, const uint8_t *data, size_t len)
{
    t->cmd  = OP_WRITE_CMD;
    t->addr = (uint32_t)cmd << 8;
    if (len > 0) {
        t->flags  = SPI_TRANS_USE_TXDATA;
        t->length = len * 8;
        memcpy(t->tx_data, data, len);
    }
}

/* Panel command, outside of a flush. Returns once it is on the wire. */
static esp_err_t send_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    if (len > 4) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    pool_reclaim(1);
    spi_transaction_t *t = pool_next();
    fill_cmd(t, cmd, data, len);
    esp_err_t err = pool_queue(t);
    pool_reclaim(POOL);   // wait for everything queued so far, this command included
    xSemaphoreGive(s_mux);
    return err;
}

/* ---------------------------------------------------------------------------
 * Interrupts
 * ------------------------------------------------------------------------- */

// SPI post-transaction callback (ISR). Only the pixel transfer carries the display.
static void post_cb(spi_transaction_t *t)
{
    lv_display_t *disp = (lv_display_t *)t->user;
    if (disp == NULL) {
        return;
    }
    lv_display_flush_ready(disp);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flush_done, &woken);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void IRAM_ATTR te_isr(void *arg)
{
    (void)arg;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_te, &woken);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void te_init(int gpio)
{
    const gpio_num_t pin = (gpio_num_t)gpio;
    s_te = xSemaphoreCreateBinary();
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode         = GPIO_MODE_INPUT,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = (s_te != NULL) ? gpio_config(&io) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = gpio_install_isr_service(0);
        if (err == ESP_ERR_INVALID_STATE) {
            err = ESP_OK;   // already installed (touch, wake buttons)
        }
    }
    if (err == ESP_OK) {
        err = gpio_isr_handler_add(pin, te_isr, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "TE sync unavailable (%s)", esp_err_to_name(err));
        return;
    }
    gpio_set_intr_type(pin, GPIO_INTR_POSEDGE);
    gpio_intr_disable(pin);   // only armed while waiting
    s_te_gpio = pin;
    s_te_on   = true;
}

// Interrupt armed only while waiting: no 60 Hz wake-ups the rest of the time.
static void te_wait(void)
{
    xSemaphoreTake(s_te, 0);   // drop a stale pulse
    gpio_intr_enable(s_te_gpio);
    const bool got = (xSemaphoreTake(s_te, pdMS_TO_TICKS(TE_TIMEOUT_MS)) == pdTRUE);
    gpio_intr_disable(s_te_gpio);

    if (got) {
        s_te_misses = 0;
    } else if (++s_te_misses >= TE_MAX_MISSES) {
        s_te_on = false;
        ESP_LOGW(TAG, "No TE pulse on GPIO%d, TE sync off", (int)s_te_gpio);
    }
}

/* ---------------------------------------------------------------------------
 * LVGL display callbacks
 * ------------------------------------------------------------------------- */

// The controller wants even start / odd end coordinates (2-pixel granularity).
static void rounder_cb(lv_event_t *e)
{
    lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    const uint32_t count = lv_area_get_size(area);
    lv_draw_sw_rgb565_swap(px, count);   // the panel takes big-endian RGB565

    if (s_te_on && !s_frame_open) {
        te_wait();
    }
    s_frame_open = !lv_display_flush_is_last(disp);

    const int x1 = area->x1 + X_GAP;
    const int x2 = area->x2 + X_GAP;
    const int y1 = area->y1;
    const int y2 = area->y2;
    const uint8_t caset[4] = { (uint8_t)(x1 >> 8), (uint8_t)x1, (uint8_t)(x2 >> 8), (uint8_t)x2 };
    const uint8_t raset[4] = { (uint8_t)(y1 >> 8), (uint8_t)y1, (uint8_t)(y2 >> 8), (uint8_t)y2 };

    xSemaphoreTake(s_flush_done, 0);   // drop a token nobody waited for

    xSemaphoreTake(s_mux, portMAX_DELAY);
    pool_reclaim(3);

    spi_transaction_t *t = pool_next();
    fill_cmd(t, CMD_CASET, caset, sizeof(caset));
    esp_err_t err = pool_queue(t);

    if (err == ESP_OK) {
        t = pool_next();
        fill_cmd(t, CMD_RASET, raset, sizeof(raset));
        err = pool_queue(t);
    }
    if (err == ESP_OK) {
        t = pool_next();
        t->cmd       = OP_WRITE_PIXELS;
        t->addr      = (uint32_t)CMD_RAMWR << 8;
        t->flags     = SPI_TRANS_MODE_QIO;
        t->tx_buffer = px;
        t->length    = count * 16;
        t->user      = disp;   // post_cb: flush done
        err = pool_queue(t);
    }
    xSemaphoreGive(s_mux);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Flush failed (%s)", esp_err_to_name(err));
        lv_display_flush_ready(disp);
    }
}

// Called by LVGL instead of spinning on disp->flushing.
static void flush_wait_cb(lv_display_t *disp)
{
    (void)disp;
    if (xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(FLUSH_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "Flush timeout");
    }
}

/* ---------------------------------------------------------------------------
 * Bring-up
 * ------------------------------------------------------------------------- */

static esp_err_t bus_init(size_t max_transfer, int mhz)
{
    const spi_bus_config_t bus = {
        .data0_io_num    = BSP_LCD_DATA0,
        .data1_io_num    = BSP_LCD_DATA1,
        .sclk_io_num     = BSP_LCD_PCLK,
        .data2_io_num    = BSP_LCD_DATA2,
        .data3_io_num    = BSP_LCD_DATA3,
        .data4_io_num    = -1,
        .data5_io_num    = -1,
        .data6_io_num    = -1,
        .data7_io_num    = -1,
        .max_transfer_sz = (int)max_transfer,
    };
    esp_err_t err = spi_bus_initialize(BSP_LCD_SPI_NUM, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        return err;
    }

    const spi_device_interface_config_t dev = {
        .command_bits   = 8,
        .address_bits   = 24,
        .mode           = 0,
        .clock_speed_hz = mhz * 1000 * 1000,
        .spics_io_num   = BSP_LCD_CS,
        .flags          = SPI_DEVICE_HALFDUPLEX,
        .queue_size     = POOL,
        .post_cb        = post_cb,
    };
    return spi_bus_add_device(BSP_LCD_SPI_NUM, &dev, &s_dev);
}

static esp_err_t panel_init(void)
{
    // Hardware reset, same timing as the sh8601 driver.
    const gpio_config_t rst = {
        .pin_bit_mask = 1ULL << BSP_LCD_RST,
        .mode         = GPIO_MODE_OUTPUT,
    };
    gpio_config(&rst);
    gpio_set_level(BSP_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(BSP_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(15));

    for (size_t i = 0; i < sizeof(s_init_cmds) / sizeof(s_init_cmds[0]); i++) {
        const init_cmd_t *c = &s_init_cmds[i];
        esp_err_t err = send_cmd(c->cmd, c->data, c->len);
        if (err != ESP_OK) {
            return err;
        }
        if (c->delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
        }
    }
    return ESP_OK;
}

static esp_err_t custom_set_brightness(int percent)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (percent < 0 || percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t level = (uint8_t)(percent * 255 / 100);
    return send_cmd(CMD_WRDISBV, &level, 1);
}

static esp_err_t custom_backlight_off(void)
{
    return custom_set_brightness(0);
}

static esp_err_t custom_enter_sleep(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, "Panel to sleep (DISPOFF + SLPIN)");
    custom_set_brightness(0);   // first, so the last frame does not flash
    send_cmd(CMD_DISPOFF, NULL, 0);
    return send_cmd(CMD_SLPIN, NULL, 0);
}

static lv_display_t *custom_start(const lvgl_port_cfg_t *port_cfg, const screen_options_t *opt)
{
    if (s_ready) {
        return NULL;
    }

    void  *buf1  = NULL;
    void  *buf2  = NULL;
    size_t bytes = 0;
    int    lines = opt->draw_lines;
    while (!screen_alloc_draw_buffers(lines, &buf1, &buf2, &bytes)) {
        if (lines / 2 < MIN_DRAW_LINES) {
            ESP_LOGE(TAG, "No internal DMA RAM for the draw buffers");
            return NULL;
        }
        lines /= 2;
    }

    s_mux        = xSemaphoreCreateMutex();
    s_flush_done = xSemaphoreCreateBinary();
    if (s_mux == NULL || s_flush_done == NULL) {
        ESP_LOGE(TAG, "No memory for semaphores");
        return NULL;
    }

    // LVGL task, tick and lock first (lv_init() runs there), as the BSP does.
    esp_err_t err = lvgl_port_init(port_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "lvgl_port_init failed (%s)", esp_err_to_name(err));
        return NULL;
    }

    err = bus_init(bytes, opt->qspi_mhz);
    if (err == ESP_OK) {
        err = panel_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Panel init failed (%s)", esp_err_to_name(err));
        return NULL;
    }
    s_ready = true;

    if (opt->te_sync) {
        te_init(opt->te_gpio);
    }

    lvgl_port_lock(0);
    lv_display_t *disp = lv_display_create(H_RES, V_RES);
    if (disp != NULL) {
        lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(disp, buf1, buf2, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(disp, flush_cb);
        lv_display_set_flush_wait_cb(disp, flush_wait_cb);
        lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    }
    lvgl_port_unlock();
    if (disp == NULL) {
        ESP_LOGE(TAG, "lv_display_create failed");
        return NULL;
    }

    esp_lcd_touch_handle_t tp = NULL;
    if (bsp_touch_new(NULL, &tp) == ESP_OK && tp != NULL) {
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp   = disp,
            .handle = tp,
        };
        if (lvgl_port_add_touch(&touch_cfg) == NULL) {
            ESP_LOGW(TAG, "Touch: lvgl_port_add_touch failed");
        }
    } else {
        ESP_LOGW(TAG, "Touch init failed");
    }

    custom_set_brightness(100);   // same as bsp_display_brightness_init()

    ESP_LOGI(TAG, "Custom driver: QSPI %d MHz, 2 x %u B draw buffers (%d lines), TE sync %s",
             opt->qspi_mhz, (unsigned)bytes, lines, s_te_on ? "on" : "off");
    return disp;
}

const screen_driver_t screen_driver_custom = {
    .name           = "custom",
    .start          = custom_start,
    .set_brightness = custom_set_brightness,
    .backlight_off  = custom_backlight_off,
    .enter_sleep    = custom_enter_sleep,
};
