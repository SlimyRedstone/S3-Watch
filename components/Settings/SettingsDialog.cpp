/*
 * Settings: shared message box, see SettingsDialog.hpp.
 * Was the message box of SettingsUpgrade.cpp, moved here for the NTP sync.
 */
#include "SettingsDialog.hpp"

#include <atomic>

#include "bsp/esp-bsp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Dialog"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps::dialog {

namespace {

// All under the LVGL lock.
lv_obj_t *s_box  = nullptr;                           // nullptr once the user closed it
lv_obj_t *s_text = nullptr;                           // its text label
lv_obj_t *s_bar  = nullptr;                           // its progress bar (BOX_BAR)
std::atomic<int> s_choice{CHOICE_NONE};               // confirmation answer, read by waitChoice()

void box_deleted_cb(lv_event_t *e)
{
    if (lv_event_get_target_obj(e) == s_box) {
        s_box  = nullptr;
        s_text = nullptr;
        s_bar  = nullptr;
        int none = CHOICE_NONE;
        s_choice.compare_exchange_strong(none, CHOICE_CANCEL);   // closed without an answer = cancel
    }
}

// The box is not deleted here (inside its own event): the worker replaces it.
void confirm_cb(lv_event_t *e)
{
    int none = CHOICE_NONE;
    s_choice.compare_exchange_strong(none, (int)(intptr_t)lv_event_get_user_data(e));
}

} // namespace

bool show(const char *title, const char *text, unsigned flags, const char *ok_label)
{
    ESP_UTILS_LOGI("%s: %s", title, text);
    if (!bsp_display_lock(2000)) {
        ESP_UTILS_LOGW("LVGL lock timeout, message not shown");
        return false;
    }
    if (s_box != nullptr) {
        lv_msgbox_close(s_box);                       // LV_EVENT_DELETE clears s_box / s_text / s_bar
    }
    s_choice = CHOICE_NONE;                           // after the close, which may have set CANCEL
    lv_obj_t *box = lv_msgbox_create(nullptr);        // modal, on the top layer
    if (box != nullptr) {
        lv_obj_set_width(box, lv_pct(86));
        lv_msgbox_add_title(box, title);
        s_text = lv_msgbox_add_text(box, text);
        if (flags & BOX_BAR) {
            s_bar = lv_bar_create(lv_msgbox_get_content(box));   // content is a flex column: below the text
            if (s_bar != nullptr) {
                lv_obj_set_size(s_bar, lv_pct(100), 16);
                lv_bar_set_range(s_bar, 0, 100);
                lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
            }
        }
        if (flags & BOX_CONFIRM) {
            lv_obj_t *b = lv_msgbox_add_footer_button(box, (ok_label != nullptr) ? ok_label : "OK");
            if (b != nullptr) lv_obj_add_event_cb(b, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)CHOICE_OK);
            b = lv_msgbox_add_footer_button(box, "Cancel");
            if (b != nullptr) lv_obj_add_event_cb(b, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)CHOICE_CANCEL);
        }
        if (flags & BOX_CLOSE) lv_msgbox_add_close_button(box);
        lv_obj_add_event_cb(box, box_deleted_cb, LV_EVENT_DELETE, nullptr);
        s_box = box;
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

int waitChoice(int64_t timeout_us)
{
    const int64_t deadline = esp_timer_get_time() + timeout_us;
    int choice;
    while ((choice = s_choice.load()) == CHOICE_NONE && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return (choice == CHOICE_OK) ? CHOICE_OK : CHOICE_CANCEL;
}

} // namespace esp_brookesia::apps::dialog
