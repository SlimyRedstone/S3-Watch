#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t FileExplorer_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&FileExplorer_objects)[index];
}

void FileExplorer_loadScreen(enum ScreensEnum screenId) {
    FileExplorer_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(FileExplorer_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void FileExplorer_ui_init() {
    FileExplorer_create_screens();
    FileExplorer_loadScreen(SCREEN_ID_MAIN);
}

void FileExplorer_ui_tick() {
    FileExplorer_tick_screen(FileExplorer_currentScreen);
}