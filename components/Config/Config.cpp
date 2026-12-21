#include "Config.hpp"

#include <sys/stat.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "bsp/esp-bsp.h"
#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

namespace esp_brookesia::apps {

	namespace {

		const char *const TAG = "Config";

		constexpr EventBits_t SD_DONE_BIT
				= BIT0;	 // mount ended (card or not), hook done

		enum : int { SD_PENDING, SD_MOUNTED, SD_ABSENT };
		std::atomic<int> s_sd_state { SD_PENDING };
		std::once_flag s_mount_once;

		// Created on first use, from whichever task gets there first.
		EventGroupHandle_t sd_events() {
			static StaticEventGroup_t buf;
			static EventGroupHandle_t group = xEventGroupCreateStatic(&buf);
			return group;
		}

		int last_errno() {
			const int e = errno;
			return (e != 0) ? e : EIO;
		}

		// Parent folder of path, unless it exists.
		int make_parent_dir(const char *path) {
			const char *slash = strrchr(path, '/');
			if (slash == nullptr || slash == path) return 0;
			char dir[160];
			const size_t n = (size_t)(slash - path);
			if (n >= sizeof(dir)) return ENAMETOOLONG;
			memcpy(dir, path, n);
			dir[n]				 = '\0';
			struct stat st = {};
			if (stat(dir, &st) == 0) return 0;
			if (mkdir(dir, 0775) != 0 && errno != EEXIST) return last_errno();
			return 0;
		}

		cJSON *find_in_array(const cJSON *array, const char *key, int *index) {
			*index = -1;
			if (!cJSON_IsArray(array) || key == nullptr) return nullptr;
			int i							= 0;
			const cJSON *item = nullptr;
			cJSON_ArrayForEach(item, array) {
				cJSON *v = Config::getValueFromKey(item, key);
				if (v != nullptr) {
					*index = i;
					return v;
				}
				i++;
			}
			return nullptr;
		}

	}	 // namespace

	// ---------------------------------------------------------------------------
	// SD card
	// ---------------------------------------------------------------------------
	bool Config::mountSdCard(MountedHook after) {
		std::call_once(s_mount_once, [after] {
			const esp_err_t e = bsp_sdcard_mount();
			s_sd_state				= (e == ESP_OK) ? SD_MOUNTED : SD_ABSENT;
			if (e != ESP_OK)
				ESP_LOGW(TAG, "SD card not mounted (%s)", esp_err_to_name(e));
			if (after != nullptr) after(e == ESP_OK);
			xEventGroupSetBits(sd_events(), SD_DONE_BIT);
		});
		return isSdMounted();
	}

	bool Config::isSdMounted() { return s_sd_state == SD_MOUNTED; }

	bool Config::waitSdCard(uint32_t timeout_ms) {
		if ((xEventGroupGetBits(sd_events()) & SD_DONE_BIT) == 0) {
			const TickType_t wait = (timeout_ms == UINT32_MAX) ?
																	portMAX_DELAY :
																	pdMS_TO_TICKS(timeout_ms);
			xEventGroupWaitBits(sd_events(), SD_DONE_BIT, pdFALSE, pdTRUE, wait);
		}
		return isSdMounted();
	}

	const char *Config::sdRelativePath(const char *path) {
		static constexpr char ROOT[] = BSP_SD_MOUNT_POINT "/";
		if (path != nullptr && strncmp(path, ROOT, sizeof(ROOT) - 1) == 0)
			return path + sizeof(ROOT) - 1;
		return path;
	}

	// ---------------------------------------------------------------------------
	// Files
	// ---------------------------------------------------------------------------
	cJSON *Config::getConfig(const char *path, int *error, size_t max_len) {
		int err			= 0;
		cJSON *json = nullptr;
		FILE *f			= (path != nullptr) ? fopen(path, "r") : nullptr;
		if (f == nullptr) {
			err = (path != nullptr) ? last_errno() : EINVAL;
		} else {
			// Heap: 8 KB would not fit most task stacks
			char *buf = (max_len > 1) ? (char *)calloc(1, max_len) : nullptr;
			if (buf == nullptr) {
				err = ENOMEM;
			} else {
				const size_t n = fread(buf, 1, max_len - 1, f);
				if (ferror(f)) {
					err = EIO;
				} else if (n == 0 || (json = cJSON_Parse(buf)) == nullptr) {
					err = EINVAL;
				}
				if (n == max_len - 1)
					ESP_LOGW(TAG, "%s is larger than %u B, cut", path, (unsigned)max_len);
				free(buf);
			}
			fclose(f);
		}
		if (error != nullptr) *error = err;
		return json;
	}

	int Config::setConfig(const char *path, const cJSON *json) {
		if (path == nullptr || json == nullptr) return EINVAL;
		char *text = cJSON_Print(json);
		if (text == nullptr) return ENOMEM;
		int err = make_parent_dir(path);
		if (err == 0) {
			FILE *f = fopen(path, "w");
			if (f == nullptr) {
				err = last_errno();
			} else {
				if (fputs(text, f) < 0) err = last_errno();
				if (fclose(f) != 0 && err == 0) err = last_errno();
			}
		}
		cJSON_free(text);
		return err;
	}

	// ---------------------------------------------------------------------------
	// Lookups
	// ---------------------------------------------------------------------------
	cJSON *Config::getValueFromKey(const cJSON *json, const char *key) {
		if (!cJSON_IsObject(json) || key == nullptr) return nullptr;
		return cJSON_GetObjectItem(json, key);
	}

	cJSON *Config::getValueFromArray(const cJSON *array, const char *key) {
		int index;
		return find_in_array(array, key, &index);
	}

	int Config::getIndexFromArray(const cJSON *array, const char *key) {
		int index;
		find_in_array(array, key, &index);
		return index;
	}

	bool Config::getBool(const cJSON *json, const char *key, bool def) {
		const cJSON *v = getValueFromKey(json, key);
		return cJSON_IsBool(v) ? cJSON_IsTrue(v) : def;
	}

	int Config::getInt(
			const cJSON *json, const char *key, int def, int min, int max) {
		const cJSON *v = getValueFromKey(json, key);
		int r					 = cJSON_IsNumber(v) ? v->valueint : def;
		if (r < min) r = min;
		if (r > max) r = max;
		return r;
	}

}	 // namespace esp_brookesia::apps
