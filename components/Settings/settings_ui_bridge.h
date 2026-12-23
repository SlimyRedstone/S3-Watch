/*
 * Prototypes the EEZ Studio export forgot.
 *
 * ui/screens.c calls get_sleep_charge_button_value() but the generated
 * ui/actions.h does not declare it (nor its setter). C treats an implicit
 * function declaration as an error since GCC 14. The ui/ folder is
 * generated and must not be edited, so this header is force-included into
 * ui/screens.c from CMakeLists.txt (-include) and also pulled into
 * Settings.cpp so the definitions match these prototypes.
 *
 * If a future EEZ export adds these two prototypes to actions.h, this file
 * and the -include line in CMakeLists.txt can be deleted.
 */
#pragma once

#include <stdbool.h>
#include "lvgl.h"                                    // lv_obj_t (action_application_clicked)

#ifdef __cplusplus
extern "C" {
#endif

bool get_sleep_charge_button_value(void);
void set_sleep_charge_button_value(bool value);

// Display > "Smart Shutdown": settings.display.smart_shutdown (hours, 0 = off)
bool get_smart_shutdown_value(void);
void set_smart_shutdown_value(bool value);

// Battery > "Display percentage" (also missing from actions.h)
bool get_battery_perc_text_value(void);
void set_battery_perc_text_value(bool value);

// Display > "Enable Full Refresh": true = whole-screen refreshes only
bool get_full_refresh_value(void);
void set_full_refresh_value(bool enable);

// Developer > "Enable Performance counter" (also missing from actions.h)
bool get_developer_performance_value(void);
void set_developer_performance_value(bool value);

// Developer > "Enable ROM logging on boot" (also missing from actions.h)
bool get_rom_logging_value(void);
void set_rom_logging_value(bool value);

// WiFi > "Disable WiFi on boot" and the IP address row (also missing from actions.h)
bool get_wifi_disable_on_boot_value(void);
void set_wifi_disable_on_boot_value(bool value);
const char *get_wifi_ip_address(void);           // "IP Address: 192.168.1.20"

// Battery rows (SettingsBattery.cpp). Static buffers, kept current by the status timer.
const char *get_battery_charge_status_label(void);        // "Status: CHARGING"
const char *get_battery_usb_status_label(void);           // "USB connected: true"
const char *get_battery_voltage_label(void);              // "Voltage: 4123mV"
const char *get_battery_ac_voltage_label(void);           // "USB voltage: 5120mV"
const char *get_battery_estimated_life_label(void);       // "Est. life: 1h35"
const char *get_battery_estimated_sleep_life_label(void); // "Est. life, while sleeping: 5h45"

// Apps page (SettingsApps.cpp). Loaded on boot = not in settings.apps.unloaded.
const char **get_applications(void);                      // every registered app, loaded or not; NULL-terminated
void set_application(const char *name, bool load_on_boot);
bool get_application_status(const char *name);            // true: loaded on boot
void action_application_clicked(lv_obj_t *item);          // create_list() row click -> set_application()

// Developer > "Reboot Watch" button (LV_EVENT_CLICKED handler).
void settings_reboot(lv_event_t *e);

// Display > "Delete Wallpaper" button (LV_EVENT_CLICKED handler): confirmation, then the flash copy is erased.
void delete_wallpaper_button(lv_event_t *e);

// File Explorer > picture > "Set as wallpaper": confirmation, then path (fopen path, e.g. "/sdcard/a.jpg") is
// decoded, shown and stored in the flash copy. LVGL task. Result in a Settings message box.
void set_wallpaper_from_file(const char *path);

// Modal "Yes" / "No" box, replaces the current Settings box (SettingsDialog.cpp). Any task. Exactly one function
// is called, once, on the LVGL task: function_no also when the box is closed or replaced unanswered, or (calling
// task) when it could not be shown. NULL: nothing called.
void create_confirm_prompt(const char *text, void (*function_yes)(void), void (*function_no)(void));
#ifdef __cplusplus
}
#endif
