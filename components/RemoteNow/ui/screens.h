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
    lv_obj_t *matrix;
    lv_obj_t *arming_button;
    lv_obj_t *arming_button_label;
} RemoteNow_objects_t;

extern RemoteNow_objects_t RemoteNow_objects;

void RemoteNow_create_screen_main();
void RemoteNow_tick_screen_main();

void RemoteNow_tick_screen_by_id(enum ScreensEnum screenId);
void RemoteNow_tick_screen(int screen_index);

void RemoteNow_create_screens();

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/