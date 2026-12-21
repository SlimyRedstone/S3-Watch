#ifndef EEZ_LVGL_UI_SCREENS_H
#define EEZ_LVGL_UI_SCREENS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

// Screens

enum ScreensEnum {
    _SCREEN_ID_FIRST = 1,
    SCREEN_ID_MAIN = 1,
    _SCREEN_ID_LAST = 1
};

typedef struct _objects_t {
    lv_obj_t *main;
    lv_obj_t *main_container;
    lv_obj_t *power_button;
    lv_obj_t *buttons_container;
    lv_obj_t *menu_button;
    lv_obj_t *obj0;
    lv_obj_t *back_button;
    lv_obj_t *middle_container;
    lv_obj_t *left_container;
    lv_obj_t *channels_matrix;
    lv_obj_t *center_container;
    lv_obj_t *obj1;
    lv_obj_t *right_container;
    lv_obj_t *volume_matrix;
} TVRemote_objects_t;

extern TVRemote_objects_t TVRemote_objects;

void TVRemote_create_screen_main();
void TVRemote_tick_screen_main();

void TVRemote_tick_screen_by_id(enum ScreensEnum screenId);
void TVRemote_tick_screen(int screen_index);

void TVRemote_create_screens();

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/