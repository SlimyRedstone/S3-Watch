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
} FileExplorer_objects_t;

extern FileExplorer_objects_t FileExplorer_objects;

void FileExplorer_create_screen_main();
void FileExplorer_tick_screen_main();

void FileExplorer_tick_screen_by_id(enum ScreensEnum screenId);
void FileExplorer_tick_screen(int screen_index);

void FileExplorer_create_screens();

// Back gesture: ignored while a picture / file info shows (swipe up closes it), else goes up one folder.
// false: at the SD card root.
bool FileExplorer_ui_back(void);

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/