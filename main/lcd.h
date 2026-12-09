// WardriveESP — color status screens over SPI: the Koko Marauder V8's 240x320 ILI9341 and the Marauder Mini v3's
// 128x128 ST7735. Only ever driven once a probe has read the panel's ID; every other board never touches these pins.
// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

/// What the dashboard shows, filled by wardrive_bridge.c a few times a second.
typedef struct {
    uint8_t  channel;        // channel being scanned (0 = none)
    char     mode[5];        // "WIFI", "CAP", "BT", "CSI"
    bool     ble, usb;       // who holds the board
    char     holder[17];     // the app's nickname ("" = didn't say)
    uint32_t captures;       // handshakes + PMKIDs this session
    uint32_t bt_devices;     // Bluetooth devices last window (BT mode)
    int      batt_pct;       // -1 = no gauge
    uint32_t aps_live;       // APs heard in the last 20-30 s
    uint32_t aps_session;    // unique APs since boot
    uint32_t aps_run;        // unique APs this run: since the board last linked to a host or lost it
    bool     ota;            // a firmware update is coming in: its screen replaces everything else
    bool     ota_installing; // every byte arrived: the board checks the image, installs it and restarts
    uint8_t  ota_pct;        // 0-100 received
    uint32_t ota_kb, ota_total_kb;
    bool     sd_log;         // no host linked and a run is going to the microSD card
    bool     no_slot;        // the board keeps nothing without a host (no card slot in use): unlinked reads SCANNING
    bool     sd_wait_gps;    // no host linked, a card in, no run because the GPS has no fix yet
    uint32_t sd_rows;        // rows in that run so far
    uint32_t sd_waiting;     // closed runs on the card waiting for an app to take them
    bool     sd_send;        // the app is taking offline runs off the card: their transfer screen replaces the dashboard
    bool     sd_sent;        // it deleted the last one: SENT for a moment, then back to the dashboard
    uint8_t  sd_run, sd_runs;// run sd_run of sd_runs this time (SENT: sd_runs = runs taken)
    char     sd_file[24];    // the file going now
    uint32_t sd_bytes;       // of that file: the furthest the app has read
    uint32_t sd_size;        // its size on the card
    uint32_t sd_rate;        // bytes a second for this file (0 = not known yet)
    uint32_t sd_sent_ms;     // how long SENT has shown
    uint32_t sd_sent_bytes;  // every run taken this time
} lcd_status_t;

typedef void (*lcd_fill_fn)(lcd_status_t *st);

/// Koko Marauder V8 check: only when a pin of its shared SPI bus already reads pulled up (input-only sense), reads the
/// panel ID over SPI and keeps the bus when it is an ILI9341. Logs what it saw either way.
bool lcd_probe_koko(bool stored);
/// Marauder Mini v3 check: same pulled-up gate, then reads the ST7735's ID (3-wire on the bus's MOSI, then MISO). `stored`:
/// the board was told it is a Mini, which stands in for an ID the panel can't give back. `hand_picked`: the Mini was picked
/// by hand, which also opens the gate on a build without the pull-ups (the Mini v3 MK).
bool lcd_probe_mini(bool stored, bool hand_picked);   // hand_picked: open the bus even without its pull-ups
/// Waveshare ESP32-C6-LCD-1.47 check (ESP32-C6): same pulled-up gate on its own pins, a hardware reset, then the
/// ST7789's ID read on the bus's MOSI. `stored`: the board was told it is one (`board waveshare_c6_lcd147`).
bool lcd_probe_waveshare(bool stored);
// LilyGO T-Display C5 (identity already proven by its I2C gauge, or picked by hand): its 170x320 ST7789.
bool lcd_probe_tdisplay_c5(void);
// The T-Display C5's CST816 touch on the I2C bus its gauge probe kept open (an i2c_master_bus_handle_t): swipe pages,
// tap to dismiss, hold for stealth. False when it doesn't answer.
bool lcd_touch_start(void *i2c_bus);
// The Koko V8's / AWOK Dual C5's XPT2046 resistive touch on the panel's bus (call after lcd_start). Same gestures.
bool lcd_touch_start_spi(void);
// Two buttons for the pages (active low, internal pull-ups): next (press = next page / end an alert, hold = dark) and
// prev (-1 = none).
bool lcd_buttons_start(int next_gpio, int prev_gpio);
/// Waveshare ESP32-S3-Touch-LCD-3.5 check (ESP32-S3): only when its I2C bus (SDA 8 / SCL 7) reads pulled up, and only
/// when the FT6336 touch chip, the AXP2101 power chip and the TCA9554 expander all answer with their own IDs. Never
/// touches a screen pin unless they do. Keeps the I2C bus (touch, battery) and the panel when it is one.
bool lcd_probe_ws35(void);
/// M5Stack Cardputer ADV check (ESP32-S3): only when its TCA8418 keyboard answers on I2C 8/9, or the board was
/// picked by hand. Its 240x135 ST7789V2 is driven landscape (MADCTL 0x68). No panel ID: the bus is write-only.
bool lcd_probe_cardputer(bool stored);
/// LilyGO T-Embed CC1101 check (ESP32-S3): only when its BQ25896 charger answers on I2C 8/18, or the board was
/// picked by hand. Its 170x320 ST7789, no reset line, ID read 3-wire on MOSI.
bool lcd_probe_tembed(bool stored);
/// M5Stack StickS3 check (ESP32-S3): only when its M5PM1 (0x2050) and BMI270 (0x24) answer on I2C 47/48, or the
/// board was picked by hand. Its 135x240 ST7789P3 is driven landscape 240x135 (MADCTL 0x6C); powers the LCD via
/// the M5PM1's GPIO2 (L3B rail) before driving the panel. No panel ID: the bus is write-only.
bool lcd_probe_sticks3(bool stored);
/// The S3 3.5's battery through its AXP2101: false when no battery is connected (or on any other board).
bool lcd_battery(int *pct, int *mv);
/// What a touch on the screen asks for (touch boards only); the firmware acts on it so the LED and the saved
/// settings follow too.
typedef enum { LCD_TOUCH_DISMISS, LCD_TOUCH_STEALTH } lcd_touch_ev_t;
typedef void (*lcd_touch_fn)(lcd_touch_ev_t ev);
void lcd_set_touch_handler(lcd_touch_fn fn);
/// What the last board probe read (pins, panel ID), "" when none ran: for `board`.
const char *lcd_probe_note(void);
/// Splash, then the live dashboard on a low-priority task.
void lcd_start(const char *board, const char *version, lcd_fill_fn fill);
/// How the Marauder Mini v3's pin 5 is driven (`lcd mode`, set before lcd_start): 0 = active-low backlight (PWM),
/// 1 = the panel's reset line (pulsed, then held high, no backlight control), 2 = active-high backlight.
void lcd_set_mini_pin5(int mode);
bool lcd_running(void);
/// "240x320" / "128x128" while a screen runs, else "".
const char *lcd_size(void);
/// A Wi-Fi AP sighting (Wi-Fi scan or capture): unique count, "+new" ticker, channel activity.
void lcd_note_ap(const uint8_t *bssid, uint8_t channel);
/// Full-screen flashing banner for `ms` (0 ends it). `soft` banners never replace one already showing. `rgb`: the
/// app's banner color for this alert (the same one the LED ring and the phone's banner use); `police`: red/blue.
void lcd_alert(const char *label, uint32_t ms, bool soft, uint32_t rgb, bool police);
/// Stealth: panel and backlight off.
void lcd_set_stealth(bool on);
/// The bus's microSD slot, once the ILI9341 screen runs and the slot's chip select read pulled up (Koko V8, AWOK Dual
/// C5): its SPI host and chip select. False on every other board.
bool lcd_sd_slot(int *host, int *cs);
/// The panel and the card never share the bus at once: each side holds this around its transfers.
void lcd_bus_lock(void);
void lcd_bus_unlock(void);
