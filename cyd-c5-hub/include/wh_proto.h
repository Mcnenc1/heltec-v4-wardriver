// CYD C5 Hub - shared ESP-NOW protocol between the CYD hub and the ESP32-C5 scan nodes.
//
// The hub sits on HUB_CHANNEL (2.4 GHz) all the time. Each node sweeps its channel plan and, every few hundred ms,
// hops back to HUB_CHANNEL to hand over what it found (unicast to the hub, MAC-level ACKed) and to pick up its
// config. Every packet fits ESP-NOW v1 (250 bytes) so the classic ESP32 and the C5 always understand each other.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <string.h>

#define WH_MAGIC0     'W'
#define WH_MAGIC1     'H'
#define WH_VERSION    1
#define HUB_CHANNEL   1          // 2.4 GHz channel the hub listens on (node 1 scans it anyway)

enum : uint8_t {
  WH_HELLO  = 1,   // node -> broadcast: looking for a hub (carries a status)
  WH_STATUS = 2,   // node -> hub: state + counters; hub answers with WH_CFG
  WH_APS    = 3,   // node -> hub: up to WH_APS_PER_PKT access points
  WH_CFG    = 4,   // hub -> node: what to do
};

#pragma pack(push, 1)
struct wh_hdr_t {
  uint8_t m0, m1, ver, type;
};

struct wh_status_t {           // WH_HELLO / WH_STATUS
  wh_hdr_t h;
  uint8_t  running;            // currently sweeping
  uint8_t  sweep_done;         // 1 = a sweep just finished (counters below are for it)
  uint64_t plan;               // channel bits the node is using (see wh_ch_bit)
  uint32_t sweeps;             // sweeps since boot
  uint16_t aps_last;           // APs heard in the last finished sweep
  uint16_t a5_last;            //   of which on 5 GHz
  uint32_t sent_total;         // AP records delivered to the hub
  uint32_t dropped;            // AP records lost (queue full)
  uint32_t up_s;               // uptime
  int8_t   temp_c;             // chip temperature, -128 unknown
  uint8_t  fw_major, fw_minor;
};

struct wh_ap_t {
  uint8_t bssid[6];
  int8_t  rssi;
  uint8_t ch;                  // > 14 = 5 GHz
  uint8_t auth;                // WH_AUTH_*
  uint8_t ssid_len;            // 0 = hidden
  char    ssid[32];
};

#define WH_APS_PER_PKT 5
struct wh_aps_t {
  wh_hdr_t h;
  uint16_t seq;
  uint8_t  n;
  wh_ap_t  ap[WH_APS_PER_PKT];
};

struct wh_cfg_t {
  wh_hdr_t h;
  uint8_t  slot;               // 0..2, which node this is on the hub
  uint8_t  run;                // 1 = sweep, 0 = idle
  uint64_t plan;               // channels to sweep
  uint8_t  identify;           // seconds to blink the LED white (0 = no)
};
#pragma pack(pop)

static_assert(sizeof(wh_aps_t) <= 250, "ESP-NOW v1 payload limit");

enum : uint8_t { WH_AUTH_OPEN, WH_AUTH_WEP, WH_AUTH_WPA, WH_AUTH_WPA2, WH_AUTH_WPA3, WH_AUTH_WPA2_WPA3, WH_AUTH_UNKNOWN };
static inline const char *wh_auth_name(uint8_t a) {
  static const char *N[] = {"OPEN", "WEP", "WPA", "WPA2", "WPA3", "WPA2_WPA3", "UNKNOWN"};
  return a <= WH_AUTH_UNKNOWN ? N[a] : "UNKNOWN";
}

// ---- Channel bitmap: same order as WardriveESP's advert (PROTOCOL.md "Advert extras") ----
// bits 0-13: 2.4 GHz channels 1-14; bits 14+: the 5 GHz channels below.
static const uint8_t WH_CH5[] = {36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120,
                                 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165, 169, 173, 177};
#define WH_N_CH5 (sizeof(WH_CH5) / sizeof(WH_CH5[0]))
#define WH_N_BITS (14 + WH_N_CH5)

static inline int wh_ch_bit(uint8_t ch) {
  if (ch >= 1 && ch <= 14) return ch - 1;
  for (unsigned i = 0; i < WH_N_CH5; i++) if (WH_CH5[i] == ch) return 14 + (int)i;
  return -1;
}
static inline uint8_t wh_bit_ch(int bit) { return bit < 14 ? (uint8_t)(bit + 1) : WH_CH5[bit - 14]; }
static inline bool wh_is_dfs(uint8_t ch) { return (ch >= 52 && ch <= 144) || ch >= 169; }

static inline uint64_t wh_mask_range(uint8_t lo, uint8_t hi) {
  uint64_t m = 0;
  for (int b = 0; b < (int)WH_N_BITS; b++) { uint8_t c = wh_bit_ch(b); if (c >= lo && c <= hi) m |= (1ULL << b); }
  return m;
}

// Presets the hub cycles through when you tap a node's plan.
struct wh_preset_t { const char *name; uint8_t lo1, hi1, lo2, hi2; };
static const wh_preset_t WH_PRESETS[] = {
  {"2.4G 1-11",   1, 11,   0, 0},
  {"5G 36-64",   36, 64,   0, 0},
  {"5G 100-165", 100, 165, 0, 0},
  {"5G all",     36, 165,  0, 0},
  {"2.4G+5G",     1, 11,  36, 165},
  {"2.4G 1-13",   1, 13,   0, 0},
  {"Off",         0, 0,    0, 0},
};
#define WH_N_PRESETS (sizeof(WH_PRESETS) / sizeof(WH_PRESETS[0]))
static inline uint64_t wh_preset_mask(unsigned i) {
  const wh_preset_t &p = WH_PRESETS[i];
  uint64_t m = 0;
  if (p.lo1) m |= wh_mask_range(p.lo1, p.hi1);
  if (p.lo2) m |= wh_mask_range(p.lo2, p.hi2);
  return m;
}

static inline void wh_hdr(wh_hdr_t &h, uint8_t type) { h.m0 = WH_MAGIC0; h.m1 = WH_MAGIC1; h.ver = WH_VERSION; h.type = type; }
static inline bool wh_ok(const uint8_t *d, int len, uint8_t type, int min_len) {
  return len >= min_len && d[0] == WH_MAGIC0 && d[1] == WH_MAGIC1 && d[2] == WH_VERSION && d[3] == type;
}
