#include <string.h>

#include "screens.h"
#include "images.h"
#include "fonts.h"
#include "actions.h"
#include "vars.h"
#include "styles.h"
#include "ui.h"

#include <string.h>

TVRemote_objects_t TVRemote_objects;

//
// Event handlers
//

lv_obj_t *TVRemote_tick_value_change_obj;

//
// Screens
//

void TVRemote_create_screen_main() {
    lv_obj_t *obj = lv_obj_create(0);
    TVRemote_objects.main = obj;
    lv_obj_set_pos(obj, 0, 0);
    lv_obj_set_size(obj, 410, 502);
    {
        lv_obj_t *parent_obj = obj;
        {
            // main_container
            lv_obj_t *obj = lv_obj_create(parent_obj);
            TVRemote_objects.main_container = obj;
            lv_obj_set_pos(obj, LV_PCT(0), LV_PCT(0));
            lv_obj_set_size(obj, LV_PCT(100), LV_PCT(100));
            lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_radius(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_bg_color(obj, lv_color_hex(0x080808), LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DEFAULT);
            {
                lv_obj_t *parent_obj = obj;
                {
                    // power_button
                    lv_obj_t *obj = lv_button_create(parent_obj);
                    TVRemote_objects.power_button = obj;
                    lv_obj_set_pos(obj, 173, LV_PCT(10));
                    lv_obj_set_size(obj, 64, 64);
                    lv_obj_add_event_cb(obj, action_button_handler, LV_EVENT_LONG_PRESSED, (void *)0);
                    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE|LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_SCROLL_CHAIN_HOR|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_ON_FOCUS|LV_OBJ_FLAG_SCROLL_WITH_ARROW|LV_OBJ_FLAG_SNAPPABLE);
                    lv_obj_set_style_bg_image_src(obj, &TVRemote_img_power_button_icon, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_bg_image_src(obj, &TVRemote_img_power_button_off_icon, LV_PART_MAIN | LV_STATE_DISABLED);
                    lv_obj_set_style_bg_image_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                    lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DISABLED);
                    lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                }
                {
                    // buttons_container
                    lv_obj_t *obj = lv_obj_create(parent_obj);
                    TVRemote_objects.buttons_container = obj;
                    lv_obj_set_pos(obj, 85, 129);
                    lv_obj_set_size(obj, 240, 80);
                    lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_radius(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_layout(obj, LV_LAYOUT_FLEX, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_flow(obj, LV_FLEX_FLOW_ROW, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_main_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_cross_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_track_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                    {
                        lv_obj_t *parent_obj = obj;
                        {
                            // menu_button
                            lv_obj_t *obj = lv_button_create(parent_obj);
                            TVRemote_objects.menu_button = obj;
                            lv_obj_set_pos(obj, 155, 128);
                            lv_obj_set_size(obj, 100, 50);
                            lv_obj_add_event_cb(obj, action_button_handler, LV_EVENT_PRESSED, (void *)1);
                            lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE|LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_SCROLL_CHAIN_HOR|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_ON_FOCUS|LV_OBJ_FLAG_SCROLL_WITH_ARROW|LV_OBJ_FLAG_SNAPPABLE);
                            lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_color(obj, lv_color_hex(0x1a1a1a), LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_grad_color(obj, lv_color_hex(0x111111), LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_grad_stop(obj, 255, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_color(obj, lv_color_hex(0x2f3237), LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_opa(obj, 80, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_width(obj, 2, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DISABLED);
                            lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                            {
                                lv_obj_t *parent_obj = obj;
                                {
                                    lv_obj_t *obj = lv_label_create(parent_obj);
                                    TVRemote_objects.obj0 = obj;
                                    lv_obj_set_pos(obj, 0, 0);
                                    lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
                                    lv_obj_set_style_align(obj, LV_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_text_color(obj, lv_color_hex(0xff7817), LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_text_font(obj, &lv_font_montserrat_20, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_label_set_text_static(obj, "Menu");
                                }
                            }
                        }
                        {
                            // back_button
                            lv_obj_t *obj = lv_button_create(parent_obj);
                            TVRemote_objects.back_button = obj;
                            lv_obj_set_pos(obj, 26, 12);
                            lv_obj_set_size(obj, 100, 50);
                            lv_obj_add_event_cb(obj, action_button_handler, LV_EVENT_PRESSED, (void *)2);
                            lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE|LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_SCROLL_CHAIN_HOR|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_ON_FOCUS|LV_OBJ_FLAG_SCROLL_WITH_ARROW|LV_OBJ_FLAG_SNAPPABLE);
                            lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_color(obj, lv_color_hex(0x1a1a1a), LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_grad_color(obj, lv_color_hex(0x111111), LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_grad_stop(obj, 255, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_color(obj, lv_color_hex(0x2f3237), LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_opa(obj, 80, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_width(obj, 2, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DISABLED);
                            lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                            {
                                lv_obj_t *parent_obj = obj;
                                {
                                    lv_obj_t *obj = lv_label_create(parent_obj);
                                    lv_obj_set_pos(obj, 0, 0);
                                    lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
                                    lv_obj_set_style_align(obj, LV_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_text_font(obj, &lv_font_montserrat_20, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_label_set_text_static(obj, "Back");
                                }
                            }
                        }
                    }
                }
                {
                    // middle_container
                    lv_obj_t *obj = lv_obj_create(parent_obj);
                    TVRemote_objects.middle_container = obj;
                    lv_obj_set_pos(obj, 0, 156);
                    lv_obj_set_size(obj, 410, 346);
                    lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_radius(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_remove_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_CHAIN_HOR|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_WITH_ARROW|LV_OBJ_FLAG_SNAPPABLE);
                    lv_obj_add_state(obj, LV_STATE_DISABLED);
                    lv_obj_set_style_layout(obj, LV_LAYOUT_FLEX, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_flow(obj, LV_FLEX_FLOW_ROW, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_main_place(obj, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_cross_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                    lv_obj_set_style_flex_track_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                    {
                        lv_obj_t *parent_obj = obj;
                        {
                            // left_container
                            lv_obj_t *obj = lv_obj_create(parent_obj);
                            TVRemote_objects.left_container = obj;
                            lv_obj_set_pos(obj, 115, 0);
                            lv_obj_set_size(obj, 81, 413);
                            lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_radius(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_CLICK_FOCUSABLE|LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_CHAIN_HOR|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_WITH_ARROW|LV_OBJ_FLAG_SNAPPABLE);
                            lv_obj_set_style_layout(obj, LV_LAYOUT_FLEX, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_flow(obj, LV_FLEX_FLOW_ROW, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_main_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_cross_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_track_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            {
                                lv_obj_t *parent_obj = obj;
                                {
                                    // channels_matrix
                                    lv_obj_t *obj = lv_buttonmatrix_create(parent_obj);
                                    TVRemote_objects.channels_matrix = obj;
                                    lv_obj_set_pos(obj, 0, 0);
                                    lv_obj_set_size(obj, 81, LV_PCT(50));
                                    static const char *map[5] = {
                                        "+",
                                        "\n",
                                        "\n",
                                        "-",
                                        NULL,
                                    };
                                    lv_buttonmatrix_set_map(obj, map);
                                    lv_obj_add_event_cb(obj, action_matrix_handler, LV_EVENT_PRESSED, (void *)0);
                                    lv_obj_add_event_cb(obj, action_matrix_handler, LV_EVENT_LONG_PRESSED_REPEAT, (void *)0);
                                    TVRemote_add_style_matrix_styling(obj);
                                    lv_obj_set_style_bg_opa(obj, 100, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_opa(obj, 255, LV_PART_ITEMS | LV_STATE_PRESSED);
                                    lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DISABLED);
                                    lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                                }
                            }
                        }
                        {
                            // center_container
                            lv_obj_t *obj = lv_obj_create(parent_obj);
                            TVRemote_objects.center_container = obj;
                            lv_obj_set_pos(obj, 0, -1873);
                            lv_obj_set_size(obj, 248, 413);
                            lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_radius(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_layout(obj, LV_LAYOUT_FLEX, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_flow(obj, LV_FLEX_FLOW_COLUMN, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_main_place(obj, LV_FLEX_ALIGN_SPACE_EVENLY, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_track_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_cross_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            {
                                lv_obj_t *parent_obj = obj;
                                {
                                    lv_obj_t *obj = lv_buttonmatrix_create(parent_obj);
                                    TVRemote_objects.obj1 = obj;
                                    lv_obj_set_pos(obj, 37, 269);
                                    lv_obj_set_size(obj, 240, 240);
                                    static const char *map[12] = {
                                        "empty",
                                        "▲",
                                        "empty",
                                        "\n",
                                        "◀",
                                        "OK",
                                        "▶",
                                        "\n",
                                        "empty",
                                        "▼",
                                        "empty",
                                        NULL,
                                    };
                                    static lv_buttonmatrix_ctrl_t TVRemote_ctrl_map[9] = {
                                        1 | LV_BUTTONMATRIX_CTRL_HIDDEN,
                                        1,
                                        1 | LV_BUTTONMATRIX_CTRL_HIDDEN,
                                        1,
                                        1 | LV_BUTTONMATRIX_CTRL_CUSTOM_1,
                                        1,
                                        1 | LV_BUTTONMATRIX_CTRL_HIDDEN,
                                        1,
                                        1 | LV_BUTTONMATRIX_CTRL_HIDDEN,
                                    };
                                    lv_buttonmatrix_set_map(obj, map);
                                    lv_buttonmatrix_set_ctrl_map(obj, TVRemote_ctrl_map);
                                    lv_obj_add_event_cb(obj, action_matrix_handler, LV_EVENT_PRESSED, (void *)1);
                                    TVRemote_add_style_matrix_styling(obj);
                                    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_radius(obj, 120, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_clip_corner(obj, true, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_border_opa(obj, 80, LV_PART_MAIN | LV_STATE_DEFAULT);
                                    lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DISABLED);
                                    lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                                    lv_obj_set_style_bg_opa(obj, 100, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_text_font(obj, &TVRemote_ui_font_mplus_rounded_36_1bpp, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_radius(obj, 16, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_clip_corner(obj, true, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_opa(obj, 255, LV_PART_ITEMS | LV_STATE_PRESSED);
                                }
                            }
                        }
                        {
                            // right_container
                            lv_obj_t *obj = lv_obj_create(parent_obj);
                            TVRemote_objects.right_container = obj;
                            lv_obj_set_pos(obj, 0, 0);
                            lv_obj_set_size(obj, 81, 413);
                            lv_obj_set_style_pad_left(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_top(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_right(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_pad_bottom(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_bg_opa(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_radius(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE|LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_CHAIN_HOR|LV_OBJ_FLAG_SCROLL_CHAIN_VER|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_WITH_ARROW|LV_OBJ_FLAG_SNAPPABLE);
                            lv_obj_set_style_layout(obj, LV_LAYOUT_FLEX, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_flow(obj, LV_FLEX_FLOW_ROW, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_main_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_cross_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            lv_obj_set_style_flex_track_place(obj, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
                            {
                                lv_obj_t *parent_obj = obj;
                                {
                                    // volume_matrix
                                    lv_obj_t *obj = lv_buttonmatrix_create(parent_obj);
                                    TVRemote_objects.volume_matrix = obj;
                                    lv_obj_set_pos(obj, 0, 0);
                                    lv_obj_set_size(obj, 81, LV_PCT(50));
                                    static const char *map[6] = {
                                        "+",
                                        "\n",
                                        "Mute",
                                        "\n",
                                        "-",
                                        NULL,
                                    };
                                    static lv_buttonmatrix_ctrl_t TVRemote_ctrl_map[3] = {
                                        1,
                                        1 | LV_BUTTONMATRIX_CTRL_CUSTOM_1,
                                        1,
                                    };
                                    lv_buttonmatrix_set_map(obj, map);
                                    lv_buttonmatrix_set_ctrl_map(obj, TVRemote_ctrl_map);
                                    lv_obj_add_event_cb(obj, action_matrix_handler, LV_EVENT_PRESSED, (void *)2);
                                    lv_obj_add_event_cb(obj, action_matrix_handler, LV_EVENT_LONG_PRESSED_REPEAT, (void *)2);
                                    TVRemote_add_style_matrix_styling(obj);
                                    lv_obj_set_style_bg_opa(obj, 100, LV_PART_ITEMS | LV_STATE_DEFAULT);
                                    lv_obj_set_style_opa(obj, 255, LV_PART_ITEMS | LV_STATE_PRESSED);
                                    lv_obj_set_style_bg_color(obj, lv_color_hex(0x000000), LV_PART_MAIN | LV_STATE_DISABLED);
                                    lv_obj_set_style_bg_opa(obj, 255, LV_PART_MAIN | LV_STATE_DISABLED);
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    
    TVRemote_tick_screen_main();
}

void TVRemote_tick_screen_main() {
    {
        bool new_val = get_var_disabled_state();
        bool cur_val = lv_obj_has_state(TVRemote_objects.power_button, LV_STATE_DISABLED);
        if (new_val != cur_val) {
            TVRemote_tick_value_change_obj = TVRemote_objects.power_button;
            if (new_val) {
                lv_obj_add_state(TVRemote_objects.power_button, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(TVRemote_objects.power_button, LV_STATE_DISABLED);
            }
            TVRemote_tick_value_change_obj = NULL;
        }
    }
    {
        bool new_val = get_var_disabled_state();
        bool cur_val = lv_obj_has_state(TVRemote_objects.menu_button, LV_STATE_DISABLED);
        if (new_val != cur_val) {
            TVRemote_tick_value_change_obj = TVRemote_objects.menu_button;
            if (new_val) {
                lv_obj_add_state(TVRemote_objects.menu_button, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(TVRemote_objects.menu_button, LV_STATE_DISABLED);
            }
            TVRemote_tick_value_change_obj = NULL;
        }
    }
    {
        bool new_val = get_var_disabled_state();
        bool cur_val = lv_obj_has_state(TVRemote_objects.back_button, LV_STATE_DISABLED);
        if (new_val != cur_val) {
            TVRemote_tick_value_change_obj = TVRemote_objects.back_button;
            if (new_val) {
                lv_obj_add_state(TVRemote_objects.back_button, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(TVRemote_objects.back_button, LV_STATE_DISABLED);
            }
            TVRemote_tick_value_change_obj = NULL;
        }
    }
    {
        bool new_val = get_var_disabled_state();
        bool cur_val = lv_obj_has_state(TVRemote_objects.channels_matrix, LV_STATE_DISABLED);
        if (new_val != cur_val) {
            TVRemote_tick_value_change_obj = TVRemote_objects.channels_matrix;
            if (new_val) {
                lv_obj_add_state(TVRemote_objects.channels_matrix, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(TVRemote_objects.channels_matrix, LV_STATE_DISABLED);
            }
            TVRemote_tick_value_change_obj = NULL;
        }
    }
    {
        bool new_val = get_var_disabled_state();
        bool cur_val = lv_obj_has_state(TVRemote_objects.obj1, LV_STATE_DISABLED);
        if (new_val != cur_val) {
            TVRemote_tick_value_change_obj = TVRemote_objects.obj1;
            if (new_val) {
                lv_obj_add_state(TVRemote_objects.obj1, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(TVRemote_objects.obj1, LV_STATE_DISABLED);
            }
            TVRemote_tick_value_change_obj = NULL;
        }
    }
    {
        bool new_val = get_var_disabled_state();
        bool cur_val = lv_obj_has_state(TVRemote_objects.volume_matrix, LV_STATE_DISABLED);
        if (new_val != cur_val) {
            TVRemote_tick_value_change_obj = TVRemote_objects.volume_matrix;
            if (new_val) {
                lv_obj_add_state(TVRemote_objects.volume_matrix, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(TVRemote_objects.volume_matrix, LV_STATE_DISABLED);
            }
            TVRemote_tick_value_change_obj = NULL;
        }
    }
}

typedef void (*tick_screen_func_t)();
tick_screen_func_t TVRemote_tick_screen_funcs[] = {
    TVRemote_tick_screen_main,
};
void TVRemote_tick_screen(int screen_index) {
    if (screen_index >= 0 && screen_index < 1) {
        TVRemote_tick_screen_funcs[screen_index]();
    }
}
void TVRemote_tick_screen_by_id(enum ScreensEnum screenId) {
    TVRemote_tick_screen(screenId - 1);
}

//
// Fonts
//

TVRemote_ext_font_desc_t TVRemote_fonts[] = {
    { "mplus_rounded_48_1bpp", &TVRemote_ui_font_mplus_rounded_48_1bpp },
    { "mplus_rounded_36_1bpp", &TVRemote_ui_font_mplus_rounded_36_1bpp },
#if LV_FONT_MONTSERRAT_8
    { "MONTSERRAT_8", &lv_font_montserrat_8 },
#endif
#if LV_FONT_MONTSERRAT_10
    { "MONTSERRAT_10", &lv_font_montserrat_10 },
#endif
#if LV_FONT_MONTSERRAT_12
    { "MONTSERRAT_12", &lv_font_montserrat_12 },
#endif
#if LV_FONT_MONTSERRAT_14
    { "MONTSERRAT_14", &lv_font_montserrat_14 },
#endif
#if LV_FONT_MONTSERRAT_16
    { "MONTSERRAT_16", &lv_font_montserrat_16 },
#endif
#if LV_FONT_MONTSERRAT_18
    { "MONTSERRAT_18", &lv_font_montserrat_18 },
#endif
#if LV_FONT_MONTSERRAT_20
    { "MONTSERRAT_20", &lv_font_montserrat_20 },
#endif
#if LV_FONT_MONTSERRAT_22
    { "MONTSERRAT_22", &lv_font_montserrat_22 },
#endif
#if LV_FONT_MONTSERRAT_24
    { "MONTSERRAT_24", &lv_font_montserrat_24 },
#endif
#if LV_FONT_MONTSERRAT_26
    { "MONTSERRAT_26", &lv_font_montserrat_26 },
#endif
#if LV_FONT_MONTSERRAT_28
    { "MONTSERRAT_28", &lv_font_montserrat_28 },
#endif
#if LV_FONT_MONTSERRAT_30
    { "MONTSERRAT_30", &lv_font_montserrat_30 },
#endif
#if LV_FONT_MONTSERRAT_32
    { "MONTSERRAT_32", &lv_font_montserrat_32 },
#endif
#if LV_FONT_MONTSERRAT_34
    { "MONTSERRAT_34", &lv_font_montserrat_34 },
#endif
#if LV_FONT_MONTSERRAT_36
    { "MONTSERRAT_36", &lv_font_montserrat_36 },
#endif
#if LV_FONT_MONTSERRAT_38
    { "MONTSERRAT_38", &lv_font_montserrat_38 },
#endif
#if LV_FONT_MONTSERRAT_40
    { "MONTSERRAT_40", &lv_font_montserrat_40 },
#endif
#if LV_FONT_MONTSERRAT_42
    { "MONTSERRAT_42", &lv_font_montserrat_42 },
#endif
#if LV_FONT_MONTSERRAT_44
    { "MONTSERRAT_44", &lv_font_montserrat_44 },
#endif
#if LV_FONT_MONTSERRAT_46
    { "MONTSERRAT_46", &lv_font_montserrat_46 },
#endif
#if LV_FONT_MONTSERRAT_48
    { "MONTSERRAT_48", &lv_font_montserrat_48 },
#endif
};

//
// Color themes
//

uint32_t TVRemote_active_theme_index = 0;

//
//
//

void TVRemote_create_screens() {

// Set default LVGL theme
    lv_display_t *dispp = lv_display_get_default();
    lv_theme_t *theme = lv_theme_default_init(dispp, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_RED), true, LV_FONT_DEFAULT);
    lv_display_set_theme(dispp, theme);
    
    // Initialize screens
    // Create screens
    TVRemote_create_screen_main();
}