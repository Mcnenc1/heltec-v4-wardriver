# Heltec WiFi LoRa 32 V4 port

This tree is the StickS3 community port of WardriveESP 1.7.12 (github.com/Lunarhop/wardriveesp-sticks3 @ 7dbd204,
imported unmodified in the first commit) with the Heltec WiFi LoRa 32 V4 added. The version stays 1.7.12.

## What changed

LoRa wardriving and keeping this firmware (see [LORA.md](LORA.md)):

- `main/lora.c` / `lora.h` (new): receive-only SX1262 driver on SPI3, V4.2 / V4.3 front-end setup, Meshtastic
  (LongFast, default key) and MeshCore (ADVERT) decoding, a node table kept in the `lora` NVS partition, and the
  `lora` command.
- `partitions.csv`: `lora` (NVS, 128 KB) in the last 128 KB of the 4 MB layout.
- `main/Kconfig.projbuild`: `WARDRIVEESP_HELTEC_V4_LORA` and the LoRa frequencies / split / table size, and
  `WARDRIVEESP_HELTEC_V4_KEEP_FIRMWARE`.
- `CMakeLists.txt`: `PROJECT_VER` "1.7.12-heltec", the mark the OTA check looks for. `FW_VERSION` (what `WD:CAPS`
  reports) is unchanged.
- `main/wardrive_bridge.c`: starts LoRa in the Heltec block; `lora` in sessions and, like `sd`, on the bare USB
  console; `ota=0` in `WD:CAPS` and `ota_check_image()` (refuses images whose version lacks "heltec") when keeping
  the firmware; LoRa fields in `display_fill()`.
- `main/display.c`: a LoRa page after the dashboard when the board has LoRa.
- `tools/lora_upload.py` (new): `lora dump` → WDGWars, signed like ratatoskr / heimdall.

Earlier, the Heltec board itself:

- `main/Kconfig.projbuild`: `WARDRIVEESP_HELTEC_V4` (the board is fixed at build time; no fingerprinting, because
  the other S3 probes would drive the Heltec's OLED and LoRa pins), `WARDRIVEESP_HELTEC_V4_FLIP` (OLED 180 degrees),
  and `WARDRIVEESP_HELTEC_V4_GNSS` (power the GNSS connector).
- `sdkconfig.defaults`: the Heltec build on; GPS UART on RX 39 / TX 38 @ 9600 (Heltec's L76K GNSS kit).
- `main/wardrive_bridge.c`:
  - `BOARD_HELTEC_V4` (`heltec_v4`, "Heltec WiFi LoRa 32 V4") in the board table and the S3 pickable list (so
    `board heltec_v4` works on a generic S3 build too).
  - `heltec_v4_probe()`: Vext (GPIO 36) low, GNSS power (34 low, 40 / 42 high), OLED reset pulse on 21, then the
    existing SSD1306 probe on SDA 17 / SCL 18.
  - `heltec_battery()`: ADC1 channel 0 (GPIO 1) at 2.5 dB with curve-fitting calibration, the divider switched in
    by ADC_CTRL (GPIO 37) only while measuring, x5.121 (Meshtastic's measured ratio), LiPo curve to percent.
    `battery_read()` uses it on this board. The health task polls it every 30 s.
  - `heltec_ui_task()`: PRG (GPIO 0): a tap ends an alert and pages the screen, a 1.2 s hold toggles stealth
    (through the existing `on_touch` handler, so it's saved like `led stealth`). The white LED (GPIO 35) flashes
    on new APs and blips every 4 s, dark in stealth.
  - `display_fill()` built for the S3 as well as the C5, with battery and GPS fix.
  - `board_pin_busy()`: the Heltec's own pins (PRG, battery, LoRa SPI + front end, OLED, LED, Vext, ADC_CTRL, GNSS
    control) are kept from the GPS probe.
  - Listed as first-party in `board_caps_set()` (`board=generic model=heltec_v4`). Advertised as having a screen.
  - `led` alerts from the app are accepted when the only output is the OLED.
- `main/display.c` / `display.h`: 128x64 support (`display_set_geometry`), with height-dependent multiplex and
  COM pins and an optional 180-degree flip. New 128x64 splash, dashboard, channel and board pages
  (`display_next_page`), and a battery glyph. The 128x32 Poltergeist screens are unchanged. Alerts fill whichever
  panel height. The firmware-update screen is centred on 64 rows.
- `main/CMakeLists.txt`: `esp_adc`.
- Hybrid test image (`WARDRIVEESP_HYBRID_BT`, off by default, on in `sdkconfig.hybrid`): `hybrid_bt_window()` runs a
  Bluetooth LE discovery window from the Wi-Fi scan task between sweeps (0.5 s at most every 4 s by default, as
  JustCallMeKoko's ESP32 Dual Band Wardriver), with the
  Bluetooth role's scan parameters, queue and `WD:BT` lines. The board still reports `mode=wifi`. Wi-Fi is idle during
  the window.

---

# WardriveESP for the M5Stack StickS3

A community port of RocketGod's [WardriveESP](https://rocketgod.dev/WardriveESP/) 1.7.12 (MIT),
adding screen support for the M5Stack StickS3, an ESP32-S3 board the stock firmware doesn't
cover. This tree builds on the Cardputer ADV + T-Embed CC1101 port
(https://github.com/Lunarhop/wardriveesp-cardputer-tembed-s3) and adds the StickS3.

- **M5Stack StickS3** — 1.14" 135x240 ST7789P3, driven landscape 240x135.

The firmware detects the board at boot (StickS3 by its M5PM1 PMIC 0x2050 **and** BMI270 0x24
on I2C SDA G47 / SCL G48 @ 100 kHz). The version stays 1.7.12, so the Wardrive Go app won't
offer an update to stock WardriveESP.

Published on the WardriveESP flasher as community firmware:
https://github.com/RocketGod-git/wardriveesp-community (firmware/wardriveesp-sticks3)

## Build

Needs ESP-IDF 5.5 (release/v5.5) with the ESP32-S3 toolchain.

```sh
idf.py set-target esp32s3
idf.py build
```

That produces `build/wardrive_bridge.bin`. Make the merged image the flasher expects:

```sh
esptool.py --chip esp32s3 merge_bin -o wardriveesp-1.7.12-sticks3-merged.bin --flash_mode dio --flash_size 8MB \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xe000 build/ota_data_initial.bin \
  0x20000 build/wardrive_bridge.bin
```

Flash it at `0x0`. The change against the Cardputer ADV + T-Embed port is in
`wardriveesp-1.7.12-sticks3.patch` (3 files).

## What changed (against the Cardputer ADV + T-Embed port)

- `main/lcd.c` / `main/lcd.h` — `INIT_STICKS3` (ST7789P3, MADCTL 0x6C = MV+MX+MH+BGR,
  LovyanGFX rotation 1; 0x68 if the image comes out mirrored), `PINS_STICKS3` (MOSI 39,
  SCK 40, CS 41, DC 45, RST 21, BL 38), the `STICKS3` panel (240x135, offsets 40/52), and
  `lcd_probe_sticks3()`. The LCD has no power until the M5PM1 PMIC's GPIO2 is driven high
  (the 3V3_L3B rail): the probe does five I2C writes to 0x6E @ 100 kHz, verifies the rail,
  waits 100 ms, then drives the panel — the same lesson as the T-Watch Ultra's ALDO2.
  A post-boot log line (`display: probe <note> | lcd running|not running`, right after
  "WardriveESP ready") makes the probe outcome visible in a log captured after boot.
- `main/lcd_draw.c` — `mini_channels` (2.4 GHz bar chart, current channel highlighted) and
  `mini_info` (board, firmware, link, uptime, captures), plus `mini_dots` (the page dots
  at the bottom right). The render chain now uses them when the panel is mini **and** the
  board can page (`mini && f->touch`). This is the same three pages the firmware already
  defines for every other screen size (dashboard, channels, board info) — the mini panels
  were the only ones that never rendered pages 1 and 2, so paging did nothing on them.
  Boards without buttons (Cardputer ADV) are unaffected: they stay on the dashboard.
- `main/wardrive_bridge.c` — `BOARD_STICKS3` in the board table and the S3 pickable list,
  the I2C fingerprint `sticks3_probe()` (M5PM1 0x2050 **and** BMI270 0x24; the M5PM1 alone
  also matches the M5StampS3Bat, so the BMI270 is what makes it a StickS3), wiring in
  `board_init()` / `board_detect()` / `lcd_start()`, and the board in the `newer` list in
  `board_caps_set()` so the app treats it as first-party. KEY1 (GPIO 11, the large front
  button) pages forward and KEY2 (GPIO 12, side) pages back via `lcd_buttons_start(11, 12)`;
  hold KEY1 ~1.2 s for stealth, hold KEY2 2 s to power off.

Two details worth knowing if you build on this:

- The M5PM1 is picky about I2C speed: 100 kHz works, 400 kHz is NAK'd. The probe runs at
  100 kHz.
- The panel is write-only (no MISO), so there is no ID read — identity comes from the
  M5PM1 + BMI270 fingerprint. No microSD slot on the StickS3, so there is no offline-run
  storage on this board.

## License

MIT, as in the upstream LICENSE. WardriveESP is Copyright 2026 RocketGod; this port is a
modification of it, shared under the same license.
