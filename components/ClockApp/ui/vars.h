#ifndef EEZ_LVGL_UI_VARS_H
#define EEZ_LVGL_UI_VARS_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// enum declarations

// Flow global variables

enum FlowGlobalVariables {
    FLOW_GLOBAL_VARIABLE_TIME_VALUE = 0,
    FLOW_GLOBAL_VARIABLE_DATE_VALUE = 1,
    FLOW_GLOBAL_VARIABLE_BATTERY_VALUE = 2
};

// Native global variables

extern const char *get_var_time_value();
extern void set_var_time_value(const char *value);
extern const char *get_var_date_value();
extern void set_var_date_value(const char *value);
extern const char *get_var_battery_value();
extern void set_var_battery_value(const char *value);

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_VARS_H*/