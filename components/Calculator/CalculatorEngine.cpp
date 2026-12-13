#include "CalculatorEngine.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace calculator {

	namespace {

		bool is_op(char c) { return c == '+' || c == '-' || c == 'x' || c == '/'; }
		bool is_num(char c) { return (c >= '0' && c <= '9') || c == '.'; }

		// Number at s[i], i moved past it. false: none there.
		bool read_number(const char *s, size_t len, size_t &i, double &out) {
			char buf[Engine::MAX_EXPR + 1];
			size_t n = 0;
			while (i < len && is_num(s[i])) buf[n++] = s[i++];
			if (n == 0) return false;
			buf[n] = '\0';
			out		 = strtod(buf, nullptr);
			return true;
		}

		// s[0..head_len) stands for head (a metric result). false + err: cannot be computed. false, no err: nothing to
		// compute yet.
		bool evaluate(const char *s, size_t len, size_t head_len, double head, double &out, const char *&err) {
			err			 = nullptr;
			size_t i = 0;
			double term;
			if (head_len > 0) {
				term = head;
				i		 = head_len;
			} else {
				const bool neg = (len > 0 && s[0] == '-');
				if (neg) i++;
				if (!read_number(s, len, i, term)) return false;
				if (neg) term = -term;
			}
			double sum = 0;
			while (i < len) {
				const char o		 = s[i++];
				const bool minus = (i < len && s[i] == '-');	// sign after x or /
				if (minus) i++;
				double n;
				if (!read_number(s, len, i, n)) break;	// trailing operator: ignored
				if (minus) n = -n;
				switch (o) {
					case 'x':
						term *= n;
						break;
					case '/':
						if (n == 0) {
							err = "Division by 0";
							return false;
						}
						term /= n;
						break;
					case '+':
						sum += term;
						term = n;
						break;
					default:
						sum += term;
						term = -n;
						break;
				}
			}
			out = sum + term;
			return true;
		}

		void strip_zeros(char *s) {
			if (strchr(s, '.') == nullptr) return;
			size_t n = strlen(s);
			while (s[n - 1] == '0') s[--n] = '\0';
			if (s[n - 1] == '.') s[--n] = '\0';
		}

		enum class Format { PLAIN, METRIC, TOO_LARGE };

		// From 1 000 000 and below 0,001: mantissa 1..999,99 (two decimals max) + prefix, "1.23M", "500u".
		// Else up to MAX_DIGITS significant digits, at most 10 decimals. No trailing zeros.
		Format format_result(double v, char *out, size_t size) {
			static constexpr char UP[]	 = "kMGTPE";	// 1e3 .. 1e18
			static constexpr char DOWN[] = "munpf";		// 1e-3 .. 1e-15
			if (!std::isfinite(v)) return Format::TOO_LARGE;
			const double a = std::fabs(v);
			if (a >= 1e6 || (a > 0 && a < 1e-3)) {
				int e		 = 0;	 // power of 1000
				double m = a;
				while (m >= 1000 && e < 6) {
					m /= 1000;
					e++;
				}
				while (m < 1 && e > -5) {
					m *= 1000;
					e--;
				}
				m = std::round(m * 100) / 100;
				if (m >= 1000) {	// 999,995 -> 1 of the next prefix
					m /= 1000;
					e++;
				}
				if (m >= 1000 || e > 6) return Format::TOO_LARGE;
				if (m > 0) {	// else below 0,005f: shown as 0
					snprintf(out, size, "%s%.2f", (v < 0) ? "-" : "", m);
					strip_zeros(out);
					const size_t n = strlen(out);
					out[n]				 = (e > 0) ? UP[e - 1] : DOWN[-e - 1];
					out[n + 1]		 = '\0';
					return Format::METRIC;
				}
			}
			const int int_digits = (a < 1) ? 1 : (int)std::floor(std::log10(a)) + 1;
			int dec							 = Engine::MAX_DIGITS - int_digits;
			if (dec > 10) dec = 10;
			if (dec < 0) dec = 0;
			snprintf(out, size, "%.*f", dec, v);
			strip_zeros(out);
			if (strcmp(out, "-0") == 0) strcpy(out, "0");
			return Format::PLAIN;
		}

	}	 // namespace

	size_t Engine::numberStart() const {
		size_t i = _len;
		while (i > 0 && is_num(_expr[i - 1])) i--;
		return i;
	}

	bool Engine::append(char c) {
		if (_len >= MAX_EXPR) return false;
		_expr[_len++] = c;
		_expr[_len]		= '\0';
		return true;
	}

	void Engine::newLine() {
		_len			= 0;
		_expr[0]	= '\0';
		_head_len = 0;
		_mode			= Mode::EDIT;
	}

	void Engine::digit(char d) {
		if (_mode != Mode::EDIT) newLine();
		const size_t start = numberStart();
		if (_len - start == 1 && _expr[start] == '0') {	 // no leading zeros
			_expr[start] = d;
			render();
			return;
		}
		int digits = 0;
		for (size_t i = start; i < _len; i++) digits += (_expr[i] != '.');
		if (digits < MAX_DIGITS) append(d);
		render();
	}

	void Engine::comma() {
		if (_mode != Mode::EDIT) newLine();
		const size_t start = numberStart();
		if (memchr(_expr + start, '.', _len - start) == nullptr
				&& _len + 2 <= MAX_EXPR) {
			if (start == _len) append('0');
			append('.');
		}
		render();
	}

	void Engine::op(char o) {
		if (_mode == Mode::ERROR) newLine();
		_mode						= Mode::EDIT;
		const char last = (_len > 0) ? _expr[_len - 1] : '\0';
		const char prev = (_len > 1) ? _expr[_len - 2] : '\0';
		if (_len == 0) {
			if (o == '-') append(o);	// negative first number
		} else if (_len == 1 && last == '-') {
			// only the sign of the first number: kept
		} else if (last == '-' && (prev == 'x' || prev == '/')) {
			if (o != '-') {	 // "5x-" + -> "5+"
				_len -= 2;
				append(o);
			}
		} else if (is_op(last)) {
			if (o == '-' && (last == 'x' || last == '/')) {
				append(o);	// sign of the next number: "5x-3"
			} else {
				_expr[_len - 1] = o;	// replaces the previous operator
			}
		} else {
			if (_expr[_len - 1] == '.') _len--;	 // "5," + -> "5+"
			_expr[_len] = '\0';
			append(o);
		}
		render();
	}

	void Engine::backspace() {
		if (_mode == Mode::ERROR || _len <= _head_len) {	// a metric result goes as a whole
			newLine();
		} else {
			_expr[--_len] = '\0';
			_mode					= (_head_len > 0 && _len == _head_len) ? Mode::RESULT : Mode::EDIT;
		}
		render();
	}

	void Engine::clear() {
		newLine();
		render();
	}

	void Engine::equals() {
		if (_mode != Mode::EDIT) return;
		double v;
		const char *err;
		if (!evaluate(_expr, _len, _head_len, _head_value, v, err)) {
			if (err != nullptr) {
				_error = err;
				_mode	 = Mode::ERROR;
				render();
			}
			return;
		}
		char out[32];
		const Format f = format_result(v, out, sizeof(out));
		if (f == Format::TOO_LARGE) {
			_error = "Too large";
			_mode	 = Mode::ERROR;
		} else {
			_len = strlen(out);
			memcpy(_expr, out, _len + 1);
			_head_len		= (f == Format::METRIC) ? _len : 0;
			_head_value = v;
			_mode				= Mode::RESULT;
		}
		render();
	}

	void Engine::render() {
		if (_mode == Mode::ERROR) {
			snprintf(_display, sizeof(_display), "%s", _error);
			return;
		}
		if (_len == 0) {
			strcpy(_display, "0");
			return;
		}
		size_t o = 0;
		size_t i = 0;
		while (i < _len) {
			if (!is_num(_expr[i])) {
				_display[o++] = _expr[i++];
				continue;
			}
			size_t int_end = i;
			while (int_end < _len && _expr[int_end] >= '0' && _expr[int_end] <= '9')
				int_end++;
			for (size_t k = i; k < int_end; k++) {
				if (k > i && (int_end - k) % 3 == 0) _display[o++] = ' ';
				_display[o++] = _expr[k];
			}
			i = int_end;
			if (i < _len && _expr[i] == '.') {
				_display[o++] = ',';
				i++;
				while (i < _len && _expr[i] >= '0' && _expr[i] <= '9')
					_display[o++] = _expr[i++];
			}
		}
		_display[o] = '\0';
	}

}	 // namespace calculator
