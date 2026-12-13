// WardriveESP — drone Remote ID (ASTM F3411 / ASD-STAN prEN 4709-002, the format the FAA's Remote ID rule uses),
// receive only. A drone broadcasts its serial number, position, height, speed and its pilot's position in 25-byte
// messages: in Bluetooth advertisements (service data 0xFFFA) and in Wi-Fi beacons (vendor element FA:0B:BC type 0x0D).
// This decodes the ones the boards' normal scans already hear; it changes nothing about how they scan or log.
// Plain C, no ESP-IDF calls (tools/rid_test.c checks it on a PC).
// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RID_MAX       8        // drones remembered at once (the oldest heard is replaced)
#define RID_ACTIVE_MS 120000   // "in the air now": heard in the last 2 minutes

enum { RID_SRC_BT = 1, RID_SRC_WIFI = 2, RID_SRC_C5 = 4 };   // RID_SRC_C5: heard by the C5, passed over the wire

typedef struct {
    bool     used;
    uint8_t  mac[6];
    uint8_t  src;              // RID_SRC_* of the last message
    char     id[21];           // serial number or registration ("" = no Basic ID message yet)
    uint8_t  ua_type;          // 0 none, 2 helicopter/multirotor, 1 aeroplane, ... (F3411 table)
    bool     has_loc;
    int32_t  lat, lon;         // 1e-7 degrees
    int16_t  alt_m;            // geodetic altitude, m (-1000 = unknown)
    int16_t  height_m;         // above takeoff or ground, m (-1000 = unknown)
    uint16_t speed_dms;        // horizontal speed, 0.1 m/s
    int16_t  dir;              // track, degrees (-1 = unknown)
    bool     has_op;
    int32_t  op_lat, op_lon;   // pilot / takeoff position, 1e-7 degrees
    char     op_id[21];        // operator registration ("" = none sent)
    int8_t   rssi;
    uint32_t first_ms, last_ms;
} rid_drone_t;

/// One message (25 bytes) or a message pack (type 0xF, `len` bytes) from `mac`. Returns 0 if nothing decoded,
/// 1 if it updated a drone, 2 if it was a drone not heard before.
int rid_msg(const uint8_t mac[6], int rssi, uint8_t src, const uint8_t *msg, size_t len, uint32_t now_ms);
/// A Bluetooth advertisement's data (AD structures). Same return as rid_msg.
int rid_ble_adv(const uint8_t mac[6], int rssi, const uint8_t *ad, size_t len, uint32_t now_ms);
/// A Wi-Fi vendor element: `oui` its 3 OUI bytes, `type` the OUI type, `payload` what follows them.
int rid_wifi_ie(const uint8_t sa[6], int rssi, const uint8_t oui[3], uint8_t type, const uint8_t *payload,
                size_t len, uint32_t now_ms);

/// Drones heard in the last RID_ACTIVE_MS, and drones since boot.
size_t rid_active(uint32_t now_ms);
uint32_t rid_total(void);
/// The drone heard most recently. False when none yet.
bool rid_newest(rid_drone_t *out);

/// The C5 passes what it hears to the Heltec: each decoded 25-byte message is queued (a small ring; the oldest is
/// dropped when full), and rid_next_line() formats the next one as "WDRID v=1 mac=... rssi=.. src=.. m=<hex>*XX".
bool rid_next_line(char *buf, size_t size);
void rid_forward(bool on);
/// The Heltec's side: a WDRID line from the wire. Same return as rid_msg (0 for a bad line).
int rid_parse_line(const char *line, uint32_t now_ms);

/// Distance (m) and bearing (degrees, 0 = north) from one 1e-7-degree point to another.
void rid_range(int32_t lat1, int32_t lon1, int32_t lat2, int32_t lon2, uint32_t *dist_m, int *bearing);

void rid_reset(void);
