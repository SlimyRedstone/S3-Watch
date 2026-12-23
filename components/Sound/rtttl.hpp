#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// RTTTL ringtones: "name:d=4,o=6,b=63:8e6,16p,8d#.6,...".
// Played through Sound::playRtttl() / Sound::playFile().
namespace esp_brookesia::apps::rtttl {

	constexpr size_t MAX_CHANNELS = 4;
	constexpr uint8_t PAUSE				= 0;

	struct Note {
		uint8_t key;		 // MIDI number (69 = A4, 440 Hz), PAUSE
		uint16_t units;	 // 1/128 of a whole note
	};

	struct Channel {
		char name[32];
		uint16_t bpm;
		std::vector<Note> notes;
	};

	struct Song {
		std::vector<Channel> channels;	// 1..MAX_CHANNELS
	};

	// One ringtone. false: invalid, err says where.
	bool parse(
			const char *line, size_t len, Channel &out, char *err, size_t err_len);

	// First MAX_CHANNELS non-empty lines, one channel each, all valid.
	// "/..." as given, else under /sdcard/rtttl; ".rtttl" tried when the name
	// has no extension.
	bool load(const char *file, Song &song);

	// Channels mixed to 16-bit mono, band-limited square voices.
	class Renderer {
	 public:
		Renderer(const Song &song, uint32_t rate, float level);
		// Frames written: fewer than asked at the end of the song.
		size_t render(int16_t *out, size_t frames);
		void rewind();

	 private:
		struct Voice {
			const Channel *ch;
			size_t note;
			uint32_t units;	 // before the note
			uint64_t start;	 // samples
			uint64_t end;
			uint32_t phase;
			uint32_t inc;	 // 0: silent
			const int16_t *wave;
			bool done;
		};

		uint64_t at(const Voice &v, uint32_t units) const;
		void begin(Voice &v);

		Voice voices_[MAX_CHANNELS] = {};
		size_t count_;
		uint32_t rate_;
		uint32_t ramp_;
		int32_t gain_;	// Q15, per voice
		uint64_t t_ = 0;
	};

}	 // namespace esp_brookesia::apps::rtttl
