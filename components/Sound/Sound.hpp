#pragma once

#include <cstddef>
#include <cstdint>

namespace esp_brookesia::apps {

	// ES7210 microphones (MIC1 top, MIC2 bottom) and ES8311 speaker (mono), one
	// duplex I2S bus: running together, both use the same sample rate.
	// Any task, not from an ISR. The codecs start on first use.
	class Sound {
	 public:
		struct Format {
			uint32_t sample_rate;	 // 8000..48000 Hz
			uint8_t bits;					 // 16, 24 or 32
			uint8_t channels;			 // mics: 1 = MIC1, 2 = MIC1 + MIC2 interleaved
		};

		static constexpr float MIC_GAIN_DB	= 24.0f;	// ES7210 PGA, 3 dB steps
		static constexpr int DEFAULT_VOLUME = 60;			// 0..100

		// ---- Microphones: one user at a time ----
		static bool setMicFormat(const Format &format);	 // false: invalid, running
		static Format getMicFormat();
		// false: in use, codec error, or the speaker plays at another rate.
		static bool startMic();
		static void stopMic();	// once the readMic() loop has stopped
		// Pull: blocks until len bytes (whole frames) are read. len, 0 on error.
		static size_t readMic(void *data, size_t len);

		// ---- Speaker stream (mono PCM) ----
		// The last of startSpeaker() / playTune() / playFile() gets the speaker.
		static bool setSpeakerFormat(uint32_t sample_rate, uint8_t bits);
		static Format getSpeakerFormat();	 // channels: 1
		// Stops a tune / file. false: codec error, or the mics run at another rate.
		static bool startSpeaker();
		static void stopSpeaker();	// what is queued is played first
		// Push: blocks until queued. len, 0 when the stream lost the speaker.
		static size_t writeSpeaker(const void *data, size_t len);

		// ---- Volume, on the fly ----
		static void setVolume(int percent);	 // 0..100
		static int getVolume();

		// ---- Tunes and files: async, stop() ends them ----
		enum class Tune : uint8_t {
			BEEP,
			DOUBLE_BEEP,	// bip-bip
			TRIPLE_BEEP,
			LONG_BEEP,
			SUCCESS,	// rising two-tone
			FAILURE,	// falling low two-tone
			NOTIFY,		// short chime
			ALARM,		// anti-theft siren, 800 <-> 2400 Hz sweep
			WARBLE,		// fast two-tone emergency
		};
		// repeat 0: until stop(). At the mics' rate while they run.
		static bool playTune(Tune tune, uint16_t repeat = 1);
		// RTTTL ringtones (rtttl.hpp): the first 4 non-empty lines play together,
		// one channel each. A name without '/' first is read from /sdcard/rtttl.
		// false: no file, or a line is not valid RTTTL. Played like a tune.
		static bool playRtttl(const char *file, uint16_t repeat = 1);
		// By extension: Opus (Ogg), AAC, M4A, FLAC, AMR (esp_audio_codec), RTTTL
		// (playRtttl()), else esp-audio-player (WAV, MP3). false: no file, player
		// busy, codec error.
		// A file at another rate than the running mics stops at its first block.
		static bool playFile(const char *path);
		static bool canPlay(const char *path);	// extension of a supported format
		static void stop();
		static bool isPlaying();	// tune or file
	};

}	 // namespace esp_brookesia::apps
