#include "ui.h"
#include "screens.h"
#include "images.h"
#include "actions.h"
#include "vars.h"

#include <string.h>

static int16_t KillSwitch_currentScreen = -1;

static lv_obj_t *getLvglObjectFromIndex(int32_t index) {
    if (index == -1) {
        return 0;
    }
    return ((lv_obj_t **)&KillSwitch_objects)[index];
}

void KillSwitch_loadScreen(enum ScreensEnum screenId) {
    KillSwitch_currentScreen = screenId - 1;
    lv_obj_t *screen = getLvglObjectFromIndex(KillSwitch_currentScreen);
    lv_scr_load_anim(screen, LV_SCR_LOAD_ANIM_FADE_IN, 200, 0, false);
}

void KillSwitch_ui_init() {
    KillSwitch_create_screens();
    KillSwitch_loadScreen(SCREEN_ID_MAIN);
}

void KillSwitch_ui_tick() {
    KillSwitch_tick_screen(KillSwitch_currentScreen);
}