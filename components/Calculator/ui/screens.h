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
    lv_obj_t *obj0;
    lv_obj_t *numbers_matrix;
    lv_obj_t *operators_matrix;
    lv_obj_t *execute_matrix;
    lv_obj_t *display_container;
    lv_obj_t *result_label;
} Calculator_objects_t;

extern Calculator_objects_t Calculator_objects;

void Calculator_create_screen_main();
void Calculator_tick_screen_main();

void Calculator_tick_screen_by_id(enum ScreensEnum screenId);
void Calculator_tick_screen(int screen_index);

void Calculator_create_screens();

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/