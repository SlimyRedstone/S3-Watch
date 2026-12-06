/*
 * Settings: message box shared by the worker-thread flows (firmware update,
 * NTP time sync, wallpaper delete). One box at a time, modal, on the top
 * layer. Callable from any task: each call takes the LVGL lock (recursive, so
 * the LVGL task may call it too). Yes / No prompts: create_confirm_prompt()
 * (settings_ui_bridge.h), same box.
 */
#pragma once

#include "settings_ui_bridge.h"

namespace esp_brookesia::apps::dialog {

enum : unsigned {
    BOX_CLOSE   = 1u << 0,                            // header close button
    BOX_BAR     = 1u << 1,                            // progress bar below the text
};

// Replaces the current box. false: not shown (LVGL lock timeout, memory).
bool show(const char *title, const char *text, unsigned flags);
// show() with only the close button.
void message(const char *title, const char *text);
// Text and bar of the current box, if still open. percent < 0: bar hidden.
void progress(const char *text, int percent);
// Closes the current box, if any.
void close();

} // namespace esp_brookesia::apps::dialog
