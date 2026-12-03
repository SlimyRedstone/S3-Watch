/*
 * Settings: message box shared by the worker-thread flows (firmware update,
 * NTP time sync). One box at a time, modal, on the top layer. Callable from
 * any task: each call takes the LVGL lock (recursive, so the LVGL task may
 * call it too). waitChoice() polls: worker threads only.
 */
#pragma once

#include <cstdint>

namespace esp_brookesia::apps::dialog {

enum : unsigned {
    BOX_CLOSE   = 1u << 0,                            // header close button
    BOX_BAR     = 1u << 1,                            // progress bar below the text
    BOX_CONFIRM = 1u << 2,                            // footer buttons: ok_label, "Cancel"
};
enum : int { CHOICE_NONE, CHOICE_OK, CHOICE_CANCEL };

// Replaces the current box. false: not shown (LVGL lock timeout, memory).
bool show(const char *title, const char *text, unsigned flags, const char *ok_label = "OK");
// show() with only the close button.
void message(const char *title, const char *text);
// Text and bar of the current box, if still open. percent < 0: bar hidden.
void progress(const char *text, int percent);
// Closes the current box, if any.
void close();
// Answer to the last BOX_CONFIRM box shown. CHOICE_OK or CHOICE_CANCEL
// (Cancel, box closed or replaced, or no answer within timeout_us).
int waitChoice(int64_t timeout_us);

} // namespace esp_brookesia::apps::dialog
