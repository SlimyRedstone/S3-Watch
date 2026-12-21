/*
 * Screen: display bring-up and panel control, with two interchangeable drivers.
 *
 *   SCREEN_DRIVER at the top of components/Screen/screen.c
 *     - SCREEN_DRIVER_BSP   : esp_lcd SH8601 driver + esp_lvgl_port, set up as the Waveshare BSP does (screen_bsp.c)
 *     - SCREEN_DRIVER_CUSTOM: own QSPI driver in this component (screen_custom.c)
 *   Both are compiled in; changing the define recompiles screen.c only.
 *
 * Both drivers keep esp_lvgl_port for the LVGL task, tick and lock, so
 * bsp_display_lock()/bsp_display_unlock() work the same with either one.
 * Panel commands (brightness, sleep) must go through this API, not through
 * bsp_display_*(): the BSP's display is never started, its functions do nothing.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "esp_lvgl_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts LVGL (task, tick, lock), the panel, the draw buffers and touch.
 * Call once, from the core the LVGL task and the display interrupts should
 * live on. Returns NULL on failure.
 */
lv_display_t *screen_start(const lvgl_port_cfg_t *port_cfg);

/** Panel brightness, 0..100 (command 0x51). ESP_ERR_INVALID_STATE before screen_start(). */
esp_err_t screen_set_brightness(int percent);

/** Brightness 0. The panel keeps running. */
esp_err_t screen_backlight_off(void);

/**
 * Brightness 0, DISPOFF, SLPIN. No exit function: waking from deep sleep is
 * a reboot, and screen_start() hardware-resets the panel.
 * ESP_ERR_INVALID_STATE before screen_start().
 */
esp_err_t screen_enter_sleep(void);

/** "bsp" or "custom". */
const char *screen_driver_name(void);

#ifdef __cplusplus
}
#endif
