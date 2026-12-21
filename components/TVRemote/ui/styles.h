#ifndef EEZ_LVGL_UI_STYLES_H
#define EEZ_LVGL_UI_STYLES_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

// Style: matrix_styling
lv_style_t *get_style_matrix_styling_MAIN_DEFAULT();
lv_style_t *get_style_matrix_styling_ITEMS_DEFAULT();
void TVRemote_add_style_matrix_styling(lv_obj_t *obj);
void TVRemote_remove_style_matrix_styling(lv_obj_t *obj);

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_STYLES_H*/