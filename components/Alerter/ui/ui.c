#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t Alerter_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&Alerter_objects)[index];
}

void Alerter_loadScreen(enum ScreensEnum screenId) {
    Alerter_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(Alerter_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void Alerter_ui_init() {
    Alerter_create_screens();
    Alerter_loadScreen(SCREEN_ID_MAIN);
}

void Alerter_ui_tick() {
    Alerter_tick_screen(Alerter_currentScreen);
}