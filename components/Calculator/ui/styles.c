#include "styles.h"
#include "images.h"
#include "fonts.h"

#include "ui.h"
#include "screens.h"

//
// Style: buttons
//

void Calculator_init_style_buttons_ITEMS_DEFAULT(lv_style_t *style) {
    lv_style_set_bg_opa(style, 255);
    lv_style_set_bg_color(style, lv_color_hex(0x00377b));
    lv_style_set_border_color(style, lv_color_hex(0x000000));
    lv_style_set_border_opa(style, 100);
    lv_style_set_border_side(style, LV_BORDER_SIDE_BOTTOM|LV_BORDER_SIDE_LEFT);
    lv_style_set_border_width(style, 3);
    lv_style_set_text_font(style, &lv_font_montserrat_36);
    lv_style_set_text_align(style, LV_TEXT_ALIGN_CENTER);
    lv_style_set_text_opa(style, 255);
    lv_style_set_text_color(style, lv_color_hex(0xffffff));
    lv_style_set_clip_corner(style, true);
    lv_style_set_radius(style, 14);
};

lv_style_t *get_style_buttons_ITEMS_DEFAULT() {
    static lv_style_t *style;
    if (!style) {
        style = (lv_style_t *)lv_malloc(sizeof(lv_style_t));
        lv_style_init(style);
        Calculator_init_style_buttons_ITEMS_DEFAULT(style);
    }
    return style;
};

void Calculator_init_style_buttons_ITEMS_PRESSED(lv_style_t *style) {
    lv_style_set_bg_color(style, lv_color_hex(0x0091b8));
    lv_style_set_bg_opa(style, 255);
    lv_style_set_border_side(style, LV_BORDER_SIDE_FULL);
    lv_style_set_border_width(style, 3);
    lv_style_set_border_opa(style, 100);
    lv_style_set_border_color(style, lv_color_hex(0x000000));
};

lv_style_t *get_style_buttons_ITEMS_PRESSED() {
    static lv_style_t *style;
    if (!style) {
        style = (lv_style_t *)lv_malloc(sizeof(lv_style_t));
        lv_style_init(style);
        Calculator_init_style_buttons_ITEMS_PRESSED(style);
    }
    return style;
};

void Calculator_init_style_buttons_MAIN_DEFAULT(lv_style_t *style) {
    lv_style_set_bg_opa(style, 0);
    lv_style_set_border_width(style, 0);
};

lv_style_t *get_style_buttons_MAIN_DEFAULT() {
    static lv_style_t *style;
    if (!style) {
        style = (lv_style_t *)lv_malloc(sizeof(lv_style_t));
        lv_style_init(style);
        Calculator_init_style_buttons_MAIN_DEFAULT(style);
    }
    return style;
};

void Calculator_add_style_buttons(lv_obj_t *obj) {
    (void)obj;
    lv_obj_add_style(obj, get_style_buttons_ITEMS_DEFAULT(), LV_PART_ITEMS | LV_STATE_DEFAULT);
    lv_obj_add_style(obj, get_style_buttons_ITEMS_PRESSED(), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_add_style(obj, get_style_buttons_MAIN_DEFAULT(), LV_PART_MAIN | LV_STATE_DEFAULT);
};

void Calculator_remove_style_buttons(lv_obj_t *obj) {
    (void)obj;
    lv_obj_remove_style(obj, get_style_buttons_ITEMS_DEFAULT(), LV_PART_ITEMS | LV_STATE_DEFAULT);
    lv_obj_remove_style(obj, get_style_buttons_ITEMS_PRESSED(), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_remove_style(obj, get_style_buttons_MAIN_DEFAULT(), LV_PART_MAIN | LV_STATE_DEFAULT);
};

//
//
//

void Calculator_add_style(lv_obj_t *obj, int32_t styleIndex) {
    typedef void (*AddStyleFunc)(lv_obj_t *obj);
    static const AddStyleFunc Calculator_add_style_funcs[] = {
        Calculator_add_style_buttons,
    };
    Calculator_add_style_funcs[styleIndex](obj);
}

void Calculator_remove_style(lv_obj_t *obj, int32_t styleIndex) {
    typedef void (*RemoveStyleFunc)(lv_obj_t *obj);
    static const RemoveStyleFunc Calculator_remove_style_funcs[] = {
        Calculator_remove_style_buttons,
    };
    Calculator_remove_style_funcs[styleIndex](obj);
}