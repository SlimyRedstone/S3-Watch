#ifndef EEZ_LVGL_UI_FONTS_H
#define EEZ_LVGL_UI_FONTS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t ClockApp_ui_font_manrope_96_1bpp;
extern const lv_font_t ClockApp_ui_font_poppins_20_1bpp;

#ifndef EXT_FONT_DESC_T
#define EXT_FONT_DESC_T
typedef struct _ext_font_desc_t {
    const char *name;
    const void *font_ptr;
} ClockApp_ext_font_desc_t;
#endif

extern ClockApp_ext_font_desc_t ClockApp_fonts[];

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_FONTS_H*/