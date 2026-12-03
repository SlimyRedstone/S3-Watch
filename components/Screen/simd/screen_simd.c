/*
 * C side of the ESP32-S3 SIMD blend routines.
 *
 * The .S files are esp_lvgl_port 2.4.4 (src/lvgl9/simd, Apache-2.0) with the
 * exported names changed. esp_lvgl_port only builds them for LVGL 9.1; in 9.2
 * only the descriptor type names changed (_lv_draw_sw_blend_*_dsc_t ->
 * lv_draw_sw_blend_*_dsc_t). The asm reads its own asm_dsc_t, filled here.
 */
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "src/draw/sw/blend/lv_draw_sw_blend_private.h"
#include "screen_simd.h"
#include "screen_priv.h"

// Layout read by the asm (offsets in the .S comments). Do not reorder.
typedef struct {
    uint32_t        opa;
    void           *dst_buf;
    uint32_t        dst_w;
    uint32_t        dst_h;
    uint32_t        dst_stride;
    const void     *src_buf;
    uint32_t        src_stride;
    const lv_opa_t *mask_buf;
    uint32_t        mask_stride;
} asm_dsc_t;

extern int screen_asm_fill_rgb565(asm_dsc_t *dsc);
extern int screen_asm_fill_argb8888(asm_dsc_t *dsc);
extern int screen_asm_blit_rgb565(asm_dsc_t *dsc);

// Set once by screen_start(), before LVGL renders its first frame.
static bool s_enabled;

void screen_simd_enable(bool on)
{
    s_enabled = on;
}

lv_result_t screen_simd_fill_rgb565(lv_draw_sw_blend_fill_dsc_t *dsc)
{
    if (!s_enabled) {
        return LV_RESULT_INVALID;   // LVGL's C fill
    }
    asm_dsc_t a = {
        .dst_buf    = dsc->dest_buf,
        .dst_w      = (uint32_t)dsc->dest_w,
        .dst_h      = (uint32_t)dsc->dest_h,
        .dst_stride = (uint32_t)dsc->dest_stride,
        .src_buf    = &dsc->color,
    };
    return (lv_result_t)screen_asm_fill_rgb565(&a);
}

lv_result_t screen_simd_fill_argb8888(lv_draw_sw_blend_fill_dsc_t *dsc)
{
    if (!s_enabled) {
        return LV_RESULT_INVALID;
    }
    asm_dsc_t a = {
        .dst_buf    = dsc->dest_buf,
        .dst_w      = (uint32_t)dsc->dest_w,
        .dst_h      = (uint32_t)dsc->dest_h,
        .dst_stride = (uint32_t)dsc->dest_stride,
        .src_buf    = &dsc->color,
    };
    return (lv_result_t)screen_asm_fill_argb8888(&a);
}

lv_result_t screen_simd_blit_rgb565(lv_draw_sw_blend_image_dsc_t *dsc)
{
    if (!s_enabled) {
        return LV_RESULT_INVALID;
    }
    asm_dsc_t a = {
        .dst_buf    = dsc->dest_buf,
        .dst_w      = (uint32_t)dsc->dest_w,
        .dst_h      = (uint32_t)dsc->dest_h,
        .dst_stride = (uint32_t)dsc->dest_stride,
        .src_buf    = dsc->src_buf,
        .src_stride = (uint32_t)dsc->src_stride,
    };
    return (lv_result_t)screen_asm_blit_rgb565(&a);
}
