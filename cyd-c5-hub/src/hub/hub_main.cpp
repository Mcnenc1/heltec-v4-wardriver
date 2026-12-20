// CYD C5 Hub - controller firmware for the Cheap Yellow Display (ESP32-2432S028).
//
//  * Runs up to 3 ESP32-C5 scan nodes over ESP-NOW (they sweep, it decides who scans what).
//  * Shows a live dashboard, per-node control and a list of the latest networks on the touchscreen.
//  * Poses as ONE WardriveESP board to the Wardrive Go app over Bluetooth LE (protocol v1.6, see PROTOCOL.md in
//    Mcnenc1/heltec-v4-wardriver), so the phone gets every node's finds and tags them with its own GPS.
// SPDX-License-Identifier: MIT
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <Preferences.h>
#include <esp_mac.h>
#include <NimBLEDevice.h>
#include "lgfx_cyd.h"
#include "wh_proto.h"
#include "wizard_boot.h"

#define HUB_FW        "1.6.0"     // protocol level we speak to the app (no OTA, no BT/capture modes)
#define HUB_VERSION   "1.0.0"
#define MAX_NODES     3
#define NODE_OFFLINE_MS 6000

#ifndef CYD_ROTATION
#define CYD_ROTATION 1            // landscape
#endif

// ======================================================================= shared state
static SemaphoreHandle_t g_mx;
#define LOCK()   xSemaphoreTake(g_mx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(g_mx)

static Preferences prefs;
static volatile bool g_run = false;                  // scanning on/off for the whole cluster
static uint64_t g_filter = ~0ULL;                    // channels the app allowed (-ch / ch)
static const uint64_t SUPPORTED = (wh_mask_range(1, 13) | wh_mask_range(36, 165));

struct Node {
  bool     used = false;
  uint8_t  mac[6] = {0};
  uint32_t last_ms = 0;
  bool     heard = false;
  wh_status_t st = {};
  uint8_t  preset = 0;
  bool     enabled = true;
  uint8_t  identify = 0;       // seconds, sent once with the next config
  uint32_t aps_rx = 0;         // AP records received from it
};
static Node g_nodes[MAX_NODES];

// stats
static uint64_t g_seen[4096];                        // open-addressing set of BSSIDs (key | 1<<63)
static uint32_t g_unique = 0, g_u24 = 0, g_u5 = 0, g_uopen = 0, g_records = 0;
static bool     g_seen_full = false;
static uint32_t g_rate_hist[7] = {0};                // unique count sampled every 10 s
static uint32_t g_rate_last = 0;
static uint32_t g_total_sweeps = 0;

struct Recent { char ssid[33]; int8_t rssi; uint8_t ch; uint8_t auth; uint8_t node; bool fresh; };
static Recent   g_recent[16];
static int      g_recent_head = 0, g_recent_n = 0;
static uint32_t g_recent_ver = 0;

// app link
static NimBLEServer *g_srv;
static NimBLECharacteristic *g_tx;
static volatile bool     g_app_conn = false, g_app_sub = false;
static volatile uint16_t g_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static volatile uint16_t g_mtu = 23;
static volatile uint32_t g_reply_id = 0;
static uint32_t g_txdrop = 0;          // lines/frames the phone link couldn't take
static uint32_t g_conns = 0;
static char g_ble_name[20];
static uint8_t g_addr_tail[2];
static char g_nick[20] = "";
static QueueHandle_t g_line_q;                       // lines to the app
static QueueHandle_t g_cmd_q;                        // raw writes from the app
static QueueHandle_t g_now_q;                        // ESP-NOW packets

struct NowPkt { uint8_t mac[6]; uint8_t len; uint8_t data[250]; };
struct CmdPkt { uint16_t len; uint8_t data[256]; };
struct LinePkt { char s[232]; };

// ======================================================================= helpers
static uint64_t node_plan(const Node &n) { return wh_preset_mask(n.preset) & g_filter & SUPPORTED; }
static bool node_online(const Node &n) { return n.heard && millis() - n.last_ms < NODE_OFFLINE_MS; }
static int c_to_f(int c) { return c * 9 / 5 + 32; }
/// Hottest chip among the online nodes, degrees C (-128 = none known). The CYD's own ESP32 has no usable sensor.
static int8_t hottest_temp() {
  int8_t t = -128;
  for (auto &n : g_nodes) if (n.used && node_online(n) && n.st.temp_c != -128 && n.st.temp_c > t) t = n.st.temp_c;
  return t;
}

static void save_node(int i) {
  char k[8];
  snprintf(k, sizeof(k), "mac%d", i); prefs.putBytes(k, g_nodes[i].mac, 6);
  snprintf(k, sizeof(k), "use%d", i); prefs.putBool(k, g_nodes[i].used);
  snprintf(k, sizeof(k), "pre%d", i); prefs.putUChar(k, g_nodes[i].preset);
  snprintf(k, sizeof(k), "en%d", i);  prefs.putBool(k, g_nodes[i].enabled);
}
static void load_nodes() {
  for (int i = 0; i < MAX_NODES; i++) {
    char k[8];
    Node &n = g_nodes[i];
    snprintf(k, sizeof(k), "use%d", i); n.used = prefs.getBool(k, false);
    snprintf(k, sizeof(k), "mac%d", i); prefs.getBytes(k, n.mac, 6);
    snprintf(k, sizeof(k), "pre%d", i); n.preset = prefs.getUChar(k, i < 3 ? i : 0);   // 2.4 / 5G low / 5G high
    snprintf(k, sizeof(k), "en%d", i);  n.enabled = prefs.getBool(k, true);
    if (n.preset >= WH_N_PRESETS) n.preset = 0;
  }
}

static int find_slot(const uint8_t *mac, bool assign) {
  for (int i = 0; i < MAX_NODES; i++) if (g_nodes[i].used && !memcmp(g_nodes[i].mac, mac, 6)) return i;
  if (!assign) return -1;
  int pick = -1;
  for (int i = 0; i < MAX_NODES; i++) if (!g_nodes[i].used) { pick = i; break; }
  if (pick < 0) {   // all taken: reuse the slot that has been silent longest (5 min+)
    uint32_t oldest = 0;
    for (int i = 0; i < MAX_NODES; i++) {
      uint32_t age = g_nodes[i].heard ? millis() - g_nodes[i].last_ms : 0xFFFFFFFF;
      if (age > 300000 && age >= oldest) { oldest = age; pick = i; }
    }
    if (pick < 0) return -1;
  }
  Node &n = g_nodes[pick];
  n.used = true;
  memcpy(n.mac, mac, 6);
  n.heard = false;
  n.aps_rx = 0;
  save_node(pick);
  return pick;
}

static bool seen_insert(const uint8_t *b) {
  uint64_t key = 0;
  for (int i = 0; i < 6; i++) key = (key << 8) | b[i];
  key |= (1ULL << 63);
  uint32_t h = (uint32_t)((key ^ (key >> 29)) * 0x9E3779B97F4A7C15ULL >> 52);   // 12 bits
  for (int probe = 0; probe < 64; probe++) {
    uint32_t idx = (h + probe) & 4095;
    if (g_seen[idx] == key) return false;
    if (g_seen[idx] == 0) {
      if (g_unique > 3500) { g_seen_full = true; return false; }   // keep the table usable
      g_seen[idx] = key;
      return true;
    }
  }
  g_seen_full = true;
  return false;
}

static void fmt_chans(char *out, size_t cap, uint64_t mask) {
  size_t len = strlen(out);
  bool first = true;
  for (int b = 0; b < (int)WH_N_BITS && len + 5 < cap; b++) {
    if (!(mask & (1ULL << b))) continue;
    len += snprintf(out + len, cap - len, "%s%u", first ? "" : ",", wh_bit_ch(b));
    first = false;
  }
}

static uint64_t parse_chans(const char *s) {
  uint64_t m = 0;
  while (*s) {
    while (*s == ' ' || *s == ',') s++;
    if (!isdigit((unsigned char)*s)) break;
    int ch = atoi(s);
    int b = wh_ch_bit((uint8_t)ch);
    if (b >= 0) m |= (1ULL << b);
    while (isdigit((unsigned char)*s)) s++;
  }
  return m;
}

static uint64_t cluster_plan() {
  uint64_t m = 0;
  for (auto &n : g_nodes) if (n.used && n.enabled) m |= node_plan(n);
  return m;
}

// ======================================================================= app output (BLE frames)
enum { FR_CMD = 1, FR_ACK = 2, FR_DATA = 3 };
static const char *SVC_UUID  = "47686F73-7445-5350-4272-696467655376";
static const char *RX_UUID   = "0147686F-7374-4553-5042-726964675852";
static const char *TX_UUID   = "0247686F-7374-4553-5042-726964675854";
static const char *CTRL_UUID = "0347686F-7374-4553-5042-72694C525443";
static const char *OTA_UUID  = "0447686F-7374-4553-5042-72694F544144";

static bool notify_frame(uint8_t type, const uint8_t *payload, size_t len, uint32_t wait_ms) {
  uint8_t f[256];
  if (len > sizeof(f) - 12) len = sizeof(f) - 12;
  memset(f, 0, 12);
  f[0] = 0x47; f[1] = 0x42; f[2] = 0x01; f[3] = type;
  uint32_t id = g_reply_id;
  f[6] = id; f[7] = id >> 8; f[8] = id >> 16; f[9] = id >> 24;
  f[10] = len & 0xFF; f[11] = len >> 8;
  if (len) memcpy(f + 12, payload, len);
  uint32_t t0 = millis();
  do {
    if (!g_app_sub || g_conn_handle == BLE_HS_CONN_HANDLE_NONE) return false;
    if (g_tx->notify(f, 12 + len, g_conn_handle)) return true;
    delay(5);
  } while (millis() - t0 < wait_ms);
  return false;
}

/// Queues one protocol line for the phone. Never blocks; counts a drop when the queue is full.
static void app_line(const char *fmt, ...) {
  if (!g_app_sub) return;
  LinePkt p;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p.s, sizeof(p.s), fmt, ap);
  va_end(ap);
  if (xQueueSend(g_line_q, &p, 0) != pdTRUE) g_txdrop++;
}

static void ble_tx_task(void *) {
  LinePkt p;
  for (;;) {
    if (xQueueReceive(g_line_q, &p, portMAX_DELAY) != pdTRUE) continue;
    size_t n = strlen(p.s);
    p.s[n++] = '\n';
    size_t step = (g_mtu > 23 ? g_mtu : 23) - 3 - 12;
    for (size_t off = 0; off < n; off += step) {
      size_t chunk = n - off < step ? n - off : step;
      if (!notify_frame(FR_DATA, (const uint8_t *)p.s + off, chunk, 1500)) { g_txdrop++; break; }
    }
  }
}

static void send_caps() {
  char b[232];
  snprintf(b, sizeof(b), "WD:CAPS fw=%s chip=esp32c5 bands=2g,5g ota=0 bt=0 gps=0 cap=0 usb=0 disp=320x240 link=ble chans=", HUB_FW);
  fmt_chans(b, sizeof(b), SUPPORTED);
  app_line("%s", b);
}
static void send_plan() {
  char b[232] = "WD:PLAN chans=";
  fmt_chans(b, sizeof(b), cluster_plan());
  app_line("%s", b);
}
static void send_begin() {
  app_line("WD:MODE mode=wifi");
  app_line("WD:BEGIN type=wifi interval=0 channel=auto");
  send_plan();
}
static void send_header() {
  send_caps();
  app_line("WD:BOOT fw=%s slot=ota_0 image=confirmed reset=power_on boots=1 prev_fw=%s prev_stage=ready rolled_back=none", HUB_FW, HUB_FW);
  app_line("WD:LINK conns=%lu mtu=%u prev_disc=none", (unsigned long)g_conns, (unsigned)g_mtu);
}
static void send_status_line() {
  uint32_t aps = 0;
  for (auto &n : g_nodes) if (n.used && node_online(n)) aps += n.st.aps_last;
  app_line("WD:STATUS aps=%lu scans=%lu", (unsigned long)aps, (unsigned long)g_total_sweeps);
}

static void set_run(bool on) {
  if (g_run == on) return;
  g_run = on;
  if (on) send_begin();
  else app_line("WD:END reason=stop");
}

// ======================================================================= commands from the app
static void exec_command(char *cmd) {
  while (*cmd == ' ') cmd++;
  size_t l = strlen(cmd);
  while (l && (cmd[l - 1] == ' ' || cmd[l - 1] == '\r' || cmd[l - 1] == '\n')) cmd[--l] = 0;
  if (!*cmd) return;
  Serial.printf("app cmd: %s\n", cmd);
  char word[24] = {0};
  sscanf(cmd, "%23s", word);
  const char *rest = cmd + strlen(word);
  while (*rest == ' ') rest++;

  if (!strcmp(word, "wdstream")) {
    if (!strncmp(rest, "stop", 4)) { set_run(false); return; }
    if (!strncmp(rest, "start", 5)) {
      const char *c = strstr(rest, "-ch ");
      if (c) {
        uint64_t m = parse_chans(c + 4) & SUPPORTED;
        if (!m) { app_line("WD:ERR reason=no_supported_channels"); return; }
        LOCK(); g_filter = m; UNLOCK();
      }
      if (g_run) send_begin(); else set_run(true);
      return;
    }
  }
  if (!strcmp(word, "stop")) { set_run(false); return; }
  if (!strcmp(word, "start")) { if (g_run) send_begin(); else set_run(true); return; }
  if (!strcmp(word, "caps")) { send_caps(); return; }
  if (!strcmp(word, "ch")) {
    if (!strcmp(rest, "all")) { LOCK(); g_filter = ~0ULL; UNLOCK(); }
    else if (*rest) {
      uint64_t m = parse_chans(rest) & SUPPORTED;
      if (!m) { app_line("WD:ERR reason=no_supported_channels"); return; }
      LOCK(); g_filter = m; UNLOCK();
    }
    send_plan();
    return;
  }
  if (!strcmp(word, "status")) {
    send_status_line();
    LOCK();
    for (int i = 0; i < MAX_NODES; i++) {
      Node &n = g_nodes[i];
      if (!n.used) continue;
      app_line("node %d %02X%02X %s plan=%s sweeps=%lu last=%u rx=%lu temp=%dC", i + 1, n.mac[4], n.mac[5],
               node_online(n) ? (n.st.running ? "scanning" : "idle") : "offline", WH_PRESETS[n.preset].name,
               (unsigned long)n.st.sweeps, n.st.aps_last, (unsigned long)n.aps_rx, n.st.temp_c);
    }
    UNLOCK();
    app_line("unique=%lu records=%lu mtu=%u txdrop=%lu", (unsigned long)g_unique, (unsigned long)g_records,
             (unsigned)g_mtu, (unsigned long)g_txdrop);
    return;
  }
  if (!strcmp(word, "info")) {
    app_line("CYD C5 Hub %s (WardriveESP protocol %s) chip=esp32 mac=%s up=%lus heap=%u", HUB_VERSION, HUB_FW,
             WiFi.macAddress().c_str(), (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap());
    return;
  }
  if (!strcmp(word, "link")) {
    app_line("link ble mtu=%u conns=%lu holder=%s", (unsigned)g_mtu, (unsigned long)g_conns, g_nick[0] ? g_nick : "-");
    return;
  }
  if (!strcmp(word, "iam")) {   // "iam a|i <nickname>"
    const char *nick = rest;
    if (*nick && nick[1] == ' ') nick += 2;
    strlcpy(g_nick, nick, sizeof(g_nick));
    return;
  }
  if (!strcmp(word, "bye") || !strcmp(word, "drop")) {
    if (g_conn_handle != BLE_HS_CONN_HANDLE_NONE) g_srv->disconnect(g_conn_handle);
    return;
  }
  if (!strcmp(word, "reboot")) { app_line("WD:END reason=stop"); delay(300); ESP.restart(); }
  if (!strcmp(word, "ota")) { app_line("WD:OTA error=unsupported"); return; }
  if (!strcmp(word, "bt") || !strcmp(word, "cap") || !strcmp(word, "csi")) { app_line("WD:ERR reason=unsupported"); return; }
  if (!strcmp(word, "help")) {
    app_line("commands: wdstream start [-wifi] [-ch 1,6,36], wdstream stop, start, stop, ch [list|all], caps, status, info, link, bye, reboot");
    return;
  }
  app_line("unknown command '%s'", word);
  app_line("commands: wdstream start [-wifi] [-ch 1,6,36], wdstream stop, start, stop, ch [list|all], caps, status, info, link, bye, reboot");
}

static void cmd_task(void *) {
  CmdPkt c;
  for (;;) {
    if (xQueueReceive(g_cmd_q, &c, portMAX_DELAY) != pdTRUE) continue;
    const uint8_t *text = c.data;
    size_t tl = c.len;
    if (c.len >= 12 && c.data[0] == 0x47 && c.data[1] == 0x42) {
      size_t pl = c.data[10] | (c.data[11] << 8);
      if (12 + pl <= c.len) {
        g_reply_id = (uint32_t)c.data[6] | ((uint32_t)c.data[7] << 8) | ((uint32_t)c.data[8] << 16) | ((uint32_t)c.data[9] << 24);
        if (c.data[3] == FR_CMD) { text = c.data + 12; tl = pl; notify_frame(FR_ACK, nullptr, 0, 200); }
      }
    }
    char buf[257];
    memcpy(buf, text, tl);
    buf[tl] = 0;
    exec_command(buf);
  }
}

// ---- NimBLE callbacks
class SrvCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *s, NimBLEConnInfo &ci) override {
    g_conn_handle = ci.getConnHandle();
    g_app_conn = true;
    g_conns++;
    g_mtu = 23;
    s->updateConnParams(ci.getConnHandle(), 24, 40, 0, 500);   // 30-50 ms, 5 s timeout, as WardriveESP asks
  }
  void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int reason) override {
    g_app_conn = false;
    g_app_sub = false;
    g_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    g_nick[0] = 0;
    LOCK(); g_filter = ~0ULL; UNLOCK();          // channel list resets on disconnect (protocol)
    xQueueReset(g_line_q);
    Serial.printf("app disconnected (%d)\n", reason);
  }
  void onMTUChange(uint16_t mtu, NimBLEConnInfo &) override { g_mtu = mtu; }
};

class TxCB : public NimBLECharacteristicCallbacks {
  void onSubscribe(NimBLECharacteristic *, NimBLEConnInfo &ci, uint16_t sub) override {
    g_conn_handle = ci.getConnHandle();
    bool on = sub & 1;
    g_app_sub = on;
    if (on) {                       // a phone linked: header, then scanning starts (as WardriveESP does)
      send_header();
      if (g_run) send_begin(); else set_run(true);
    }
  }
};

class CmdCB : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override {
    NimBLEAttValue v = c->getValue();
    CmdPkt p;
    p.len = v.size() > sizeof(p.data) ? sizeof(p.data) : v.size();
    memcpy(p.data, v.data(), p.len);
    xQueueSend(g_cmd_q, &p, 0);
  }
};
class OtaCB : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *, NimBLEConnInfo &) override {}   // no OTA on the hub (ota=0 in WD:CAPS)
};

static SrvCB s_srv_cb;
static TxCB s_tx_cb;
static CmdCB s_cmd_cb;
static OtaCB s_ota_cb;

// Status beacon (PROTOCOL.md 1.6.5): the scan response carries the name and 9 status bytes, so any phone nearby sees
// the board's temperature (the hottest C5), whether it's scanning, and its last sweep. Refreshed every 5 s.
static void beacon_update() {
  if (g_app_conn) return;                        // linked: not advertising; the app gets temp= in WD:HEALTH instead
  uint32_t aps = 0;
  LOCK();
  for (auto &n : g_nodes) if (n.used && node_online(n)) aps += n.st.aps_last;
  int8_t t = hottest_temp();
  UNLOCK();
  if (aps > 0xFFFF) aps = 0xFFFF;
  std::vector<uint8_t> m = {0xFF, 0xFF, 'W', (uint8_t)(g_run ? 0x02 : 0x00), (uint8_t)t, (uint8_t)(aps & 0xFF),
                            (uint8_t)(aps >> 8), 0x16, 0x00, g_addr_tail[0], g_addr_tail[1]};   // fw 1.6.0
  NimBLEAdvertisementData sr;
  sr.setName(g_ble_name);
  sr.setManufacturerData(m);
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  adv->setScanResponseData(sr);
  if (adv->isAdvertising()) adv->refreshAdvertisingData();
}

static void ble_init() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(g_ble_name, sizeof(g_ble_name), "WardriveESP-%02X%02X", mac[4], mac[5]);
  g_addr_tail[0] = mac[4]; g_addr_tail[1] = mac[5];
  NimBLEDevice::init(g_ble_name);
  NimBLEDevice::setMTU(247);
  NimBLEDevice::setPower(9);
  g_srv = NimBLEDevice::createServer();
  g_srv->setCallbacks(&s_srv_cb);
  g_srv->advertiseOnDisconnect(true);
  NimBLEService *svc = g_srv->createService(SVC_UUID);
  g_tx = svc->createCharacteristic(TX_UUID, NIMBLE_PROPERTY::NOTIFY);
  g_tx->setCallbacks(&s_tx_cb);
  NimBLECharacteristic *rx = svc->createCharacteristic(RX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  rx->setCallbacks(&s_cmd_cb);
  NimBLECharacteristic *ctrl = svc->createCharacteristic(CTRL_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  ctrl->setCallbacks(&s_cmd_cb);
  NimBLECharacteristic *ota = svc->createCharacteristic(OTA_UUID, NIMBLE_PROPERTY::WRITE_NR);
  ota->setCallbacks(&s_ota_cb);
  g_srv->start();

  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData ad, sr;
  ad.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  ad.setCompleteServices(NimBLEUUID(SVC_UUID));
  sr.setName(g_ble_name);
  adv->setAdvertisementData(ad);
  adv->setScanResponseData(sr);
  adv->start();
  beacon_update();
  Serial.printf("BLE advertising as %s\n", g_ble_name);
}

// ======================================================================= ESP-NOW (nodes)
static void now_recv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len < 4 || len > 250 || data[0] != WH_MAGIC0 || data[1] != WH_MAGIC1) return;
  NowPkt p;
  memcpy(p.mac, info->src_addr, 6);
  p.len = len;
  memcpy(p.data, data, len);
  xQueueSend(g_now_q, &p, 0);
}

static void send_cfg(int slot) {
  Node &n = g_nodes[slot];
  if (!esp_now_is_peer_exist(n.mac)) {
    esp_now_peer_info_t pi = {};
    memcpy(pi.peer_addr, n.mac, 6);
    pi.channel = 0;
    pi.ifidx = WIFI_IF_STA;
    esp_now_add_peer(&pi);
  }
  wh_cfg_t c = {};
  wh_hdr(c.h, WH_CFG);
  c.slot = slot;
  c.plan = node_plan(n);
  c.run = g_run && n.enabled && c.plan;
  c.identify = n.identify;
  n.identify = 0;
  esp_now_send(n.mac, (const uint8_t *)&c, sizeof(c));
}

static void handle_aps(int slot, const wh_aps_t &p) {
  for (int i = 0; i < p.n && i < WH_APS_PER_PKT; i++) {
    const wh_ap_t &a = p.ap[i];
    g_records++;
    g_nodes[slot].aps_rx++;
    if (seen_insert(a.bssid)) {
      g_unique++;
      if (a.ch > 14) g_u5++; else g_u24++;
      if (a.auth == WH_AUTH_OPEN) g_uopen++;
      Recent &r = g_recent[g_recent_head];
      g_recent_head = (g_recent_head + 1) % 16;
      if (g_recent_n < 16) g_recent_n++;
      memset(r.ssid, 0, sizeof(r.ssid));
      memcpy(r.ssid, a.ssid, a.ssid_len > 32 ? 32 : a.ssid_len);
      r.rssi = a.rssi; r.ch = a.ch; r.auth = a.auth; r.node = slot; r.fresh = true;
      g_recent_ver++;
    }
    if (g_app_sub) {
      char hex[65];
      int sl = a.ssid_len > 32 ? 32 : a.ssid_len;
      for (int k = 0; k < sl; k++) {
        static const char *H = "0123456789abcdef";
        hex[2 * k] = H[(uint8_t)a.ssid[k] >> 4];
        hex[2 * k + 1] = H[(uint8_t)a.ssid[k] & 15];
      }
      hex[2 * sl] = 0;
      app_line("WD:AP ts=%lu bssid=%02X:%02X:%02X:%02X:%02X:%02X ssid_hex=%s rssi=%d ch=%u auth=%s hidden=%u",
               (unsigned long)millis(), a.bssid[0], a.bssid[1], a.bssid[2], a.bssid[3], a.bssid[4], a.bssid[5], hex,
               a.rssi, a.ch, wh_auth_name(a.auth), sl == 0 ? 1 : 0);
    }
  }
}

static void now_task(void *) {
  NowPkt p;
  for (;;) {
    if (xQueueReceive(g_now_q, &p, portMAX_DELAY) != pdTRUE) continue;
    uint8_t type = p.data[3];
    LOCK();
    if ((type == WH_HELLO || type == WH_STATUS) && wh_ok(p.data, p.len, type, sizeof(wh_status_t))) {
      int s = find_slot(p.mac, true);
      if (s >= 0) {
        Node &n = g_nodes[s];
        memcpy(&n.st, p.data, sizeof(wh_status_t));
        n.last_ms = millis();
        n.heard = true;
        send_cfg(s);                                   // the node is listening right now
        if (n.st.sweep_done) { g_total_sweeps++; send_status_line(); }
      }
    } else if (type == WH_APS && wh_ok(p.data, p.len, WH_APS, 7)) {
      int s = find_slot(p.mac, true);
      if (s >= 0) {
        wh_aps_t a = {};
        memcpy(&a, p.data, p.len > sizeof(a) ? sizeof(a) : p.len);
        g_nodes[s].last_ms = millis();
        g_nodes[s].heard = true;
        handle_aps(s, a);
      }
    }
    UNLOCK();
  }
}

static void now_init() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(HUB_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);
  if (esp_now_init() != ESP_OK) Serial.println("ESP-NOW init failed");
  esp_now_register_recv_cb(now_recv);
  Serial.printf("ESP-NOW hub on channel %d, MAC %s\n", HUB_CHANNEL, WiFi.macAddress().c_str());
}

// ======================================================================= UI
static LGFX_CYD tft;
static int g_tab = 0;                       // 0 dash, 1 nodes, 2 list
static bool g_full_redraw = true;
static uint32_t g_last_ui = 0;

#define C_BG     0x0841
#define C_PANEL  0x18E3
#define C_LINE   0x31A6
#define C_TEXT   TFT_WHITE
#define C_DIM    0x8410
#define C_GREEN  0x07E8
#define C_RED    0xF0A2
#define C_AMBER  0xFD20
#define C_CYAN   0x2E7F
#define C_PURPLE 0x9A9F

static const int W = 320, H = 240, HDR = 26, TAB_Y = 206;

static void box(int x, int y, int w, int h, uint16_t fill, uint16_t edge = C_LINE) {
  tft.fillRoundRect(x, y, w, h, 6, fill);
  tft.drawRoundRect(x, y, w, h, 6, edge);
}
static void text(const char *s, int x, int y, const lgfx::IFont *f, uint16_t fg, textdatum_t d = top_left) {
  tft.setFont(f);
  tft.setTextColor(fg);
  tft.setTextDatum(d);
  tft.drawString(s, x, y);
}
/// Clears a rectangle and draws text in it (for values that change).
static void field(int x, int y, int w, int h, const char *s, const lgfx::IFont *f, uint16_t fg, uint16_t bg,
                  textdatum_t d = middle_left) {
  tft.fillRect(x, y, w, h, bg);
  int tx = (d == middle_center) ? x + w / 2 : (d == middle_right) ? x + w - 2 : x + 2;
  text(s, tx, y + h / 2, f, fg, d);
}

static void draw_header() {
  tft.fillRect(0, 0, W, HDR, C_PANEL);
  text("C5 HUB", 8, HDR / 2, &fonts::FreeSansBold9pt7b, C_CYAN, middle_left);
  bool run = g_run;
  tft.fillRoundRect(110, 4, 100, 18, 9, run ? 0x0320 : 0x4208);
  text(run ? "SCANNING" : "STOPPED", 160, 13, &fonts::Font2, run ? C_GREEN : C_DIM, middle_center);
  uint16_t ac = g_app_sub ? C_GREEN : (run ? C_AMBER : C_DIM);
  tft.fillCircle(232, 13, 5, ac);
  text(g_app_sub ? "APP LINKED" : "NO APP", 242, 13, &fonts::Font2, ac, middle_left);
}

static void draw_tabs() {
  static const char *T[] = {"DASH", "NODES", "LIST"};
  for (int i = 0; i < 3; i++) {
    int x = i * 107;
    bool on = i == g_tab;
    tft.fillRect(x, TAB_Y, 106, H - TAB_Y, on ? C_PANEL : C_BG);
    if (on) tft.fillRect(x, TAB_Y, 106, 3, C_CYAN);
    text(T[i], x + 53, TAB_Y + 18, &fonts::FreeSansBold9pt7b, on ? C_TEXT : C_DIM, middle_center);
  }
  tft.drawFastHLine(0, TAB_Y, W, C_LINE);
}

// ---- DASH
static void dash_static() {
  box(6, HDR + 6, 190, 92, C_PANEL);
  text("NETWORKS", 16, HDR + 12, &fonts::Font2, C_DIM);
  box(6, HDR + 104, 60, 46, C_PANEL);  box(71, HDR + 104, 60, 46, C_PANEL);  box(136, HDR + 104, 60, 46, C_PANEL);
  text("2.4G", 36, HDR + 110, &fonts::Font2, C_CYAN, top_center);
  text("5G", 101, HDR + 110, &fonts::Font2, C_PURPLE, top_center);
  text("OPEN", 166, HDR + 110, &fonts::Font2, C_GREEN, top_center);
  for (int i = 0; i < 3; i++) box(6 + i * 65, HDR + 156, 60, 20, C_PANEL);
}
static void dash_button() {
  bool run = g_run;
  box(204, HDR + 6, 110, 92, run ? 0x6000 : 0x0300, run ? C_RED : C_GREEN);
  text(run ? "STOP" : "START", 259, HDR + 52, &fonts::FreeSansBold12pt7b, C_TEXT, middle_center);
}
static void dash_update() {
  char b[32];
  LOCK();
  uint32_t u = g_unique, u24 = g_u24, u5 = g_u5, uo = g_uopen;
  uint32_t rate = g_unique - g_rate_hist[(g_rate_last + 1) % 7];
  int sweeping = 0, online = 0;
  bool on[3], sc[3]; uint16_t last[3]; bool used[3];
  for (int i = 0; i < 3; i++) {
    used[i] = g_nodes[i].used; on[i] = node_online(g_nodes[i]); sc[i] = on[i] && g_nodes[i].st.running;
    last[i] = g_nodes[i].st.aps_last; online += on[i]; sweeping += sc[i];
  }
  bool full = g_seen_full;
  UNLOCK();
  snprintf(b, sizeof(b), "%lu%s", (unsigned long)u, full ? "+" : "");
  field(12, HDR + 30, 180, 42, b, &fonts::FreeSansBold24pt7b, C_TEXT, C_PANEL);
  snprintf(b, sizeof(b), "+%lu /min   %d/3 nodes", (unsigned long)rate, online);
  field(12, HDR + 76, 180, 18, b, &fonts::Font2, C_DIM, C_PANEL);
  snprintf(b, sizeof(b), "%lu", (unsigned long)u24); field(10, HDR + 126, 52, 20, b, &fonts::FreeSansBold9pt7b, C_TEXT, C_PANEL, middle_center);
  snprintf(b, sizeof(b), "%lu", (unsigned long)u5);  field(75, HDR + 126, 52, 20, b, &fonts::FreeSansBold9pt7b, C_TEXT, C_PANEL, middle_center);
  snprintf(b, sizeof(b), "%lu", (unsigned long)uo);  field(140, HDR + 126, 52, 20, b, &fonts::FreeSansBold9pt7b, C_TEXT, C_PANEL, middle_center);
  for (int i = 0; i < 3; i++) {
    int x = 6 + i * 65;
    uint16_t c = !used[i] ? C_DIM : !on[i] ? C_RED : sc[i] ? C_GREEN : C_AMBER;
    tft.fillRect(x + 3, HDR + 159, 54, 14, C_PANEL);
    tft.fillCircle(x + 10, HDR + 166, 4, c);
    snprintf(b, sizeof(b), used[i] ? "N%d %u" : "N%d --", i + 1, last[i]);
    text(b, x + 18, HDR + 166, &fonts::Font2, C_TEXT, middle_left);
  }
  // right column: app + filter info
  tft.fillRect(204, HDR + 104, 112, 72, C_BG);
  text(g_app_sub ? "Wardrive Go" : "Phone not linked", 206, HDR + 108, &fonts::Font2, g_app_sub ? C_GREEN : C_AMBER);
  snprintf(b, sizeof(b), "%s", g_app_sub ? (g_nick[0] ? g_nick : "linked") : g_ble_name);
  text(b, 206, HDR + 126, &fonts::Font2, C_DIM);
  snprintf(b, sizeof(b), "sent %lu", (unsigned long)g_records);
  text(b, 206, HDR + 144, &fonts::Font2, C_DIM);
  LOCK(); int8_t hot = hottest_temp(); UNLOCK();
  if (hot != -128) {
    snprintf(b, sizeof(b), "hottest %dF", c_to_f(hot));
    text(b, 206, HDR + 160, &fonts::Font2, hot >= 80 ? C_RED : hot >= 65 ? C_AMBER : C_DIM);
  } else if (g_txdrop) { snprintf(b, sizeof(b), "drop %lu", (unsigned long)g_txdrop); text(b, 206, HDR + 160, &fonts::Font2, C_AMBER); }
}

// ---- NODES (3 cards)
static const int NODE_H = 58;
static void nodes_static() {
  for (int i = 0; i < 3; i++) box(4, HDR + 4 + i * (NODE_H + 2), W - 8, NODE_H, C_PANEL);
}
static void nodes_update() {
  char b[64];
  for (int i = 0; i < 3; i++) {
    int y = HDR + 4 + i * (NODE_H + 2);
    LOCK();
    Node n = g_nodes[i];
    uint64_t plan = node_plan(n);
    UNLOCK();
    bool on = node_online(n);
    tft.fillRect(8, y + 3, W - 16, NODE_H - 6, C_PANEL);
    uint16_t c = !n.used ? C_DIM : !on ? C_RED : n.st.running ? C_GREEN : C_AMBER;
    tft.fillCircle(18, y + 15, 5, c);
    snprintf(b, sizeof(b), "NODE %d", i + 1);
    text(b, 28, y + 15, &fonts::FreeSansBold9pt7b, C_TEXT, middle_left);
    if (!n.used) {
      text("waiting for a C5 to say hello...", 14, y + 40, &fonts::Font2, C_DIM, middle_left);
    } else {
      const char *state = !on ? "OFFLINE" : n.st.running ? "SCANNING" : (!n.enabled ? "DISABLED" : (plan ? "IDLE" : "NO CHANNELS"));
      snprintf(b, sizeof(b), "%02X%02X  %s", n.mac[4], n.mac[5], state);
      text(b, 104, y + 15, &fonts::Font2, c, middle_left);
      if (n.st.temp_c != -128 && on) snprintf(b, sizeof(b), "sw %lu  last %u (5G %u)  rx %lu  %dF", (unsigned long)n.st.sweeps,
                                              n.st.aps_last, n.st.a5_last, (unsigned long)n.aps_rx, c_to_f(n.st.temp_c));
      else snprintf(b, sizeof(b), "sw %lu  last %u (5G %u)  rx %lu", (unsigned long)n.st.sweeps, n.st.aps_last,
                    n.st.a5_last, (unsigned long)n.aps_rx);
      text(b, 14, y + 40, &fonts::Font2, C_DIM, middle_left);
    }
    // buttons: plan | on/off | ID
    box(196, y + 6, 70, 20, 0x2945, C_CYAN);
    text(WH_PRESETS[n.preset].name, 231, y + 16, &fonts::Font0, C_TEXT, middle_center);
    box(270, y + 6, 42, 20, n.enabled ? 0x0300 : 0x4208, n.enabled ? C_GREEN : C_DIM);
    text(n.enabled ? "ON" : "OFF", 291, y + 16, &fonts::Font2, C_TEXT, middle_center);
    box(270, y + 30, 42, 20, 0x2945, C_LINE);
    text("ID", 291, y + 40, &fonts::Font2, n.used ? C_TEXT : C_DIM, middle_center);
  }
}

// ---- LIST
static uint32_t g_list_drawn = 0xFFFFFFFF;
static void list_update() {
  if (g_list_drawn == g_recent_ver) return;
  LOCK();
  Recent r[16];
  int cnt = g_recent_n, head = g_recent_head;
  memcpy(r, g_recent, sizeof(r));
  g_list_drawn = g_recent_ver;
  UNLOCK();
  tft.fillRect(0, HDR, W, TAB_Y - HDR, C_BG);
  text("SSID", 6, HDR + 4, &fonts::Font2, C_DIM);
  text("CH", 206, HDR + 4, &fonts::Font2, C_DIM);
  text("dBm", 236, HDR + 4, &fonts::Font2, C_DIM);
  text("SEC", 274, HDR + 4, &fonts::Font2, C_DIM);
  const int rows = 9, rh = 18;
  for (int i = 0; i < rows && i < cnt; i++) {
    const Recent &e = r[(head - 1 - i + 32) % 16];
    int y = HDR + 22 + i * rh;
    if (i & 1) tft.fillRect(0, y, W, rh, C_PANEL);
    char ss[24];
    if (e.ssid[0]) { strlcpy(ss, e.ssid, sizeof(ss)); if (strlen(e.ssid) > 22) strcpy(ss + 20, ".."); }
    else strcpy(ss, "<hidden>");
    uint16_t sc = e.auth == WH_AUTH_OPEN ? C_GREEN : C_TEXT;
    text(ss, 6, y + rh / 2, &fonts::Font2, e.ssid[0] ? sc : C_DIM, middle_left);
    char b[12];
    snprintf(b, sizeof(b), "%u", e.ch);
    text(b, 206, y + rh / 2, &fonts::Font2, e.ch > 14 ? C_PURPLE : C_CYAN, middle_left);
    snprintf(b, sizeof(b), "%d", e.rssi);
    text(b, 236, y + rh / 2, &fonts::Font2, e.rssi > -60 ? C_GREEN : e.rssi > -75 ? C_AMBER : C_DIM, middle_left);
    const char *a = wh_auth_name(e.auth);
    text(!strcmp(a, "WPA2_WPA3") ? "WPA2/3" : a, 274, y + rh / 2, &fonts::Font2, e.auth == WH_AUTH_OPEN ? C_GREEN : C_DIM, middle_left);
  }
  if (!cnt) text("no networks yet - press START", W / 2, 110, &fonts::Font2, C_DIM, middle_center);
}

static void ui_draw(bool full) {
  static bool last_run = false, last_app = false;
  if (g_run != last_run || g_app_sub != last_app) { full = true; last_run = g_run; last_app = g_app_sub; }
  if (full) {
    tft.fillScreen(C_BG);
    draw_header();
    draw_tabs();
    g_list_drawn = 0xFFFFFFFF;
    if (g_tab == 0) { dash_static(); dash_button(); }
    if (g_tab == 1) nodes_static();
  }
  if (g_tab == 0) dash_update();
  else if (g_tab == 1) nodes_update();
  else list_update();
}

// ---- touch
static void touch_calibrate(bool force) {
  uint16_t cal[8];
  if (!force && prefs.getBytes("cal", cal, sizeof(cal)) == sizeof(cal)) { tft.setTouchCalibrate(cal); return; }
  tft.fillScreen(C_BG);
  text("Touch the arrow in each corner", W / 2, H / 2 - 10, &fonts::FreeSansBold9pt7b, C_TEXT, middle_center);
  text("(hold the screen at power-on to redo)", W / 2, H / 2 + 14, &fonts::Font2, C_DIM, middle_center);
  tft.calibrateTouch(cal, C_CYAN, C_BG, 15);
  prefs.putBytes("cal", cal, sizeof(cal));
  tft.setTouchCalibrate(cal);
}

static void on_tap(int x, int y) {
  if (y >= TAB_Y) { int t = x / 107; if (t > 2) t = 2; if (t != g_tab) { g_tab = t; g_full_redraw = true; } return; }
  if (g_tab == 0 && x >= 204 && x <= 314 && y >= HDR + 6 && y <= HDR + 98) {
    set_run(!g_run);
    LOCK(); for (int i = 0; i < MAX_NODES; i++) if (g_nodes[i].used && node_online(g_nodes[i])) send_cfg(i); UNLOCK();
    g_full_redraw = true;
    return;
  }
  if (g_tab == 1) {
    for (int i = 0; i < 3; i++) {
      int yy = HDR + 4 + i * (NODE_H + 2);
      if (y < yy || y > yy + NODE_H) continue;
      LOCK();
      Node &n = g_nodes[i];
      bool changed = false;
      if (x >= 196 && x <= 266 && y <= yy + 28) { n.preset = (n.preset + 1) % WH_N_PRESETS; changed = true; }
      else if (x >= 270 && y <= yy + 28) { n.enabled = !n.enabled; changed = true; }
      else if (x >= 270 && y > yy + 28 && n.used) { n.identify = 5; }
      if (changed) save_node(i);
      if (n.used && node_online(n)) send_cfg(i);
      UNLOCK();
      if (changed && g_app_sub && g_run) send_plan();
    }
  }
}

static void touch_poll() {
  static bool down = false;
  static uint32_t down_ms = 0;
  static int dx = 0, dy = 0;
  static bool long_done = false;
  int32_t x, y;
  bool t = tft.getTouch(&x, &y);
  if (t && !down) { down = true; down_ms = millis(); dx = x; dy = y; long_done = false; }
  if (t && down && !long_done && dy >= TAB_Y && millis() - down_ms > 2000) {   // hold tab bar: rotate 180 degrees
    long_done = true;
    uint8_t rot = (tft.getRotation() + 2) & 3;
    prefs.putUChar("rot2", rot);
    tft.setRotation(rot);                         // touch calibration follows the rotation by itself
    g_full_redraw = true;
  }
  if (t && down && !long_done && dy < HDR && millis() - down_ms > 2000) {   // hold title bar: flip colour inversion
    long_done = true;
    bool inv = !prefs.getBool("inv", CYD_INVERT);
    prefs.putBool("inv", inv);
    tft.invertDisplay(inv);
    g_full_redraw = true;
  }
  if (!t && down) {
    down = false;
    if (!long_done && millis() - down_ms < 1500) on_tap(dx, dy);
  }
}

// ======================================================================= setup / loop
// The CYD's RGB LED (active LOW): red = booting, blue = display up, green = radios up, then off.
static void status_led(bool r, bool g, bool b) {
  const int pins[3] = {4, 16, 17};
  const bool on[3] = {r, g, b};
  for (int i = 0; i < 3; i++) { pinMode(pins[i], OUTPUT); digitalWrite(pins[i], on[i] ? LOW : HIGH); }
}

void setup() {
  Serial.begin(115200);
  g_mx = xSemaphoreCreateMutex();
  g_line_q = xQueueCreate(80, sizeof(LinePkt));     // bursts: 3 nodes flushing at once
  g_cmd_q = xQueueCreate(6, sizeof(CmdPkt));
  g_now_q = xQueueCreate(24, sizeof(NowPkt));
  pinMode(CYD_PIN_BL, OUTPUT);
  digitalWrite(CYD_PIN_BL, HIGH);                    // backlight on before anything else
  status_led(1, 0, 0);                               // red: firmware is running
  Serial.println("\nCYD C5 Hub " HUB_VERSION " booting");
  prefs.begin("c5hub", false);
  load_nodes();

  Serial.println("display init...");
  bool ok = tft.init();
  digitalWrite(CYD_PIN_BL, HIGH);
  tft.setRotation(prefs.getUChar("rot2", CYD_ROTATION) & 3);   // 1 or 3 (flipped 180) - hold the tab bar 2 s to switch
  tft.invertDisplay(prefs.getBool("inv", CYD_INVERT));
  tft.fillScreen(C_BG);
  Serial.printf("display %s (%dx%d)\n", ok ? "ok" : "FAILED", tft.width(), tft.height());
  status_led(0, 0, 1);                               // blue: display is up
  int32_t tx, ty;
  bool held = false;
  for (int i = 0; i < 10; i++) { if (tft.getTouch(&tx, &ty)) held = true; delay(20); }
  if (!held) wizboot::play(tft);                     // the wizard's boot dance (tap to skip)
  touch_calibrate(held);

  now_init();
  ble_init();
  xTaskCreatePinnedToCore(now_task, "now", 4096, nullptr, 5, nullptr, 0);
  xTaskCreatePinnedToCore(ble_tx_task, "bletx", 4096, nullptr, 3, nullptr, 0);
  xTaskCreatePinnedToCore(cmd_task, "cmd", 4096, nullptr, 3, nullptr, 1);
  status_led(0, 1, 0);                               // green: radios up
  Serial.printf("ready, heap %u\n", (unsigned)ESP.getFreeHeap());
  ui_draw(true);
  delay(300);
  status_led(0, 0, 0);
}

void loop() {
  touch_poll();
  uint32_t now = millis();
  static uint32_t last_rate_ms = 0;
  if (now - last_rate_ms >= 10000) {           // unique count every 10 s -> "+N /min" on the dashboard
    last_rate_ms = now;
    LOCK(); g_rate_last = (g_rate_last + 1) % 7; g_rate_hist[g_rate_last] = g_unique; UNLOCK();
  }
  static uint32_t last_beacon = 0;
  if (now - last_beacon >= 5000) { last_beacon = now; beacon_update(); }
  static uint32_t last_health = 0;
  if (g_app_sub && now - last_health >= 15000) {
    last_health = now;
    char tb[16] = "";
    LOCK(); int8_t t = hottest_temp(); UNLOCK();
    if (t != -128) snprintf(tb, sizeof(tb), " temp=%d", t);       // the app shows this on the board's card
    app_line("WD:HEALTH up=%lu heap=%u heap_min=%u largest=%u mtu=%u last=wifi txdrop=%lu%s", (unsigned long)(now / 1000),
             (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
             (unsigned)g_mtu, (unsigned long)g_txdrop, tb);
  }
  // nodes that went quiet still get their config re-sent when they next speak; nothing to do here
  if (g_full_redraw || now - g_last_ui >= 500) {
    ui_draw(g_full_redraw);
    g_full_redraw = false;
    g_last_ui = now;
  }
  delay(10);
}
