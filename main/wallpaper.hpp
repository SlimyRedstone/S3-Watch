#pragma once

#include "lvgl.h"

namespace wallpaper {

// Background task: shows the flash copy ("wallpaper" partition) at once, then syncs it with
// the SD card's background.png / .jpg / .jpeg / .bmp (SHA-256 compare, decoded and stored on change).
// Card without a picture: wallpaper removed. No card: flash copy kept.
// status_bar (may be nullptr): dark background when the wallpaper under it is too bright, else transparent.
void load(lv_obj_t *target, lv_obj_t *status_bar);

} // namespace wallpaper
