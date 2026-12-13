#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t ClockApp_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&ClockApp_objects)[index];
}

void ClockApp_loadScreen(enum ScreensEnum screenId) {
    ClockApp_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(ClockApp_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void ClockApp_ui_init() {
    ClockApp_create_screens();
    ClockApp_loadScreen(SCREEN_ID_MAIN);
}

void ClockApp_ui_tick() {
    ClockApp_tick_screen(ClockApp_currentScreen);
}