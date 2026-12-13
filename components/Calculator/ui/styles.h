#ifndef EEZ_LVGL_UI_STYLES_H
#define EEZ_LVGL_UI_STYLES_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

// Style: buttons
lv_style_t *get_style_buttons_ITEMS_DEFAULT();
lv_style_t *get_style_buttons_ITEMS_PRESSED();
lv_style_t *get_style_buttons_MAIN_DEFAULT();
void Calculator_add_style_buttons(lv_obj_t *obj);
void Calculator_remove_style_buttons(lv_obj_t *obj);

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_STYLES_H*/