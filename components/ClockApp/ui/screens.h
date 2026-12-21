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
    SCREEN_ID_FLASHLIGHT = 2,
    _SCREEN_ID_LAST = 2
};

typedef struct _objects_t {
    lv_obj_t *main;
    lv_obj_t *flashlight;
    lv_obj_t *recording_led;
    lv_obj_t *main_container;
    lv_obj_t *clock_label;
    lv_obj_t *date_label;
    lv_obj_t *obj0;
    lv_obj_t *white_container;
} ClockApp_objects_t;

extern ClockApp_objects_t ClockApp_objects;

void ClockApp_create_screen_main();
void ClockApp_tick_screen_main();

void ClockApp_create_screen_flashlight();
void ClockApp_tick_screen_flashlight();

void ClockApp_tick_screen_by_id(enum ScreensEnum screenId);
void ClockApp_tick_screen(int screen_index);

void ClockApp_create_screens();

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/