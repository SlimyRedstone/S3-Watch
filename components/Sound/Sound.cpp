#include "Sound.hpp"

#include <strings.h>

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

#include "audio_player.h"
#include "bsp/esp-bsp.h"
#include "esp_aac_dec.h"
#include "esp_amrnb_dec.h"
#include "esp_amrwb_dec.h"
#include "esp_audio_dec.h"
#include "esp_audio_simple_dec.h"
#include "esp_codec_dev.h"
#include "esp_flac_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_opus_dec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "impl/esp_m4a_dec.h"
#include "rtttl.hpp"

namespace esp_brookesia::apps {

	namespace {

		const char *const TAG = "Sound";

		constexpr uint32_t TUNE_RATE		= 16000;	// tunes while the mics are off
		constexpr size_t TUNE_CHUNK			= 256;		// frames per write
		constexpr int RAMP_MS						= 4;			// tone fade in / out: no clicks
		constexpr float TUNE_LEVEL			= 0.7f;	 // of full scale, before the volume
		constexpr uint16_t RTTTL_GAP_MS = 500;	 // between two repeats
		// BSP I2S: 6 DMA buffers of 240 frames. Zeros over all of them: the tail is
		// played, no stale buffer loops while TX stays on for the mics.
		constexpr size_t FLUSH_FRAMES = 7 * 240;
		constexpr float TWO_PI				= 6.28318531f;
		constexpr uint32_t DEC_STACK	= 24 * 1024;	// PSRAM; esp_audio_codec ~20 KB
		constexpr size_t DEC_IN_CHUNK = 4096;
		constexpr size_t DEC_OUT_START	 = 4096;	// PCM buffer, grows on demand
		constexpr size_t DEC_WRITE_CHUNK = 1024;	// bytes per locked write
		constexpr size_t OGG_PACKET_MAX	 = 8192;	// larger Opus packets skipped
		constexpr uint32_t OPUS_RATES[]	 = { 8000, 12000, 16000, 24000, 48000 };

		enum class Source : uint8_t { NONE, STREAM, TUNE, PLAYER, DECODER };
		// NONE: unknown extension, esp-audio-player probes the content.
		enum class Codec : uint8_t {
			NONE,
			PLAYER,
			OGG,
			AAC,
			M4A,
			FLAC,
			AMR,
			RTTTL
		};

		std::mutex s_lock;	// devices, formats, source changes
		esp_codec_dev_handle_t s_spk = nullptr;
		esp_codec_dev_handle_t s_mic = nullptr;
		bool s_spk_open							 = false;
		std::atomic<bool> s_mic_open { false };
		Sound::Format s_spk_open_fmt = {};
		Sound::Format s_spk_fmt			 = { 16000, 16, 1 };
		Sound::Format s_mic_fmt			 = { 16000, 16, 2 };
		std::atomic<Source> s_source { Source::NONE };
		std::atomic<int> s_volume { Sound::DEFAULT_VOLUME };

		TaskHandle_t s_tune_task = nullptr;
		uint32_t s_tune_gen			 = 0;	 // every start / stop: a running tune ends
		Sound::Tune s_tune			 = Sound::Tune::BEEP;
		uint16_t s_tune_repeat	 = 1;
		std::unique_ptr<rtttl::Song> s_tune_song;	 // set: played instead of s_tune
		int16_t s_tune_buf[TUNE_CHUNK];						 // tune task only

		bool s_player_ready			= false;
		int s_files							= 0;	// sent to the player, until their MUTE
		uint8_t s_file_channels = 1;

		TaskHandle_t s_dec_task = nullptr;
		uint32_t s_dec_gen			= 0;	// every start / stop: a running decode ends
		FILE *s_dec_file				= nullptr;	// opened by playFile(), for the task
		Codec s_dec_codec				= Codec::NONE;
		bool s_codecs_ready			= false;

		bool valid(uint32_t rate, uint8_t bits) {
			return rate >= 8000 && rate <= 48000
						 && (bits == 16 || bits == 24 || bits == 32);
		}

		bool init_locked() {
			if (s_spk == nullptr) s_spk = bsp_audio_codec_speaker_init();
			if (s_mic == nullptr) s_mic = bsp_audio_codec_microphone_init();
			if (s_spk == nullptr || s_mic == nullptr) {
				ESP_LOGE(TAG, "Codec init failed");
				return false;
			}
			return true;
		}

		esp_codec_dev_sample_info_t sample_info(const Sound::Format &f) {
			esp_codec_dev_sample_info_t fs = {};
			fs.bits_per_sample						 = f.bits;
			fs.channel										 = f.channels;
			fs.sample_rate								 = f.sample_rate;
			return fs;
		}

		bool speaker_open_locked(uint32_t rate, uint8_t bits) {
			if (s_mic_open && rate != s_mic_fmt.sample_rate) {
				ESP_LOGE(
						TAG, "Speaker at %" PRIu32 " Hz: the mics run at %" PRIu32 " Hz",
						rate, s_mic_fmt.sample_rate);
				return false;
			}
			if (s_spk_open && s_spk_open_fmt.sample_rate == rate
					&& s_spk_open_fmt.bits == bits)
				return true;
			if (!init_locked()) return false;
			if (s_spk_open) {
				esp_codec_dev_close(s_spk);
				s_spk_open = false;
			}
			const Sound::Format f					 = { rate, bits, 1 };
			esp_codec_dev_sample_info_t fs = sample_info(f);
			if (esp_codec_dev_open(s_spk, &fs) != ESP_CODEC_DEV_OK) {
				esp_codec_dev_close(s_spk);
				ESP_LOGE(
						TAG, "Speaker open failed (%" PRIu32 " Hz, %u bits)", rate,
						(unsigned)bits);
				return false;
			}
			esp_codec_dev_set_out_vol(s_spk, s_volume);
			s_spk_open		 = true;
			s_spk_open_fmt = f;
			return true;
		}

		void speaker_close_locked() {
			if (!s_spk_open) return;
			static uint8_t zeros[480] = {};	 // whole 16 / 24 / 32-bit frames
			size_t left								= FLUSH_FRAMES * (s_spk_open_fmt.bits / 8);
			while (left > 0) {
				const size_t n = std::min(left, sizeof(zeros));
				esp_codec_dev_write(s_spk, zeros, (int)n);
				left -= n;
			}
			esp_codec_dev_close(s_spk);
			s_spk_open = false;
		}

		// Ends the current stream / tune / file.
		void release_locked() {
			if (s_source == Source::TUNE) {
				s_tune_gen++;
				s_tune_song.reset();	// not picked up by the tune task yet
			}
			if (s_source == Source::PLAYER) audio_player_stop();
			if (s_source == Source::DECODER) s_dec_gen++;
			s_source = Source::NONE;
			speaker_close_locked();
		}

		// ---- Tunes ----
		enum Wave : uint8_t { SINE, SQUARE };
		struct Step {
			uint16_t f0;	// Hz, 0: silence
			uint16_t f1;	// Hz at the end: f0 != f1 sweeps
			uint16_t ms;
			Wave wave;
			bool ramp;	// fade in / out
		};
		struct TuneDef {
			const Step *steps;
			uint8_t count;
			uint16_t gap_ms;	// between two repeats
		};

		constexpr Step T_BEEP[]		= { { 2000, 2000, 120, SINE, true } };
		constexpr Step T_DOUBLE[] = { { 2000, 2000, 90, SINE, true },
																	{ 0, 0, 70, SINE, false },
																	{ 2000, 2000, 90, SINE, true } };
		constexpr Step T_TRIPLE[] = { { 2000, 2000, 80, SINE, true },
																	{ 0, 0, 60, SINE, false },
																	{ 2000, 2000, 80, SINE, true },
																	{ 0, 0, 60, SINE, false },
																	{ 2000, 2000, 80, SINE, true } };
		constexpr Step T_LONG[]		= { { 2000, 2000, 600, SINE, true } };
		constexpr Step T_SUCCESS[]
				= { { 1319, 1319, 90, SINE, true }, { 1760, 1760, 160, SINE, true } };
		constexpr Step T_FAILURE[] = { { 440, 440, 140, SQUARE, true },
																	 { 0, 0, 40, SINE, false },
																	 { 330, 330, 260, SQUARE, true } };
		constexpr Step T_NOTIFY[]
				= { { 1568, 1568, 70, SINE, true }, { 2093, 2093, 140, SINE, true } };
		constexpr Step T_ALARM[]	= { { 800, 2400, 400, SQUARE, false },
																	{ 2400, 800, 400, SQUARE, false } };
		constexpr Step T_WARBLE[] = { { 1400, 1400, 150, SQUARE, false },
																	{ 1900, 1900, 150, SQUARE, false } };

		template<size_t N>
		constexpr TuneDef def(const Step (&steps)[N], uint16_t gap_ms) {
			return { steps, (uint8_t)N, gap_ms };
		}

		// Sound::Tune order.
		constexpr TuneDef TUNES[] = {
			def(T_BEEP, 200),		def(T_DOUBLE, 300),	 def(T_TRIPLE, 400),
			def(T_LONG, 300),		def(T_SUCCESS, 300), def(T_FAILURE, 300),
			def(T_NOTIFY, 300), def(T_ALARM, 0),		 def(T_WARBLE, 0),
		};
		constexpr size_t TUNE_COUNT = sizeof(TUNES) / sizeof(TUNES[0]);
		static_assert(TUNE_COUNT == (size_t)Sound::Tune::WARBLE + 1);

		float wave_sample(Wave wave, float phase, float f, uint32_t rate) {
			if (wave == SINE) return sinf(phase);
			// Band-limited square: odd harmonics below 0.45 * rate, up to the 7th.
			float s = 0.0f;
			for (int k = 1; k <= 7 && k * f < 0.45f * rate; k += 2)
				s += sinf(k * phase) / k;
			return s * 1.27323954f;	 // 4 / pi
		}

		// Lock per chunk: stop() / a new tune end the tune between two chunks.
		bool write_tune_chunk(int16_t *buf, size_t frames, uint32_t gen) {
			std::lock_guard<std::mutex> lock(s_lock);
			if (s_tune_gen != gen || s_source != Source::TUNE) return false;
			esp_codec_dev_write(s_spk, buf, (int)(frames * sizeof(int16_t)));
			return true;
		}

		bool render_step(
				const Step &st, uint32_t rate, uint32_t gen, float &phase) {
			int16_t *buf			= s_tune_buf;
			const size_t n		= (size_t)st.ms * rate / 1000;
			const size_t ramp = (size_t)RAMP_MS * rate / 1000;
			size_t i					= 0;
			while (i < n) {
				const size_t m = std::min(TUNE_CHUNK, n - i);
				for (size_t j = 0; j < m; j++, i++) {
					float v = 0.0f;
					if (st.f0 != 0) {
						const float f = st.f0 + ((float)st.f1 - st.f0) * i / n;
						phase += TWO_PI * f / rate;
						if (phase >= TWO_PI) phase -= TWO_PI;
						v = wave_sample(st.wave, phase, f, rate);
						if (st.ramp && ramp > 0) {
							const size_t edge = std::min(i, n - 1 - i);
							if (edge < ramp) v *= (float)edge / ramp;
						}
					}
					buf[j] = (int16_t)(v * TUNE_LEVEL * 32767.0f);
				}
				if (!write_tune_chunk(buf, m, gen)) return false;
			}
			return true;
		}

		void play_tune(
				Sound::Tune tune, uint32_t rate, uint16_t repeat, uint32_t gen) {
			const TuneDef &d = TUNES[(size_t)tune];
			const Step gap	 = { 0, 0, d.gap_ms, SINE, false };
			float phase			 = 0.0f;
			bool alive			 = true;
			for (uint32_t r = 0; alive && (repeat == 0 || r < repeat); r++) {
				if (r > 0 && d.gap_ms > 0) alive = render_step(gap, rate, gen, phase);
				for (uint8_t s = 0; alive && s < d.count; s++)
					alive = render_step(d.steps[s], rate, gen, phase);
			}
		}

		void play_song(
				const rtttl::Song &song, uint32_t rate, uint16_t repeat, uint32_t gen) {
			rtttl::Renderer song_pcm(song, rate, TUNE_LEVEL);
			const Step gap = { 0, 0, RTTTL_GAP_MS, SINE, false };
			float phase		 = 0.0f;
			bool alive		 = true;
			for (uint32_t r = 0; alive && (repeat == 0 || r < repeat); r++) {
				if (r > 0) {
					alive = render_step(gap, rate, gen, phase);
					song_pcm.rewind();
				}
				size_t got = TUNE_CHUNK;
				while (alive && got == TUNE_CHUNK) {
					got = song_pcm.render(s_tune_buf, TUNE_CHUNK);
					if (got > 0) alive = write_tune_chunk(s_tune_buf, got, gen);
				}
			}
		}

		void tune_task(void *) {
			for (;;) {
				ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
				uint32_t gen, rate;
				Sound::Tune tune;
				uint16_t repeat;
				std::unique_ptr<rtttl::Song> song;
				{
					std::lock_guard<std::mutex> lock(s_lock);
					if (s_source != Source::TUNE) continue;
					gen		 = s_tune_gen;
					tune	 = s_tune;
					repeat = s_tune_repeat;
					rate	 = s_spk_open_fmt.sample_rate;
					song	 = std::move(s_tune_song);
				}
				if (song) {
					play_song(*song, rate, repeat, gen);
					song.reset();
				} else {
					play_tune(tune, rate, repeat, gen);
				}
				std::lock_guard<std::mutex> lock(s_lock);
				if (s_tune_gen == gen && s_source == Source::TUNE) {
					s_source = Source::NONE;
					speaker_close_locked();
				}
			}
		}

		// song: an RTTTL ringtone, else s_tune.
		bool tune_start_locked(uint16_t repeat, std::unique_ptr<rtttl::Song> song) {
			if (s_tune_task == nullptr
					&& xTaskCreatePinnedToCore(
								 tune_task, "snd_tune", 4096, nullptr, 5, &s_tune_task, 0)
								 != pdPASS) {
				s_tune_task = nullptr;
				ESP_LOGE(TAG, "Tune task not started");
				return false;
			}
			if (s_source != Source::NONE && s_source != Source::TUNE)
				release_locked();
			s_tune_gen++;
			const uint32_t rate = s_mic_open ? s_mic_fmt.sample_rate : TUNE_RATE;
			if (!speaker_open_locked(rate, 16)) {
				s_tune_song.reset();
				s_source = Source::NONE;
				return false;
			}
			s_tune_repeat = repeat;
			s_tune_song		= std::move(song);
			s_source			= Source::TUNE;
			xTaskNotifyGive(s_tune_task);
			return true;
		}

		// ---- Files (esp-audio-player task) ----
		// After each file, played to its end or stopped.
		esp_err_t player_mute(AUDIO_PLAYER_MUTE_SETTING setting) {
			if (setting != AUDIO_PLAYER_MUTE) return ESP_OK;
			std::lock_guard<std::mutex> lock(s_lock);
			if (s_files > 0) s_files--;
			if (s_files == 0 && s_source == Source::PLAYER) {
				s_source = Source::NONE;
				speaker_close_locked();
			}
			return ESP_OK;
		}

		esp_err_t player_clk(uint32_t rate, uint32_t bits, i2s_slot_mode_t ch) {
			std::lock_guard<std::mutex> lock(s_lock);
			if (s_source != Source::PLAYER) return ESP_FAIL;	// stopped, taken over
			if (bits != 16 && bits != 32) {
				ESP_LOGE(TAG, "%" PRIu32 "-bit files not supported", bits);
				return ESP_FAIL;
			}
			if (!speaker_open_locked(rate, (uint8_t)bits)) return ESP_FAIL;
			s_file_channels = (ch == I2S_SLOT_MODE_STEREO) ? 2 : 1;
			return ESP_OK;
		}

		// Stereo (the player doubles mono files) -> mono, in place.
		size_t downmix(void *buf, size_t len, uint8_t bits) {
			if (bits == 16) {
				int16_t *s		 = static_cast<int16_t *>(buf);
				const size_t n = len / 4;
				for (size_t i = 0; i < n; i++)
					s[i] = (int16_t)(((int32_t)s[2 * i] + s[2 * i + 1]) >> 1);
				return n * 2;
			}
			int32_t *s		 = static_cast<int32_t *>(buf);
			const size_t n = len / 8;
			for (size_t i = 0; i < n; i++)
				s[i] = (int32_t)(((int64_t)s[2 * i] + s[2 * i + 1]) >> 1);
			return n * 4;
		}

		esp_err_t player_write(
				void *buf, size_t len, size_t *written, uint32_t timeout_ms) {
			(void)timeout_ms;
			if (written != nullptr) *written = len;	 // dropped data too: no error log
			std::lock_guard<std::mutex> lock(s_lock);
			if (s_source != Source::PLAYER || !s_spk_open) return ESP_OK;
			size_t out = len;
			if (s_file_channels == 2) out = downmix(buf, len, s_spk_open_fmt.bits);
			if (esp_codec_dev_write(s_spk, buf, (int)out) != ESP_CODEC_DEV_OK)
				return ESP_FAIL;
			return ESP_OK;
		}

		// ---- Files (esp_audio_codec, own task) ----
		Codec codec_of(const char *path) {
			struct Ext {
				const char *ext;
				Codec codec;
			};
			static constexpr Ext EXTS[] = {
				{ ".mp3", Codec::PLAYER }, { ".wav", Codec::PLAYER },
				{ ".opus", Codec::OGG },	 { ".ogg", Codec::OGG },
				{ ".oga", Codec::OGG },		 { ".aac", Codec::AAC },
				{ ".m4a", Codec::M4A },		 { ".flac", Codec::FLAC },
				{ ".amr", Codec::AMR },		 { ".rtttl", Codec::RTTTL },
			};
			const char *dot = strrchr(path, '.');
			if (dot == nullptr || strchr(dot, '/') != nullptr) return Codec::NONE;
			for (const Ext &e : EXTS)
				if (strcasecmp(dot, e.ext) == 0) return e.codec;
			return Codec::NONE;
		}

		// Registered once: only these decoders are linked.
		void codecs_register_locked() {
			if (s_codecs_ready) return;
			const esp_audio_err_t res[] = {
				esp_opus_dec_register(),	esp_aac_dec_register(),
				esp_flac_dec_register(),	esp_amrnb_dec_register(),
				esp_amrwb_dec_register(), esp_m4a_dec_register(),
			};
			for (esp_audio_err_t e : res)
				if (e != ESP_AUDIO_ERR_OK && e != ESP_AUDIO_ERR_ALREADY_EXIST)
					ESP_LOGW(TAG, "Decoder registration: %d", (int)e);
			s_codecs_ready = true;
		}

		// PSRAM first.
		struct Buf {
			uint8_t *p = nullptr;
			size_t cap = 0;
			~Buf() { heap_caps_free(p); }
			bool reserve(size_t n) {
				if (n <= cap) return true;
				void *q = heap_caps_realloc_prefer(
						p, n, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
				if (q == nullptr) return false;
				p		= static_cast<uint8_t *>(q);
				cap = n;
				return true;
			}
		};

		// 16-bit PCM, 1 or 2 channels. false: stopped, taken over, rate refused.
		bool dec_output(
				uint8_t *pcm, size_t len, uint32_t rate, uint8_t channels,
				uint32_t gen) {
			if (channels == 2) len = downmix(pcm, len, 16);
			for (size_t off = 0; off < len;) {
				const size_t n = std::min(len - off, DEC_WRITE_CHUNK);
				std::lock_guard<std::mutex> lock(s_lock);
				if (s_dec_gen != gen || s_source != Source::DECODER) return false;
				if (!speaker_open_locked(rate, 16)) return false;
				esp_codec_dev_write(s_spk, pcm + off, (int)n);
				off += n;
			}
			return true;
		}

		// Ogg (RFC 3533) packets of the file's first logical stream.
		class OggReader {
		 public:
			explicit OggReader(FILE *f): f_(f) {}

			// len: full packet size. over: larger than cap, not stored.
			// false: end of file, broken page.
			bool next(uint8_t *buf, size_t cap, size_t &len, bool &over) {
				len	 = 0;
				over = false;
				for (;;) {
					if (seg_ == nseg_) {
						if (!page()) return false;
						continue;
					}
					const size_t n = lacing_[seg_++];
					if (!over && len + n <= cap) {
						if (fread(buf + len, 1, n, f_) != n) return false;
					} else {
						over = true;
						if (fseek(f_, (long)n, SEEK_CUR) != 0) return false;
					}
					len += n;
					if (n < 255) return true;
				}
			}

		 private:
			bool page() {
				for (;;) {
					uint8_t h[27];
					if (fread(h, 1, sizeof(h), f_) != sizeof(h)
							|| memcmp(h, "OggS", 4) != 0 || h[4] != 0)
						return false;
					const uint32_t serial
							= h[14] | (h[15] << 8) | (h[16] << 16) | ((uint32_t)h[17] << 24);
					nseg_ = h[26];
					seg_	= 0;
					if (fread(lacing_, 1, nseg_, f_) != nseg_) return false;
					if (!have_serial_) {
						serial_			 = serial;
						have_serial_ = true;
					}
					if (serial == serial_) return true;
					long body = 0;	// other stream: skipped
					for (uint8_t i = 0; i < nseg_; i++) body += lacing_[i];
					if (fseek(f_, body, SEEK_CUR) != 0) return false;
				}
			}

			FILE *f_;
			uint8_t lacing_[255];
			uint8_t nseg_			= 0;
			uint8_t seg_			= 0;
			uint32_t serial_	= 0;
			bool have_serial_ = false;
		};

		// The mics' rate when Opus can decode at it: no rate clash.
		uint32_t opus_rate() {
			std::lock_guard<std::mutex> lock(s_lock);
			if (s_mic_open)
				for (uint32_t r : OPUS_RATES)
					if (r == s_mic_fmt.sample_rate) return r;
			return 48000;
		}

		// RFC 7845, channel mapping family 0 (mono / stereo).
		void play_ogg(FILE *f, uint32_t gen) {
			OggReader ogg(f);
			Buf pkt, pcm;
			if (!pkt.reserve(OGG_PACKET_MAX) || !pcm.reserve(DEC_OUT_START)) return;
			size_t len = 0;
			bool over	 = false;
			if (!ogg.next(pkt.p, pkt.cap, len, over) || over || len < 19
					|| memcmp(pkt.p, "OpusHead", 8) != 0) {
				ESP_LOGE(TAG, "Not an Ogg Opus file");
				return;
			}
			const uint8_t channels	= pkt.p[9];
			const uint32_t pre_skip = pkt.p[10] | (pkt.p[11] << 8);	 // 48 kHz
			if (channels < 1 || channels > 2 || pkt.p[18] != 0) {
				ESP_LOGE(TAG, "Opus: %u channels not supported", (unsigned)channels);
				return;
			}
			if (!ogg.next(pkt.p, pkt.cap, len, over)) return;	 // OpusTags

			const uint32_t rate				 = opus_rate();
			esp_opus_dec_cfg_t oc			 = {};
			oc.sample_rate						 = rate;
			oc.channel								 = channels;
			oc.frame_duration					 = ESP_OPUS_DEC_FRAME_DURATION_INVALID;
			oc.self_delimited					 = false;
			esp_audio_dec_cfg_t cfg		 = { ESP_AUDIO_TYPE_OPUS, &oc, sizeof(oc) };
			esp_audio_dec_handle_t dec = nullptr;
			if (esp_audio_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
				ESP_LOGE(TAG, "Opus decoder not opened");
				return;
			}
			const size_t frame = channels * sizeof(int16_t);
			size_t skip				 = (size_t)pre_skip * rate / 48000 * frame;
			bool alive				 = true;
			while (alive && ogg.next(pkt.p, pkt.cap, len, over)) {
				if (over || len == 0) continue;
				esp_audio_dec_in_raw_t raw = { pkt.p, (uint32_t)len, 0 };
				while (alive && raw.len > 0) {
					esp_audio_dec_out_frame_t out = { pcm.p, (uint32_t)pcm.cap, 0, 0 };
					const esp_audio_err_t e = esp_audio_dec_process(dec, &raw, &out);
					if (e == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
						alive = pcm.reserve(out.needed_size);
						continue;
					}
					if (e != ESP_AUDIO_ERR_OK || raw.consumed == 0) break;	// damaged
					const size_t cut = std::min(skip, (size_t)out.decoded_size);
					skip -= cut;
					if (out.decoded_size > cut)
						alive = dec_output(
								pcm.p + cut, out.decoded_size - cut, rate, channels, gen);
					raw.buffer += raw.consumed;
					raw.len -= raw.consumed;
				}
			}
			esp_audio_dec_close(dec);
		}

		esp_audio_simple_dec_type_t amr_type(FILE *f) {
			char h[9]			 = {};
			const size_t n = fread(h, 1, sizeof(h), f);
			rewind(f);
			if (n == 9 && memcmp(h, "#!AMR-WB\n", 9) == 0)
				return ESP_AUDIO_SIMPLE_DEC_TYPE_AMRWB;
			if (n >= 6 && memcmp(h, "#!AMR\n", 6) == 0)
				return ESP_AUDIO_SIMPLE_DEC_TYPE_AMRNB;
			return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
		}

		void play_simple(FILE *f, Codec codec, uint32_t gen) {
			fseek(f, 0, SEEK_END);
			const long size = ftell(f);
			rewind(f);
			if (size <= 0) {
				ESP_LOGE(TAG, "Empty file");
				return;
			}
			esp_aac_dec_cfg_t aac					 = {};
			esp_m4a_dec_cfg_t m4a					 = {};
			aac.aac_plus_enable						 = true;	// HE-AAC: full bandwidth
			m4a.aac_plus_enable						 = true;
			esp_audio_simple_dec_cfg_t cfg = {};
			if (codec == Codec::AAC) {
				cfg = { ESP_AUDIO_SIMPLE_DEC_TYPE_AAC, &aac, sizeof(aac) };
			} else if (codec == Codec::M4A) {
				cfg = { ESP_AUDIO_SIMPLE_DEC_TYPE_M4A, &m4a, sizeof(m4a) };
			} else if (codec == Codec::FLAC) {
				cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
			} else {
				cfg.dec_type = amr_type(f);
			}
			if (cfg.dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
				ESP_LOGE(TAG, "Not an AMR file");
				return;
			}
			esp_audio_simple_dec_handle_t dec = nullptr;
			if (esp_audio_simple_dec_open(&cfg, &dec) != ESP_AUDIO_ERR_OK) {
				ESP_LOGE(TAG, "Decoder %d not opened", (int)cfg.dec_type);
				return;
			}
			Buf in, pcm;
			bool alive	= in.reserve(DEC_IN_CHUNK) && pcm.reserve(DEC_OUT_START);
			size_t left = (size_t)size;
			while (alive && left > 0) {
				const size_t n = fread(in.p, 1, std::min(left, DEC_IN_CHUNK), f);
				if (n == 0) break;
				left -= n;
				esp_audio_simple_dec_raw_t raw = { in.p, (uint32_t)n, left == 0, 0 };
				// Unconsumed input must stay as is until consumed.
				while (alive && raw.len > 0) {
					esp_audio_simple_dec_out_t out = { pcm.p, (uint32_t)pcm.cap, 0, 0 };
					const esp_audio_err_t e
							= esp_audio_simple_dec_process(dec, &raw, &out);
					if (e == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
						alive = pcm.reserve(out.needed_size);
						continue;
					}
					if (e != ESP_AUDIO_ERR_OK
							|| (raw.consumed == 0 && out.decoded_size == 0)) {
						ESP_LOGE(TAG, "Decoder %d: error %d", (int)cfg.dec_type, (int)e);
						alive = false;
						break;
					}
					if (out.decoded_size > 0) {
						esp_audio_simple_dec_info_t info = {};
						esp_audio_simple_dec_get_info(dec, &info);
						if (info.bits_per_sample != 16 || info.channel < 1
								|| info.channel > 2) {
							ESP_LOGE(
									TAG, "%u channels, %u bits not supported",
									(unsigned)info.channel, (unsigned)info.bits_per_sample);
							alive = false;
							break;
						}
						alive = dec_output(
								pcm.p, out.decoded_size, info.sample_rate, info.channel, gen);
					}
					raw.buffer += raw.consumed;
					raw.len -= raw.consumed;
				}
			}
			esp_audio_simple_dec_close(dec);
		}

		void dec_task(void *) {
			for (;;) {
				ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
				FILE *f;
				Codec codec;
				uint32_t gen;
				{
					std::lock_guard<std::mutex> lock(s_lock);
					f					 = s_dec_file;
					s_dec_file = nullptr;
					codec			 = s_dec_codec;
					gen				 = s_dec_gen;
					if (f != nullptr && s_source != Source::DECODER) {
						fclose(f);	// stopped before it started
						f = nullptr;
					}
				}
				if (f == nullptr) continue;
				if (codec == Codec::OGG) {
					play_ogg(f, gen);
				} else {
					play_simple(f, codec, gen);
				}
				fclose(f);
				std::lock_guard<std::mutex> lock(s_lock);
				if (s_dec_gen == gen && s_source == Source::DECODER) {
					s_source = Source::NONE;
					speaker_close_locked();
				}
			}
		}

		bool decode_locked(const char *path, Codec codec) {
			if (s_dec_task == nullptr
					&& xTaskCreatePinnedToCoreWithCaps(
								 dec_task, "snd_dec", DEC_STACK, nullptr, 5, &s_dec_task, 0,
								 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
								 != pdPASS) {
				s_dec_task = nullptr;
				ESP_LOGE(TAG, "Decode task not started");
				return false;
			}
			codecs_register_locked();
			FILE *fp = fopen(path, "rb");
			if (fp == nullptr) {
				ESP_LOGE(TAG, "Cannot open %s", path);
				return false;
			}
			if (s_source != Source::NONE) release_locked();
			if (s_dec_file != nullptr) fclose(s_dec_file);	// not started yet
			s_dec_file	= fp;
			s_dec_codec = codec;
			s_dec_gen++;
			s_source = Source::DECODER;
			xTaskNotifyGive(s_dec_task);
			return true;
		}

	}	 // namespace

	// ---- Microphones ----
	bool Sound::setMicFormat(const Format &format) {
		if (!valid(format.sample_rate, format.bits) || format.channels < 1
				|| format.channels > 2)
			return false;
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_mic_open) {
			ESP_LOGW(TAG, "Mic format: the mics are in use");
			return false;
		}
		s_mic_fmt = format;
		return true;
	}

	Sound::Format Sound::getMicFormat() {
		std::lock_guard<std::mutex> lock(s_lock);
		return s_mic_fmt;
	}

	bool Sound::startMic() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_mic_open) {
			ESP_LOGW(TAG, "Mics already in use");
			return false;
		}
		if (s_spk_open && s_spk_open_fmt.sample_rate != s_mic_fmt.sample_rate) {
			ESP_LOGE(
					TAG, "Mics at %" PRIu32 " Hz: the speaker plays at %" PRIu32 " Hz",
					s_mic_fmt.sample_rate, s_spk_open_fmt.sample_rate);
			return false;
		}
		if (!init_locked()) return false;
		esp_codec_dev_sample_info_t fs = sample_info(s_mic_fmt);
		if (esp_codec_dev_open(s_mic, &fs) != ESP_CODEC_DEV_OK) {
			esp_codec_dev_close(s_mic);
			ESP_LOGE(TAG, "Mic open failed");
			return false;
		}
		esp_codec_dev_set_in_gain(s_mic, MIC_GAIN_DB);
		s_mic_open = true;
		return true;
	}

	void Sound::stopMic() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (!s_mic_open) return;
		esp_codec_dev_close(s_mic);
		s_mic_open = false;
	}

	size_t Sound::readMic(void *data, size_t len) {
		if (data == nullptr || len == 0 || !s_mic_open) return 0;
		if (esp_codec_dev_read(s_mic, data, (int)len) != ESP_CODEC_DEV_OK) return 0;
		return len;
	}

	// ---- Speaker stream ----
	bool Sound::setSpeakerFormat(uint32_t sample_rate, uint8_t bits) {
		if (!valid(sample_rate, bits)) return false;
		std::lock_guard<std::mutex> lock(s_lock);
		s_spk_fmt = { sample_rate, bits, 1 };
		if (s_source != Source::STREAM) return true;
		if (speaker_open_locked(sample_rate, bits)) return true;
		s_source = Source::NONE;
		return false;
	}

	Sound::Format Sound::getSpeakerFormat() {
		std::lock_guard<std::mutex> lock(s_lock);
		return s_spk_fmt;
	}

	bool Sound::startSpeaker() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_source != Source::NONE && s_source != Source::STREAM)
			release_locked();
		if (!speaker_open_locked(s_spk_fmt.sample_rate, s_spk_fmt.bits)) {
			s_source = Source::NONE;
			return false;
		}
		s_source = Source::STREAM;
		return true;
	}

	void Sound::stopSpeaker() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_source != Source::STREAM) return;
		s_source = Source::NONE;
		speaker_close_locked();
	}

	size_t Sound::writeSpeaker(const void *data, size_t len) {
		if (data == nullptr || len == 0 || s_source != Source::STREAM) return 0;
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_source != Source::STREAM) return 0;
		// ES8311: volume in the codec, esp_codec_dev leaves the data untouched.
		void *buf = const_cast<void *>(data);
		if (esp_codec_dev_write(s_spk, buf, (int)len) != ESP_CODEC_DEV_OK) return 0;
		return len;
	}

	// ---- Volume ----
	void Sound::setVolume(int percent) {
		percent = std::clamp(percent, 0, 100);
		std::lock_guard<std::mutex> lock(s_lock);
		s_volume = percent;
		if (s_spk_open) esp_codec_dev_set_out_vol(s_spk, percent);
	}

	int Sound::getVolume() { return s_volume; }

	// ---- Tunes and files ----
	bool Sound::playTune(Tune tune, uint16_t repeat) {
		if ((size_t)tune >= TUNE_COUNT) return false;
		std::lock_guard<std::mutex> lock(s_lock);
		s_tune = tune;	// read by the tune task under the lock
		return tune_start_locked(repeat, nullptr);
	}

	bool Sound::playRtttl(const char *file, uint16_t repeat) {
		// Read and checked here, outside the lock: the SD card is slow.
		std::unique_ptr<rtttl::Song> song(new (std::nothrow) rtttl::Song());
		if (!song || !rtttl::load(file, *song)) return false;
		std::lock_guard<std::mutex> lock(s_lock);
		return tune_start_locked(repeat, std::move(song));
	}

	bool Sound::playFile(const char *path) {
		if (path == nullptr) return false;
		const Codec codec = codec_of(path);
		if (codec == Codec::RTTTL) return playRtttl(path);
		std::lock_guard<std::mutex> lock(s_lock);
		if (!init_locked()) return false;
		if (codec != Codec::NONE && codec != Codec::PLAYER)
			return decode_locked(path, codec);
		if (!s_player_ready) {
			audio_player_config_t cfg = {};
			cfg.mute_fn								= player_mute;
			cfg.clk_set_fn						= player_clk;
			cfg.write_fn							= player_write;
			cfg.priority							= 5;
			cfg.coreID								= 0;
			if (audio_player_new(cfg) != ESP_OK) {
				ESP_LOGE(TAG, "Audio player not started");
				return false;
			}
			s_player_ready = true;
		}
		FILE *fp = fopen(path, "rb");
		if (fp == nullptr) {
			ESP_LOGE(TAG, "Cannot open %s", path);
			return false;
		}
		if (s_source != Source::NONE && s_source != Source::PLAYER)
			release_locked();
		if (audio_player_play(fp) != ESP_OK) {	// last request still pending
			fclose(fp);
			return false;
		}
		s_files++;
		s_source = Source::PLAYER;
		return true;
	}

	bool Sound::canPlay(const char *path) {
		return path != nullptr && codec_of(path) != Codec::NONE;
	}

	void Sound::stop() {
		std::lock_guard<std::mutex> lock(s_lock);
		if (s_source != Source::NONE && s_source != Source::STREAM)
			release_locked();
	}

	bool Sound::isPlaying() {
		const Source s = s_source;
		return s != Source::NONE && s != Source::STREAM;
	}

}	 // namespace esp_brookesia::apps
