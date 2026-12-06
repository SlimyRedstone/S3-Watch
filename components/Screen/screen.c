/*
 * Screen: driver selection and dispatch.
 *
 * Both drivers are always compiled in; the one below is picked at boot.
 * Change a value here and rebuild: only this file recompiles (no sdkconfig.h,
 * no LVGL rebuild).
 */

/* ======================= Screen settings ======================= */

#define SCREEN_DRIVER_BSP      0   // Waveshare BSP + esp_lvgl_port (as before components/Screen)
#define SCREEN_DRIVER_CUSTOM   1   // components/Screen/screen_custom.c

#define SCREEN_DRIVER          SCREEN_DRIVER_BSP

// Draw buffers, both drivers: 2 x 410 x lines x 2 bytes of internal DMA RAM (16 = 2 x 13.1 KB).
#define SCREEN_DRAW_LINES      16

// ESP32-S3 SIMD fills / image copies, either driver. Default: on with the custom driver only.
#define SCREEN_SIMD            (SCREEN_DRIVER == SCREEN_DRIVER_CUSTOM)

// Custom driver only.
#define SCREEN_QSPI_MHZ        80  // BSP: 40. Back to 40 if the picture is noisy.
#define SCREEN_TE_SYNC         0   // 1: start each frame on the panel TE pulse (up to ~17 ms wait per frame)
#define SCREEN_TE_GPIO         13  // schematic: LCD_TE

/* =============================================================== */

#include <string.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "bsp/esp-bsp.h"
#include "screen.h"
#include "screen_priv.h"

#if SCREEN_DRIVER != SCREEN_DRIVER_BSP && SCREEN_DRIVER != SCREEN_DRIVER_CUSTOM
#error "SCREEN_DRIVER must be SCREEN_DRIVER_BSP or SCREEN_DRIVER_CUSTOM"
#endif

// The SIMD sources are built when LVGL's asm mode is CUSTOM on an ESP32-S3 (CMakeLists.txt).
#define SCREEN_SIMD_BUILT (CONFIG_LV_DRAW_SW_ASM_CUSTOM && CONFIG_IDF_TARGET_ESP32S3)

static const char *TAG = "Screen";

static const screen_driver_t *s_drv;   // NULL until screen_start()

static const char *simd_apply(void)
{
#if SCREEN_SIMD_BUILT
    screen_simd_enable(SCREEN_SIMD);
    if (!SCREEN_SIMD) {
        return "off";
    }
    if (strcmp(CONFIG_LV_DRAW_SW_ASM_CUSTOM_INCLUDE, "screen_simd.h") != 0) {
        return "off (LVGL asm include is not screen_simd.h)";
    }
    return "on";
#else
    return SCREEN_SIMD ? "off (LVGL asm mode is not CUSTOM)" : "off";
#endif
}

lv_display_t *screen_start(const lvgl_port_cfg_t *port_cfg)
{
    if (port_cfg == NULL || s_drv != NULL) {
        return NULL;
    }

    const screen_driver_t *drv = (SCREEN_DRIVER == SCREEN_DRIVER_CUSTOM) ? &screen_driver_custom
                                                                          : &screen_driver_bsp;
    const screen_options_t opt = {
        .draw_lines = SCREEN_DRAW_LINES,
        .qspi_mhz   = SCREEN_QSPI_MHZ,
        .te_sync    = SCREEN_TE_SYNC,
        .te_gpio    = SCREEN_TE_GPIO,
    };

    const char *simd = simd_apply();   // before the first frame is rendered

    lv_display_t *disp = drv->start(port_cfg, &opt);
    if (disp == NULL) {
        ESP_LOGE(TAG, "%s driver failed to start", drv->name);
        return NULL;
    }
    s_drv = drv;
    ESP_LOGI(TAG, "Driver: %s, SIMD %s", drv->name, simd);
    return disp;
}

esp_err_t screen_set_brightness(int percent)
{
    return (s_drv != NULL) ? s_drv->set_brightness(percent) : ESP_ERR_INVALID_STATE;
}

esp_err_t screen_backlight_off(void)
{
    return (s_drv != NULL) ? s_drv->backlight_off() : ESP_ERR_INVALID_STATE;
}

esp_err_t screen_enter_sleep(void)
{
    return (s_drv != NULL) ? s_drv->enter_sleep() : ESP_ERR_INVALID_STATE;
}

const char *screen_driver_name(void)
{
    return (SCREEN_DRIVER == SCREEN_DRIVER_CUSTOM) ? screen_driver_custom.name : screen_driver_bsp.name;
}

bool screen_alloc_draw_buffers(int lines, void **buf1, void **buf2, size_t *bytes)
{
    // RGB565. Internal SRAM: the SPI DMA cannot read PSRAM directly, and
    // rendering into PSRAM is slower (cache).
    const size_t   size = (size_t)BSP_LCD_H_RES * lines * sizeof(uint16_t);
    const uint32_t caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

    void *b1 = heap_caps_aligned_alloc(64, size, caps);
    void *b2 = heap_caps_aligned_alloc(64, size, caps);
    if (b1 == NULL || b2 == NULL) {
        heap_caps_free(b1);
        heap_caps_free(b2);
        return false;
    }
    *buf1  = b1;
    *buf2  = b2;
    *bytes = size;
    return true;
}
