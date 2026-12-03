#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_lvgl_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Settings handed to the drivers (values set at the top of screen.c). */
typedef struct {
    int  draw_lines;    // both drivers
    int  qspi_mhz;      // custom driver
    bool te_sync;       // custom driver
    int  te_gpio;       // custom driver
} screen_options_t;

/* One per driver: screen_driver_bsp (screen_bsp.c), screen_driver_custom (screen_custom.c). */
typedef struct {
    const char   *name;
    lv_display_t *(*start)(const lvgl_port_cfg_t *port_cfg, const screen_options_t *opt);
    esp_err_t     (*set_brightness)(int percent);
    esp_err_t     (*backlight_off)(void);
    esp_err_t     (*enter_sleep)(void);
} screen_driver_t;

extern const screen_driver_t screen_driver_bsp;
extern const screen_driver_t screen_driver_custom;

/**
 * Two internal, DMA-capable RGB565 draw buffers of 410 x `lines` pixels.
 * False (and nothing allocated) if internal RAM is short.
 */
bool screen_alloc_draw_buffers(int lines, void **buf1, void **buf2, size_t *bytes);

/* simd/screen_simd.c: LVGL hooks fall back to LVGL's C code while off. */
void screen_simd_enable(bool on);

#ifdef __cplusplus
}
#endif
