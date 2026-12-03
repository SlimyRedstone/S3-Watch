/*
 * LVGL software-renderer hooks (LV_DRAW_SW_ASM_CUSTOM_INCLUDE = "screen_simd.h").
 *
 * Included by LVGL's own blend sources. The hooks are always compiled in; each
 * one returns LV_RESULT_INVALID while SIMD is off (SCREEN_SIMD in screen.c),
 * and LVGL then runs its C code. Toggling SIMD never recompiles LVGL.
 *
 * LVGL calls the hooks only for opaque, unmasked fills and RGB565 copies
 * (mask == NULL && opa >= LV_OPA_MAX).
 */
#pragma once

#include "sdkconfig.h"

#if CONFIG_LV_DRAW_SW_ASM_CUSTOM && CONFIG_IDF_TARGET_ESP32S3

#ifdef __cplusplus
extern "C" {
#endif

lv_result_t screen_simd_fill_rgb565(lv_draw_sw_blend_fill_dsc_t *dsc);
lv_result_t screen_simd_fill_argb8888(lv_draw_sw_blend_fill_dsc_t *dsc);
lv_result_t screen_simd_blit_rgb565(lv_draw_sw_blend_image_dsc_t *dsc);

#ifdef __cplusplus
}
#endif

#define LV_DRAW_SW_COLOR_BLEND_TO_RGB565(dsc)           screen_simd_fill_rgb565(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_ARGB8888(dsc)         screen_simd_fill_argb8888(dsc)
#define LV_DRAW_SW_RGB565_BLEND_NORMAL_TO_RGB565(dsc)   screen_simd_blit_rgb565(dsc)

#endif
