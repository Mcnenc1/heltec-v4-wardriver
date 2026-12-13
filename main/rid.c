// WardriveESP — drone Remote ID, receive only (see rid.h). Field layout from ASTM F3411-22a, as the open-source
// opendroneid-core-c encodes it.
// SPDX-License-Identifier: MIT

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rid.h"

#ifdef RID_HOST_TEST
#define RID_LOCK()
#define RID_UNLOCK()
#else
#include "freertos/FreeRTOS.h"
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
#define RID_LOCK()   portENTER_CRITICAL(&s_lock)
#define RID_UNLOCK() portEXIT_CRITICAL(&s_lock)
#endif

#define MSG_LEN 25
#define FWD_N   24

static rid_drone_t s_d[RID_MAX];
static uint32_t s_total;

typedef struct { uint8_t mac[6]; int8_t rssi; uint8_t src; uint8_t m[MSG_LEN]; } fwd_t;
static fwd_t s_fwd[FWD_N];
static size_t s_fwd_head, s_fwd_n;
static bool s_fwd_on;

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static int32_t le32(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24); }

static bool latlon_ok(int32_t lat, int32_t lon) {
    return (lat || lon) && lat >= -900000000 && lat <= 900000000 && lon >= -1800000000 && lon <= 1800000000;
}

static int16_t alt_of(uint16_t enc) {   // 0.5 m steps from -1000 m; 0 = unknown
    return enc ? (int16_t)(enc / 2 - 1000) : -1000;
}

static void copy_text(char *dst, const uint8_t *src, size_t n) {   // printable ASCII only, trailing padding dropped
    size_t k = 0;
    for (size_t i = 0; i < n && src[i]; i++) dst[k++] = (src[i] >= 0x21 && src[i] <= 0x7E) ? (char)src[i] : '_';
    dst[k] = '\0';
}

// A drone's slot: the one with this address, else a free one, else the one heard longest ago. Under the lock.
static rid_drone_t *slot_for(const uint8_t mac[6], uint32_t now, bool *fresh) {
    rid_drone_t *oldest = &s_d[0];
    for (int i = 0; i < RID_MAX; i++) {
        if (s_d[i].used && !memcmp(s_d[i].mac, mac, 6)) { *fresh = false; return &s_d[i]; }
        if (!s_d[i].used) { oldest = &s_d[i]; break; }
        if ((int32_t)(s_d[i].last_ms - oldest->last_ms) < 0) oldest = &s_d[i];
    }
    memset(oldest, 0, sizeof(*oldest));
    oldest->used = true;
    memcpy(oldest->mac, mac, 6);
    oldest->alt_m = oldest->height_m = -1000;
    oldest->dir = -1;
    oldest->first_ms = now;
    *fresh = true;
    return oldest;
}

// One 25-byte message into the drone's record. Under the lock. False for a type this doesn't use or a bad one.
static bool decode_one(rid_drone_t *d, const uint8_t *m) {
    uint8_t type = m[0] >> 4, ver = m[0] & 0x0F;
    if (ver > 2) return false;
    switch (type) {
    case 0: {   // Basic ID
        uint8_t id_type = m[1] >> 4;
        if (id_type == 0 || id_type > 4) return false;
        if (id_type == 1 || !d->id[0]) copy_text(d->id, m + 2, 20);   // a serial number outranks other IDs
        d->ua_type = m[1] & 0x0F;
        return true;
    }
    case 1: {   // Location / vector
        int32_t lat = le32(m + 5), lon = le32(m + 9);
        if (latlon_ok(lat, lon)) { d->lat = lat; d->lon = lon; d->has_loc = true; }
        d->alt_m = alt_of(le16(m + 15));
        d->height_m = alt_of(le16(m + 17));
        uint8_t sp = m[3];
        if (sp != 255) d->speed_dms = (m[1] & 1) ? (uint16_t)((sp * 75 + 6375) / 10) : (uint16_t)(sp * 5 / 2);
        int dir = m[2] + ((m[1] & 2) ? 180 : 0);
        d->dir = (int16_t)(dir < 360 ? dir : -1);
        return true;
    }
    case 2: case 3: return true;   // authentication, self-ID: the drone is there, nothing to keep
    case 4: {   // System: the pilot's (or takeoff) position
        int32_t lat = le32(m + 2), lon = le32(m + 6);
        if (latlon_ok(lat, lon)) { d->op_lat = lat; d->op_lon = lon; d->has_op = true; }
        return true;
    }
    case 5:     // Operator ID
        copy_text(d->op_id, m + 2, 20);
        return true;
    default: return false;
    }
}

static void fwd_push(const uint8_t mac[6], int rssi, uint8_t src, const uint8_t *m) {   // under the lock
    fwd_t *f = &s_fwd[(s_fwd_head + s_fwd_n) % FWD_N];
    if (s_fwd_n == FWD_N) s_fwd_head = (s_fwd_head + 1) % FWD_N; else s_fwd_n++;
    memcpy(f->mac, mac, 6);
    f->rssi = (int8_t)rssi;
    f->src = src;
    memcpy(f->m, m, MSG_LEN);
}

int rid_msg(const uint8_t mac[6], int rssi, uint8_t src, const uint8_t *msg, size_t len, uint32_t now) {
    if (!msg || len < MSG_LEN) return 0;
    const uint8_t *list = msg;
    size_t count = 1;
    if ((msg[0] >> 4) == 0xF) {   // message pack: size, count, then the messages
        if (len < 3 || msg[1] != MSG_LEN || msg[2] == 0 || msg[2] > 9 || len < 3 + (size_t)msg[2] * MSG_LEN) return 0;
        list = msg + 3;
        count = msg[2];
    }
    int ret = 0;
    RID_LOCK();
    rid_drone_t *d = NULL;
    bool fresh = false;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *m = list + i * MSG_LEN;
        uint8_t type = m[0] >> 4;
        if (type > 5 || (m[0] & 0x0F) > 2) continue;
        if (!d) d = slot_for(mac, now, &fresh);
        if (!decode_one(d, m)) continue;
        if (s_fwd_on && !(src & RID_SRC_C5)) fwd_push(mac, rssi, src, m);
        ret = 1;
    }
    if (d) {
        if (ret) {
            d->rssi = (int8_t)(rssi < -127 ? -127 : rssi > 0 ? 0 : rssi);
            d->src = src;
            d->last_ms = now;
            if (fresh) { s_total++; ret = 2; }
        } else if (fresh) {
            d->used = false;   // nothing usable: don't keep an empty drone
        }
    }
    RID_UNLOCK();
    return ret;
}

int rid_ble_adv(const uint8_t mac[6], int rssi, const uint8_t *ad, size_t len, uint32_t now) {
    int best = 0;
    for (size_t i = 0; ad && i + 1 < len;) {
        size_t l = ad[i];
        if (l == 0 || i + 1 + l > len) break;
        const uint8_t *f = ad + i + 1;   // f[0] the AD type, then l-1 bytes
        // service data, 16-bit UUID 0xFFFA (ASTM Remote ID), app code 0x0D, a counter, then the message(s)
        if (f[0] == 0x16 && l >= 5 + MSG_LEN && le16(f + 1) == 0xFFFA && f[3] == 0x0D) {
            int r = rid_msg(mac, rssi, RID_SRC_BT, f + 5, l - 5, now);
            if (r > best) best = r;
        }
        i += 1 + l;
    }
    return best;
}

int rid_wifi_ie(const uint8_t sa[6], int rssi, const uint8_t oui[3], uint8_t type, const uint8_t *payload,
                size_t len, uint32_t now) {
    if (!oui || !payload || oui[0] != 0xFA || oui[1] != 0x0B || oui[2] != 0xBC || type != 0x0D || len < 1 + MSG_LEN)
        return 0;
    return rid_msg(sa, rssi, RID_SRC_WIFI, payload + 1, len - 1, now);   // payload[0]: the message counter
}

size_t rid_active(uint32_t now) {
    size_t n = 0;
    RID_LOCK();
    for (int i = 0; i < RID_MAX; i++) if (s_d[i].used && now - s_d[i].last_ms < RID_ACTIVE_MS) n++;
    RID_UNLOCK();
    return n;
}

uint32_t rid_total(void) { return s_total; }

bool rid_newest(rid_drone_t *out) {
    bool any = false;
    RID_LOCK();
    for (int i = 0; i < RID_MAX; i++)
        if (s_d[i].used && (!any || (int32_t)(s_d[i].last_ms - out->last_ms) > 0)) { *out = s_d[i]; any = true; }
    RID_UNLOCK();
    return any;
}

void rid_forward(bool on) { s_fwd_on = on; }

bool rid_next_line(char *buf, size_t size) {
    fwd_t f;
    RID_LOCK();
    bool have = s_fwd_n > 0;
    if (have) { f = s_fwd[s_fwd_head]; s_fwd_head = (s_fwd_head + 1) % FWD_N; s_fwd_n--; }
    RID_UNLOCK();
    if (!have) return false;
    char body[160];
    int n = snprintf(body, sizeof(body), "WDRID v=1 mac=%02X%02X%02X%02X%02X%02X rssi=%d src=%u m=", f.mac[0], f.mac[1],
                     f.mac[2], f.mac[3], f.mac[4], f.mac[5], f.rssi, (unsigned)f.src);
    if (n <= 0 || (size_t)n + 2 * MSG_LEN >= sizeof(body)) return false;
    for (int i = 0; i < MSG_LEN; i++) n += snprintf(body + n, sizeof(body) - (size_t)n, "%02X", f.m[i]);
    uint8_t x = 0;
    for (int i = 0; i < n; i++) x ^= (uint8_t)body[i];
    return snprintf(buf, size, "\r\n%s*%02X\r\n", body, x) < (int)size;
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool hexbytes(const char *s, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int a = hexv(s[2 * i]), b = a < 0 ? -1 : hexv(s[2 * i + 1]);
        if (b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}

static const char *field(const char *s, const char *end, const char *key) {   // the value after " key="
    size_t kl = strlen(key);
    for (const char *p = s; p && p < end && (p = strstr(p, key)) != NULL && p < end; p += kl)
        if (p > s && p[-1] == ' ' && p[kl] == '=') return p + kl + 1;
    return NULL;
}

int rid_parse_line(const char *line, uint32_t now) {
    const char *s = strstr(line, "WDRID ");
    if (!s) return 0;
    const char *star = strchr(s, '*');
    if (!star || hexv(star[1]) < 0 || hexv(star[2]) < 0) return 0;
    uint8_t x = 0;
    for (const char *p = s; p < star; p++) x ^= (uint8_t)*p;
    if (x != (uint8_t)(hexv(star[1]) << 4 | hexv(star[2]))) return 0;
    const char *v = field(s, star, "v"), *mac = field(s, star, "mac"), *rs = field(s, star, "rssi"),
               *src = field(s, star, "src"), *m = field(s, star, "m");
    if (!v || *v != '1' || !mac || !rs || !src || !m || m + 2 * MSG_LEN != star) return 0;
    uint8_t a[6], msg[MSG_LEN];
    if (!hexbytes(mac, a, 6) || !hexbytes(m, msg, MSG_LEN)) return 0;
    int rssi = atoi(rs), sr = atoi(src);
    return rid_msg(a, rssi, (uint8_t)((sr & (RID_SRC_BT | RID_SRC_WIFI)) | RID_SRC_C5), msg, MSG_LEN, now);
}

void rid_range(int32_t lat1, int32_t lon1, int32_t lat2, int32_t lon2, uint32_t *dist_m, int *bearing) {
    const double k = 1e-7 * 3.14159265358979 / 180.0;
    double p1 = lat1 * k, p2 = lat2 * k;
    double dx = (double)(lon2 - lon1) * k * cos((p1 + p2) / 2), dy = p2 - p1;
    *dist_m = (uint32_t)(6371000.0 * sqrt(dx * dx + dy * dy) + 0.5);
    int b = (int)(atan2(dx, dy) * 180.0 / 3.14159265358979 + 360.5) % 360;
    *bearing = b;
}

void rid_reset(void) {
    RID_LOCK();
    memset(s_d, 0, sizeof(s_d));
    s_total = 0;
    s_fwd_head = s_fwd_n = 0;
    RID_UNLOCK();
}
