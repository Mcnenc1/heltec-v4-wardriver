// LoRa wardriving on the Heltec WiFi LoRa 32 V4's SX1262: receive only, never transmits.
// Listens to Meshtastic (US LongFast, default channel key) and MeshCore (US preset) in turn, keeps every node it
// hears in a table that survives power cycles (the "lora" flash partition), and hands that table out as JSON lines
// for tools/lora_upload.py to send to WDGWars. See LORA.md.
// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     built;         // this firmware has LoRa
    char     fail[32];      // why the radio didn't start ("" = it did, or not tried yet)
    bool     up;            // the radio answered and is listening
    bool     paused;        // `lora off`
    char     listening;     // 'M' Meshtastic, 'C' MeshCore, 0 none
    uint16_t nodes;         // every node heard
    uint16_t mt, mc;        // of which Meshtastic / MeshCore
    uint16_t ready;         // nodes with a name, a position and a time: what WDGWars will take
    uint32_t packets;       // packets received with a good CRC
    uint32_t packets_mt, packets_mc;   // of which on Meshtastic / on MeshCore
    uint32_t crc_errors;
    char     last_name[24]; // the last node heard, display-safe ASCII ("" = none yet)
    char     last_type;     // 'M' / 'C'
    int16_t  last_rssi;
    uint32_t last_age_s;    // seconds since it was heard
    bool     stored;        // the table is kept in flash (false: RAM only, lost at power off)
} lora_stats_t;

/// Writes one reply line (no newline) to whoever asked.
typedef void (*lora_emit_fn)(const char *line, void *ctx);

/// Powers the radio's front end, probes the SX1262 and starts the listening task. `clock_ok` says whether the
/// system clock holds real UTC (GPS or the app's `time`), so first-seen times can be trusted.
bool lora_start(bool (*clock_ok)(void));
bool lora_running(void);
void lora_get_stats(lora_stats_t *st);
/// `lora`, `lora dump`, `lora recent`, `lora clear`, `lora on|off`, `lora split <mt_s> <mc_s>`, `lora save`.
void lora_cmd(const char *arg, lora_emit_fn emit, void *ctx);
