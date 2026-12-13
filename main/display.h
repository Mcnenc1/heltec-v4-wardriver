// WardriveESP — 128x32 SSD1306 status screen (the Rabbit Labs Poltergeist's). Only ever driven once board_detect()
// has identified a board that has one; generic boards never touch the pins or allocate anything here.
// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "rid.h"

/// What the dashboard shows, filled by wardrive_bridge.c a few times a second.
typedef struct {
    uint8_t  channel;        // channel being scanned (0 = none)
    char     mode[5];        // "WIFI", "CAP", "BT"
    bool     ble, usb;       // who holds the board
    char     holder[17];     // the app's nickname ("" = didn't say)
    uint32_t captures;       // handshakes + PMKIDs this session
    uint32_t bt_devices;     // Bluetooth devices last window (BT mode)
    uint32_t aps_live;       // APs heard in the last 20-30 s
    uint32_t aps_session;    // unique APs since boot
    bool     ota;            // a firmware update is coming in: its screen replaces everything else
    bool     ota_installing; // every byte arrived: the board checks the image, installs it and restarts
    uint8_t  ota_pct;        // 0-100 received
    uint32_t ota_kb, ota_total_kb;
    int      batt_pct;       // battery state of charge, -1 = unknown / none (128x64 panels show it)
    int      batt_mv;        // battery voltage, 0 = unknown
    bool     gps_fix;        // the board's own GPS has a fix (128x64 panels show it)
    // LoRa wardriving (Heltec V4): a page of its own when lora_up
    bool     lora_built;      // the firmware has LoRa: its page is shown, with lora_fail when the radio didn't start
    char     lora_fail[32];
    bool     lora_up, lora_paused, lora_stored;
    char     lora_listening;  // 'M' Meshtastic, 'C' MeshCore, 0 none
    uint16_t lora_mt, lora_mc, lora_ready;
    uint32_t lora_packets, lora_packets_mt, lora_packets_mc;
    char     lora_last[24];   // last node heard ("" = none yet)
    char     lora_last_type;  // 'M' / 'C'
    int16_t  lora_last_rssi;
    uint32_t lora_last_age_s;
    // A second board on a wire (Heltec V4 + XIAO ESP32-C5, C5LINK.md): a page of its own when peer_built
    bool     peer_built;      // the firmware listens for a C5
    int      peer_gpio;       // on this pin
    bool     peer_heard;      // a good line arrived since boot
    uint32_t peer_age_s;      // seconds since the last one
    bool     peer_link, peer_scan;
    uint32_t peer_aps, peer_a2, peer_a5;   // last sweep: all, 2.4 GHz, 5 GHz
    int16_t  peer_best;       // strongest AP last sweep, dBm (-127 = none)
    uint8_t  peer_bch;        // and its channel
    uint32_t peer_sweeps, peer_seen, peer_live;
    // Drone Remote ID (rid.c): a page of its own on 128x64 panels
    bool     drone_built;
    uint32_t drone_active, drone_total;   // heard in the last 2 minutes / since boot
    bool     drone_have;                  // drone holds the one heard most recently
    rid_drone_t drone;
    uint32_t drone_age_s;
    // Safe mode (Heltec V4): the board kept restarting; shown until PRG is pressed
    bool     safe_mode;
    char     safe1[22], safe2[22];
} display_status_t;

typedef void (*display_fill_fn)(display_status_t *st);

/// True when an SSD1306 answers at 0x3C on this pair (both lines must read pulled up). Leaves the bus open on success.
bool display_probe(int sda, int scl);
/// Closes the bus display_probe() opened, when the board turns out not to be one that has this screen.
void display_release(void);
/// Panel geometry, before display_start(): 128x32 (default, the Poltergeist's) or 128x64 (the Heltec V4's).
/// `flip` turns the picture 180 degrees for a panel mounted the other way up.
void display_set_geometry(int w, int h, bool flip);
/// 128x64 only: the next page (dashboard, LoRa and C5 when the board has them, drones, channels, board). No effect on 128x32.
void display_next_page(void);
/// Splash, then the live dashboard on a low-priority task.
void display_start(const char *board, const char *version, display_fill_fn fill);
bool display_running(void);
/// A Wi-Fi AP sighting (Wi-Fi scan or capture): unique count, "+new" ticker, channel activity.
void display_note_ap(const uint8_t *bssid, uint8_t channel);
/// Full-width inverted banner that flashes for `ms`, then back to the dashboard.
void display_alert(const char *label, uint32_t ms);
/// Stealth: the screen goes fully dark.
void display_set_stealth(bool on);
/// What the panel shows now, for `screen`: per 8-pixel page, two hex lines of 64 column bytes (bit 0 at the top).
void display_dump(void (*emit)(int page, int x, const char *hex));
