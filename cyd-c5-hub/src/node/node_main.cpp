// CYD C5 Hub - scan node firmware for ESP32-C5 boards (2.4 + 5 GHz).
//
// Sweeps the channel plan the hub gives it and hands every access point to the hub over ESP-NOW.
// No screen and no buttons: the hub (CYD) controls everything. The on-board RGB LED shows the state:
//   slow red blink  = no hub heard          dim blue = hub linked, idle
//   green flicker   = sweeping              white blink = "identify" from the hub's node page
//
// Scan settings follow JustCallMeKoko's ESP32 Dual Band Wardriver / WardriveESP: active scan on 2.4 GHz and the
// open 5 GHz channels, passive (listen only, 120 ms) on radar/DFS channels as the rules require.
// SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <esp_idf_version.h>
#include "wh_proto.h"

#define FW_MAJOR 1
#define FW_MINOR 0

#ifndef NODE_LED_PIN
#define NODE_LED_PIN 27          // ESP32-C5-DevKitC-1 style boards: WS2812 on GPIO27 (printed "GPIO27" by the LED)
#endif

static const uint32_t DEDUP_MS        = 15000;  // re-report an AP at most this often...
static const int8_t   DEDUP_RSSI_GAIN = 8;      // ...unless it got this many dB stronger
static const uint32_t FLUSH_MS        = 400;    // hop back to the hub at least this often while sweeping
static const uint32_t HUB_LOST_MS     = 8000;   // no config for this long: stop and look for the hub again
static const int      QUEUE_PKTS      = 40;     // AP packets waiting for the hub (40 x 5 = 200 APs)

// ---------------------------------------------------------------- state
static uint8_t  s_hub[6];
static volatile bool     s_hub_known = false;
static volatile uint32_t s_last_cfg_ms = 0;
static volatile bool     s_cfg_seen = false;     // a config arrived since we asked
static volatile uint8_t  s_slot = 0xFF;
static volatile bool     s_run = false;
static volatile uint64_t s_plan = 0;
static volatile uint32_t s_identify_until = 0;
static volatile int      s_send_result = 0;      // 0 pending, 1 ok, -1 fail

static uint32_t s_sweeps = 0, s_sent_total = 0, s_dropped = 0;
static uint16_t s_aps_last = 0, s_a5_last = 0;
static uint16_t s_seq = 0;
static uint32_t s_last_flush = 0;

static wh_aps_t s_queue[QUEUE_PKTS];
static int      s_q_head = 0, s_q_len = 0;      // ring of full packets
static wh_aps_t s_cur;                           // packet being filled

struct seen_t { uint64_t key; uint32_t ms; int8_t rssi; };
static seen_t s_seen[1024];

// ---------------------------------------------------------------- LED
static void led(uint8_t r, uint8_t g, uint8_t b) {
#if NODE_LED_PIN >= 0
  rgbLedWrite(NODE_LED_PIN, r, g, b);
#endif
}
static void led_idle_state() {
  uint32_t now = millis();
  if (now < s_identify_until) { bool on = (now / 150) & 1; led(on ? 60 : 0, on ? 60 : 0, on ? 60 : 0); return; }
  if (!s_hub_known) { led(((now / 700) & 1) ? 25 : 0, 0, 0); return; }
  if (s_run) return;              // sweeping flickers green per channel
  led(0, 0, 8);
}

// ---------------------------------------------------------------- ESP-NOW
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
static void on_sent(const wifi_tx_info_t *info, esp_now_send_status_t st) {
#else
static void on_sent(const uint8_t *mac, esp_now_send_status_t st) {
#endif
  s_send_result = (st == ESP_NOW_SEND_SUCCESS) ? 1 : -1;
}

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (!wh_ok(data, len, WH_CFG, sizeof(wh_cfg_t))) return;
  wh_cfg_t c;
  memcpy(&c, data, sizeof(c));
  if (!s_hub_known || memcmp(s_hub, info->src_addr, 6) != 0) {
    memcpy(s_hub, info->src_addr, 6);
    if (!esp_now_is_peer_exist(s_hub)) {
      esp_now_peer_info_t p = {};
      memcpy(p.peer_addr, s_hub, 6);
      p.channel = 0;                // whatever channel we're on when sending (always HUB_CHANNEL)
      p.ifidx = WIFI_IF_STA;
      esp_now_add_peer(&p);
    }
    s_hub_known = true;
  }
  s_slot = c.slot;
  s_run = c.run;
  s_plan = c.plan;
  if (c.identify) s_identify_until = millis() + c.identify * 1000UL;
  s_last_cfg_ms = millis();
  s_cfg_seen = true;
}

static void to_hub_channel() { esp_wifi_set_channel(HUB_CHANNEL, WIFI_SECOND_CHAN_NONE); }

/// Sends one packet and waits for its MAC-level ACK. True when the hub got it.
static bool send_wait(const uint8_t *mac, const void *buf, size_t len) {
  s_send_result = 0;
  if (esp_now_send(mac, (const uint8_t *)buf, len) != ESP_OK) return false;
  uint32_t t0 = millis();
  while (s_send_result == 0 && millis() - t0 < 40) delay(1);
  return s_send_result == 1;
}

static void push_cur() {
  if (!s_cur.n) return;
  if (s_q_len == QUEUE_PKTS) {     // full: drop the oldest
    s_dropped += s_queue[s_q_head].n;
    s_q_head = (s_q_head + 1) % QUEUE_PKTS;
    s_q_len--;
  }
  s_cur.seq = s_seq++;
  s_queue[(s_q_head + s_q_len) % QUEUE_PKTS] = s_cur;
  s_q_len++;
  memset(&s_cur, 0, sizeof(s_cur));
  wh_hdr(s_cur.h, WH_APS);
}

/// Hop to the hub's channel, deliver queued APs, report status, pick up the config.
static void flush(bool sweep_done) {
  to_hub_channel();
  push_cur();
  if (s_hub_known) {
    while (s_q_len) {
      wh_aps_t &p = s_queue[s_q_head];
      if (!send_wait(s_hub, &p, sizeof(wh_hdr_t) + 3 + p.n * sizeof(wh_ap_t))) break;   // try again next flush
      s_sent_total += p.n;
      s_q_head = (s_q_head + 1) % QUEUE_PKTS;
      s_q_len--;
    }
  }
  wh_status_t st = {};
  wh_hdr(st.h, s_hub_known ? WH_STATUS : WH_HELLO);
  st.running = s_run;
  st.sweep_done = sweep_done;
  st.plan = s_plan;
  st.sweeps = s_sweeps;
  st.aps_last = s_aps_last;
  st.a5_last = s_a5_last;
  st.sent_total = s_sent_total;
  st.dropped = s_dropped;
  st.up_s = millis() / 1000;
  float t = temperatureRead();
  st.temp_c = isnan(t) ? -128 : (int8_t)constrain((int)t, -127, 127);
  st.fw_major = FW_MAJOR; st.fw_minor = FW_MINOR;
  static const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  s_cfg_seen = false;
  send_wait(s_hub_known ? s_hub : BCAST, &st, sizeof(st));
  uint32_t t0 = millis();
  while (!s_cfg_seen && millis() - t0 < 30) delay(1);      // the hub answers every status with a config
  s_last_flush = millis();
}

// ---------------------------------------------------------------- scanning
static uint8_t map_auth(wifi_auth_mode_t m) {
  switch (m) {
    case WIFI_AUTH_OPEN: return WH_AUTH_OPEN;
    case WIFI_AUTH_WEP: return WH_AUTH_WEP;
    case WIFI_AUTH_WPA_PSK: return WH_AUTH_WPA;
    case WIFI_AUTH_WPA2_PSK: case WIFI_AUTH_WPA_WPA2_PSK: case WIFI_AUTH_WPA2_ENTERPRISE: return WH_AUTH_WPA2;
    case WIFI_AUTH_WPA3_PSK: return WH_AUTH_WPA3;
    case WIFI_AUTH_WPA2_WPA3_PSK: return WH_AUTH_WPA2_WPA3;
    default: return WH_AUTH_UNKNOWN;
  }
}

/// True when this AP should go to the hub now (new, not reported lately, or notably stronger).
static bool dedup_take(const uint8_t *bssid, int8_t rssi) {
  uint64_t key = 0;
  for (int i = 0; i < 6; i++) key = (key << 8) | bssid[i];
  uint32_t h = (uint32_t)(key ^ (key >> 21) ^ (key >> 37)) * 2654435761u;
  seen_t &e = s_seen[h >> 22];                     // 10 bits -> 1024 slots
  uint32_t now = millis();
  if (e.key == key && now - e.ms < DEDUP_MS && rssi < e.rssi + DEDUP_RSSI_GAIN) return false;
  if (e.key != key || now - e.ms >= DEDUP_MS || rssi > e.rssi) e.rssi = rssi;
  e.key = key;
  e.ms = now;
  return true;
}

/// Scans one channel; returns how many APs it heard (5 GHz ones counted in *a5).
static int scan_channel(uint8_t ch, uint16_t *a5) {
  bool dfs = wh_is_dfs(ch);
  int n = WiFi.scanNetworks(false, true, dfs, dfs ? 120 : (ch > 14 ? 70 : 80), ch);
  if (n <= 0) { WiFi.scanDelete(); return 0; }
  for (int i = 0; i < n; i++) {
    wifi_ap_record_t *r = (wifi_ap_record_t *)WiFi.getScanInfoByIndex(i);
    if (!r) continue;
    if (r->primary > 14) (*a5)++;
    if (!dedup_take(r->bssid, r->rssi)) continue;
    wh_ap_t &a = s_cur.ap[s_cur.n++];
    memcpy(a.bssid, r->bssid, 6);
    a.rssi = r->rssi;
    a.ch = r->primary;
    a.auth = map_auth(r->authmode);
    size_t sl = strnlen((const char *)r->ssid, 32);
    a.ssid_len = (uint8_t)sl;
    memset(a.ssid, 0, sizeof(a.ssid));
    memcpy(a.ssid, r->ssid, sl);
    if (s_cur.n == WH_APS_PER_PKT) push_cur();
  }
  WiFi.scanDelete();
  return n;
}

static void sweep() {
  uint64_t plan = s_plan;
  uint16_t aps = 0, a5 = 0;
  for (int b = 0; b < (int)WH_N_BITS; b++) {
    if (!(plan & (1ULL << b))) continue;
    if (!s_run || s_plan != plan) return;           // hub changed its mind: start over with the new plan
    uint8_t ch = wh_bit_ch(b);
    if (millis() >= s_identify_until) led(0, 30, 0);
    aps += scan_channel(ch, &a5);
    led_idle_state();
    if (millis() >= s_identify_until) led(0, 0, 0);
    if (millis() - s_last_flush >= FLUSH_MS || s_q_len >= 3) flush(false);
  }
  s_sweeps++;
  s_aps_last = aps;
  s_a5_last = a5;
  flush(true);
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  led(0, 0, 0);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_ps(WIFI_PS_NONE);
  WiFi.setScanActiveMinTime(30);                     // default is 100 ms, longer than our per-channel max
#if CONFIG_SOC_WIFI_SUPPORT_5G || SOC_WIFI_SUPPORT_5G
  WiFi.setBandMode(WIFI_BAND_MODE_AUTO);            // 2.4 + 5 GHz
#endif
  to_hub_channel();
  if (esp_now_init() != ESP_OK) { Serial.println("ESP-NOW init failed"); delay(2000); ESP.restart(); }
  esp_now_register_send_cb(on_sent);
  esp_now_register_recv_cb(on_recv);
  esp_now_peer_info_t p = {};
  memset(p.peer_addr, 0xFF, 6);
  p.channel = 0;
  p.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&p);
  memset(&s_cur, 0, sizeof(s_cur));
  wh_hdr(s_cur.h, WH_APS);
  Serial.printf("C5 node %d.%d  MAC %s\n", FW_MAJOR, FW_MINOR, WiFi.macAddress().c_str());
}

void loop() {
  if (s_hub_known && millis() - s_last_cfg_ms > HUB_LOST_MS) {   // hub gone: stop and go looking
    s_hub_known = false;
    s_run = false;
  }
  if (s_run && s_plan) {
    sweep();
  } else {
    if (millis() - s_last_flush >= 1000) flush(false);
    led_idle_state();
    delay(20);
  }
}
