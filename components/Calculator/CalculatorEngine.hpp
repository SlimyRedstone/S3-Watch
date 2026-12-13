#pragma once

#include <cstddef>

namespace calculator {

// Expression typed on the keypad, evaluated with x and / before + and -.
// Kept raw ("-1234.5x-2+"): digits, '.', operators + - x /, a '-' sign first or after x and /.
// Shown with the integer digits grouped by three with spaces and ',' as the decimal mark ("-1 234,5x-2+").
// Results from 1 000 000 and below 0,001 are shown with a metric prefix, two decimals max ("1,23M", "500u"):
// that head of the line keeps the full value for the next operation and is erased as a whole.
class Engine {
public:
    static constexpr size_t MAX_EXPR   = 64;    // raw characters
    static constexpr int    MAX_DIGITS = 15;    // per number: what a double holds exactly
    static constexpr size_t DISPLAY_LEN = MAX_EXPR * 2;   // text() buffer, grouping spaces included

    void digit(char d);     // '0'..'9'
    void comma();           // decimal mark
    void op(char o);        // '+', '-', 'x', '/'
    void backspace();
    void clear();
    void equals();

    const char *text() const { return _display; }

private:
    enum class Mode { EDIT, RESULT, ERROR };

    char        _expr[MAX_EXPR + 1] = "";
    size_t      _len = 0;
    Mode        _mode = Mode::EDIT;
    const char *_error = "";
    char        _display[DISPLAY_LEN] = "0";
    size_t      _head_len = 0;      // _expr[0.._head_len) is a metric result worth _head_value
    double      _head_value = 0;

    void newLine();
    size_t numberStart() const;
    bool append(char c);
    void render();
};

} // namespace calculator
