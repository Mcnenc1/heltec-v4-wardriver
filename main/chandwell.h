// WardriveESP — busy-channel revisits after each sweep, after JustCallMeKoko's ESP32 Dual Band Wardriver
// (ChannelDwell.cpp, MIT): every channel keeps a smoothed score of new APs found per second of scanning
// (one part new sample, three parts history), and after a full sweep the busiest few channels get one more visit
// before the next sweep starts. A dense street gets scanned more often without dropping any channel.
// Plain C, no ESP-IDF calls (tools/chandwell_test.c checks it on a PC).
// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHD_BONUS_MAX 8   // JCMK's SOLO_BONUS_CHANNEL_COUNT: about 20 % extra time on a 40-channel sweep

/// True the first time this BSSID is noted (a fixed 4 KB set; it starts over when three-quarters full).
bool chd_note_bssid(const uint8_t bssid[6]);
/// One channel scan finished: `new_aps` first-time BSSIDs in `dur_ms`.
void chd_update(uint8_t ch, uint16_t new_aps, uint32_t dur_ms);
/// The current score of a channel (new APs per second, smoothed).
uint16_t chd_score(uint8_t ch);
/// Up to `max` channels from `plan` with a nonzero score, busiest first. Returns how many.
size_t chd_pick_bonus(const uint8_t *plan, size_t n, uint8_t *out, size_t max);
/// Forget every score and BSSID (a new plan or a new run).
void chd_reset(void);
