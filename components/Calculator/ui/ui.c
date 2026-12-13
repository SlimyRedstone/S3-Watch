#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t Calculator_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&Calculator_objects)[index];
}

void Calculator_loadScreen(enum ScreensEnum screenId) {
    Calculator_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(Calculator_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void Calculator_ui_init() {
    Calculator_create_screens();
    Calculator_loadScreen(SCREEN_ID_MAIN);
}

void Calculator_ui_tick() {
    Calculator_tick_screen(Calculator_currentScreen);
}