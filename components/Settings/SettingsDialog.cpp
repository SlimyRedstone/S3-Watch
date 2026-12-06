/*
 * Settings: shared message box, see SettingsDialog.hpp.
 * Was the message box of SettingsUpgrade.cpp, moved here for the NTP sync.
 */
#include "SettingsDialog.hpp"

#include "bsp/esp-bsp.h"
#include "lvgl.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Dialog"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps::dialog {

namespace {

using Answer = void (*)(void);

// All under the LVGL lock.
lv_obj_t *s_box    = nullptr;                         // nullptr once closed, or answered (prompt)
lv_obj_t *s_text   = nullptr;                         // its text label
lv_obj_t *s_bar    = nullptr;                         // its progress bar (BOX_BAR)
bool      s_prompt = false;                           // s_box is a prompt not answered yet
Answer    s_yes    = nullptr;
Answer    s_no     = nullptr;

void call_answer(void *fn)
{
    reinterpret_cast<Answer>(fn)();
}

void box_deleted_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) != s_box) {
        return;                                       // answered prompt, already detached
    }
    s_box  = nullptr;
    s_text = nullptr;
    s_bar  = nullptr;
    if (s_prompt) {                                   // closed or replaced unanswered: no, after the current call
        s_prompt = false;
        if (s_no != nullptr) lv_async_call(call_answer, reinterpret_cast<void *>(s_no));
    }
}

// Inside the button's own event: the box is detached and deleted later.
void answer(lv_event_t *e, bool yes)
{
    lv_obj_t *box = static_cast<lv_obj_t *>(lv_event_get_user_data(e));
    if (box != s_box || !s_prompt) return;
    const Answer fn = yes ? s_yes : s_no;
    s_prompt = false;
    s_box    = nullptr;
    s_text   = nullptr;
    s_bar    = nullptr;
    lv_msgbox_close_async(box);
    if (fn != nullptr) fn();
}

void yes_cb(lv_event_t *e) { answer(e, true); }
void no_cb(lv_event_t *e) { answer(e, false); }

// LVGL lock held. Replaces the current box. title nullptr: none.
lv_obj_t *open_box(const char *title, const char *text)
{
    if (s_box != nullptr) {
        lv_msgbox_close(s_box);                       // LV_EVENT_DELETE clears s_box / s_text / s_bar
    }
    lv_obj_t *box = lv_msgbox_create(nullptr);        // modal, on the top layer
    if (box == nullptr) return nullptr;
    lv_obj_set_width(box, lv_pct(86));
    if (title != nullptr) lv_msgbox_add_title(box, title);
    s_text = lv_msgbox_add_text(box, text);
    lv_obj_add_event_cb(box, box_deleted_cb, LV_EVENT_DELETE, nullptr);
    s_box = box;
    return box;
}

} // namespace

bool show(const char *title, const char *text, unsigned flags)
{
    ESP_UTILS_LOGI("%s: %s", title, text);
    if (!bsp_display_lock(2000)) {
        ESP_UTILS_LOGW("LVGL lock timeout, message not shown");
        return false;
    }
    lv_obj_t *box = open_box(title, text);
    if (box != nullptr) {
        if (flags & BOX_BAR) {
            s_bar = lv_bar_create(lv_msgbox_get_content(box));   // content is a flex column: below the text
            if (s_bar != nullptr) {
                lv_obj_set_size(s_bar, lv_pct(100), 16);
                lv_bar_set_range(s_bar, 0, 100);
                lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
            }
        }
        if (flags & BOX_CLOSE) lv_msgbox_add_close_button(box);
    }
    bsp_display_unlock();
    return box != nullptr;
}

void message(const char *title, const char *text)
{
    show(title, text, BOX_CLOSE);
}

void progress(const char *text, int percent)
{
    if (!bsp_display_lock(500)) return;
    if (s_text != nullptr) lv_label_set_text(s_text, text);
    if (s_bar != nullptr) {
        if (percent < 0) {
            lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
            lv_bar_set_value(s_bar, percent, LV_ANIM_OFF);
        }
    }
    bsp_display_unlock();
}

void close()
{
    if (!bsp_display_lock(2000)) return;
    if (s_box != nullptr) lv_msgbox_close(s_box);     // LV_EVENT_DELETE clears s_box / s_text / s_bar
    bsp_display_unlock();
}

} // namespace esp_brookesia::apps::dialog

void create_confirm_prompt(const char *text, void (*function_yes)(void), void (*function_no)(void))
{
    using namespace esp_brookesia::apps::dialog;
    ESP_UTILS_LOGI("Prompt: %s", text);
    lv_obj_t *box = nullptr;
    if (bsp_display_lock(2000)) {
        box = open_box(nullptr, text);
        if (box != nullptr) {
            lv_obj_add_event_cb(lv_msgbox_add_footer_button(box, "Yes"), yes_cb, LV_EVENT_CLICKED, box);
            lv_obj_add_event_cb(lv_msgbox_add_footer_button(box, "No"), no_cb, LV_EVENT_CLICKED, box);
            s_yes    = function_yes;
            s_no     = function_no;
            s_prompt = true;
        }
        bsp_display_unlock();
    } else {
        ESP_UTILS_LOGW("LVGL lock timeout, prompt not shown");
    }
    if (box == nullptr && function_no != nullptr) {
        function_no();
    }
}
