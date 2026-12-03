/*
 * BSP driver: the Waveshare BSP + esp_lvgl_port, as before this component.
 */
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "screen_priv.h"

static const char *TAG = "Screen";

static lv_display_t *bsp_start(const lvgl_port_cfg_t *port_cfg, const screen_options_t *opt)
{
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = *port_cfg,
    };
    lv_display_t *disp = bsp_display_start_with_config(&cfg);
    if (disp == NULL) {
        return NULL;
    }

    // Move LVGL onto internal, DMA-capable draw buffers.
    //
    // The BSP hard-codes one 410x50 px draw buffer allocated with plain malloc,
    // which lands in PSRAM. The SPI master does not treat PSRAM as DMA-capable
    // (esp_ptr_dma_capable() = internal SRAM only), so for EVERY flush it did
    // heap_caps_aligned_alloc(<stripe bytes>, MALLOC_CAP_DMA) + memcpy, up to
    // 41 kB of contiguous internal RAM per stripe, freed again in the DMA-done
    // ISR. As soon as BLE (or anything else) fragments the internal heap that
    // allocation fails with ESP_ERR_NO_MEM, esp_lcd logs
    //   panel_io_spi_tx_color(395): spi transmit (queue) color failed
    // once per stripe and the frame is torn.
    //
    // Two internal buffers (allocated once at boot) are handed to the DMA
    // directly. Double buffering lets LVGL render stripe N+1 while stripe N is
    // on the wire. The BSP's PSRAM buffer is simply unused.
    void  *buf1  = NULL;
    void  *buf2  = NULL;
    size_t bytes = 0;
    if (screen_alloc_draw_buffers(opt->draw_lines, &buf1, &buf2, &bytes)) {
        lvgl_port_lock(0);
        lv_display_set_buffers(disp, buf1, buf2, bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
        lvgl_port_unlock();
        ESP_LOGI(TAG, "BSP driver: 2 x %u B internal DMA draw buffers (%d lines)",
                 (unsigned)bytes, opt->draw_lines);
    } else {
        ESP_LOGW(TAG, "BSP driver: internal DMA draw buffers unavailable, keeping the BSP PSRAM buffer");
    }
    return disp;
}

const screen_driver_t screen_driver_bsp = {
    .name           = "bsp",
    .start          = bsp_start,
    .set_brightness = bsp_display_brightness_set,
    .backlight_off  = bsp_display_backlight_off,
    .enter_sleep    = bsp_display_enter_sleep,
};
