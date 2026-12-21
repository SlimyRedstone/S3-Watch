#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t TVRemote_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&TVRemote_objects)[index];
}

void TVRemote_loadScreen(enum ScreensEnum screenId) {
    TVRemote_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(TVRemote_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void TVRemote_ui_init() {
    TVRemote_create_screens();
    TVRemote_loadScreen(SCREEN_ID_MAIN);
}

void TVRemote_ui_tick() {
    TVRemote_tick_screen(TVRemote_currentScreen);
}