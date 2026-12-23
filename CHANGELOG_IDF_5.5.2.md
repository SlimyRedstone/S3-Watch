# Migration log: ESP-IDF v5.4.3 -> v5.5.2

Date: 2026-11-13. Target: ESP32-S3, Waveshare ESP32-S3-Touch-AMOLED-2.06.
Toolchain used by the 5.5.2 build: xtensa-esp-elf GCC 14.2.0 (`esp-14.2.0_20251107`), same major as 5.4.3.

## 1. Verdict

- The build break was **not** caused by ESP-IDF 5.5.2. All errors were in `components/Settings/Settings.cpp`
  and would fail on any IDF version: the C bridge for the EEZ-generated UI referenced `cfg` and `Settings`
  outside their namespace, and used struct fields (`user_wake_up`, `sleep_charge`, `vibrations_enabled`,
  `wifi_enabled`, `bluetooth_enabled`, `upgrade_enabled`, `espnow_enabled`) that do not exist in
  `Settings::AppConfig`. The committed HEAD (`fb2ec52`) contains the same code, so HEAD did not build on 5.4.3 either.
- No ESP-IDF 5.5 API change touches this codebase. Checked against the 5.5.2 headers and the official 5.5
  migration guide (touch sensor driver, TWAI driver, `esp_flash_os_functions_t::start` flags,
  `esp32s3/rtc.h` -> `esp_rtc_time.h`, Log V2, HTTP server header option, ESP-NOW send callback signature).
  None of these are used.
- Evidence the rest of the tree is 5.5.2-clean:
  - The failed build had already compiled 1735/2052 targets, including `Podometer.cpp`, the ULP RISC-V
    firmware (`ulp_pod`), XPowersLib, brookesia_core, every managed component, and the Settings UI `.c` files.
  - After the fixes, all 10 project translation units (`Settings.cpp`, `bsp_board_extra.c`, `BLEMouse.cpp`,
    `BLEMultiMedia.cpp`, `Flashlight.cpp`, `Recorder.cpp`, `RemoteNow.cpp`, `main.cpp`, `ClockApp.cpp`,
    `Podometer.cpp`) pass a `-fsyntax-only` pass using the exact flags from `build/compile_commands.json`
    and the 5.5.2 compiler. No build was run and no object files were written. Link and runtime are untested.

## 2. Files changed

### components/Settings/Settings.cpp
| Change | Reason |
|---|---|
| Added `using esp_brookesia::apps::Settings;` before the `extern "C"` block | `Settings::cfg` / `Settings::sleep_locked` were not visible from global scope (errors at lines 55-116). |
| Getters/setters now read and write `Settings::cfg` directly. Field mapping: `user_wake_up` -> `enable_user_button_wake_up`, `sleep_charge` -> `disable_sleep_on_charge`, `vibrations_enabled` -> `enable_vibrations`, `wifi_enabled` -> `enable_wifi`, `bluetooth_enabled` -> `enable_bluetooth`, `espnow_enabled` -> `enable_espnow`, `upgrade_enabled` -> `enable_upgrade` (new field) | The old names did not exist. The duplicate C globals (`bool dim_screen, user_wake_up, ...`) were removed: they were never initialised from the persisted config, so every switch rendered "off" regardless of the SD file. Behaviour change: switches now show the persisted value. |
| `get_version_value()`: buffer made `static` | Returned the address of a stack array (`-Wreturn-local-addr`). The generated `screens.c` stores that pointer as label text: use-after-return. |
| `set_version_value()`: `sizeof(value)` -> `sizeof(version_text) - 1` + NUL terminator | `sizeof(value)` is the pointer size (4), so at most 3 characters were copied. |
| `action_slider_changed()`: `(void)v;` | Unused-variable warning. Logic untouched (still a stub). |
| `loadFromSd()`: removed the six `cJSON_Delete(aa..af)` calls; added reading of `dim_screen` | `cJSON_GetObjectItem()` returns items owned by the root object, and `cJSON_Delete()` also frees every `->next` sibling. The old code therefore freed most of the `settings` object, then `cJSON_Delete(j)` freed it again: heap corruption on every boot where `/sdcard/.settings.json` exists. `dim_screen` was written by `saveToSd()` but never read back. |

### NimBLE host log level
- `CONFIG_BT_NIMBLE_LOG_LEVEL_WARNING=y` (was INFO). The host logged `GATT procedure initiated: notify` +
  `att_handle=..` for every HID report sent (mouse move at 30 ms, each media key twice). Compiled out now.

### BLE Mouse gestures
- `components/BLEMouse`: two-finger vertical drag scrolls (wheel notch every 10 px of travel, slide down = scroll
  down; scroll mode is latched for the whole press so a finger lifting early does not move the cursor). Quick single-finger
  tap (< 250 ms, < 12 px) sends a left click. Edge-swipe "back" is unchanged and suppressed for taps and scrolls.
  Second finger is detected via the FT5x06 touch-count register (register 0x02), as before; the 5.5.2 I2C driver accepts the
  second device handle at the touch address.
- Rev 2: scrolling now measures the mean Y of both fingers read straight from the controller (`read_touch()`, one 13-byte
  register read: TD_STATUS + two touch records) instead of LVGL's single point. The controller is free to swap which finger
  it reports first; with LVGL's point that swap either cancelled the travel or tripped the jump filter, so no notch was ever
  sent. One finger lifting early pauses scrolling instead of moving the cursor. `ESP_UTILS_LOGD` traces added
  (`scroll: start`, `scroll: dy=.. wheel=..`); raise the BLEMouse log level to debug to see them.
- Rev 3: the FT3168 datasheet (files.waveshare.com/wiki/common/FT3168.pdf, v0.6) says "single point touch and gesture
  **or** two-point touch" (self-capacitive); the mode is a firmware option and the board most likely ships in 1-point mode,
  so a finger count of 2 may never be reported. Added: (a) `touch: fingers=N` INFO trace on every count change, which
  settles that on the console; (b) a right-edge scroll strip (`SCROLL_STRIP_PX`=48, faint shaded column with up/down
  arrows): a one-finger drag that starts there scrolls (same notch rule) and does not move the cursor or count as a tap.
  Two-finger scroll is kept for firmware that does report two points.

### Bluetooth status-bar icon
- `components/Settings/icon/bluetooth_icon_2.c` (user-supplied, 16x16 ARGB8888) shown in status-bar area 2 next to the SD
  icon while a BLE central is connected. `Settings::setBluetoothConnected()` adds/removes icon id 1002; the Settings status
  timer re-syncs in case the event arrived before the status bar existed. `BLEMouse::onConnectionChanged()` calls it under
  the LVGL lock. BLEMouse now `REQUIRES Settings` (no cycle: Settings does not depend on BLEMouse). The 56x56
  `bluetooth_icon.c` is compiled but unused.

### Display: internal DMA draw buffers (fixes `panel_io_spi_tx_color(395): spi transmit (queue) color failed`)
- `main/main.cpp`: after `bsp_display_start_with_config()`, LVGL is switched to two 410x20 px internal DMA buffers
  (`lv_display_set_buffers`, partial mode, double buffered). The BSP's single 410x50 px buffer is `malloc`ed and lands in
  PSRAM; the SPI master does not consider PSRAM DMA-capable and allocated a fresh internal bounce copy (up to 41 kB) for
  every stripe, freed in the DMA-done ISR. With BLE loaded the internal heap fragments, that allocation fails with
  `ESP_ERR_NO_MEM`, and `esp_lcd` logs the error once per stripe with a torn frame. Falls back to the BSP buffer if the two
  allocations fail at boot (logged).
- `components/BLEMouse/BLEMouse.cpp`: `onConnectionChanged()` runs on the NimBLE host task (from `gap_event`) and touched
  LVGL without the lock. Now wrapped in `bsp_display_lock(1000)`/`bsp_display_unlock()`.

### Core split (radio on core 0, UI on core 1)
- `sdkconfig` / `sdkconfig.defaults`: `CONFIG_BT_NIMBLE_PINNED_TO_CORE_0=y` (host now with the controller on core 0, was core 1
  next to LVGL), `CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU0=y` (was unpinned).
- `main/main.cpp`: new `run_on_core()` helper. `bsp_i2c_init()` and `bsp_display_start_with_config()` are executed on a
  task pinned to core 1 so the I2C and LCD SPI interrupts are allocated on the UI core (drivers use the calling core
  with the default `isr_cpu_id`). `mem_info` pthread pinned to core 1.
- `ClockApp` `ClockSleep` task pinned to core 1; Podometer `imu_pod`/`pod_bg` and Recorder `rec` pinned to core 0.
- Not changed by this: shared heap, flash-cache stalls on NVS writes, the single SPI panel handle and I2C bus, DFS.

### main/main.cpp
- `mem_info` thread: `boost::this_thread::sleep_for(5 s)` replaced by `vTaskDelay(pdMS_TO_TICKS(5000))`. On 5.5.2 the task
  watchdog fired every 5-15 s with `IDLE0` starved and `mem_info` as the running task on CPU 0 in three consecutive samples,
  each inside boost's `wait_until`/`pthread_cond_timedwait` polling loop or the `sprintf` right after it. That thread also
  takes the LVGL lock on every pass, which is what made touch sluggish. IDF's `pthread_cond_timedwait`, newlib `time.c`
  and esp-boost 0.3.1 are byte-identical to the 5.4.3 setup, so the exact trigger is not identified; the fix removes the
  only boost sleep in this firmware (the other users are in the disabled speaker/anim_player code).

### components/Settings/settings_ui_bridge.h (new) + components/Settings/CMakeLists.txt
- Second build attempt failed in the generated `ui/screens.c`: it calls `get_sleep_charge_button_value()` but the
  generated `ui/actions.h` declares neither that getter nor its setter. GCC 14 rejects implicit function declarations
  in C (`-Werror=implicit-function-declaration` is the default). The `ui/` folder is generated, so instead of editing it
  the two prototypes live in `settings_ui_bridge.h`, which CMake force-includes into `ui/screens.c`
  (`COMPILE_FLAGS "-include ..."`) and which `Settings.cpp` also includes. Delete both once the EEZ export declares them.

### components/Settings/Settings.hpp
- Added `bool enable_upgrade = false;` to `AppConfig` (backs the existing `get_upgrade_value()` / `set_upgrade_value()` bridge). Not persisted to SD on purpose; nothing consumes it yet.

### components/bsp_extra/src/bsp_board_extra.c
- Removed `#include "driver/i2c.h"`. Nothing in the file uses the legacy I2C driver (the BSP uses `i2c_master`).
  In 6.0 this header prints an end-of-life `#pragma message` and it is scheduled for removal in 7.0.

### CMakeLists.txt
- `set(CMAKE_NINJA_FORCE_RESPONSE_FILE ON)` before `include(project.cmake)`. Third build attempt died at the very end with
  `ninja: fatal: CreateProcess: The parameter is incorrect. (is the command line too long?)` while compiling
  `build/project_elf_src_esp32s3.c`. That stub is compiled with the public include directories of every component in the
  link (316 `-I` entries, 32 661 characters under 5.5.2, versus the Windows limit of 32 767). 5.4.3 stayed just below the
  limit; 5.5.2 adds `esp_driver_twai`, `esp_driver_touch_sens`, new `esp_hw_support/*` and NimBLE service dirs. With the
  flag, CMake's Ninja generator passes compiler arguments via `@file.rsp` for every target. No effect on the ULP sub-build
  (separate CMake invocation) and `compile_commands.json` still lists the expanded commands.
- `cmake_minimum_required(VERSION 3.5)` -> `3.16`. ESP-IDF 5.5 itself requires CMake 3.22; CMake 3.27+ warns on
  policy versions below 3.10 and CMake 4.x refuses anything below 3.5. No functional change.

### README.md
- Requirement line now says v5.5.2.

### sdkconfig (already modified in the working tree before this session)
Regenerated by 5.5.2. Diff reviewed; nothing project-relevant was dropped:
- SOC capability renames (`SOC_MEMSPI_SRC_FREQ_120M` -> `..._SUPPORTED`, `SOC_SPI_MEM_SUPPORT_OPI_MODE` -> `..._FLASH_OPI_MODE`, new touch/TWAI/UART caps).
- `CONFIG_NEWLIB_*` options now mirrored as `CONFIG_LIBC_*` (`CONFIG_LIBC_NEWLIB=y`; both spellings kept).
- Log V1 and bootloader log V1 made explicit (`CONFIG_LOG_VERSION=1`), i.e. unchanged behaviour.
- New IRAM-placement options default-on (`CONFIG_FREERTOS_IN_IRAM`, `CONFIG_ESP_TIMER_IN_IRAM`, `CONFIG_LOG_IN_IRAM`, `CONFIG_PM_SLP_IRAM_OPT`, ...).
- NimBLE options reordered only; `S3Watch` device name, bonds, NVS persist unchanged.
- `CONFIG_ESP_TLS_USE_DS_PERIPHERAL=y` dropped (no TLS used).
- Still present and required: `CONFIG_ULP_COPROC_ENABLED/TYPE_RISCV/RESERVE_MEM=6144`, `CONFIG_BT_NIMBLE_ENABLED`, `CONFIG_PM_ENABLE`, SPIRAM octal 80 MHz, custom partition table.
- Note: `sdkconfig.defaults` does not contain the ULP, Bluetooth or PM options. The committed `sdkconfig` is the only place they live. Do not delete it.

### sdkconfig: boot crash `BLE_INIT: Malloc failed` / `BLE assert emi.c 164` (internal RAM exhausted)
Cause: three IRAM options turned on in the working tree (`CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM`,
`CONFIG_LWIP_IRAM_OPTIMIZATION`, `CONFIG_LWIP_EXTRA_IRAM_OPTIMIZATION`) grew `.iram0.text` from 0x1C113 to 0x2C1F7 B.
On the S3, IRAM and DRAM are the same SRAM, so the internal heap at app start shrank by 65 KB (heap start moved
0x3FCA4600 -> 0x3FCB4700; about 155 KB left). The BLE controller allocates with `MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA`
only, got NULL during `esp_bt_controller_enable()`, and the controller library asserts instead of checking (`emi.c 164`).
Fix:
- The three IRAM options set back to off (same as the committed sdkconfig).
- `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` 4096 -> 65536 (sdkconfig and sdkconfig.defaults). Plain `malloc()`/`new`
  (LVGL objects, Brookesia, std::string) now spills to PSRAM once internal free drops under 64 KB, so controller,
  Wi-Fi, SPI and the DMA draw buffers always find internal RAM. `heap_caps_malloc(MALLOC_CAP_INTERNAL)` callers are
  not affected by the reserve.
Not changed, still costing internal RAM in the working tree: `CONFIG_HEAP_POISONING_LIGHT` (8 B per allocation),
NimBLE host stack 8192, `CONFIG_ESP_WIFI_IRAM_OPT`/`RX_IRAM_OPT` (about 25 KB IRAM, off is fine for ESP-NOW).

### dependencies.lock / managed_components
Re-resolved by the component manager for `idf 5.5.2`. Every component version is identical to the 5.4.3 lock
(lvgl 9.2.2, esp_lvgl_port 2.4.4, waveshare BSP 1.0.6, esp_codec_dev 1.3.6, esp-lib-utils 0.3.0, esp-boost 0.3.1, ...).
Both files are git-ignored.

## 3. APIs used by the project, checked unchanged in 5.5.2

| Area | Symbols | Status |
|---|---|---|
| I2C master | `i2c_master_bus_add_device`, `i2c_master_transmit(_receive)`, `i2c_master_bus_rm_device` | unchanged |
| GPIO / RTC IO | `gpio_config`, `gpio_wakeup_enable`, `gpio_deep_sleep_hold_en/dis`, `gpio_reset_pin`, `rtc_gpio_*` | unchanged |
| Sleep | `esp_sleep_enable_ext1_wakeup`, `esp_sleep_enable_ulp_wakeup`, `esp_sleep_enable_gpio_wakeup`, `esp_sleep_pd_config`, `esp_light_sleep_start`, `esp_deep_sleep_start`, `esp_sleep_get_wakeup_cause` | unchanged (ext1 variant carries a "will be deprecated in 6.0" doc note, see TODO file) |
| ULP RISC-V | `ulp_riscv_load_binary`, `ulp_riscv_run`, `ulp_riscv_halt`, `ulp_riscv_timer_stop`, `ulp_set_wakeup_period`, `ulp_embed_binary()` | unchanged, firmware built |
| Power mgmt | `esp_pm_configure`, `esp_pm_config_t{max,min,light_sleep_enable}` | unchanged |
| NimBLE | `nimble_port_init`, `ble_gatts_notify_custom`, `ble_svc_gap_device_name_set`, `ble_store_util_delete_peer`, `ble_store_config_init`, `ble_sm_inject_io` | unchanged |
| Storage | `nvs_*`, `esp_vfs_fat.h`, `esp_vfs_common.h`, `esp_vfs.h` (still pulls `<sys/stat.h>`, `<unistd.h>`, `<dirent.h>` that Recorder/Podometer rely on transitively) | unchanged |
| Misc | `esp_timer_get_time`, `esp_rom_delay_us`, `heap_caps_*`, `RTC_DATA_ATTR`, `esp_random` | unchanged |

## 4. Known broken or fragile, NOT fixed (pre-existing, unrelated to the IDF bump)

1. **Settings UI does nothing persistent.** The generated switches call `action_button_pressed()` (empty) and never
   call the `set_*_value()` setters; `saveToSd()` is only reachable from the old, commented-out +/- buttons.
   Toggles are lost at reboot. Needs wiring in `Settings.cpp` (the `ui/` folder must stay untouched).
2. **Generated-UI warnings** in `components/Settings/ui/screens.h` (`create_text/create_slider/create_switch` declared
   `static` but never defined). Comes from the EEZ export; left alone. In 6.0 these become errors (see TODO file).
3. **LVGL private struct access**: `t->user_data` (`main/main.cpp` clock timer lambda) and `touch->state`
   (`ClockApp.cpp`) poke `lv_timer_t` / `lv_indev_t` internals. Fine with the pinned lvgl 9.2.2, breaks on 9.3.
   Use `lv_timer_get_user_data()` / `lv_indev_get_state()` when convenient.
4. `Recorder.cpp`: `update_sd_label()` is a stub and the spectrum timer is commented out. `s_bar_db` is written by
   the recorder task and never displayed.
5. `RemoteNow.cpp`: ESP-NOW is not implemented. When it is, note the 5.5 breaking change: the send callback is
   `void cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)` (was `const uint8_t *mac_addr`).
6. `Settings::init()` calls `s_pmu.isVbusIn()` even if `pmu_open()` failed. Safe (the read callback returns -1) but
   the resulting `sleep_locked` value is meaningless in that case.
7. `.vscode/settings.json` (`idf.espIdfPathWin`) and `.vscode/c_cpp_properties.json` still point IntelliSense at
   the v5.4.3 tree. Git-ignored, machine-local; `idf.currentSetup` already points at 5.5.2. Not changed.
8. The installed framework reports `v5.5.2-dirty`: the IDF tree at
   `C:/Users/SlimyRedstone/ESP-IDF/.espressif/v5.5.2/esp-idf` has local modifications. Unknown what or why.
9. Untestable here: light/deep-sleep paths, ULP bit-banged I2C, PMU rail handling, NimBLE pairing. 5.5 touched
   sleep internals (new `CONFIG_PM_SLP_IRAM_OPT`, `CONFIG_ESP_SLEEP_*` workarounds). Watch the first sleep/wake
   cycle and the ULP batch wake on hardware.

## Settings app: every Display / Audio / Bluetooth control now does something

`components/Settings` (UI in `ui/` untouched; the generated code gives one shared callback per widget type and no user
data, so widgets are identified by their row title, e.g. "Time before light sleep").

- `Settings::AppConfig` restructured to mirror the JSON: `cfg.display.*`, `cfg.audio.*`, `cfg.bluetooth.enabled`,
  `cfg.wifi.enabled`, `cfg.espnow.enabled`, `cfg.upgrade.enabled`. `inactivity_delay_ms` is gone. File layout:
  `settings.display{brightness, dim_screen, user_button_wake_up, disable_sleep_on_charge, light_sleep_brightness,
  light_sleep_delay_s, deep_sleep_delay_s}`, `settings.audio{vibrations, vibration_duration, volume}`,
  `settings.bluetooth{enabled}`, plus `wifi`/`espnow`/`upgrade{enabled}`. Old flat files are ignored (defaults apply,
  file rewritten on first save). Defaults = the generated sliders' initial values (85, 80, 15 s, 30 s, 30).
- Slider values are overwritten from `cfg` right after `Settings_ui_init()` (`syncSlidersFromCfg()`); switches already
  read the getters. Switch changes were never reaching the setters (generated code only hooks `action_button_pressed`),
  now mapped by row title. Saves are debounced (1 s after the last change) so a slider drag is one SD write.
- Brightness: live `bsp_display_brightness_set()` under the LVGL lock (`Settings::setPanelBrightness()`).
  `ClockApp::setBacklight(true)` now restores `cfg.display.brightness` instead of the BSP's fixed 100 %.
- Sleep ladder (`ClockApp::sleepMonitorTask`): idle >= `light_sleep_delay_s` -> `enterLightSleep()` (was: straight to
  deep sleep). Light sleep dims the panel to `light_sleep_brightness` (1..255 slider -> %) when "Dim screen on light
  sleep" is on, else panel off; wake on touch INT, plus GPIO0 only when "User button wake-up" is on; timer wake at
  `deep_sleep_delay_s` -> `enterDeepSleep()`. "Disable sleep when charging" skips both while VBUS is present
  (`Settings::isCharging()`, AXP2101). While the BLE stack is up, `esp_light_sleep_start()` is replaced by a polling
  wait (`waitForInput()`): the controller does not survive forced light sleep with modem sleep off.
- Deep sleep + "User button wake-up": ESP deep sleep with ext1 on GPIO0 (rails stay up) instead of the AXP2101 shutdown,
  which only the power key can wake. Off: unchanged PMU shutdown. The Podometer's ULP handler (when it owns deep sleep)
  always uses ext1 on GPIO0.
- Vibrations: motor on GPIO18 (schematic "Motor" block; same pin as Waveshare's factory VibrationTest), active high,
  `Settings::vibrate(ms)` with an esp_timer off-switch, capped at 1 s. A press hook on the pointer indev
  (`lv_indev_add_event_cb(.., LV_EVENT_PRESSED)`) ticks on buttons, switches, sliders, checkboxes, dropdowns, rollers,
  text areas, button matrices, arcs, spinboxes, keyboards, menu rows and clickable images/labels (launcher icons).
  Plain containers do not vibrate (LVGL makes them clickable by default). `vibration_duration` defaults to 100 ms.
- Volume: `Settings::setVolume()` -> `bsp_extra_codec_volume_set()` when the codec is up (`bsp_extra_codec_is_init()`,
  new in `components/bsp_extra`). Recorder's lazy codec init now starts at `cfg.audio.volume` (was 60) and its own
  slider writes through Settings. Recorder `REQUIRES Settings`.
- Bluetooth: `BLEMouse::init()` no longer starts NimBLE unconditionally. It calls `Settings::ensureLoaded()` (app init
  order is undefined), registers `ble_set_enabled()` via `Settings::setBluetoothHandler()`, and starts the stack only if
  `cfg.bluetooth.enabled`. The switch starts/stops at runtime: stop = `nimble_port_stop()` + `nimble_port_deinit()`
  (controller memory kept, so it restarts), with GAP callbacks muted during the stop so the host task cannot block on
  the LVGL lock held by the switch handler. `Settings::bluetooth_running` tells ClockApp which light-sleep path to use.
- Removed: the old `sleep_locked = isVbusIn()` at Settings init and in the wake-up switch setter (it blocked sleep on
  USB regardless of any setting); the dead +/- delay UI code.
- Settings `REQUIRES` gains `esp_timer bsp_extra`.

### Runtime crash `assert failed: bt_osi_mem_malloc bt_osi_mem.c:40 (mem != NULL)` when switching Bluetooth on
Internal SRAM was exhausted at runtime: LVGL used plain `malloc()`, and with `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=8192`
every small allocation (objects, styles, draw tasks: the whole launcher and every app screen) landed in internal SRAM
first. Boot had room for the controller; 18 s of UI later the NimBLE host could not get a sub-kilobyte block.
- `main/lv_mem_core_psram.c` (new) + `CONFIG_LV_USE_CUSTOM_MALLOC=y`: LVGL allocator with a floor policy. Blocks of
  4 KB and more (layer buffers, snapshots) go to PSRAM. Smaller ones stay in internal SRAM as long as internal free stays
  above 112 KB after the allocation, else PSRAM. Rev 1 put everything in PSRAM: draw tasks are allocated per frame and
  the object/style tree is read per redraw, so the frame rate halved and the partial-stripe flush showed as tearing.
  With the floor the UI runs from SRAM as before, while the radio always finds its memory; once BLE is up (it lives
  inside the floor) LVGL keeps spilling to PSRAM until it is stopped. The DMA draw buffers are still the two internal
  ones from `main.cpp`.
- `main/CMakeLists.txt`: `WHOLE_ARCHIVE` on the main component. liblvgl references `lv_malloc_core()` & co., main's
  archive is scanned first and nothing in it uses them, so the linker dropped the object (undefined `lv_mem_init`).
- `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y`: NimBLE host heap (mbufs, GATT/ATT state) in PSRAM. The controller
  cannot (internal only) and stays there. Both in `sdkconfig` and `sdkconfig.defaults`.
- `BLEMouse.cpp ble_set_enabled()`: refuses to start when internal SRAM is below 72 KB free / 24 KB largest block
  (the controller library asserts instead of failing). The Settings handler now returns `bool`; a refused start logs the
  numbers, keeps `cfg.bluetooth.enabled = false` and un-checks the switch.
- `main.cpp` mem_info thread: one INFO line every 5 s with SRAM/PSRAM free and largest block
  (`heap: SRAM .. free / .. max block | PSRAM ..`). `EXAMPLE_SHOW_MEM_INFO = false` silences it.

## Settings: Developer > "Enable Performance counter"
- `settings.developer.performance_counter` (bool, default false) loaded/saved with the rest. The switch is mapped by its row
  title like the others. `Settings::applyPerformanceCounter()` hides/shows LVGL's perf monitor label (created by LVGL at
  display creation, `CONFIG_LV_USE_PERF_MONITOR`) and pauses/resumes its refresh timer; applied at `Settings::init()` and
  on every switch change. `lv_sysmon_show_performance()` is not called again: in 9.2.2 it creates a second label and timer.
- `settings_ui_bridge.h`: prototypes of `get/set_developer_performance_value()` (the regenerated `screens.c` calls the
  getter, `actions.h` does not declare it: implicit declaration error in C with GCC 14).

## Sonometer: FFT tab blocking the touch screen
- `fft_render()` is incremental: only the rows between a column's old and new bar top are written (was a full rewrite of
  the 96 KB A8 plane in PSRAM per spectrum, in the LVGL task). Returns the changed rectangle; `fft_timer_cb()` invalidates
  that instead of the whole plot, so quiet parts of the spectrum are not redrawn or re-sent over QSPI.
- `FFT_UPDATE_PERIOD_MS` 20 -> 50: 20 spectra/s instead of 50. 50 full-plot redraws per second exceeded what the LVGL core
  renders, so it never got idle time to process touch. Also 2.5x less PSRAM churn from `fft_task` on core 0: the ESP32-S3
  data cache (64 KB) is shared by both cores, so the FFT buffers in PSRAM evicted the fonts/images core 1 renders from.

## Recorder / BLEMultiMedia: double-prefixed EEZ symbols (`Recorder_RemoteNow_Recorder_objects`)
- `components/{Recorder,BLEMultiMedia,Sonometer}/update_eez.py` were copies of RemoteNow's with `APP_NAME = "RemoteNow"`.
  Recorder and BLEMultiMedia run theirs at CMake configure: it prefixed their already-prefixed ui/ symbols with
  `RemoteNow_`, then `dev/prefix_eez.py` added the component prefix again. Recorder.cpp / BLEMultiMedia.cpp no longer
  compile. `APP_NAME` fixed in the three scripts (Sonometer's is not run by its CMakeLists, fixed anyway).
- The ui/ files were not touched by hand. Their diff against HEAD is only that rename, so restoring them is safe:
  `git checkout -- components/Recorder/ui components/BLEMultiMedia/ui`.

### Performance counter never visible (fix)
- Brookesia's `Display::begin()` replaces `disp->sys_layer` with its own system screen. LVGL had created the perf monitor
  label on the original system layer at display creation, which is never drawn after that, so hiding/showing it did
  nothing. `Settings::applyPerformanceCounter()` now re-parents the label onto the current system layer (once), marks it
  floating, re-aligns it to `LV_USE_PERF_MONITOR_POS` and brings it to the foreground when shown.

### `Bluetooth not started: internal RAM 54727 free / 40960 max block` at boot (fix)
- `CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM` was on again: `.iram0.text` 0x2C183 (180 KB) instead of 0x1C113 (115 KB), and
  internal heap start 0x3FCC3DF0 instead of 0x3FCB3738, about 67 KB less internal SRAM. Turned off in `sdkconfig`, and
  written as explicitly off with the reason in `sdkconfig.defaults`. BLEMouse's start guard (72 KB free / 24 KB block)
  is unchanged: it is what stopped this from becoming the earlier controller assert.

### Internal SRAM moved to PSRAM so Bluetooth can start at runtime
Link map before the change: `.dram0.bss` 41.9 KB, of which 24.2 KB is `Recorder.cpp` (FFT window 4 KB, FFT work buffer
8 KB, file-name table 12 KB) and 5.9 KB the NimBLE host (`libbt.a`). Measured on the watch: 69 KB internal free at 96 s
against the 72 KB the BLE start check asks for.
- `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`: `EXT_RAM_BSS_ATTR` globals go to PSRAM, and IDF moves the `bt`
  library's `.bss` there by itself (`bt_extram_bss` linker scheme).
- `Recorder.cpp`: `s_fft_wind`, `s_fft_buf` and `refresh_file_list()`'s `names` tagged `EXT_RAM_BSS_ATTR` (24 KB).
- `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 8192 -> 1024: plain `malloc`/`new` above 1 KB (Brookesia, C++ containers, audio
  player, cJSON documents) goes to PSRAM first. Code that needs internal or DMA memory asks for it explicitly and is
  unaffected; LVGL has its own allocator.
- `main.cpp` mem_info thread stack (4 KB) in PSRAM (`stack_in_ext`): it never touches flash or sleeps.
- `BLEMouse.cpp`: logs the real cost of starting the stack once the host has synced
  (`BLE up: internal RAM A -> B free, stack took N B`). The 72 KB / 24 KB start check is an estimate; set it to the
  measured cost plus a margin.

## Status bar, battery percentage, Upgrade sub-menu, firmware update check

### Status bar (top-right)
- Only 3 icons showed: the icon area was 30 % of 410 px minus the 60 px corner offset (about 63 px), and Brookesia hides
  an icon that does not fit its area when it is added (`StatusBarIcon::updateByNewData`). `main/dark/status_bar_data.hpp`:
  icon area 62 % (room for 5 icons + the battery percentage). It overlaps the clock area; both are transparent.
- `brookesia_core` StatusBar: new public `getAreaObject(index)` (read access to the area containers).
- `Settings::layoutStatusBar()`, run on `LV_EVENT_LAYOUT_CHANGED` of the icon and clock areas: once more than
  `STATUS_ICONS_BEFORE_SHIFT` (3) icons are visible the clock area moves left (`translate_x`) by the width of the extra
  icons, and in any case far enough to keep 8 px from the icon group (covers the percentage text); never further left
  than 40 px from the edge. Written only when the value changes, so the layout pass it triggers settles.
- Wi-Fi icon (`Settings::refreshWifiIcon()`): hidden unless Wi-Fi or ESP-NOW is enabled; then "connected" (3 bars) when
  the station has an IP, else the "Wi-Fi off" glyph. Updated by both switches and every status tick.
  `BLEMouse::refreshStatusIcon()` no longer drives the Wi-Fi icon with the BLE link (the Bluetooth icon does that).
- Battery > "Display percentage": `settings.battery.show_percentage`, getter/setter `get/set_battery_perc_text_value()`
  (prototypes in `settings_ui_bridge.h`, not in `actions.h`). Stylesheet `enable_battery_label = 1`; the label is shown
  or hidden with `showBatteryPercent()` / `hideBatteryPercent()`, text refreshed by the status timer.

### Settings UI (`components/Settings/ui/screens.c|h`, hand-written: the Settings EEZ project has no screens)
- `create_button(parent, text, event_cb, user_id)`: a menu row (`lv_menu_cont`) holding a button with the previous
  styling (content size, label centred, Montserrat 24); `user_id` is the button's user data (a `buttons_t`). The Upgrade
  and About buttons use it; they used to be created straight in the menu section, outside any row.

### Firmware update check (`components/Settings/SettingsUpgrade.cpp`, new)
- `settings.upgrade.src_url`, default `https://api.slimyredstone.net/code/s3-watch/version`; written to the file at boot
  when missing. `loadFromSd()` reads into a 4 KB heap buffer (the file passed 1 KB; it was a 1 KB stack array on the
  main task).
- `Settings::getVersion()` / `getVersionText()`: hard-coded `FW_VERSION` (1.0.0) in `Settings.hpp`. The About page shows
  it instead of the build time.
- `Settings::fetchLatestVersion()`: HTTPS GET (`esp_http_client`, CA bundle, redirects followed), parses
  `{"last":{"t":"v1.2.0","n":[1,2,0]},"url":"..."}` (`n` first, `t` as fallback).
- "Check for updates" -> `Settings::checkForUpdates()`: no Wi-Fi connection -> message asking to enable Wi-Fi and connect
  to a router. Then, on a pthread with its stack in PSRAM: up to date -> message; newer and no SD card -> message that
  the SD card is mandatory, nothing downloaded; newer -> download to `/sdcard/.temp/<file name from the URL>` through a
  `.part` file, progress in the message box, size checked against Content-Length. Installing is not implemented.
- `Settings::isWifiConnected()` checks `esp_netif_get_nr_of_ifs()` first: nothing in the project starts Wi-Fi yet, and
  the handle lookup goes through the lwIP thread, which would hang if lwIP was never initialised.
- `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` (sdkconfig + defaults): TLS buffers in PSRAM. Settings `REQUIRES` gains
  `esp_http_client esp-tls mbedtls esp_netif pthread`.
- Partition table: unchanged. `partitions.csv` already has `otadata` + `ota_0` + `ota_1` (6 MB each, app is 3.1 MB).

### Status bar follow-up, Upgrade button width
- Battery percentage text at half the clock's size: the enabled Montserrat font whose line height is closest to half
  the clock font's (`half_size_font()` in Settings.cpp; Montserrat 14 with the current stylesheet).
- Battery icon first in the icon area, percentage right after it: [battery][%][Wi-Fi][SD][BT]. Brookesia builds
  [Wi-Fi][%][battery]; `applyBatteryPercentage()` re-orders once (`lv_obj_move_to_index`).
- `create_button()`: the label kept `lv_obj_set_pos(label, -1, 0)` from the old block. LVGL 9.2 leaves a centred child
  with x != 0 out of its parent's `LV_SIZE_CONTENT` width (`calc_content_width()`, circular-dependency guard), so the
  button was only as wide as its padding (about 3 letters). The offset is gone.
- `SettingsUpgrade.cpp`: two error messages printed the full `.part` path (up to 199 chars) into a 128-byte buffer,
  rejected by `-Werror=format-truncation`; they print `.temp/<file name>` now.

## Settings copy in flash, Wi-Fi station owned by Settings

### Settings copy in flash (`Settings.cpp`)
- Same JSON text as `/sdcard/.settings.json`, stored as NVS blob `settings`/`json` (existing `nvs` partition, no
  partition change).
- Boot (`ensureLoaded()`): SD file -> else flash copy -> else defaults, then `save()`.
- SD file that is not valid JSON: renamed `.settings.bad.json` (kept for the user), flash copy used, SD file rewritten
  from it. Before, a broken file was overwritten with defaults.
- `save()` (was `saveToSd()`): one JSON text, SD rewritten only when it changes (hash), flash only when it differs
  from the stored blob. SD write failure (card pulled out) still updates flash. `loadFromSd()` -> private
  `loadFromText()`. Buffer 4 -> 8 KB.

### Wi-Fi (`SettingsWifi.cpp`, new)
- JSON: `settings.wifi.disabled_on_boot`, `settings.wifi.ssid` (array), `settings.wifi.pass` (array, `false` = open
  network). Arrays of different lengths, more than 10 networks, an SSID not 1..32 chars or a pass not a string/false:
  whole list rejected (`ESP_LOGE`, status FAILED with the reason), arrays saved back untouched.
- One task `wifi_mgr` (4 KB internal stack, core 0) makes every `esp_wifi` call. Created on first need: Wi-Fi disabled
  or on standby costs no RAM.
- `enabled` false: nothing runs, `requestWifi()` returns false. `disabled_on_boot` false: connects at boot, stays
  connected. `disabled_on_boot` true: radio off until `requestWifi()`, off again 30 s after the last `releaseWifi()`.
- Pass: networks in order, next on disconnect event or no IP after 20 s. All failed: FAILED, radio off, until the next
  request or switch toggle. Link lost later: one new pass.
- Radio off = `esp_wifi_stop` + `esp_wifi_deinit` + netif destroyed: its internal RAM goes back to BLE.
- Start check: 56 KB internal free / 16 KB block (estimate). Log `Radio on: internal RAM A -> B free` gives the real
  cost.
- Status-bar icon: "no Wi-Fi" glyph unless connected; bars from RSSI (>= -60 / -72 dBm), sampled every 10 s.
- App API: `requestWifi()`, `waitWifi()`, `releaseWifi()`, `wifiStatus()`, `wifiStatusText()`, `wifiRssi()`.

### Users
- "Enable WiFi" switch -> `applyWifi()`.
- Firmware update check: `requestWifi()`, worker waits for the connection, `releaseWifi()` at the end. Message box
  shows `wifiStatusText()` on failure. Old `isWifiConnected()` (esp_netif lookup) replaced by the status.
- `ClockApp`: no forced light sleep while the radio is on (as with BLE); no sleep at all while an app holds a Wi-Fi
  request (download).

### Device name, Wi-Fi menu rows, no sleep during firmware work
- `settings.device.name` (max 31 bytes, cut on a UTF-8 boundary; default "S3 Watch"). A top-level `device.name` is
  read too, then saved under `settings`.
  - BLE: GAP name (`ble_mouse_init(cfg.device.name)`). Advertisement has 15 bytes left for the name: longer names go
    shortened there and complete in the scan response (29 bytes). Before, `ble_gap_adv_set_fields()` failed silently
    with names over 15 bytes.
  - Wi-Fi: DHCP hostname (router client list), set before each radio start. Hostname rules: letters, digits, '-';
    "SlimyRedstone's Watch" -> `SlimyRedstones-Watch`.
- `get/set_wifi_disable_on_boot_value()` ("Disable WiFi on boot" switch): off -> connect now (if Wi-Fi enabled),
  on -> standby, radio off 30 s after the last app releases it.
- `get_wifi_ip_address()`: "IP Address: 192.168.1.20", "IP Address: connecting..." or "IP Address: not connected".
  The status timer rewrites the row while the menu is open (label found by its prefix, pointer cleared on delete).
- `Settings::isFirmwareBusy()`: true for the whole update worker (Wi-Fi wait, check, download, future install).
  ClockApp: no light/deep sleep and no power-key deep sleep meanwhile (AXP2101 4 s hard power-off unchanged).

### Wi-Fi start `ESP_ERR_NO_MEM` (fix)
Log: `Init static rx buffer size: 2212`, `malloc buffer fail`, `Expected to init 10 rx buffer, actual is 5`, with
61 KB internal free (BLE up). The Wi-Fi MAC only DMAs from internal SRAM: static TX/RX buffers are internal whatever
`SPIRAM_TRY_ALLOCATE_WIFI_LWIP` says (`zalloc_internal_wrapper`, esp32s3/esp_adapter.c).
- `CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM` 16 -> 8 (~13 KB), `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` 10 -> 6 (~9 KB,
  still >= `RX_BA_WIN` 6), `CONFIG_ESP_WIFI_CSI_ENABLED` off (unused, ~1 KB per RX buffer). sdkconfig (both names) +
  sdkconfig.defaults.
- The `wifi_init: Failed to deinit Wi-Fi driver (0x3001)` lines are IDF's own clean-up inside the failed
  `esp_wifi_init()`, not an extra error.
- `ESP_ERR_NO_MEM` now shows "Not enough memory to start Wi-Fi (N KB free). Turn Bluetooth off and try again."

### BLE Mouse: no left/right swipe, wider scroll strip
- Brookesia `phone::App::Config::flags.disable_navigation_gesture_back` (new, default 0) + protected
  `disableNavigationGestureBack()`; `Manager::processGestureScreenChange()` then turns the left/right "back" swipe and
  its edge mask/indicator off for that app only. Bottom-edge swipe (home / recents) unchanged.
- BLEMouse: calls it in its constructor; its own edge-drag "back" in `onPadRelease()` removed.
- Scroll strip `SCROLL_STRIP_PX` 48 -> 58 (+20 %): drawn strip and touch zone.

### Sonometer: Options tab saved to `/sdcard/apps/sonometer.json`
- `{"fft": {"bars", "min_db", "max_db", "hide_peaks", "peaks"}}` = `n_bars_selector`, `fft_min_sens_slider`,
  `fft_max_sens_slider`, `fft_options_peaks_disabled_switch`, `fft_peaks_n_selector`.
- `run()`: file -> widgets (`params_setup()`) right after `Sonometer_ui_init()`, before `sound_graph_setup()` /
  `fft_options_setup()`, which read the widgets as before. Read on every opening: a file edited on a PC applies at the
  next one. Number not in a dropdown -> nearest option (warning); slider value clamped to its range; file rewritten
  with what is shown. Missing file/key: UI initial values, file written. Not JSON: renamed `sonometer.bad.json`.
- Changes (bar/peak selectors, peaks switch, both sliders) saved 1 s after the last one (`lv_timer`), and on `close()`.
- No SD card: values kept in RAM until restart. An unsaved change is not overwritten by the older file.
- Sonometer CMake: `REQUIRES ... json`.

### Sonometer: new Options UI (range slider, peaks grid)
- `fft_min_sens_slider` + `fft_max_sens_slider` -> `fft_sens_slider` (range mode, 0..90 dB in the UI): left knob =
  bottom of `fft_graph`, right knob = top. Label `fft_sens_value_label` through EEZ variable `fft_sensitivity_value`:
  "16dB to 54dB" (`get/set_var_fft_min|max_sensitivity_value` -> `get/set_var_fft_sensitivity_value`).
- `range_slider_set()`: LVGL 9.2 clamps the left knob to the right one and the right knob to the left one on every
  call, so the knob set first depends on the direction. Used for `apps/sonometer.json` (`min_db` / `max_db`, swapped
  if reversed). An older file with `min_db` below the new slider range (old default -48) is clamped to 0 and rewritten.
- `fft_peaks_list` as a 3-column grid (`FFT_PEAKS_GRID_COLS`), filled left to right then top to bottom: 3 x 4 for 10
  peaks. The EEZ export sets grid track *sizes* `{4}` / `{3}` (one 4 px row, one 3 px column in LVGL), replaced in
  `fft_peaks_grid_setup()` by 3 `LV_GRID_FR(1)` columns and one `LV_GRID_CONTENT` row per line. Cell padding 2 / 4 px
  (`FFT_PEAKS_CELL_PAD_VER/HOR`) so 4 rows fit the 100 px list.
- Cell text `"#%02u: %0.0fHz (%0.1fdB)"`, #01 = strongest; empty cell `"#04: -"`.

### Sonometer: readable peak cells, peak bars in colour
- Index removed: cell text back to `"%0.0fHz (%0.1fdB)"`, empty cell `"-"`.
- A scrolling label (list button default, `LV_LABEL_LONG_SCROLL_CIRCULAR`) restarts its scroll on every
  `lv_label_set_text()`, 4 times a second here: labels now `LV_LABEL_LONG_CLIP`. Wider cells so the text fits: list
  side padding 16 -> 4 px (`FFT_PEAKS_LIST_PAD_HOR`), cell side padding 4 -> 2 px: about 112 px per cell, against
  111 px for "1234Hz (56.7dB)" in Montserrat 14 (126 px for a 5-digit frequency: its end is clipped).
- Colours: cell i of n gets hue `FFT_PEAKS_HUE_FIRST` (0, red) + i * (240 - 0) / (n - 1) up to `FFT_PEAKS_HUE_LAST`
  (240, blue), saturation 70 % (pure blue is hard to read on the dark list), value 100 %. Text in that colour.
- Bars: each listed peak's bar (the bar holding the peak's bin centre, then its pixel column(s) as `fft_render` lays
  them out) is drawn in its cell's colour by `fft_draw_cb`: one opaque rectangle from the bar's current top
  (`s_fft_top`) to the bottom, over the white image. At most 10 rect draw tasks, no RGB plane rewrite in PSRAM.
  Updated with the list (every 250 ms); only changed columns are invalidated. Cleared when the peaks are hidden, the
  bar count or the peak count changes.

### Performance: Settings at rest, recents screen
- Settings 50-60 % "CPU" with nothing touched: every menu row label is `LV_LABEL_LONG_SCROLL_CIRCULAR`
  (`ui/screens.c` `create_text()`). The menu has a sidebar (`lv_menu_set_sidebar_page`), so both columns are narrow
  and long titles ("Disable sleep when charging", ...) overflow: each one scrolls for ever, its area re-rendered and
  flushed every 16 ms. `Settings::run()` now switches those labels to `LV_LABEL_LONG_WRAP` (`labels_stop_scrolling()`,
  ui/ untouched): long titles take 2 lines, nothing animates. (The perf monitor's CPU % is the LVGL task's busy time,
  flush DMA waits included.)
- Recents screen (swipe up from the bottom) under 1 FPS / 95 %: each app snapshot is the full 410x502 RGB565 screen
  shown at 40 % with `lv_image_set_scale()`; LVGL's software transform resampled it on every frame, for every visible
  app. Brookesia `RecentsScreenSnapshot` now shrinks it once per opening (box filter, `updateScaledSnapshot()`) into
  its own 163x200 draw buffer, drawn 1:1 (plain blit). Freed with the snapshot widget; formats other than RGB565 keep
  the scaled draw. The rounded corners (`clip_corner`, radius 20) stay: LVGL 9.2 only layers the 4 corner strips.
- Left as is: the snapshot itself (`lv_snapshot_take_to_draw_buf`, one off-screen render of the app when the recents
  screen opens) is a one-time hitch, not a per-frame cost.

### Settings menu fonts
- `ui/screens.c`: the screen and menu fonts used `LV_PART_MAIN | LV_PART_ITEMS` = `LV_PART_ITEMS` (`LV_PART_MAIN` is
  0, parts are values): labels inherit from `LV_PART_MAIN` only, so they always showed the theme font (Montserrat 14).
  Now `LV_PART_MAIN`: page contents 18 (menu font, inherited; the "Check for updates" button too), sidebar categories
  and "Settings" title (sidebar header) 16.
- Sidebar 30 % -> 39 % (159 px): "Developer" at 16 px + icon + paddings is 155 px, it wrapped before even at 14 px.
- Montserrat 8/10/12/16/20 were added to `sdkconfig.defaults` only; the existing `sdkconfig` had them as "is not set",
  which wins over the defaults (`lv_font_montserrat_16` would not exist). Enabled in `sdkconfig` too.
- Side effect: `half_size_font()` (battery percentage at half the clock size) now also picks among 8/10/12/16/20.

### Settings horizontal separator
- `create_h_separator()`: the line is 75 % of the parent's width, centred (12.5 % free on each side). The section is
  a flex column: `lv_obj_set_pos()` was ignored and margins take pixels only. The line now sits in a full-width
  transparent row (`lv_obj_remove_style_all`, not clickable/scrollable) and is aligned `TOP_MID` inside it.
- The end point is `LV_PCT(100)` (resolved by `lv_line` against its own width) instead of a fixed 410 px.

### Settings > Battery rows (`SettingsBattery.cpp`, new)
- Getters for the 6 rows (status, USB connected, battery voltage, USB voltage, est. life, est. life while sleeping;
  prototypes in `settings_ui_bridge.h`), rows found by prefix after each menu build and rewritten by the status timer
  (1.5 s) when the text changes. One PMU read shared by the getters (500 ms cache).
- Current and temperature rows removed (with their getters, the charging-session rate and the die-temperature read).
- The AXP2101 has no current measurement (no current ADC, no coulomb counter): the life rows use the mean current
  from the fuel gauge, % lost over time x 400 mAh (`BATTERY_CAPACITY_MAH`). 1 % = 4 mAh. "measuring..." until 5 min
  (awake) / 1 h (asleep) and 2 % steps were seen. On battery only.
- Awake / sleep rates kept apart, with exponential forgetting (2 h awake, 48 h asleep):
  - awake: gauge read every 10 s (status timer);
  - light sleep and its BLE/Wi-Fi stand-in: `batterySleepBegin()` / `batterySleepEnd()` in `ClockApp::enterLightSleep()`;
  - deep sleep / power off: `batteryCommit()` at the top of `ClockApp::enterDeepSleep()` saves the stats plus gauge %
    and wall-clock time to NVS (`settings`/`bat_stats`); the next boot counts the drop once the RTC sync set the clock.
- Saved every 15 min while awake too. No ULP: it could only re-read the same gauge %.
- Sleep life shows "> 12d04h" (lower bound) when fewer than 2 % were lost after 6 h of sleep.
- `pmu_open()`: VBUS voltage ADC channel enabled.

### Settings > Display: "Enable Full Refresh"
- `get_full_refresh_value()` / `set_full_refresh_value(bool)` (prototypes in `settings_ui_bridge.h`), switch mapped
  in `action_button_pressed`, saved as `settings.display.full_refresh` (default false), applied in `init()`.
- `Settings::applyFullRefresh()`: on = an `LV_EVENT_INVALIDATE_AREA` display callback widens every invalidated area
  to the whole screen, so each refresh redraws and flushes the full 410x502 frame; off = callback removed, changed
  areas only. Still the two 20-line internal DMA buffers (25 stripes per frame).
- Not `LV_DISPLAY_RENDER_MODE_FULL`: it needs a full-frame buffer (411 KB, PSRAM only), copied by the SPI driver
  through internal DMA bounce buffers on every flush (the failure the main.cpp buffers avoid).
- Cost: every change (a blinking cursor, the clock) renders and sends ~411 KB: lower FPS, more CPU and power.
- Fix (freeze + "esp_lcd_panel_draw_bitmap: start position must be smaller than end position" loop, task watchdog
  on taskLVGL): LVGL's `get_max_row()` sends the same `LV_EVENT_INVALIDATE_AREA` during rendering, with a probe area,
  to round the strip height. Widened to the screen it never fit 20 lines: max_row 0, `refr_area()` looped on
  y2 < y1 strips. The callback now leaves areas alone while `disp->rendering_in_progress` (real invalidations never
  happen then). `lv_display_private.h` included unconditionally in `Settings.cpp`.

### Settings > Apps: apps loaded on boot (`SettingsApps.cpp`, new)
- `settings.apps.unloaded[]`: names of registered apps not loaded at boot (`cfg.apps`, up to 16 x 31 bytes). Missing =
  all loaded. Unknown names are kept (logged), non-strings ignored.
- `main.cpp`: `initAppFromRegistry()` replaced by a loop over `App::Registry::listRegisteredNames()` (creates no app):
  apps with `Settings::isAppLoadedOnBoot()` false are neither created nor installed (no icon, no `init()`).
  `Settings::ensureLoaded()` runs first. Changes apply at the next boot.
- App tags, set by the app in its .cpp with `SETTINGS_APP_TAGS(APP_NAME, tags)` (static init, known for apps never
  created; table in `SettingsApps.cpp`, `Settings::tagApp()` / `appTags()`):
  - `APP_TAG_HIDDEN`: not in `get_applications()`, so not on the Apps page;
  - `APP_TAG_ALWAYS_LOADED`: `set_application(name, false)` refused, `settings.apps.unloaded` entry ignored, row
    disabled if listed;
  - `APP_TAG_SYSTEM` = both. Set on Clock (sleep, wake-up, auto-start) and Settings (this list, PMU, Wi-Fi).
    Replaces the hard-coded always-loaded names.
- C bridge (`settings_ui_bridge.h`): `get_applications()` (every registered app, NULL-terminated, built once),
  `set_application(name, load)`, `get_application_status(name)`, `action_application_clicked(item)`.
- `ui/screens.c` `create_list(parent, get_items, on_click)`: `lv_list` (not scrollable, the page scrolls), one list
  button per item with a checkbox left of the label. A click on the item toggles the checkbox, then `on_click(item)`.
  Checkboxes start unchecked: `Settings::syncAppList()` sets them from cfg in `run()`.
- Side effects: BLE Mouse unloaded = no Bluetooth handler (the switch stays off). Podometer unloaded: its background
  service is still started by `main.cpp` (steps still counted).

### Screen driver switch (`components/Screen`, new)
- One switch: `#define SCREEN_DRIVER` at the top of `components/Screen/screen.c` = `SCREEN_DRIVER_BSP` (Waveshare
  BSP + esp_lvgl_port, default) or `SCREEN_DRIVER_CUSTOM` (`screen_custom.c`). Both drivers are always compiled in
  and picked at boot (`screen_driver_t` table), all options are defines in `screen.c`: changing one recompiles
  `screen.c` only. No Kconfig (a Kconfig change rewrites `sdkconfig.h` and rebuilds everything). Both drivers keep
  esp_lvgl_port's LVGL task, tick and lock, so every `bsp_display_lock()` / `bsp_display_unlock()` call is unchanged.
- API (`screen.h`): `screen_start(port_cfg)`, `screen_set_brightness()`, `screen_backlight_off()`,
  `screen_enter_sleep()`, `screen_driver_name()`. Replaces `bsp_display_start_with_config()` + the draw-buffer block
  in `main.cpp`, `bsp_display_brightness_set()` / `bsp_display_backlight_off()` / `bsp_display_enter_sleep()` in
  `ClockApp.cpp` and `Settings.cpp` (the BSP ones do nothing with the custom driver).
- `SCREEN_DRAW_LINES` (default 20, now 16): both drivers, two internal DMA buffers.
- Custom driver:
  - own SPI device: one queued transaction per command (opcode 0x02/0x32 + 24-bit address + data). esp_lcd sends
    5 blocking polling transfers per stripe (CASET, RASET, RAMWR), each first draining the DMA queue;
  - QSPI clock `SCREEN_QSPI_MHZ` (default 80, BSP 40). Back to 40 if the picture is noisy;
  - `lv_display_set_flush_wait_cb()`: LVGL sleeps on a semaphore (given by the SPI DMA-done ISR) instead of spinning
    on `disp->flushing`;
  - `SCREEN_TE_SYNC` (default 0): waits for the TE pulse (`SCREEN_TE_GPIO` 13, schematic `LCD_TE`) before the first
    stripe of each frame. Interrupt armed only while waiting. Turns itself off after 3 missed pulses;
  - same panel init as the BSP (reset, MADCTL/COLMOD, `lcd_init_cmds`), same 2-pixel rounder, touch via
    `bsp_touch_new()` + `lvgl_port_add_touch()`.
- SIMD (`SCREEN_SIMD`, default = on with the custom driver, works with either): ESP32-S3 asm from esp_lvgl_port
  2.4.4 (opaque fills in RGB565 / ARGB8888, opaque RGB565 image copies). esp_lvgl_port only builds it for LVGL 9.1;
  for 9.2 only the C wrappers changed (`simd/screen_simd.c`). Exported names renamed (`screen_asm_*`) so a newer
  esp_lvgl_port cannot clash. LVGL: `CONFIG_LV_DRAW_SW_ASM_CUSTOM=y`,
  `CONFIG_LV_DRAW_SW_ASM_CUSTOM_INCLUDE="screen_simd.h"` (sdkconfig + sdkconfig.defaults, set once). The hooks are
  always compiled into LVGL and return `LV_RESULT_INVALID` while SIMD is off (runtime flag set by `screen_start()`),
  so LVGL runs its C code; toggling never recompiles LVGL.
- New dependency for `Screen`: `espressif/esp_lcd_touch` (esp_lvgl_port hides its touch API without it).

### Sonometer: FFT tab CPU ~99 % with tall bars (fix)
- `fft_render()` boxed every changed pixel in one rectangle. Tall bass bars + short treble bars = a box from the tallest
  moving top to the lowest one, full width: nearly the whole 384x252 plot redrawn 20 times/s (screen + tab backgrounds,
  translucent chart background, band rectangles, RGB565A8 image read from PSRAM with per-pixel alpha).
- Now one box per group of pixel columns (`FFT_GRAPH_DIRTY_CHUNKS` = 12, `Sonometer.hpp`), each with its own height
  range; `fft_timer_cb()` invalidates each. Kept well under LVGL's 32 dirty areas per frame (`LV_INV_BUF_SIZE`; above it
  the whole screen is redrawn), leaving room for the peak marks and peak labels.

### Clock: quick flashlight (user button long press)
- User button (GPIO0) held `FLASHLIGHT_LONG_PRESS_US` (1.25 s, `ClockApp.hpp`): full-white overlay on `lv_layer_top()`
  (above every app's screen, clickable so touches stop there), panel at 100 %. Fires while still held. Works in any
  app and from DIMMED; a button still held from a light-sleep wake also reaches it.
- Next button press: overlay deleted. Its `LV_EVENT_DELETE` handler clears the flag, restarts LVGL's idle counter (the
  flashlight time counted as idle) and restores the user's brightness, whoever deletes it (`close()` also does).
- While on (`_flashlight_on`, own flag: `Settings::sleep_locked` is shared and cleared by other apps): no AOD dim, no
  light / deep sleep, no power-key sleep; touches do not wake / re-foreground; `setBacklight(true)` gives 100 % and
  `setBacklight(false)` does nothing.
- Behaviour change: the button's click action (AOD toggle / re-foreground) now runs on release, not on press, so a
  long press does not toggle AOD first.
- Double click also turns it on, at the second press: second press within `DOUBLE_CLICK_GAP_US` (0.35 s) of the first
  release. A single click therefore runs 0.35 s after its release. Debounce is 2 polls (~100 ms): a release shorter
  than that is not seen.

### Boot: screen start and settings load in parallel (`main.cpp`)
- Before: `screen_start()` (core 1, ~80 ms of fixed panel / touch reset delays), then phone build, then
  `Settings::ensureLoaded()` (SD mount + JSON + NVS), all one after the other.
- Now: `core_start()` launches both at once after `powerUpAfterUlpSleep()`: screen on core 1 (`screen_init` task),
  settings on core 0 (`settings_load` task). `app_main` joins the screen, builds the phone, then joins the settings
  just before the app list (`isAppLoadedOnBoot()`). Saved: up to min(settings load, screen start + phone build).
- `run_on_core()` = `core_start()` + `core_join()`; unchanged for the I2C init.
- If the settings task cannot be created, `ensureLoaded()` after the join loads inline, as before.
- No LVGL in the settings load; NVS init is lock-protected, so the Podometer task racing it is safe.
- New log: `TIMING t_settings=` (end of settings load). Compare with `t_display` / `t_phone` / `t_apps`.

### Boot: quiet log while `app_main` runs (`main.cpp`, `BOOT_QUIET_LOG`)
- Console = UART0 at 115200 (`CONFIG_ESP_CONSOLE_UART_BAUDRATE`); `uart_tx_char()` busy-waits on the FIFO, ~11.5
  bytes/ms. A Brookesia line (`[file:line](func): ...` prefix, 100-150 chars) costs ~9-13 ms in the logging task,
  often with the LVGL lock held. 2 lines per installed app, plus Settings / BLE / Wi-Fi / Podometer lines.
- `BOOT_QUIET_LOG = true`: `BootLogQuiet` guard at the top of `app_main` sets `*` to WARN, keeps `TIMING` at INFO,
  restores `CONFIG_LOG_DEFAULT_LEVEL` when `app_main` returns (early error exits included). Applies to every task's
  logs in that window. `false` = full boot log. Only `main.cpp` recompiles.
- Not covered: bootloader and IDF startup logs before `app_main` (Kconfig levels, full rebuild).
- User side: `CONFIG_ESP_CONSOLE_UART_BAUDRATE` 1000000 (higher rejected), `CONFIG_BOOTLOADER_LOG_LEVEL` lowered. At 1
  Mbaud a line costs ~1-1.5 ms instead of ~10 ms.

### Boot: Bluetooth stack started off the app-install path (`BLEMouse.cpp`)
- Before: `BLEMouse::init()` called `ble_set_enabled(true)` inline: `nimble_port_init()` (controller + host) on
  `app_main`, during `installAppFromRegistry()`, LVGL lock held.
- Now: `init()` creates `ble_boot_task` (core 0 = radio core, as before; priority 1 = `app_main`'s, shares the core
  instead of preempting the boot). It reads `cfg.bluetooth.enabled` under the lock, starts the stack, exits. Task not
  created: starts inline, as before.
- New `Settings::radioLock()` / `radioUnlock()` (binary semaphore, `SettingsWifi.cpp`): Wi-Fi `radio_start()` and every
  Bluetooth start / stop, one at a time. Both stacks check internal RAM then allocate; run together, both checks pass
  and the BT controller asserts on the shortfall. Also closes that race when the Settings app is installed before BLE
  Mouse (registry order = registration order, not fixed).
- `init()` takes the lock without waiting and hands it to the task: a Wi-Fi start queued by `Settings::init()` comes
  after Bluetooth, as when it started inline. Lock busy: the task waits for it, not `app_main`.
- Settings switch during the start: its handler waits for the lock (<= the start time), then applies on/off.
- Side effect: `bluetooth_running` / advertising come up a little after the UI instead of before it.

### Boot: settings from the flash copy, SD card synced in the background (`Settings.cpp`)
- Cause of the 2.5 s cold boots: after a PMU power cut the SD card needs ~2 s before it answers (IDF polls ACMD41 every
  10 ms, up to 3 s); `t_settings` was 2286 ms vs 202 ms after a software reset, and app install waited for it.
- `ensureLoaded()`: loads the flash copy (NVS blob `settings/json`, a few ms; defaults if none), reads the sync hash,
  starts `settings_sd` (core 0, prio 5, 6 KB, exits when done). The boot no longer waits for the card.
- New NVS key `settings/sync_sha256` (32-byte blob, SHA-256; first version: `settings/sync_hash`, u32 FNV-1a, erased
  at the next store): text the SD file and the flash copy both held at their last sync.
  `save()` updates it whenever both end up with the same text. At boot only the SD file is hashed:
  - SD hash == sync hash: card unchanged; `saveLocked()` brings it in line with cfg (missing keys, changes made on the
    watch without the card or before the mount ended: those are no longer lost to a stale card);
  - SD hash != sync hash: edited outside the watch. Flash copy = SD text, sync hash = SD hash, `esp_restart()` (cfg is
    already in use by every app, and the next save would write the old values over the edit). One extra boot, only
    after an outside edit; it does not loop (equal hashes after the restart; no restart if the NVS write fails);
  - no sync hash yet (first boot with this firmware, or only the old FNV-1a key): the flash copy hash stands in (the old
    firmware wrote the same text to both), so no restart;
  - not JSON: renamed to `.settings.bad.json`, rewritten from cfg; missing: written from cfg;
  - hash failed (mbedTLS error): file left as is, no restart; the next save from the watch rewrites it.
- Hash: `text_hash()` = SHA-256 (`mbedtls_sha256()`, hardware SHA unit), `TextHash` 32 bytes, all zero = none / unknown.
  Was FNV-1a 32-bit.
- The flash copy is rewritten only when its hash changes (`s_flash_hash`), no NVS read-back per save.
- `save()` vs the sync task: `s_store_mux`. Before the mount ends, `save()` writes flash only.
- New `Settings::waitSdCard(timeout_ms = SD_WAIT_MS = 3500)`: waits for the mount to end. Sonometer `params_setup()`
  uses it (opened within ~2 s of a cold power-on it waits, instead of taking defaults and later writing them over
  `sonometer.json`); the firmware download check too (worker thread).
- `isSdMounted()`: false while the mount is pending. SD status-bar icon: added by `Settings::init()` if the mount already
  ended, else by the sync task when it does (both under the LVGL lock).
- New log: `TIMING t_sd=... (mounted|no card)`. `t_settings` now = flash copy load.

### Settings > Display: "Smart Shutdown"
- `cfg.display.smart_shutdown_h` = `settings.display.smart_shutdown`, hours of total inactivity before power-off,
  0 = off, default `SMART_SHUTDOWN_DEFAULT_H` (4), file values clamped to 0..`SMART_SHUTDOWN_MAX_H` (168). A
  hand-written `true` / `false` is read as 4 / 0.
- `get_smart_shutdown_value()` = hours > 0. `set_smart_shutdown_value(on)`: off -> 0; on -> the last hours used this
  session (a hand-edited value survives off/on), else 4. Declared in `settings_ui_bridge.h` (missing from `actions.h`),
  mapped in `action_button_pressed()` by the row title "Smart Shutdown", saved like the other switches.
- Behaviour (ClockApp, Podometer, `main.cpp`):
  - `ClockApp::enterDeepSleep()` sets the deadline: last user activity + hours. Last activity = the deep-sleep delay ago
    (light-sleep timeout) or now (power key). Off -> no deadline.
  - Deadline in RTC memory (`RTC_DATA_ATTR`), as `esp_rtc_get_time_us()` time: the RTC timer keeps counting in deep
    sleep. Any boot other than a deep-sleep wake starts with no deadline; a boot to the UI clears it.
  - Every deep sleep arms a timer wake for it (`smartShutdownArm()`): Podometer's ULP sleep
    (`enter_deep_sleep_internal()`, `SLEEPER_ULP`) and ClockApp's GPIO0 sleep (`deepSleepOnButton()`, `SLEEPER_BUTTON`).
    The ULP batch wakes re-arm it with the time left.
  - Timer wake, no UI: `Podometer::handleUlpWakeAndSleep()` (steps folded into NVS first) or
    `ClockApp::handleSmartShutdownWake()` (right after it in `app_main`). Due (1 min slack for RTC drift) and no USB
    power -> AXP2101 power-off (`pmuPowerOff()`); the power key turns the watch back on. Not due -> back to sleep. On
    USB power or PMU unreachable -> back to sleep, checked again in 1 h. GPIO0 held at the timer wake -> normal boot.
  - ULP step batches are not user activity.
  - `pmuPowerOff()` also replaces the existing power-off in `enterDeepSleep()`: if the power is still on 2 s after the
    shutdown write, it falls back to deep sleep instead of spinning forever.
- SD card power in deep sleep: not switchable. Schematic: the card's VDD is VCC3V3 (DCDC1), the ESP32-S3's own rail; no
  separate PMU rail or enable pin.

### Settings > Upgrade: verified download and install (`SettingsUpgrade.cpp`)
- Version document: new field `file.hash` (`"file":{"hash":"..."}`, 64 hex digits, SHA-256 of the `.bin`).
  `UpdateInfo.sha256` / `has_sha256`. Optional for the "up to date" answer; without it a newer release is not
  downloaded ("Update refused").
- `/sdcard/.temp/<name>` already there: its SHA-256 is checked (text + bar). Match -> used, no download. Else deleted and
  downloaded again.
- Download: progress bar (`lv_bar`) below the percentage text in the message box; hidden when the server sends no
  length. After the download the file is read back from the SD card and hashed; mismatch -> deleted, "Download
  corrupted".
- Wi-Fi released once the file is verified (radio can stop, internal RAM back for the install).
- Confirmation box: "Install" / "Cancel" footer buttons (close button = cancel, no answer in 2 min = cancel). Text: do not
  switch the watch off, keep it plugged in, current power state (USB connected / battery %). Cancel keeps the file; the
  next check reuses it.
- Install: `fw_install` task (8 KB stack in internal RAM: flash writes cannot run from the PSRAM-stack worker), core 0,
  prio 4. Reads the file once; each 4 KB block is hashed and passed to `esp_ota_write()` (`OTA_WITH_SEQUENTIAL_WRITES`:
  erased as it goes). Hash of the written bytes != published hash -> `esp_ota_abort()`, nothing changes. Then
  `esp_ota_end()` (image validation), `esp_ota_set_boot_partition()`, file deleted, `Settings::save()`, restart after
  3 s. Box: text + bar, "Do NOT switch the watch off", no close button.
- Failure at any step before the slot switch: the running firmware is untouched ("The current firmware is unchanged").
- `isFirmwareBusy()` stays true after a successful install, until the restart (no sleep).
- `Settings/CMakeLists.txt`: `REQUIRES app_update`.
- Rollback: `main.cpp` `confirm_running_firmware()` after `t_done` (display up, apps installed, outside the LVGL lock):
  running image `ESP_OTA_IMG_PENDING_VERIFY` -> `esp_ota_mark_app_valid_cancel_rollback()`. Without it, with
  `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`, the next reset or deep-sleep wake returns to the previous firmware. No-op
  when rollback is off. `main/CMakeLists.txt`: `REQUIRES app_update`.

### `dev/release.py`: release a firmware version
- Shows `FW_VERSION` (Settings.hpp), asks the new one (default patch + 1; must be higher, tag must not exist), writes it,
  `idf.py build` (failure or Ctrl+C: old value put back). Warns if `IDF_PATH` is not the ESP-IDF `build/` was configured
  with.
- Copies `build/<app>.bin` to `<folder>/vX.Y.Z.bin` (refused if larger than ota_0), SHA-256, writes
  `<folder>/version.json` (`last.t`, `last.n`, `url` = `<base url>/vX.Y.Z.bin`, `file.hash`).
- Shows `git status`, asks, then `git add -A` (files that look like secrets, e.g. `.settings.json`, `*.pem`: left out
  unless confirmed), commit "Release vX.Y.Z", annotated tag, push branch + tag. Optional `gh release create` with the
  .bin if `gh` is installed.
- Folder and base URL remembered in `dev/.release.local.json` (added to `.gitignore`).
- Later: `version.json` replaced by the release document `<folder>/vX.Y.Z.json`, next to the `.bin` (the server's
  version endpoint points to it): `last`, `url`, `file.size` (`bytes` + `str`), `file.hash`, `version.ota`.
  `version.ota` is asked. Default no when `partitions.csv` or an sdkconfig `CONFIG_PARTITION_TABLE_*`,
  `CONFIG_BOOTLOADER_*` (except `_LOG_*`), `CONFIG_SECURE_*`, `CONFIG_ESPTOOLPY_FLASHSIZE/MODE/FREQ` option differs
  from the last `vX.Y.Z` tag (the changes are listed), or when there is no tag yet.

### Settings > Upgrade: "Update Time and RTC" (NTP), timezone, RTC in UTC (`SettingsTime.cpp`)
- Button `BUTTON_UPDATE_TIME_RTC` -> `Settings::syncTimeNtp()`. Worker pthread (`time_sync`, 6 KB PSRAM stack):
  confirmation box ("Update" / "Cancel", 60 s = cancel) -> `requestWifi()` + wait -> SNTP (`esp_netif_sntp`, one
  server, 20 s timeout; it steps the system time) -> Wi-Fi released -> RTC written (UTC) at the start of the next
  second -> box with the new local time, the correction, RTC status. Not while a firmware update check runs, and the
  update check refuses while it runs (shared box). ClockApp does not sleep meanwhile (`isTimeSyncBusy()`).
- New settings: `settings.time.timezone` and `settings.time.posix`, both POSIX TZ strings with DST rules (e.g.
  `CET-1CEST,M3.5.0,M10.5.0/3`; POSIX sign: `UTC-1` = UTC+1), `""` = not set. Used: `posix` when set, else
  `timezone`, else `UTC0`. Defaults: `timezone` `UTC0`, `posix` `""`. Both saved.
  and `settings.time.ntp_server` (default `pool.ntp.org`). Invalid values: default, logged.
- Time model changed: system time is UTC, local time = `localtime_r()` with `TZ`. `applyTimezone()` in
  `ensureLoaded()`; the TZ string is also kept in RTC memory and restored at the top of `app_main`
  (`restoreTimezone()`), so the Podometer's ULP wake path (no settings load) dates steps in local time.
- RTC (PCF85063A) holds UTC. Its driver moved from ClockApp to Settings (`rtcRead()` / `rtcWrite()`, static I2C buffers
  under a mutex: callers may run on a PSRAM stack). `timeFromRtc()` (boot, from `ClockApp::syncTimeFromRtc()`): UTC ->
  epoch without TZ (days-from-civil, newlib has no `timegm()`); RTC invalid: build time (local) written back.
  `setLocalTime()` (Set Clock panel): local -> `mktime()` -> system time + RTC; the weekday is recomputed from the date.
- A watch set by hand before this firmware holds local time in its RTC: off by the UTC offset until one NTP sync or
  Set Clock.
- Message box moved from `SettingsUpgrade.cpp` to `SettingsDialog.cpp` (`dialog::show/message/progress/close/
  waitChoice`), shared by both flows.
- `ui/screens.h`: `BUTTON_CHECK_UPDATES = 1,,` (syntax error) -> `= 1,`.

### User button shared by all apps (`components/UserButton`, new) + `main.cpp` split

- `UserButton`: GPIO0, any-edge interrupt -> task, 20 ms debounce. `isPressed()`, `pressedSinceUs()`,
  `pressCount()` (catches taps between polls). `claim(owner, cb)` / `release(owner)`: the owner gets PRESS / RELEASE
  callbacks (button task); ClockApp ignores the button while it is claimed (except to turn its flashlight off).
  `suspend()` / `resume()` around ClockApp's light sleep and deep sleep (the pin goes to the wake-up logic).
- ClockApp: own GPIO config and debounce removed, `pollButton()` reads UserButton. BLEMouse: claims the button in
  `run()` / `resume()`, releases in `pause()` / `close()`. BLEMultiMedia: shutter on PRESS via a claim callback.
- `main.cpp`: only the app install (Settings > Apps, Clock + Settings always) and the first app start. The rest moved
  to `main/boot.cpp` (`boot::start / waitSettings / uiReady / finish`, `boot::QuietLog`). `UserButton::begin()` in
  `boot::start()`, after the ULP / Smart Shutdown wake paths. Comments shortened in `main/`.
- `light_sleep_enable` back to `false`: without `CONFIG_FREERTOS_USE_TICKLESS_IDLE`, `true` makes
  `esp_pm_configure()` return `ESP_ERR_NOT_SUPPORTED` and apply nothing (DFS off too).

### Home screen wallpaper from the SD card (`main/wallpaper.cpp`, new)

- `boot::uiReady()` starts a task (core 0, priority 1): waits for the SD mount (10 s max), then tries
  `/sdcard/background.png`, `.jpg`, `.jpeg`, `.bmp` (FAT: any case). First one decoded becomes the background image of
  the main screen object (what `wallpaper_image_resource` in `core_data.hpp` targets). None or unreadable: 0x050505 as
  before. No boot delay: the launcher shows first, the picture appears when decoded.
- Any size: scaled to cover 410x502, centred crop, nearest pixel. Kept as RGB565 in PSRAM (402 KB, for good).
- Decoders, all streaming (big photos fit), no sdkconfig change, no LVGL decoder:
  - JPEG: ROM TJpgDec (`esp32s3/rom/tjpgd.h`), baseline colour only (no progressive, no grayscale). Decoded at 1/2,
    1/4 or 1/8 when the result still covers the screen.
  - PNG: ROM miniz `tinfl` + own chunk parser and unfilter. Gray 1-16 bits, RGB 8/16, palette 1-8 bits + tRNS,
    gray+alpha, RGBA; alpha blended over black. Not interlaced.
  - BMP: uncompressed 1/4/8/16/24/32 bits, BI_BITFIELDS, bottom-up and top-down. Reads only the rows it needs.
- Host test (zlib in place of `tinfl`, LVGL's TJpgDec copy in place of the ROM one): PNG / BMP bit-exact against
  Pillow on 19 files; JPEG within decoder rounding at every scale; truncated PNG, progressive JPEG, GIF rejected.

### Wallpaper flash copy (`partitions.csv`: `wallpaper`, data 0x40, 0xF7D000, 0x65000)

- Partition = 410 x 502 x 2 bytes of RGB565 (411 640) rounded up to 4 KB sectors; the 44-byte header sits in the
  slack at 0x64800: magic, version, size, colour format, SHA-256 of the source file.
- Boot: flash copy mmapped and copied to PSRAM (no decode, no SD card needed), shown at once. Then, card mounted:
  SHA-256 of `background.*` vs the stored one. Same: nothing else. Different: decoded, shown, written to flash.
  Card without a picture, no card, undecodable picture: copy kept (erased only from Settings, see below).
- Write order: header sector erased first, rest erased, pixels, header last. A power cut at any step leaves no
  valid copy (never a half-written picture); the next boot with the card rewrites it.
- Writing (only when the picture changes): ~400 KB erase + program, the UI stalls during flash operations.
- No `wallpaper` partition (OTA-only update, table not reflashed): warning, SD card decode every boot as before.
  The partition table only changes with a USB flash (`idf.py flash`).
- Host test (RAM flash with NOR rules, power cut injected after each flash operation): 19 scenarios pass.
- Status bar background: black, transparent by default (`main/dark/status_bar_data.hpp`). Each time a wallpaper is
  shown, `update_bar()` averages the linear luminance of the wallpaper under the bar in 16 px columns; one column
  with a contrast below 3:1 against the white text (WCAG AA, large text) -> opacity 120/255, else 0. No wallpaper ->
  0. `wallpaper::load()` takes the bar object (parent of `getAreaObject(0)`, Brookesia has no getter). Host test:
  10 synthetic wallpapers (greys around the threshold, specks, one bright patch, pure colours, gradient) pass.

### Settings > Upgrade: two-step server documents, OTA flag, file size (`SettingsUpgrade.cpp`)

- `settings.upgrade.src_url` (default unchanged, `.../s3-watch/version`) now answers
  `{"version":"v0.7.3","url":"<release document>"}`. The release document at that `url` holds the old fields plus
  `file.size` (`{"bytes":N,"str":"N"}`) and `version.ota`. Two HTTPS GETs (`http_get_json()`), two TLS handshakes.
- `UpdateInfo` gains `size` (`file.size.bytes`, `str` as fallback, 0 = unknown) and `ota` (`version.ota`).
- Newer release with `version.ota` false or missing: "USB update required" (update from a computer), nothing
  downloaded. Up to date: "up to date" as before, the flag is not looked at.
- `file.size` known: refused before downloading if larger than the OTA slot; a file already in `.temp/` of another
  size is re-downloaded without hashing it; the download is refused if Content-Length differs, and checked against it
  at the end (also used for the progress bar when the server sends no length).
- Watches on older firmware expect the old one-document format at `src_url`: they report "No version number" and
  must be updated over USB.

### Settings sliders: value shown while pressed (`components/Settings/ui/screens.c`, hand-written)

- From LVGL `lv_example_slider_3` (extended drawer), single-value version: `create_slider()` adds
  `Settings_slider_value_cb` on `LV_EVENT_REFR_EXT_DRAW_SIZE` (50 px) and `LV_EVENT_DRAW_MAIN_END`. While pressed, the
  value is drawn 10 px above the knob (knob x from min/max, not the example's fixed 0..100), in the row font (white),
  on a rounded bubble in the slider's indicator colour (it overlaps the row title). Kept within the slider's width at
  both ends, so the row does not clip it.

### File Explorer app (`components/FileExplorer`, UI hand-written in `ui/screens.c|h`)

- sdkconfig: `CONFIG_LV_USE_FS_STDIO=y` (letter 83 = `S:`, path `/sdcard`, no cache), `CONFIG_LV_USE_LODEPNG=y`,
  `CONFIG_LV_USE_TJPGD=y` (BMP was already on). Not in `sdkconfig.defaults`.
- Top-level `CMakeLists.txt`: LVGL's `jd_prepare` / `jd_decomp` renamed to `lv_tjpgd_jd_*` inside the LVGL target.
  Without it they replace the ROM TJpgDec (`PROVIDE` in `esp32s3.rom.ld`) that `main/wallpaper.cpp` calls, with
  another `JDEC` layout.
- `lv_file_explorer` below the status bar (y = 50), dark, quick access bar hidden, header = current folder.
  After each folder load the rows are tidied: no `.`, no `..` at the root, no `.json` file (any case), folders first,
  then by name (case-insensitive), `.jpeg` with the picture icon. Empty card: one "Empty" row (`lv_table` cannot
  have 0 rows: `LV_ASSERT_MALLOC` on `lv_realloc(…, 0)`).
- Navigation is done here, not by the explorer's table handler (removed): in LVGL 9.2.2 `show_dir()` writes the
  trailing `/` over the old terminator, so a path shorter than the previous one keeps stale bytes
  (`S:/DCIM/2024/` -> up -> `S:/DCIM/2024`). The folder path is kept in `FileExplorer_path`.
- Tap a picture (`.png`, `.jpg`, `.jpeg`, `.bmp`): size read from the header (`lv_image_decoder_get_info`). Over
  410 x 502 -> "Too large to preview". Else "Loading..." then decoded once into an RGB565 canvas (black under
  transparency), centred, caption name + size. The image cache is off, so a file source would be decoded again on
  each redraw. The extension is lowercased in the path given to LVGL (its decoders match `png`/`jpg`/`bmp`
  case-sensitively; FAT does not care).
- Tap another file: name + size. Tap or back gesture closes the viewer; back goes up one folder, at the root it
  closes the app. No card at start: "No SD card", retried every second.
- Timers created after `run()` and the canvas buffer are freed in `LV_EVENT_DELETE` handlers (Brookesia only cleans
  what was created during `run()`).

### Settings > Display > "Delete Wallpaper" (`SettingsWallpaper.cpp`, new; `main/wallpaper.cpp`)

- Replaces the automatic erase when the card has no `background.*`: the flash copy now stays until deleted here.
- Button (`ui/screens.c`, `delete_wallpaper_button`, declared in `settings_ui_bridge.h`): `create_confirm_prompt()`
  (see below). Yes: short task (`wp_delete`, 6 KB internal RAM, the erase writes to flash) -> eraser -> "Wallpaper
  deleted." or "Could not erase the wallpaper from the flash.".
- Settings cannot link against main/: `Settings::setWallpaperEraser()` hook, set to `wallpaper::erase` in
  `boot::uiReady()`.
- `wallpaper::erase()`: header sector erased (no valid copy left), plain background, status bar transparent. The SD
  card is not touched: a `background.*` still on it is decoded and stored again at the next boot.
- `std::mutex` between `erase()` and the boot sync task (flash copy, shown pixels). Taken before the LVGL lock, never
  inside it: `erase()` runs on the worker task, not on the LVGL task. After an erase the sync task shows and stores
  nothing more this boot. Partition lookup moved to `wallpaper::load()`.
- Host test: 23 scenarios pass (card without picture keeps the copy; erase; after erase: no card, empty card, card
  with a picture; erase without partition).

### Settings: `create_confirm_prompt(text, function_yes, function_no)` (`SettingsDialog.cpp`)

- One Yes / No prompt for every confirmation. C linkage, declared in `settings_ui_bridge.h` (also usable from
  `ui/screens.c`). Same single modal box as `dialog::show()`: replaces the current box, no title. Any task.
- Exactly one function called, once, on the LVGL task: Yes or No pressed (box detached, then deleted with
  `lv_msgbox_close_async`, so the callback may open the next box at once); No also when the box is closed or
  replaced unanswered (`lv_async_call`, after the current call). Not shown (LVGL lock timeout): No, on the calling
  task. NULL: nothing called.
- Replaced: NTP sync (`SettingsTime.cpp`), firmware install (`SettingsUpgrade.cpp`), Delete Wallpaper. Removed from
  `dialog`: `BOX_CONFIRM`, `CHOICE_*`, `waitChoice()`, the OK label, the polling worker threads.
- NTP: the prompt comes first, Yes starts the `time_sync` pthread. No: nothing.
- Firmware: the worker ends at the prompt (`s_busy` released just before it). Yes: `install_confirmed()` takes
  `s_busy` again, shows the progress box, starts `fw_install`, which now updates the progress itself (no more
  `InstallJob`, semaphore, 200 ms polling). No: "Update cancelled", the file stays in `.temp`.
- Behaviour change: no 60 s / 2 min timeout any more, and the busy flags are not held while a prompt waits: the watch
  may sleep with the prompt open (deep sleep = reset = no install). Buttons read "Yes" / "No".

### Boot loop with `CONFIG_LV_USE_TJPGD=y` (fix, `main/boot.cpp`)

- Symptom: `TG1WDT_SYS_RST`, saved PC in `_DoubleExceptionVector` / `_xt_context_save`, reset during
  `phone->begin()` (no `t_phone` log).
- Cause: LVGL 9.2.2 `lv_tjpgd.c` `decoder_info()` has `uint8_t workb[4096]` + `JDEC` on the stack: `entry a1, 0x10b0`
  (4272 B), reserved even for C-array images. TJPGD is created last in `lv_init()`, so it is the head of the decoder
  list and is asked first about every image. The main task (3584 B) creates the Brookesia icons: overflow.
  `settings_sd` (6144 B, SD status bar icon) was close too.
- Fix: after the display starts (LVGL lock held, before any image), `limit_tjpgd()` swaps TJPGD's `info_cb` for a
  wrapper (32 B frame) that only passes `.jpg` / `.jpeg` file sources to it. Same result as before: without
  `LV_USE_FS_MEMFS` TJPGD never accepts a C array. JPEG previews still call it, on the LVGL task (16 KB) and the draw
  threads (8 KB).
- Not the cause: the `jd_*` rename (ROM symbols checked in the ELF), the wallpaper task (starts after `phone->begin()`).

### `Wi-Fi not started: internal RAM 56371 free / 38912 max block (need 57344 / 16384)` (internal RAM freed)

- Blocked by our own start check (56 KB), 973 B short. Wi-Fi DMA buffers cannot go to PSRAM: internal RAM freed.
- `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY=y` (`sdkconfig` only, like the other BT options): BT controller code moves from
  IRAM/ROM to flash (`libbtdm_app_flash.a`), 17 KB of `.iram0.text` in the last map, over 20 KB per Espressif.
  Cost: its interrupt is no longer IRAM, so BLE pauses during flash erase/write (OTA install, wallpaper store, NVS);
  flash auto-suspend is off. Watch for BLE drops while one of those runs.
- `SCREEN_DRAW_LINES` 20 -> 16: two 13.1 KB DMA buffers instead of 16.4 KB, 6.5 KB back. More flushes per frame.
- `SettingsWifi.cpp`: heap local-minimum monitor from `radio_start()` to `radio_stop()`, logged at radio off:
  `Wi-Fi session: internal RAM A at start, lowest B (peak use N)`. Whole-system low point while the radio was on
  (BLE, LVGL included): use it to tune `WIFI_MIN_INTERNAL_FREE`. Check unchanged (56 KB / 16 KB).

### Clock: leaving it by swipe no longer bounces back on the next touch (fix, `ClockApp.cpp`)

- Cause: the wake poll (`onWakeTimer`, runs while paused) re-foregrounded the Clock on any touch while the launcher
  showed (`isLauncherVisible()`). Swipe home from the Clock -> first touch on the launcher -> back to the Clock.
- Now: touch only wakes the Clock when it is foreground and DIMMED. In the background, touches belong to the launcher /
  other app, like every app. `isLauncherVisible()` removed (no other user).
- Unchanged: the user button still re-foregrounds the Clock from anywhere (its dedicated key).

### File Explorer: "Set as wallpaper" (`ui/screens.c`, `SettingsWallpaper.cpp`, `main/wallpaper.cpp`)

- Button above the caption in the picture viewer, and on the "Too large to preview" screen (the wallpaper decoder
  scales big pictures down). Not bubbled: tapping it does not close the viewer.
- Click -> `set_wallpaper_from_file("/sdcard/...")` (new, `settings_ui_bridge.h`): `create_confirm_prompt()`
  "Set <name> as the wallpaper?". Yes -> "Applying the picture..." box (no close button) -> `wp_set` task (6 KB
  internal RAM, core 0) -> setter hook -> "Wallpaper set." or the reason.
- `Settings::setWallpaperSetter()` (new hook, registered in `boot.cpp` with `wallpaper::set`). Delete and set share
  one busy flag: a second request gets "Another wallpaper change is running.".
- `wallpaper::set(path)`: SHA-256 of the file, decoded with the boot decoders (PNG not interlaced, baseline JPEG,
  uncompressed BMP; scaled to cover, centred), shown, stored in the flash copy. Returns nullptr or the reason
  (cannot read, cannot decode / no memory, no partition = shown until restart, flash write failed).
- Flash header: new `sd_sha256` = SHA-256 of the card's `background.*` when the copy was stored (zeros: none).
  Boot sync keeps the copy if the card's picture matches `sha256` or `sd_sha256`: the picked picture survives
  reboots until a different `background.*` is put on the card, which then wins as before.
  Copies stored by the previous firmware have 0xFF there (never matches): same behaviour as before. Header version
  unchanged; the old firmware reads the first 44 bytes only (rollback safe).
- `s_erased` -> `s_user`: after `erase()` or `set()`, the boot sync shows and stores nothing more this boot.
- Host test (stubbed ESP-IDF, real decoders): 37 cases PASS, including set with/without card picture, reboot keeps
  it, new card picture wins, undecodable / missing file refused, no partition, old header, set then erase.

### Calculator app logic (`Calculator.cpp`, new `CalculatorEngine.cpp|hpp`; `ui/` untouched)

- EEZ hooks: `action_numbers_action` (digits, ","), `action_operators_action` (+ - x /), `action_execute_action`
  ("C" = last character, "=" = result), `action_clear_action` (long "C" = everything, "=" nothing), native variable
  `result_text` (`get_var_result_text` / `set_var_result_text`), pushed to `result_label` with `Calculator_ui_tick()`
  after each key. Key = `lv_buttonmatrix_get_selected_button()` (set by the matrix on LV_EVENT_PRESSED, before the
  user callbacks). Keys act on press (EEZ events): a long "C" removes one character first, then clears.
- `calculator::Engine` (no LVGL): raw line `-1234.5x-2`, shown `-1 234,5x-2` (integer digits grouped by three with
  spaces, "," decimal mark, operators without spaces). Empty line shows "0".
- Input rules: no leading zeros; one "," per number ("," first = "0,"); 15 digits per number; 64 characters per line;
  a second operator replaces the first; "-" accepted first and after x or / (sign: `5x-3`); a dangling "," is
  dropped before an operator.
- "=": x and / before + and -, trailing operator ignored, double. Result: 15 significant digits, at most 10 decimals,
  trailing zeros removed (0,1+0,2 = 0,3; 1/3 = 0,3333333333). Errors: "Division by 0", "Too large" (see below).
  After a result: digit or "," starts a new line, operator continues from the result, "C" edits it. After an error:
  any key starts over.
- The line is kept while the app is closed (static engine, shown again by `run()`).
- Host test of the engine: 61 cases PASS (grouping, decimals, operators, signs, precedence, rounding, errors).

### Calculator: metric prefixes on results (`CalculatorEngine.cpp|hpp`)

- Results >= 1 000 000 or below 0,001 (not 0): mantissa 1..999,99, two decimals max, trailing zeros removed, then
  k M G T P E / m u n p f ("1,23M", "-2,47M", "333,33u", "1p"). "u" for micro (ASCII font).
- Rounding moves to the next prefix (999 999 000 = "1G", 0,000999999999 = "1m"). >= 999,995E: "Too large"
  (was >= 1e15). Below 0,005f: "0". Results in between unchanged (plain, grouped).
- The shown result is the head of the line; the engine keeps the full double behind it (`_head_len`,
  `_head_value`): 1234567+1 = 1,23M, then -1234567 = 1. "C" erases the head as a whole (one character after it
  first: "1,23M+" -> "1,23M" -> "0"). Digit or "," after it: new line, as before.
- Host test: 95 cases PASS (61 previous, 3 updated for the prefixes, 34 new).

### File Explorer: picture carousel (`ui/screens.c`, hand-written)

- Viewer = overlay (takes the touches) + up to three pages: previous / current / next picture of the folder, side by
  side (x = -410 / 0 / +410 + drag). Order = the list (sorted by name), around the ends; a single picture: no swipe.
- Horizontal drag moves the pages with the finger; release past 80 px -> 200 ms ease-out slide to the neighbour,
  else back. Then the far page is deleted and the new neighbour created. Tap (< 12 px of movement) still closes;
  vertical moves are ignored; presses during a slide are ignored.
- Pages start as "<name> Loading..."; a 30 ms timer decodes one page per run (current, then next, then previous),
  never while the finger is down or a slide runs (the decode blocks the LVGL task). Each page keeps its path (with
  the extension lowercased) for its "Set as wallpaper" button. Non-picture files: single page, no swipe.
- Memory: up to three 410x502 RGB565 canvases (3 x 412 KB, PSRAM through the LVGL allocator). Two-picture folders
  decode the other picture twice (previous = next).

### Clock: EEZ UI, press sequences, flashlight page, discrete recording, wake-up window (`ClockApp.cpp|hpp`, `Recorder.cpp|hpp`)

- Build: `update_eez.py` had `APP_NAME = "FileExplorer"` (copied): now "ClockApp", run by CMake at configure like the
  other apps (prefixes `ui/` symbols with `ClockApp_`). `ui/` is a private include dir (other apps have their own
  `screens.h` / `vars.h`). `fonts/` is left out of the sources: `manrope_96_1bpp.c` and `poppins_20_1bpp.c` there are
  TrueType files, the EEZ fonts are in `ui/fonts/`. Old JetBrains font declarations removed (files deleted).
- UI from EEZ (`ClockApp_ui_init()` in `run()`): native vars `time_value` "16:53", `date_value` "Mon, 01 Jan 2026",
  `battery_value` "69%" ("--%" unknown), pushed with `ClockApp_tick_screen_main()` by `refreshTime()` (1 s tick, as
  before). Pixel shift = translate of every main-page child (EEZ layout untouched), "Set Clock" panel excluded.
  "Set Clock" swipe-down panel kept, on the EEZ main page.
- BOOT button = press sequences: presses less than 350 ms apart (release -> next press), read 350 ms after the last
  release, so a 4-press never runs the 2-press action. 2 / 4 presses count only if first to last press < 1 s.
  - 1 press: as before (AOD toggle in the Clock, back to the Clock from another app), same 350 ms delay.
  - 2-press or 600 ms hold (first press): flashlight. Was a white overlay on `lv_layer_top()` over any app; now the EEZ
    "flashlight" page: from another app the Clock comes to the front first (`resume()` shows the page). 100 %
    brightness, no dim / sleep as before. Next press: main page, user brightness; the rest of that sequence is
    ignored. Back gesture: main page. Leaving the Clock (pause / close): off. 2-press now acts after the 350 ms
    wait (was on the second press).
  - 4-press, Clock in front only: discrete recording on / off, `recording_led` #FF0000 / #000000 (also follows a
    recording stopped elsewhere). Screen unchanged (dimmed stays dimmed).
  - 3 or 5+ presses: nothing.
- Wake-up window (6 s): after a light-sleep wake (touch / button, also the BLE / Wi-Fi stand-in) and after a boot from
  deep sleep (EXT0/EXT1/GPIO wake) or power-on (power key after a PMU power-off): the Clock is brought to the front
  (it was the previous app before), no 5 s AOD dim, and with no touch / button press in 6 s -> `enterDeepSleep()`.
  Any input ends the window: the usual dim / light / deep sleep delays. A wake-lock (app lock, flashlight, Wi-Fi in
  use, firmware / time sync, "no sleep on charge", recording) ends it without sleep. ULP / timer wakes: no window.
  The sleep monitor waits while it runs. Note: power-on also covers USB / battery insertion power-ons.
- Recording and sleep: AOD dim and the light-sleep screen (dim / off) as usual, but the chip stays up (stand-in
  wait, like BLE / Wi-Fi) and no deep sleep until the recording stops (then at most one light -> deep gap). Power
  key deep sleep stops the recording first (WAV header written).
- Recorder: `Recorder::startRecording()` / `stopRecording()` / `isRecording()` (same files, audio init on first use).
  `run()` shows "Stop" if a recording is running; `close()` zeroes `Recorder_objects` (no dangling pointers after
  the screens go). Closing the Recorder app still stops any recording (as before), the Clock LED follows.
- Removed, unused: `prepareDeepSleepPower()` (only a commented-out call), `DEEP_SLEEP_IDLE_MS` (the delays come from
  Settings), `<sys/time.h>`, the `icon/` include dir (no header there).
- Not built. ESP toolchain compile OK: `ClockApp.cpp`, `Recorder.cpp`, renamed `ui/screens.c` / `ui.c` (scratch copy).

### Clock reduced to the watch face; power moved to Settings; press sequences in UserButton

- ClockApp keeps: time / date / battery (EEZ vars), flashlight page, 4-press recording (`Recorder::` API), pixel
  shift. 1 s tick only. "Set Clock" swipe-down panel removed (time comes from NTP / the RTC), so is
  `Settings::setLocalTime()` (its only caller). Own AXP2101 instance removed: battery % = `Settings::batteryPercent()`,
  cached by the status-bar timer (no I2C from the Clock). CMake: `REQUIRES UserButton`, `PRIV_REQUIRES Settings Recorder`.
- `components/Settings/SettingsPower.cpp` (new) has the PMU (moved from `Settings.cpp`, one instance) and everything
  that was in ClockApp besides the face: backlight / panel sleep, AOD (home app in front, 5 s), sleep monitor task,
  light sleep + BLE / Wi-Fi / hold stand-in, deep sleep, wake-up window (6 s), power key long press, ULP-sleep rails,
  deep sleep handler, Smart Shutdown, BOOT click (1 press). Same rules and delays as before. New generic hooks:
  - `setHomeApp()` / `isHomeInFront()` / `showHomeApp()`: the Clock registers itself in `init()`.
  - `holdScreen(percent)`: panel lit, no dim / sleep / power-key sleep (the Clock flashlight; 0 = off).
  - `holdAwake()` / `releaseAwake()`: chip up, panel dims as usual (Recorder, while recording).
  - `addSleepHook()`: run before deep sleep / power off (Recorder: stop, WAV header written).
  - `timeFromRtc()` now in `Settings::init()` (was each Clock `run()`).
  Callers: `main/boot.cpp`, Podometer (`Settings::smartShutdownArm()` etc.; CMake no longer requires ClockApp).
  Settings CMake requires UserButton.
- UserButton: press sequences and hold detected in its task (timed waits, no polling): `listen(cb, arg)` (4 max)
  gets PRESS / RELEASE / SEQUENCE(presses, quick) / HOLD; `cancelSequence()`. Gap 350 ms, window 1 s, hold 600 ms
  (first press only, its sequence is then not reported). No SEQUENCE / HOLD while claimed; `resume()` after light
  sleep: the held wake press can still give a HOLD. `claim()` / polling API unchanged (BLE apps untouched).
- Behaviour differences:
  - The button click, wake-up window and power key work even when the Clock app was closed (the click and the
    wake-up open it). Before, they stopped with the Clock's poll timer.
  - Sequence timings exact (were up to +50 ms, 50 ms poll).
  - Clock: 1 s tick also while dimmed (was 1 / min); battery % refreshed every 1,5 s (was 1 s).
- Not built. ESP toolchain compile OK, `-Wall -Wextra`, no new warning: `SettingsPower.cpp`, `Settings.cpp`,
  `SettingsTime.cpp`, `SettingsBattery.cpp`, `UserButton.cpp`, `ClockApp.cpp`, `Recorder.cpp`, `Podometer.cpp`,
  `main/boot.cpp`, `BLEMouse.cpp`, `BLEMultiMedia.cpp`. `nm`: no undefined power / button symbol left.

### Clock: 2-press stops its discrete recording (`ClockApp.cpp|hpp`)

- Recording started by the Clock's 4-press (`_rec_by_clock`): 2-press, Clock in front -> recording off, LED black, no
  flashlight. 4-press no longer stops it (does nothing while it runs).
- 2-press otherwise (no recording, one from the Recorder app, Clock not in front): flashlight, as before. Hold:
  flashlight, as before. 4-press on a recording started in the Recorder app: off, as before.
- The flag clears whenever no recording runs (stopped in the Recorder app, deep sleep).
- Not built. ESP toolchain compile OK: `ClockApp.cpp`.

### Clock: discrete recording at 80 MHz (`SettingsPower.cpp`, `Recorder.cpp|hpp`, `ClockApp.cpp|hpp`)

- `Settings::capCpuFrequency(max_mhz)`: DFS max (`esp_pm_configure()`, min unchanged, 40 MHz); 0 = back to the boot
  value (240, `main/boot.cpp`). Settings CMake: `PRIV_REQUIRES esp_pm`.
- `Recorder::startRecording(cpu_max_mhz = 0)`: cap set after a successful start, removed by every stop path
  (`stop_recording()`: Clock 2-press, Recorder app, its close, deep sleep hook). The Record button: no cap.
- Clock 4-press: `startRecording(80)`. Before, the I2S APB lock kept the CPU at 240 MHz for the whole recording
  (with max 240, APB_FREQ_MAX runs the CPU at 240); now at 80 MHz, busy or not. UI (if woken meanwhile) and anything
  else running is slower until the recording stops.
- Not built. ESP toolchain compile OK: `SettingsPower.cpp`, `Recorder.cpp`, `ClockApp.cpp`.

### Recorder: no FFT for the discrete recording (`Recorder.cpp|hpp`, `ClockApp.cpp|hpp`)

- `Recorder::startRecording(bool discrete = false)` replaces `startRecording(int cpu_max_mhz)`. discrete (Clock
  4-press): FFT, window and float copy skipped per block (only downmix + WAV write), CPU capped at
  `Recorder::DISCRETE_CPU_MHZ` (80). The Record button: spectrum computed as before (its drawing,
  `draw_spectrum_cb()`, is still not hooked up).

### File Explorer: viewer touch handling (`ui/screens.c|h`, hand-written)

- Why it went back to the file tree: a tap closed the viewer, and the app's back gesture (horizontal swipe starting in
  the 30 px left / right edge strip, `main/dark/gesture_data.hpp`) closed it too: carousel swipes often start there.
- Close = swipe up: the viewer follows the finger; released 100 px up, or a quick flick (< 250 ms, 24 px), it slides
  away, else it comes back. Taps do nothing. `FileExplorer_ui_back()` ignores the back gesture while the viewer
  shows (folder up as before otherwise). Info pages: "Swipe up to close".
- Carousel: drag starts after 8 px (was 12), page change at 60 px (was 80) or 24 px for a flick, slide 160 ms (was
  200).
- Decoding blocks the LVGL task: the current picture as before, the next / previous ones only after 400 ms without
  touch, so a quick next swipe is not held up by them (they show "Loading..." if reached first).
- Brookesia's own bottom-edge swipe up (home / recents) still applies from the bottom 20 px strip.
- Not built. ESP toolchain compile OK: `ui/screens.c`, `FileExplorer.cpp`; `update_eez.py` leaves the file unchanged.

### Recorder: SD writes moved out of the capture task (fix, `Recorder.cpp`)

- Symptom: high-pitch glitches in discrete recordings. Cause: `fwrite()` ran in `rec_task` between I2S reads; an SD
  stall (FAT/cluster update, card busy) longer than the I2S DMA queue (5 x 240 frames, ~27 ms) made the driver drop
  the oldest buffers: a sample jump = a click. Worse at 80 MHz.
- `rec_task` (prio 2, core 0, stack 16 -> 8 KB): I2S read, downmix, push to a ring buffer, FFT if not discrete. No
  file I/O.
- Ring: 64 K samples (128 KB, ~1.5 s) in PSRAM, allocated by `start_recording()`, freed by `stop_recording()`.
  Lock-free single producer / single consumer (atomic head / tail). Full ring: the block is dropped and counted.
- New `writer_task` ("rec_wr", prio 1, core 0, 4 KB): writes 8 KB blocks (4 K samples) from an internal DMA buffer
  (`s_chunk`, so the SD driver needs no per-sector bounce), drains the rest once `rec_task` has exited.
- `stop_recording()`: waits for both tasks, then WAV header, close; logs `SD card too slow, N ms of audio dropped` if
  the ring overflowed.
- RAM during a recording: +128 KB PSRAM, +8 KB internal (chunk), stacks 16 -> 12 KB. Nothing when idle.
- Not built. ESP toolchain compile OK: `Recorder.cpp`, `ClockApp.cpp`.
- Tested afterwards: the glitch only happens with USB connected to the PC (electrical noise picked up by the mic),
  not without it. The buffered writer is kept: it still covers real SD stalls.

### Launcher: icon order, empty first page (`main/main.cpp`, `main/dark/app_launcher_data.hpp`, Brookesia `app_launcher`)

- Order: `APP_ORDER[]` in `main.cpp` (registered names) passed to `installAppFromRegistry(list, &order)` (existing
  Brookesia parameter). Apps not listed follow in registry order (static-init / link order, as before for all).
  Settings > Apps keeps registry order.
- Empty first page: new `AppLauncherData::flags.enable_empty_first_page` (S3-Watch), set in
  `main/dark/app_launcher_data.hpp`. Page 0 gets no icon: `addIcon()` maps page 0 to 1, overflow and re-layout
  (`updateByNewData()`) skip page 0, page count = 1 + icons / page. Boot shows page 0 (wallpaper only), swipe for
  the apps. Other stylesheets: flag 0, behaviour unchanged.
- 4 icons per page (2 x 2, 200 px icons): 12 apps = pages 1-3, 4 pages total (= `default_num`).
- Not built. ESP toolchain compile OK: `esp_brookesia_app_launcher.cpp`, `esp_brookesia_phone.cpp`,
  `esp_brookesia_phone_display.cpp`, `main.cpp`, `boot.cpp`.

### Clock: no flash when it starts (fix, `ClockApp.cpp`)

- Cause: EEZ's generated `ClockApp_ui_init()` loads the main page with `lv_scr_load_anim(FADE_IN, 200 ms)`. Brookesia
  has just loaded the app's blank default screen (`initDefaultScreen()`), so that screen shows first and the clock
  fades in over it. Also, `saveRecentScreen(true)` right after `run()` recorded the blank screen (the fade only
  switches the active screen on the next anim tick).
- `run()`: `ClockApp_create_screens()` + `lv_scr_load(main)`, no animation. `ui/` untouched. `ClockApp_ui_tick()`
  is not used (the tick calls `ClockApp_tick_screen_main()` itself).
- Other EEZ apps keep the 200 ms fade (same generated `ui.c`).
- Not built. ESP toolchain compile OK: `ClockApp.cpp`.

### Green flash at cold boot; `managed_components/` back to upstream (`components/Screen`)

- Cause: the BSP's `lcd_init_cmds[]` ends with `{0x51, 0xFF}` (full brightness) right after DISPON. After
  power-up the panel GRAM holds random data (green), lit until the first LVGL frame overwrote it and `boot.cpp`
  set the backlight off.
- `managed_components/` restored from the registry archives (BSP 1.0.6, esp_lcd_sh8601 2.0.0): every component
  matches its `CHECKSUMS.json`. The older local edits there (never in git) are gone:
  - BSP: shorter init delays, `bsp_display_enter_sleep()` (+ `display.h` declaration), `buff_dma` in the unused
    `bsp_display_start()`, a commented-out define;
  - `esp_lcd_sh8601.c`: shorter reset delays (10/150 -> 5/15 ms, SWRESET 80 -> 5 ms).
- `screen_bsp.c` (`SCREEN_DRIVER_BSP`, the default) no longer calls `bsp_display_start_with_config()`. It sets up
  the same pins / panel / LVGL / touch itself with the unmodified `esp_lcd_sh8601` driver:
  - SPI bus + QSPI panel IO (`SH8601_PANEL_*_QSPI_CONFIG`, 40 MHz), own init table = the BSP's without the final
    `{0x51, 0xFF}`, with the short delays (SLPOUT 20 ms, others 5 ms); own GPIO reset 5 / 15 ms
    (`reset_gpio_num = -1`, `esp_lcd_panel_reset()` not called); gap 0x16, DISPON;
  - black frame at brightness 0 (32-line stripes, 26 KB internal DMA buffer, freed after a command that waits for
    the queued transfers), then LVGL display, touch, brightness 100 % as before;
  - `lvgl_port_add_disp()` instead of the BSP's `lvgl_port_add_disp_rgb()`. The RGB variant called
    `esp_lcd_rgb_panel_register_event_callbacks()` on the SH8601 handle: 5 pointers written at RGB-panel struct
    offsets, past the end of the SH8601 allocation (heap corruption), and each flush reported done right after
    queueing its DMA. Now flush done = DMA-done callback of the panel IO;
  - port buffers: `draw_lines` (16) lines in PSRAM, unused (were 2 x 50 lines); internal DMA draw buffers as before;
    `sw_rotate` on as in the BSP (no MADCTL writes from the port);
  - touch init failure: warning, boot goes on (the BSP returned NULL: no display);
  - brightness / backlight off / sleep (DISPOFF + SLPIN) sent on its own panel IO, same QSPI framing.
- `idf_component.yml`: `waveshare/esp_lcd_sh8601: "*"` (2.0.0 in the lock, not public from the BSP).
- Boot: about +20 ms for the black frame; delays otherwise as before.
- BSP display functions (`bsp_display_brightness_set()`, ...) now do nothing (BSP display never started); only
  `bsp_display_lock()` / `unlock()` are used, unchanged (esp_lvgl_port).
- Custom driver (`screen_custom.c`, not in use): same `0xFF` in its init table, unchanged.
- Not built. ESP toolchain compile OK: `screen_bsp.c` (with the sh8601 include path, which the next CMake run
  adds), `screen.c`, `screen_custom.c`, upstream BSP and `esp_lcd_sh8601.c`, `boot.cpp`, `Settings.cpp`.

### TV Remote: "Mute" in Montserrat 14 (`TVRemote.cpp`)

- LVGL button matrices use one font for all items (`matrix_styling`: Montserrat 36). `volume_matrix` gets
  `LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS` + a `LV_EVENT_DRAW_TASK_ADDED` handler: the label task whose text is "Mute"
  gets `lv_font_montserrat_14`, centered (text area is still sized by LVGL for the 36 px font). "+" / "-" unchanged.
- `ui/` untouched. Matches on the text: renaming the button in EEZ removes the override.
- Not built. ESP toolchain compile OK: `TVRemote.cpp`.

### `update_eez.py` (all apps): struct members no longer prefixed (fix)

- The rename regex also hit designated initializers in EEZ font files: `.glyph_bitmap = glyph_bitmap` became
  `.TVRemote_glyph_bitmap = TVRemote_glyph_bitmap` (same for `glyph_dsc`, `cmaps`, `cache`): build error.
- A name right after `.` or `->` is now left as is; only values / references get the prefix.
- Members wrongly prefixed by the old script (`.<App>_x`, `-><App>_x`) are restored on the next run, even when
  there is nothing left to rename. Only ClockApp's fonts still have one (`.ClockApp_cache`, LVGL 8 branch only).
- Same file in the 10 apps, only `APP_NAME` differs. Tested on copies of TVRemote `ui/`: fresh EEZ-like input
  (only change vs old script = member names), old broken output repaired, re-run = no change.

### TV Remote: keys over Wi-Fi (`TVRemote.cpp|hpp`, `CMakeLists.txt`)

- Config: `/sdcard/apps/tv_remote.json` read at each opening: `ip_address` (required, IPv4 or host name),
  `port` (default 8080), `delay_between_executions_ms` (default 100, 10..10000). Missing / invalid: buttons
  disabled, reason in the log.
- Key = GET `http://{ip_address}:{port}/remoteControl/cmd?operation=01&mode=1&key={code}`, codes from
  `remoteActions` (remote_control.js): arrows / OK, menu / back, channel +/-, volume +/- / mute; power only on
  long press (EEZ `LV_EVENT_LONG_PRESSED`, once).
- Long press (LVGL long press time) on any other button: the key again `delay_between_executions_ms` after each
  request ends, until release / slide off. EEZ `LV_EVENT_LONG_PRESSED_REPEAT` ignored (fixed 100 ms LVGL rate).
- Requests on a `tv_remote` task (6 KB internal stack, created on open / resume, ends on pause / close), queue of
  8 presses, 2 s timeout. Failures logged (esp_err / HTTP status), no UI.
- Wi-Fi through Settings: `requestWifi()` on open / resume, `releaseWifi()` on pause / close / failure (a held
  request blocks sleep). `disabled_state` (EEZ native variable, `get_var_` / `set_var_` defined here) = not
  (config OK and Wi-Fi connected), polled every 200 ms with `TVRemote_ui_tick()`. All networks failed: request
  dropped, buttons stay disabled until the next resume / opening.
- Matrices matched by label text ("▲", "OK", "Mute", ...) and EEZ action argument; the D-pad matrix is
  `TVRemote_objects.obj1` (unnamed in EEZ).
- `CMakeLists.txt`: `REQUIRES driver Settings json esp_http_client` (Settings.hpp, cJSON, HTTP client).
- Not built. ESP toolchain compile OK: `TVRemote.cpp` (with the include paths the next CMake run adds).

### Shared service components: `Config`, `Wifi`, `Ble`, `EspNow` (new); `UserButton` power key

Any app uses these without the Settings app. A method missing for an app is added to its component, never
reimplemented in the app. Static classes in `esp_brookesia::apps`. Inside an App member, write `apps::Config`
(Brookesia's `App::Config` hides the name).

- `Config` (`json fatfs` + BSP): `getConfig(path, &err, max_len)` (errno / `EINVAL` not JSON), `setConfig(path, json)`
  (pretty-printed, creates a missing folder), `getValueFromKey`, `getValueFromArray`, `getIndexFromArray`,
  `getBool` / `getInt` (Settings' old `json_bool` / `json_int`). SD card: `mountSdCard(hook)` (once; Settings runs it
  at boot with its sync as the hook), `isSdMounted`, `waitSdCard` (was `Settings::waitSdCard`), `sdRelativePath`.
- `Wifi` (was `SettingsWifi.cpp`, deleted): `start` / `stop` (was `requestWifi` / `releaseWifi`), `wait`, `status`,
  `statusText` (texts unchanged), `getIp`, `getNetworkName` (SSID), `getNetworkUserName` (hostname), `rssi`,
  `inUse`, `isRunning`. Settings feeds it: `configure(enabled, disabled_on_boot)`, `setNetworks`, `setHostname`.
  HTTP(S): `sendGetRequest` / `sendPostRequest` (body of a 2xx answer, `HttpResult {status, length, truncated,
  error}`, free with `freeText`), `downloadFile(url, path, expected_size, progress)` (through `.part`),
  `makeGetParams` / `makePostParams` (JSON object -> URL-encoded `k=v&...`). Radio without a connection, counted:
  `startRadio` / `stopRadio` (ESP-NOW). `radioLock` / `radioUnlock` moved here.
- `Ble` (NimBLE, was in `BLEMouse.cpp`): `start` / `stop` / `startInBackground`, `isRunning`, `isConnected`,
  `notify`, `addListener` / `removeListener` (connection). Apps register GATT tables with `addServices` and the
  advertised UUID / appearance with `setAdvertising` before the start. New Battery Service (0x180F, level 0x2A19,
  read + notify): `sendBatteryLevel`, fed by Settings' status timer. Registered after the app services: HID handles
  unchanged.
- `EspNow`: `start` / `stop` (counted, radio through `Wifi::startRadio`), `sendBytes(mac or nullptr = broadcast)`,
  `addListener` / `removeListener` (receive). `setEnabled` = Settings > "Enable ESP-Now".
- `UserButton`: second button, `Button::POWER` (AXP2101 PWRON). Its IRQ line reaches no GPIO: press / release
  flags (INTSTS2 bits 1 / 0) polled every 200 ms over I2C from boot, INTEN2 bits enabled at the first poll, stale
  flags dropped. Every method takes the button last (`Button::BOOT` by default: old calls unchanged). Hold
  1.5 s. `suspend` / `resume` act on BOOT only.
- Apps moved to them: Settings (switches, status bar Wi-Fi / Bluetooth icons, SD sync, NTP, firmware check and
  download), SettingsPower (power key = `UserButton::pressedSinceUs(Button::POWER)`, same guards and 1.5 s),
  BLEMouse (HID tables + pad only), TV Remote (`Config` + `Wifi`, params built with `makeGetParams`), Sonometer
  (`Config`), `main/wallpaper.cpp` (`Config::waitSdCard`). RemoteNow untouched (sends nothing yet).

Behaviour changes:
- Bluetooth switch works without BLE Mouse (advertises with no HID). Before: refused.
- `nimble_port_init()` result checked: a failed init reports "could not start" instead of going on.
- Battery Service visible to centrals; a bonded host may need to pair again to see it.
- "Enable ESP-Now" now gates `EspNow::start()`.
- `pmuOpen()` no longer enables / clears the PMU IRQs: `UserButton` owns the power-key flags (else a cleared
  release could leave the key "held" and trigger deep sleep).
- Texts: download size mismatch now "The server sends N bytes, M expected."; TV Remote requests send
  User-Agent "S3-Watch"; Sonometer save failure log gives the errno.
- `CMakeLists.txt`: Settings drops `esp_wifi esp_event esp_http_client esp-tls`, adds `Config Wifi Ble EspNow`
  (private); BLEMouse `Ble` instead of `nvs_flash`; TV Remote `Config Wifi` instead of `Settings
  esp_http_client`; Sonometer and `main` add `Config`. New `idf_component.yml` in Config and UserButton (BSP):
  the component manager may refresh `dependencies.lock`.
- Not built. ESP toolchain compile OK (`-fsyntax-only -Wall -Wextra`): the 5 components, `Settings*.cpp`,
  `BLEMouse.cpp`, `BLEMultiMedia.cpp`, `TVRemote.cpp`, `Sonometer.cpp`, `ClockApp.cpp`, `main/*.cpp`.

### Shared service component: `Imu` (new); clang-format config

- `Imu` (QMI8658 on the BSP I2C bus, 400 kHz, mutex): `start` / `stop` (counted; first start = accel +-8g
  250 Hz, gyro off; last stop = both sensors off), `isRunning`, `setAccel(range, odr)`, `setGyro(enabled, range,
  odr)`, `readAccel` (g), `readGyro` (dps), `readTemperature` (degrees C), `enablePedometer` (on-chip step
  detector on INT1). Same register values as the old Podometer driver.
- Podometer moved to it: its QMI8658 code (`qmi_*`, register macros) removed; calls `Imu::start` +
  `setAccel(G8, HZ_250)` (the ULP reads raw counts at +-8g), `readAccel` in the 50 Hz task, `enablePedometer` in
  the INT fallback (`POD_ULP_MODE_INT`). Never stops the IMU: the ULP needs the accelerometer on in deep sleep.
  `POD_LSB_PER_G` removed from `pod_ulp_shared.h` (unused). `CMakeLists.txt`: Podometer adds `Imu`.
- Fix: an IMU that answered the wrong WHO_AM_I was reported OK on the second init; the task now exits with
  "IMU init failed". Log tag of "QMI8658 OK" is now `Imu`.
- `.clang-format` (repo root) and `.clang-format-ignore` (`ui/` folders, `managed_components/`). The ignore file
  is honoured when files are named on the command line; clang-format 18 still formats stdin
  (`--assume-filename`, used by editors).
- Not built. ESP toolchain compile OK (`-fsyntax-only -Wall -Wextra`): `Imu.cpp`, `Podometer.cpp`.

### `update_eez.py` (all apps): struct names prefixed, members never (fix)

- Build error in FileExplorer `ui/screens.c`: `'FileExplorer_row_t' has no member named 'kind'`. An older script had
  prefixed the member everywhere (`char FileExplorer_kind;`, `x->FileExplorer_kind`); the previous fix restored the
  uses (`x->kind`) but not the declaration inside the struct.
- Names declared inside a `struct` / `union` body are never prefixed (any declarator: pointers, arrays, bitfields,
  function pointers, nested structs, `a, b`); prefixed ones are restored (`char FileExplorer_kind;` -> `char kind;`).
- Struct / union names are now prefixed: typedef names and tags not starting with `_`. On the next configure:
  `objects_t`, `ext_img_desc_t`, `ext_font_desc_t` -> `<App>_...` in every app, Sonometer's `screen_main_state_t`
  too. None of them is used outside `ui/`.
- Files keep their line endings (CRLF files were rewritten LF when changed).
- Same file in the 10 apps, only `APP_NAME` differs. Tested on copies of every app's `ui/` and on the HEAD (broken)
  FileExplorer `screens.c`: member restored, second run = no change. ESP toolchain compile OK on the rewritten
  FileExplorer / Sonometer / Calculator `screens.c` and Podometer `images.c`.

### TV Remote: channel "-" key (fix, `TVRemote.cpp`)

- Log `No action for button "` + newline: the channels map is now `"+", "\n", "\n", "-"` (empty middle row).
  LVGL 9.2 `lv_buttonmatrix_get_button_text()` skips a single `"\n"` per button, so "-" read as `"\n"`.
- `button_text()` walks the map itself, every `"\n"` skipped. `ui/` untouched.

### TV Remote: Menu / Back buttons (fix, `TVRemote.cpp`)

- Menu / Back (y 144-194) sent nothing: `center_container` (y 123-536, 413 px tall in the 346 px
  `middle_container`, centered) is created after them, is clickable by default and took every touch below y 156.
  Only their top 12 px worked.
- `let_touches_through()`: after `TVRemote_ui_init()`, every plain `lv_obj` container under the screen loses
  `LV_OBJ_FLAG_CLICKABLE` (none has an action). Buttons, matrices and the screen unchanged. `ui/` untouched.

### Clock discrete recording: no clicks at start / end (`Recorder.cpp|hpp`, `ClockApp.cpp`, `UserButton.cpp|hpp`)

- End: the stop sequence (2-press, or 4-press on a Recorder-app recording) is reported 350 ms after its last
  release, so its 4 clicks were in the file. `Recorder::stopRecording(cut_from_us)`: audio from
  `CUT_MARGIN_MS` (100) before that time is dropped, `CUT_MAX_MS` (3000) at most; file `ftruncate`d, header
  rewritten. Time map: end of the last I2S block pushed. ClockApp passes `UserButton::sequenceStartUs()`.
- Start: recording starts 350 ms after the 4th release; the I2S queue holds ~33 ms and `bsp_extra_codec_set_fs()`
  reopens the codec, so the click there is the codec start-up pop. Discrete recordings drop their first
  `DISCRETE_SKIP_MS` (300).
- `UserButton::sequenceStartUs(button)`: first press of the last SEQUENCE reported (new).
- Recorder app Record / Stop button: unchanged. Sleep hook now a lambda (`stopRecording` has a parameter).
- Not built. ESP toolchain compile OK: `Recorder.cpp`, `ClockApp.cpp`, `UserButton.cpp`, `SettingsPower.cpp`,
  `BLEMultiMedia.cpp`, `BLEMouse.cpp`, `main/boot.cpp`.

### Podometer: Goertzel walk gate, awake and ULP (`Podometer.cpp`, `ulp/main.c`, `pod_ulp_shared.h`)

- False positives: every peak over the threshold was a step (wrist flick, tap, bump). Peaks are now held per
  3.2 s window and counted only while the motion is a walk.
- A window passes when the strongest Goertzel bin of the residual lies in 0.94-3.44 Hz (bins 3-11, one extra
  bin each side must be lower) and holds, with its strongest neighbour, >= 25 % of the window's energy. Held
  peaks count once 2 windows in a row pass, then as long as they pass. Parameters `POD_WALK_*` in
  `pod_ulp_shared.h`, shared by both detectors.
- Awake: float Goertzel, 160 samples at 50 Hz. Task paced by `vTaskDelayUntil` (was `vTaskDelay(20)`, ~48-49
  Hz). On task exit, the unfinished window counts if a walk is going on.
- ULP: Q14 integer Goertzel, 64 samples at 20 Hz, ~130 instructions per tick. `POD_ULP_WALK_GATE` in
  `ulp/main.c`: 1 (default) walk gate, 0 the older detector (every peak). ULP image 2.2 KB (was 1.3 KB) of 6 KB.
- `ulp_restart` (new, both modes): set by the host on a normal sleep, the ULP drops the stale window (its
  peaks too, up to 3.2 s of steps). Not set when re-sleeping after a ULP batch wake: the window goes on (the
  batch wake lands on a window end anyway).
- `total_pulses` (ULP, debug): raw peaks; `batch_count`: counted steps.
- Simulation (synthetic signals): walks 1.0-3.4 Hz 97-100 % kept; taps, 0.7 Hz arm waves 0 %, bus vibration
  1 %, vigorous random arm motion 24 % of windows passed. To tune on real walks: `POD_WALK_RATIO_PCT`.
- Not built. ESP toolchain compile OK: `Podometer.cpp`; ULP `main.c` compiled and linked both ways (all host
  symbols present). Host test: ULP gate code == Python model.

### EEZ prefixing: every script on the current rules (`dev/`, Flashlight)

- `dev/new_app.py`: the embedded `update_eez.py` was the old one (struct members prefixed, CRLF lost). It is now
  the current one: output byte-identical to the apps' copies.
- `dev/prefix_eez.py` (run by `main/CMakeLists.txt` on every configure, all apps): same rules as `update_eez.py`.
  Struct / union names prefixed, members never (declarations, `.x` / `->x`; prefixed ones restored), `#include`
  lines skipped, line endings kept. Its own wider name regexes kept (`[N]` arrays, `*name` variables). It was the
  only prefixer of Settings, Sonometer and Flashlight.
- `components/Flashlight/update_eez.py` (new): its `CMakeLists.txt` already ran it, so every configure warned
  `update_eez.py failed (rc=2)`.
- `dev/Podometer/update_eez.py`: copy of the current Podometer one (not built).
- Next configure, struct names only: Flashlight `ext_img_desc_t`; Settings `objects_t`, `ext_img_desc_t`,
  `menu_section`; Sonometer `objects_t`, `ext_img_desc_t`, `ext_font_desc_t`, `screen_main_state_t` ->
  `<App>_...` (12 files, `ui/` only, none used outside it). Other apps: no change.
- Tested on copies of every app's `ui/`, `prefix_eez.py` before and after the per-app scripts: same result,
  second configure = no change. ESP toolchain compile OK on the rewritten Settings / Sonometer / Flashlight
  `screens.c`, `images.c`, and on `Settings.cpp`, `Sonometer.cpp`, `Flashlight.cpp` against them.

### ESP-NOW v2 packets (`EspNow.hpp|cpp`)

- IDF 5.5.2 is ESP-NOW v2.0 (no menuconfig option): receives up to 1470 B already. `EspNow::MAX_DATA` 250 -> 1470
  (`ESP_NOW_MAX_DATA_LEN_V2`, `static_assert`ed): compile-time cap, for callers' buffers.
- `start()` reads `esp_now_get_version()` (libespnow `g_mt_version` = 2 on 5.5.2). `sendBytes()` limit = 1470 B on
  v2, 250 B on v1. Log: `ESP-NOW on (v2.0, 1470 B max)` (was `ESP-NOW on`).
- Wi-Fi buffers (1600 B) already hold a 1470 B frame: no sdkconfig change.
- Peer rate: every peer (broadcast included) gets `esp_now_set_peer_rate_config()` 11g 6 Mbps when added (was the
  1 Mbps default). 1470 B: ~12 ms -> ~2 ms on air; ~5 dB less sensitive (shorter range). Failure: warning, 1 Mbps.
  One constant (`PEER_RATE`, `EspNow.cpp`) to change it.
- Send pacing: send-done callback (`on_send`) + binary semaphore. `sendBytes()` waits up to `EspNow::SEND_WAIT_MS`
  (100 ms) for the previous frame, then sends anyway (no lockup on a lost callback). No wait from a listener (Wi-Fi
  task runs both callbacks). Was: back-to-back sends returned false on `ESP_ERR_ESPNOW_NO_MEM`.
- Over 250 B, the peer must be v2 (IDF >= 5.4); a v1 peer truncates to 250 B or drops the packet. Broadcasts to
  unknown devices: keep <= 250 B.
- No app sends through `EspNow` yet (Settings only toggles it). Not built. ESP toolchain syntax check OK:
  `EspNow.cpp`, `Settings.cpp`.

### ROM boot log off in sleep loops (`Settings`, `Podometer`)

- Developer > "Enable ROM logging on boot" (`developer.rom_logging`, default on, saved in `.settings.json`).
- Off: `Settings::romLogBeforeDeepSleep()` calls `esp_deep_sleep_disable_rom_logging()` right before the two
  `esp_deep_sleep_start()` (Podometer ULP sleep; GPIO0 sleep only with the Smart Shutdown timer armed). Any other
  sleep, or on: flag cleared (`RTC_CNTL_STORE4` bits 0/16, no IDF call for it).
- The flag lasts across deep sleeps (IDF clock init keeps it); the ROM reads it on every deep-sleep wake, so the
  button wake that ends a loop has no ROM log either. Full boot (`applyRomLogging()`): flag cleared.
- Setting copied to `RTC_DATA_ATTR s_rom_log_quiet`: quick wakes do not load the SD config.
- Fixed in the started code: `get_rom_logging_value()` returned `void`; the row icon `LV_STR_SYMBOL_ENVELOPE` (an enum,
  int-to-pointer error with GCC 14) -> `LV_SYMBOL_ENVELOPE` in `Settings/ui/screens.c`; prototypes added to
  `settings_ui_bridge.h`; switch mapped in `action_button_pressed()`.
- Not built. ESP toolchain syntax check OK: `Settings.cpp`, `SettingsPower.cpp`, `Podometer.cpp`, `ui/screens.c`.

### Sound component (`components/Sound`), Recorder / Sonometer / Settings on it

- New shared component over the BSP's `esp_codec_dev` handles (ES7210 mics, ES8311 speaker, one duplex I2S port):
  - mics: `setMicFormat()` / `getMicFormat()` (rate, 16/24/32 bits, 1 = MIC1 or 2 channels), `startMic()` /
    `stopMic()`, `readMic()`; gain `Sound::MIC_GAIN_DB` (24 dB, as before); one user at a time.
  - speaker (mono): `setSpeakerFormat()` / `getSpeakerFormat()`, `startSpeaker()` / `stopSpeaker()`, `writeSpeaker()`.
  - `setVolume()` / `getVolume()`, on the fly.
  - `playTune(tune, repeat)`: BEEP, DOUBLE_BEEP, TRIPLE_BEEP, LONG_BEEP, SUCCESS, FAILURE, NOTIFY, ALARM (siren),
    WARBLE; generated on the `snd_tune` task (core 0), repeat 0 = until `stop()`.
  - `playFile(path)`: WAV / MP3 via esp-audio-player (its task, core 0, priority 5 as before); stereo -> mono.
  - `stop()`, `isPlaying()`. Last of stream / tune / file gets the speaker. Speaker closed (amp off) when idle,
    after zeros over the DMA ring (tail played, no stale buffer loop).
- Hardware limit (esp_codec_dev): speaker and mics running together need the same sample rate. Tunes follow the
  mics' rate; a file or stream at another rate is refused.
- Recorder: mics 44.1 kHz / 16-bit / stereo via `Sound` (downmix kept); playback `Sound::playFile()` / `stop()`.
  Changes: the Play button now returns to "Play" at the end of a file (`isPlaying()`; the old path check never did);
  a read error waits 10 ms instead of spinning; a recording is refused while the Sonometer holds the mics (no empty
  WAV left). Secret recorder (ClockApp) goes through `Recorder::startRecording()`: same path.
- Sonometer: mics 48 kHz / 32-bit / stereo via `Sound`; `static_assert` on `Sound::MIC_GAIN_DB`; `stopMic()` at
  close (the speaker is no longer closed by it). Refused while the Recorder records (was: both reconfigured the
  codec under each other).
- Settings: `applyVolume()` -> `Sound::setVolume()`, also at boot (was: applied by the Recorder's codec init).
- `bsp_extra` no longer used by any component (still in `components/`, can go).
- Not built. ESP toolchain syntax check OK (also without `bsp_extra` / esp-audio-player include paths for the apps):
  `Sound.cpp`, `Recorder.cpp`, `Sonometer.cpp`, `Settings.cpp`.

### Sound: more file formats; updater tunes; File Explorer audio player

- `Sound::playFile()` by extension:
  - `.opus` / `.ogg` / `.oga` (Ogg Opus, mono / stereo), `.aac` (ADTS, HE-AAC on), `.m4a`, `.flac`, `.amr`
    (NB / WB from its header): `esp_audio_codec` 2.2 (already in the tree through brookesia's GMF, now a
    `Sound` dependency). Own Ogg page reader (the simple decoder has no Ogg container). Decoded on the `snd_dec`
    task (core 0, priority 5, 24 KB stack in PSRAM, created on first use); 16-bit, stereo -> mono.
  - `.mp3`, `.wav` and any other name: esp-audio-player, unchanged.
  - Only these decoders are registered: Opus, AAC, FLAC, AMR-NB, AMR-WB, M4A parser. Flash grows (not measured:
    whole library ~0.93 MB code, the OTA slot had ~1.45 MB free).
  - Opus decodes at the mics' rate while they run (8 / 12 / 16 / 24 / 48 kHz), else 48 kHz; Opus pre-skip dropped.
  - New `Sound::canPlay(path)`. `stop()` / `isPlaying()` cover decoded files.
- Updater (`SettingsUpgrade.cpp`): `Tune::SUCCESS` on "Up to date", on the install prompt (downloaded and
  verified) and on "Update installed"; `Tune::FAILURE` on every error box (Wi-Fi, check, refused, SD, download,
  verification, install, time sync busy). Progress boxes and "Update cancelled": silent.
- File Explorer (`ui/screens.c`, `FileExplorer.cpp`, new `file_explorer_bridge.h`): audio files get the audio
  icon; a tap opens a page (name, size) that starts playing at once, Play / Stop button ("Cannot play" if refused),
  back to Play at the end (250 ms poll). Swiping the viewer up or closing the app stops it; going home keeps it
  playing. `FileExplorer_info()` now returns its hint label.
- Not built. Syntax check OK: `Sound.cpp` (also with missing-initializer warnings), `SettingsUpgrade.cpp`,
  `FileExplorer.cpp`, `ui/screens.c`, `Recorder.cpp`, `Sonometer.cpp`, `Settings.cpp`. `update_eez.py` leaves
  `screens.c` unchanged.

### Sound: RTTTL ringtones, up to 4 channels (`rtttl.cpp|hpp`, `Sound.cpp|hpp`)

- `Sound::playRtttl(file, repeat = 1)`: a name without a leading `/` is read from `/sdcard/rtttl/` (`.rtttl` tried
  when it has no extension). The first 4 non-empty lines are 4 channels, played together; later lines ignored.
  Every line must be valid, else nothing plays (log: file, line, column, reason). UTF-8 BOM, CRLF, blank lines OK.
- Parser: `name:d=..,o=..,b=..:notes`; defaults d=4, o=6, b=63 (d 1..64, o 1..8, b 1..1200; other keys such as
  RTX `l=` / `s=` ignored). Notes `[duration]letter[#|_][.][octave][.]`, a..g, h = b, p = pause, case-insensitive.
  Each channel has its own defaults and tempo; note times computed exactly from the channel start (no drift).
- Mixer (`rtttl::Renderer`): band-limited square voices (harmonics up to the 7th, below 0.45 x rate), 4 ms fade per
  note, level split between the channels (no clipping). Same rate as the tunes (16 kHz, the mics' rate while they
  run), on the `snd_tune` task: `stop()`, `isPlaying()`, takeover by stream / tune / file as for tunes. Repeats
  500 ms apart, 0 = until `stop()`.
- `playFile()` / `canPlay()`: `.rtttl` added, so the File Explorer plays ringtones too.
- Not built. Syntax check OK (`Sound.cpp`, `rtttl.cpp`, also with missing-initializer warnings). Host test of
  `rtttl.cpp` (stub BSP / log): parsing, errors, durations (4-channel file 4.000 s), pitch (A4 440.00 Hz, C7
  2093.00 Hz), peak below the level, BOM / CRLF / 5th line ignored.

## 5. What to do now

1. `idf.py build` (full build, link untested by me).
2. Flash, boot with an SD card that already has `.settings.json` (this used to corrupt the heap).
3. Exercise: Clock -> dim -> deep sleep -> button wake; Podometer ULP wake; BLE Mouse pairing; Recorder record/playback.
