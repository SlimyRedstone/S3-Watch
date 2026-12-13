#pragma once

#include "lvgl.h"

namespace wallpaper {

// Background task: shows the flash copy ("wallpaper" partition) at once, then syncs it with
// the SD card's background.png / .jpg / .jpeg / .bmp (SHA-256 compare, decoded and stored on change).
// No card, or no picture on it: flash copy kept. A picture set by set() is kept while the card's
// background.* is still the one it had then.
// status_bar (may be nullptr): dark background when the wallpaper under it is too bright, else transparent.
void load(lv_obj_t *target, lv_obj_t *status_bar);

// File Explorer > picture > "Set as wallpaper": decodes path (fopen path, e.g. "/sdcard/dir/a.jpg"), shows it,
// stores it in the flash copy. Blocking (decode + flash write), internal-RAM stack, never with the LVGL lock.
// nullptr: done, else the reason (static text).
const char *set(const char *path);

// Settings > Display > "Delete Wallpaper": erases the flash copy, plain background. The SD card is not touched:
// its picture comes back at the next boot. Blocking (flash erase), internal-RAM stack, never with the LVGL lock.
// true: no stored copy left.
bool erase();

} // namespace wallpaper
