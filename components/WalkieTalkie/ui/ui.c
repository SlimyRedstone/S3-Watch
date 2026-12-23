#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t WalkieTalkie_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&WalkieTalkie_objects)[index];
}

void WalkieTalkie_loadScreen(enum ScreensEnum screenId) {
    WalkieTalkie_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(WalkieTalkie_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void WalkieTalkie_ui_init() {
    WalkieTalkie_create_screens();
    WalkieTalkie_loadScreen(SCREEN_ID_MAIN);
}

void WalkieTalkie_ui_tick() {
    WalkieTalkie_tick_screen(WalkieTalkie_currentScreen);
}