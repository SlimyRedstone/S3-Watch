#include "rtttl.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "bsp/esp-bsp.h"
#include "esp_log.h"

namespace esp_brookesia::apps::rtttl {

	namespace {

		const char *const TAG = "RTTTL";

		constexpr char RTTTL_DIR[] = BSP_SD_MOUNT_POINT "/rtttl";
		constexpr size_t MAX_LINE	 = 16 * 1024;
		constexpr uint16_t WHOLE	 = 128;	 // Note::units per whole note
		constexpr int RAMP_MS			 = 4;		 // note fade in / out: no clicks
		constexpr size_t WAVE_SIZE = 256;

		float harmonics(int h, size_t i) {
			const float x = 6.28318531f * i / WAVE_SIZE;
			float s				= 0.0f;
			for (int k = 1; k <= 2 * h + 1; k += 2) s += sinf(k * x) / k;
			return s;
		}

		// Odd harmonics up to 1, 3, 5, 7: picked per note below 0.45 * rate.
		struct Waves {
			int16_t w[4][WAVE_SIZE];
			Waves() {
				for (int h = 0; h < 4; h++) {
					float peak = 0.0f;
					for (size_t i = 0; i < WAVE_SIZE; i++)
						peak = std::max(peak, fabsf(harmonics(h, i)));
					for (size_t i = 0; i < WAVE_SIZE; i++)
						w[h][i] = (int16_t)(harmonics(h, i) / peak * 32767.0f);
				}
			}
		};

		const Waves &waves() {
			static const Waves w;
			return w;
		}

		bool valid_duration(unsigned d) {
			return d == 1 || d == 2 || d == 4 || d == 8 || d == 16 || d == 32
						 || d == 64;
		}

		struct Cursor {
			const char *begin;
			const char *p;
			const char *end;
			char *err;
			size_t err_len;

			bool fail(const char *what) {
				snprintf(
						err, err_len, "column %u: %s", (unsigned)(p - begin + 1), what);
				return false;
			}
			void skip_ws() {
				while (p < end && isspace((unsigned char)*p)) p++;
			}
			bool number(unsigned &v) {
				if (p >= end || !isdigit((unsigned char)*p)) return false;
				v = 0;
				while (p < end && isdigit((unsigned char)*p)) {
					v = std::min(v * 10 + (unsigned)(*p - '0'), 100000u);
					p++;
				}
				return true;
			}
		};

		// false: end of file. Longer than MAX_LINE: too_long, the rest skipped.
		bool read_line(FILE *f, std::string &line, bool &too_long) {
			line.clear();
			too_long = false;
			bool any = false;
			int c;
			while ((c = getc(f)) != EOF) {
				any = true;
				if (c == '\n') break;
				if (c == '\r') continue;
				if (line.size() < MAX_LINE) {
					line.push_back((char)c);
				} else {
					too_long = true;
				}
			}
			return any;
		}

		FILE *open_file(const char *file, char *path, size_t len) {
			const int n = (file[0] == '/') ?
												snprintf(path, len, "%s", file) :
												snprintf(path, len, "%s/%s", RTTTL_DIR, file);
			if (n < 0 || (size_t)n >= len) return nullptr;
			FILE *f					 = fopen(path, "rb");
			const char *base = strrchr(path, '/');
			base						 = (base != nullptr) ? base + 1 : path;
			if (f == nullptr && strchr(base, '.') == nullptr
					&& strlcat(path, ".rtttl", len) < len)
				f = fopen(path, "rb");
			return f;
		}

	}	 // namespace

	bool parse(
			const char *line, size_t len, Channel &out, char *err, size_t err_len) {
		Cursor c				 = { line, line, line + len, err, err_len };
		const char *name = line;
		const char *sep	 = static_cast<const char *>(memchr(line, ':', len));
		if (sep == nullptr) return c.fail("no ':' after the name");
		while (name < sep && isspace((unsigned char)*name)) name++;
		size_t name_len = (size_t)(sep - name);
		while (name_len > 0 && isspace((unsigned char)name[name_len - 1]))
			name_len--;
		name_len = std::min(name_len, sizeof(out.name) - 1);
		memcpy(out.name, name, name_len);
		out.name[name_len] = '\0';

		// Defaults: d (duration), o (octave), b (beats per minute). Other keys
		// (RTX l=, s=) ignored.
		c.p				 = sep + 1;
		sep				 = static_cast<const char *>(memchr(c.p, ':', c.end - c.p));
		unsigned d = 4;
		unsigned o = 6;
		unsigned b = 63;
		unsigned v = 0;
		if (sep == nullptr) return c.fail("no ':' after the defaults");
		while (c.p < sep) {
			c.skip_ws();
			if (c.p >= sep) break;
			const char key = (char)tolower((unsigned char)*c.p++);
			c.skip_ws();
			if (c.p >= sep || *c.p != '=') return c.fail("'=' expected");
			c.p++;
			c.skip_ws();
			if (!c.number(v)) return c.fail("number expected");
			if (key == 'd') {
				if (!valid_duration(v)) return c.fail("d: 1, 2, 4, 8, 16, 32 or 64");
				d = v;
			} else if (key == 'o') {
				if (v < 1 || v > 8) return c.fail("o: 1 to 8");
				o = v;
			} else if (key == 'b') {
				if (v < 1 || v > 1200) return c.fail("b: 1 to 1200");
				b = v;
			}
			c.skip_ws();
			if (c.p < sep) {
				if (*c.p != ',') return c.fail("',' expected");
				c.p++;
			}
		}
		out.bpm = (uint16_t)b;

		// Notes: [duration] letter [#] [.] [octave] [.]
		static constexpr int8_t SEMITONE[] = { 9, 11, 0, 2, 4, 5, 7 };	// a..g
		c.p																 = sep + 1;
		out.notes.clear();
		while (c.p < c.end) {
			c.skip_ws();
			if (c.p >= c.end) break;
			if (*c.p == ',') {	// empty note
				c.p++;
				continue;
			}
			unsigned dur = d;
			if (c.number(v)) {
				if (!valid_duration(v)) return c.fail("duration: 1 to 64");
				dur = v;
			}
			if (c.p >= c.end) return c.fail("note expected");
			const char letter = (char)tolower((unsigned char)*c.p);
			int semi					= -1;	 // pause
			if (letter >= 'a' && letter <= 'g') {
				semi = SEMITONE[letter - 'a'];
			} else if (letter == 'h') {
				semi = 11;
			} else if (letter != 'p') {
				return c.fail("note expected: a to h, p");
			}
			c.p++;
			if (c.p < c.end && (*c.p == '#' || *c.p == '_')) {
				if (semi < 0) return c.fail("sharp on a pause");
				semi++;
				c.p++;
			}
			bool dotted = false;
			if (c.p < c.end && *c.p == '.') {
				dotted = true;
				c.p++;
			}
			unsigned oct = o;
			if (c.number(v)) {
				if (v < 1 || v > 8) return c.fail("octave: 1 to 8");
				oct = v;
			}
			if (c.p < c.end && *c.p == '.') {
				dotted = true;
				c.p++;
			}
			c.skip_ws();
			if (c.p < c.end) {
				if (*c.p != ',') return c.fail("',' expected");
				c.p++;
			}
			Note n;
			n.key		= (semi < 0) ? PAUSE : (uint8_t)((oct + 1) * 12 + semi);
			n.units = (uint16_t)(WHOLE / dur * (dotted ? 3 : 2) / 2);
			out.notes.push_back(n);
		}
		if (out.notes.empty()) return c.fail("no notes");
		return true;
	}

	bool load(const char *file, Song &song) {
		song.channels.clear();
		if (file == nullptr || file[0] == '\0') return false;
		char path[256];
		FILE *f = open_file(file, path, sizeof(path));
		if (f == nullptr) {
			ESP_LOGE(TAG, "Cannot open %s", path);
			return false;
		}
		std::string line;
		bool too_long = false;
		bool ok				= true;
		unsigned row	= 0;
		while (song.channels.size() < MAX_CHANNELS
					 && read_line(f, line, too_long)) {
			row++;
			if (row == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0)
				line.erase(0, 3);	 // UTF-8 BOM
			if (line.find_first_not_of(" \t") == std::string::npos) continue;
			char err[64];
			Channel ch;
			if (too_long) {
				snprintf(err, sizeof(err), "longer than %u bytes", (unsigned)MAX_LINE);
				ok = false;
			} else {
				ok = parse(line.data(), line.size(), ch, err, sizeof(err));
			}
			if (!ok) {
				ESP_LOGE(TAG, "%s, line %u: %s", path, row, err);
				break;
			}
			song.channels.push_back(std::move(ch));
		}
		fclose(f);
		if (ok && song.channels.empty()) {
			ESP_LOGE(TAG, "%s: no ringtone", path);
			ok = false;
		}
		if (!ok) {
			song.channels.clear();
			return false;
		}
		ESP_LOGI(
				TAG, "%s: \"%s\", %u channel(s)", path, song.channels[0].name,
				(unsigned)song.channels.size());
		return true;
	}

	Renderer::Renderer(const Song &song, uint32_t rate, float level)
			: count_(std::min(song.channels.size(), MAX_CHANNELS)), rate_(rate) {
		ramp_ = std::max<uint32_t>(1, rate * RAMP_MS / 1000);
		gain_ = (count_ > 0) ? (int32_t)(level * 32768.0f / count_) : 0;
		for (size_t i = 0; i < count_; i++) voices_[i].ch = &song.channels[i];
		rewind();
	}

	void Renderer::rewind() {
		t_ = 0;
		for (size_t i = 0; i < count_; i++) {
			Voice &v = voices_[i];
			v.note	 = 0;
			v.units	 = 0;
			v.done	 = v.ch->notes.empty();
			if (!v.done) begin(v);
		}
	}

	// Exact from the start of the channel: no drift between channels.
	uint64_t Renderer::at(const Voice &v, uint32_t units) const {
		// whole note = 240 / bpm s
		return (uint64_t)units * rate_ * 240 / ((uint64_t)v.ch->bpm * WHOLE);
	}

	void Renderer::begin(Voice &v) {
		const Note &n = v.ch->notes[v.note];
		v.start				= at(v, v.units);
		v.end					= at(v, v.units + n.units);
		v.phase				= 0;
		v.inc					= 0;
		v.wave				= waves().w[0];
		if (n.key == PAUSE) return;
		const float f		= 440.0f * powf(2.0f, (n.key - 69) / 12.0f);
		const float top = 0.45f * rate_;
		if (f >= top) return;	 // above the band: silent
		v.inc = (uint32_t)(f / rate_ * 4294967296.0f);
		int h = 3;
		while (h > 0 && (2 * h + 1) * f >= top) h--;
		v.wave = waves().w[h];
	}

	size_t Renderer::render(int16_t *out, size_t frames) {
		size_t i = 0;
		for (; i < frames; i++, t_++) {
			int32_t acc = 0;
			bool any		= false;
			for (size_t c = 0; c < count_; c++) {
				Voice &v = voices_[c];
				while (!v.done && t_ >= v.end) {
					v.units += v.ch->notes[v.note].units;
					if (++v.note >= v.ch->notes.size()) {
						v.done = true;
					} else {
						begin(v);
					}
				}
				if (v.done) continue;
				any = true;
				if (v.inc == 0) continue;
				int32_t s = v.wave[v.phase >> 24] * gain_ >> 15;
				v.phase += v.inc;
				const uint64_t pos	= t_ - v.start;
				const uint64_t len	= v.end - v.start;
				const uint64_t edge = std::min(pos, len - 1 - pos);
				if (edge < ramp_) s = s * (int32_t)edge / (int32_t)ramp_;
				acc += s;
			}
			if (!any) break;
			out[i] = (int16_t)acc;
		}
		return i;
	}

}	 // namespace esp_brookesia::apps::rtttl
