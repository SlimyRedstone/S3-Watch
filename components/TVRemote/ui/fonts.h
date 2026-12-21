#ifndef EEZ_LVGL_UI_FONTS_H
#define EEZ_LVGL_UI_FONTS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t TVRemote_ui_font_mplus_rounded_48_1bpp;
extern const lv_font_t TVRemote_ui_font_mplus_rounded_36_1bpp;

#ifndef EXT_FONT_DESC_T
#define EXT_FONT_DESC_T
typedef struct _ext_font_desc_t {
    const char *name;
    const void *font_ptr;
} TVRemote_ext_font_desc_t;
#endif

extern TVRemote_ext_font_desc_t TVRemote_fonts[];

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_FONTS_H*/