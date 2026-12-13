#include "Calculator.hpp"
#include "CalculatorEngine.hpp"

#include <cstring>

#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Calculator"
#include "esp_lib_utils.h"

// EEZ Studio generates C code; pull its entry point in with C linkage.
extern "C" {
    #include "ui.h"
    #include "vars.h"
    #include "styles.h"
    #include "structs.h"
    #include "images.h"
    #include "fonts.h"
    #include "screens.h"
}

LV_IMG_DECLARE(calculator_icon);

// ---------------------------------------------------------------------------
// EEZ actions and the result_text variable (LVGL task only). The keys act on
// press (LV_EVENT_PRESSED in ui/screens.c): a long "C" first removes one
// character, then clear_action empties the line.
// ---------------------------------------------------------------------------
namespace {

calculator::Engine s_calc;
char s_result_text[calculator::Engine::DISPLAY_LEN] = "0";

// Label of the key under the finger, nullptr: none (gap, hidden key).
const char *pressed_key(lv_event_t *e)
{
    lv_obj_t *matrix = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
    const uint32_t id = lv_buttonmatrix_get_selected_button(matrix);
    return (id == LV_BUTTONMATRIX_BUTTON_NONE) ? nullptr : lv_buttonmatrix_get_button_text(matrix, id);
}

void show()
{
    set_var_result_text(s_calc.text());
    Calculator_ui_tick();
}

} // namespace

extern "C" const char *get_var_result_text()
{
    return s_result_text;
}

extern "C" void set_var_result_text(const char *value)
{
    strlcpy(s_result_text, value != nullptr ? value : "", sizeof(s_result_text));
}

extern "C" void action_numbers_action(lv_event_t *e)
{
    const char *key = pressed_key(e);
    if (key == nullptr) return;
    if (key[0] == ',') {
        s_calc.comma();
    } else if (key[0] >= '0' && key[0] <= '9') {
        s_calc.digit(key[0]);
    } else {
        return;
    }
    show();
}

extern "C" void action_operators_action(lv_event_t *e)
{
    const char *key = pressed_key(e);
    if (key == nullptr || strchr("+-x/", key[0]) == nullptr || key[1] != '\0') return;
    s_calc.op(key[0]);
    show();
}

// "C": last character. "=": result.
extern "C" void action_execute_action(lv_event_t *e)
{
    const char *key = pressed_key(e);
    if (key == nullptr) return;
    if (strcmp(key, "C") == 0) {
        s_calc.backspace();
    } else if (strcmp(key, "=") == 0) {
        s_calc.equals();
    } else {
        return;
    }
    show();
}

// Long press. "C": whole line. "=": nothing.
extern "C" void action_clear_action(lv_event_t *e)
{
    const char *key = pressed_key(e);
    if (key == nullptr || strcmp(key, "C") != 0) return;
    s_calc.clear();
    show();
}

namespace esp_brookesia::apps {

static constexpr char APP_NAME[] = "Calculator";

Calculator *Calculator::_instance = nullptr;

Calculator *Calculator::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) _instance = new Calculator(use_status_bar, use_navigation_bar);
    return _instance;
}

Calculator::Calculator(bool use_status_bar, bool use_navigation_bar)
    : App(APP_NAME,
          &calculator_icon,
          /*use_default_screen=*/true,
          use_status_bar,
          use_navigation_bar) {}

Calculator::~Calculator() { _instance = nullptr; }

bool Calculator::run()
{
    Calculator_ui_init();   // EEZ Studio entry. Builds widgets on the active screen.
    show();                 // line kept from the last time the app was open
    return true;
}

bool Calculator::back()
{
    notifyCoreClosed();
    return true;
}

bool Calculator::close()
{
    return true;
}

ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, Calculator, APP_NAME, []()
{
    return std::shared_ptr<Calculator>(Calculator::requestInstance(), [](Calculator *p) {});
})

} // namespace esp_brookesia::apps
