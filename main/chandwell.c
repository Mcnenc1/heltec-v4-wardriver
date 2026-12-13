// WardriveESP — busy-channel revisits (see chandwell.h). The scoring and selection follow JustCallMeKoko's
// ChannelDwell.cpp (updateSoloYieldEma / selectSoloBonusChannels).
// SPDX-License-Identifier: MIT

#include <string.h>
#include "chandwell.h"

#define CH_MAX   178          // channel numbers 0-177
#define SET_N    1024         // BSSID fingerprints (power of two)
#define SET_FULL (SET_N * 3 / 4)

static uint16_t s_score[CH_MAX];
static uint32_t s_set[SET_N];
static size_t   s_set_n;

static uint32_t fp(const uint8_t b[6]) {   // FNV-1a over the address; 0 is the empty slot
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6; i++) { h ^= b[i]; h *= 16777619u; }
    return h ? h : 1;
}

bool chd_note_bssid(const uint8_t bssid[6]) {
    uint32_t h = fp(bssid);
    for (uint32_t i = h & (SET_N - 1);; i = (i + 1) & (SET_N - 1)) {
        if (s_set[i] == h) return false;
        if (s_set[i] == 0) {
            if (s_set_n >= SET_FULL) { memset(s_set, 0, sizeof(s_set)); s_set_n = 0; i = h & (SET_N - 1); }
            s_set[i] = h;
            s_set_n++;
            return true;
        }
    }
}

void chd_update(uint8_t ch, uint16_t new_aps, uint32_t dur_ms) {
    if (ch >= CH_MAX) return;
    if (dur_ms == 0) dur_ms = 1;
    uint32_t sample = (uint32_t)new_aps * 1000u / dur_ms;
    if (sample > 0xFFFF) sample = 0xFFFF;
    uint32_t ema = ((uint32_t)s_score[ch] * 3 + sample) / 4;   // rounded down, so a quiet channel reaches 0
    s_score[ch] = (uint16_t)(ema > 0xFFFF ? 0xFFFF : ema);
}

uint16_t chd_score(uint8_t ch) { return ch < CH_MAX ? s_score[ch] : 0; }

size_t chd_pick_bonus(const uint8_t *plan, size_t n, uint8_t *out, size_t max) {
    size_t k = 0;
    if (max > CHD_BONUS_MAX) max = CHD_BONUS_MAX;
    for (size_t i = 0; i < n; i++) {
        uint8_t ch = plan[i];
        uint16_t sc = chd_score(ch);
        if (sc == 0) continue;
        bool dup = false;
        for (size_t j = 0; j < k; j++) if (out[j] == ch) dup = true;
        if (dup) continue;
        size_t at = k;
        while (at > 0 && sc > chd_score(out[at - 1])) at--;
        if (at >= max) continue;
        size_t nk = k < max ? k + 1 : k;
        for (size_t j = nk; j > at + 1; j--) out[j - 1] = out[j - 2];
        out[at] = ch;
        k = nk;
    }
    return k;
}

void chd_reset(void) {
    memset(s_score, 0, sizeof(s_score));
    memset(s_set, 0, sizeof(s_set));
    s_set_n = 0;
}
