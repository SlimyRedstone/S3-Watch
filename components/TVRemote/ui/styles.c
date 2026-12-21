#include "styles.h"
#include "images.h"
#include "fonts.h"

#include "ui.h"
#include "screens.h"

//
// Style: matrix_styling
//

void TVRemote_init_style_matrix_styling_MAIN_DEFAULT(lv_style_t *style) {
    lv_style_set_bg_opa(style, 50);
    lv_style_set_border_opa(style, 0);
};

lv_style_t *get_style_matrix_styling_MAIN_DEFAULT() {
    static lv_style_t *style;
    if (!style) {
        style = (lv_style_t *)lv_malloc(sizeof(lv_style_t));
        lv_style_init(style);
        TVRemote_init_style_matrix_styling_MAIN_DEFAULT(style);
    }
    return style;
};

void TVRemote_init_style_matrix_styling_ITEMS_DEFAULT(lv_style_t *style) {
    lv_style_set_radius(style, 3);
    lv_style_set_clip_corner(style, false);
    lv_style_set_text_font(style, &lv_font_montserrat_36);
    lv_style_set_bg_opa(style, 100);
    lv_style_set_text_opa(style, 255);
};

lv_style_t *get_style_matrix_styling_ITEMS_DEFAULT() {
    static lv_style_t *style;
    if (!style) {
        style = (lv_style_t *)lv_malloc(sizeof(lv_style_t));
        lv_style_init(style);
        TVRemote_init_style_matrix_styling_ITEMS_DEFAULT(style);
    }
    return style;
};

void TVRemote_add_style_matrix_styling(lv_obj_t *obj) {
    (void)obj;
    lv_obj_add_style(obj, get_style_matrix_styling_MAIN_DEFAULT(), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_add_style(obj, get_style_matrix_styling_ITEMS_DEFAULT(), LV_PART_ITEMS | LV_STATE_DEFAULT);
};

void TVRemote_remove_style_matrix_styling(lv_obj_t *obj) {
    (void)obj;
    lv_obj_remove_style(obj, get_style_matrix_styling_MAIN_DEFAULT(), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_remove_style(obj, get_style_matrix_styling_ITEMS_DEFAULT(), LV_PART_ITEMS | LV_STATE_DEFAULT);
};

//
//
//

void TVRemote_add_style(lv_obj_t *obj, int32_t styleIndex) {
    typedef void (*AddStyleFunc)(lv_obj_t *obj);
    static const AddStyleFunc TVRemote_add_style_funcs[] = {
        TVRemote_add_style_matrix_styling,
    };
    TVRemote_add_style_funcs[styleIndex](obj);
}

void TVRemote_remove_style(lv_obj_t *obj, int32_t styleIndex) {
    typedef void (*RemoveStyleFunc)(lv_obj_t *obj);
    static const RemoveStyleFunc TVRemote_remove_style_funcs[] = {
        TVRemote_remove_style_matrix_styling,
    };
    TVRemote_remove_style_funcs[styleIndex](obj);
}