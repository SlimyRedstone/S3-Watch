# S3-Watch

Custom smartwatch firmware for the [Waveshare ESP32-S3-Touch-AMOLED-2.06](https://www.waveshare.com/esp32-s3-touch-amoled-2.06.htm?sku=31957).

Built on ESP-IDF, written in C and C++. The UI runs on LVGL through the
ESP-Brookesia phone system, so every feature is a self-contained app
installed into a launcher.

## Requirements

- ESP-IDF **v5.5.2** (exact version, other releases are untested; v5.4.3 was the previous baseline)
- Waveshare ESP32-S3-Touch-AMOLED-2.06 board
- A microSD card (required by the Recorder and by persisted settings). Optional:
  `background.png`, `.jpg` or `.bmp` at its root becomes the home screen wallpaper (copied to flash, kept
  without the card; File Explorer can set any picture instead; Settings > Display > Delete Wallpaper erases the
  copy)
- Python 3 (used by the build to generate per-app UI symbols)

## Hardware

| Part | Chip | Used for |
|---|---|---|
| Display | SH8601 QSPI AMOLED, 410x502 | UI, backlight control |
| Touch | FT5x06 | Input, wake from light sleep |
| PMU | AXP2101 | Battery gauge, rail control across sleep |
| IMU | QMI8658C | Step detection |
| RTC | PCF85063A (I2C 0x51) | Battery-backed time across deep sleep |

## Apps

- **Clock**: the default (home) app. Shows time ("16:53"), date ("Mon, 01 Jan 2026")
  and battery ("69%"). BOOT button: 2-press or 0,6 s hold = flashlight page (next
  press: off), 4-press in the Clock = discrete recording on (red LED on the clock
  page; the screen sleeps as usual, the watch stays awake at 80 MHz until it stops), 2-press
  in the Clock while it records = recording off.
- **Podometer**: counts steps and tracks progress against an adjustable
  daily goal. Uses the ULP RISC-V co-processor so counting continues while
  the watch is in deep sleep. Steps and goal persist in NVS.
- **Recorder**: records speech to the SD card as 16-bit mono WAV at 44.1 kHz,
  with a live FFT visualizer. Recordings are listed and can be replayed.
  Also started / stopped from the Clock (BOOT 4-press) without opening the app.
  SD writes go through a 1.5 s buffer, so card stalls don't cut the audio.
- **Flashlight**: full-screen white or red light.
- **BLE Mouse**: acts as a Bluetooth LE trackpad to control a computer from
  afar. NimBLE HID over GATT.
- **BLE Media**: acts as a Bluetooth LE keyboard for media keys (play/pause,
  track skip, volume, mute) on a computer or phone. Shares the HID
  connection owned by BLE Mouse.
- **Settings** (WIP): manages watch parameters such as sleep timer, speaker
  volume, screen dimming and radio toggles. Config is stored on the SD card.
  Also runs the power ladder from the idle time: Clock dimmed (AOD) after 5 s,
  light sleep, deep sleep. After any wake-up the Clock is shown 6 s, then the
  watch goes back to deep sleep if nothing was touched or pressed. BOOT 1 press =
  AOD on/off (other app: back to the Clock), power key 1,5 s = deep sleep, Smart
  Shutdown.
- **RemoteNow** (scaffold): UI shell for an ESP-NOW remote, no radio logic yet.
- **File Explorer**: browses the SD card (JSON files hidden). PNG, JPEG and BMP pictures up to 410x502 can be
  previewed; other files show their size. Swipe left / right in the viewer for the next / previous picture of the
  folder (carousel, around the ends), swipe up to close it. "Set as wallpaper" on a picture (larger ones too) makes it the home screen
  wallpaper.
- **Calculator**: + - x / with x and / first, "," for decimals, numbers grouped by spaces (1 234 567,89).
  Results from 1 000 000 and below 0,001 use metric prefixes, two decimals max (1,23M, 500u; f to E).
  "C": last character, held: everything. "=": result, which the next operator continues at full precision.
- **TV Remote**: TV decoder remote over Wi-Fi (HTTP GET `/remoteControl/cmd` per key): power (long press), menu, back, arrows,
  OK, channel +/-, volume +/-, mute. A held key repeats. Needs `apps/tv_remote.json` on the SD card, e.g.
  `{"ip_address":"192.168.1.10","port":8080,"delay_between_executions_ms":100}` (delay = gap between repeated
  requests), and a saved Wi-Fi network; buttons stay disabled until connected.

## Build and flash

```sh
idf.py set-target esp32s3
idf.py build
idf.py -p <PORT> flash monitor
```

The board is configured for 16 MB flash with octal PSRAM at 80 MHz, and uses
a custom OTA partition table (`partitions.csv`).

## Project layout

```
main/            app_main, boot sequence, stylesheet
components/      one folder per app, plus shared libraries
  */ui/          LVGL UI generated from EEZ Studio projects
  Config/        JSON config files, SD card mount wait
  Wifi/          Wi-Fi station, HTTP(S) requests and downloads
  Ble/           NimBLE stack, GATT services, Battery Service
  EspNow/        ESP-NOW send / receive
  Imu/           QMI8658 accelerometer / gyroscope / temperature
  UserButton/    BOOT button and power key (press sequences, hold)
  Podometer/ulp/ ULP RISC-V firmware for deep-sleep step counting
  bsp_extra/     audio codec, I2S and player helpers on top of the BSP
  XPowersLib/    AXP2101 PMU driver
  brookesia_core/ vendored ESP-Brookesia UI framework
datasheets/      component datasheets and the board schematic
dev/             scaffolding and EEZ Studio helper scripts
```

### Developer tools

#### Creating a new app

`dev/new_app.py` scaffolds a complete Brookesia app, ready to host an EEZ
Studio LVGL UI. Run it from the project root (or from `dev/`):

```sh
python dev/new_app.py
```

It prompts for an app name in PascalCase (letters, digits and underscores,
starting with a letter) and then creates `components/<Name>/` containing:

- `<Name>.hpp` and `<Name>.cpp`, a working app subclassing
  `systems::phone::App`, already registered with the launcher plugin macro
- `CMakeLists.txt` that globs every source under the component and runs the
  symbol prefixer at configure time
- `idf_component.yml` depending on `brookesia_core` and the Waveshare BSP
- `ui/` with stub `ui.h` and `ui.c`, so the app builds and shows a
  placeholder screen before any UI exists
- `update_eez.py`, this app's own symbol-prefix script
- `<Name>.eez-project` and `<Name>.eez-project-ui-state`, copied from the
  templates in `dev/`

It also patches the `REQUIRES` list in `main/CMakeLists.txt` so the new
component is linked in. The script aborts if `components/<Name>` already
exists, so it never overwrites an app.

After scaffolding:

1. Open `components/<Name>/<Name>.eez-project` in EEZ Studio and design the UI.
2. Export it for the LVGL target.
3. Copy the generated files (`ui.*`, `screens.*`, `actions.*`, `images.*`,
   `vars.*`, `styles.*`, `fonts.*`) into `components/<Name>/ui/`, overwriting
   the stubs.
4. Implement any user actions EEZ declared in `actions.h`.
5. Rebuild:

```sh
idf.py fullclean && idf.py build
```

The app then appears in the launcher on its own, with no registration code
to write by hand.

Its icon goes after the apps listed in `APP_ORDER[]` (`main/main.cpp`); add its
registered name there to place it. The launcher's first page stays empty (wallpaper
only), icons start on the second page.

#### EEZ symbol prefixing

`dev/prefix_eez.py` and the per-app `update_eez.py` prepend `<Name>_` to
every EEZ Studio global symbol, so several apps can each ship their own
`ui.c`, `screens.c` and `actions.c` without multiple-definition link errors.
Both are idempotent and run automatically at CMake configure time, so you
only need to call them by hand when debugging a rename.

## Datasheets

The `datasheets/` folder holds the references used to write the drivers:
the AMOLED panel, AXP2101 PMU, PCF8563 RTC, QMI8658C IMU, and the board
schematic.

## Work in progress

- Better BLE management (random crashes for now)
- Faster boot time (currently ~0.5 s from deep sleep, 2 to 3 s from a full
  shutdown)
- Higher refresh rate and less screen tearing
- AirMouse
- Push notifications pulled from a connected phone
- Alarms
- Customizable backgrounds

## License

GPL-3.0. See [LICENSE](LICENSE).
