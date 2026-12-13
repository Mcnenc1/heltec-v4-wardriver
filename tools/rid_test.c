// Host check for main/rid.c: cc -DRID_HOST_TEST -I main tools/rid_test.c main/rid.c -lm && ./a.out
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rid.h"

static void put32(uint8_t *p, int32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)((uint32_t)v >> (8 * i)); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void basic(uint8_t *m, const char *id) {
    memset(m, 0, 25); m[0] = 0x02; m[1] = (1 << 4) | 2; memcpy(m + 2, id, strlen(id));
}
static void location(uint8_t *m, int32_t lat, int32_t lon, int alt, int height, uint8_t sp, uint8_t dir, bool ew) {
    memset(m, 0, 25); m[0] = 0x12; m[1] = (2 << 4) | (ew ? 2 : 0); m[2] = dir; m[3] = sp;
    put32(m + 5, lat); put32(m + 9, lon); put16(m + 15, (uint16_t)((alt + 1000) * 2)); put16(m + 17, (uint16_t)((height + 1000) * 2));
}
static void systemm(uint8_t *m, int32_t lat, int32_t lon) { memset(m, 0, 25); m[0] = 0x42; put32(m + 2, lat); put32(m + 6, lon); }

int main(void) {
    const uint8_t mac1[6] = {0x60, 0x60, 0x1F, 1, 2, 3}, mac2[6] = {0xAA, 0xBB, 0xCC, 1, 2, 3};
    uint8_t m[25];
    rid_drone_t d;
    assert(!rid_newest(&d));

    // Bluetooth legacy: one message per advertisement
    uint8_t ad[31] = {0x1E, 0x16, 0xFA, 0xFF, 0x0D, 0x07};   // the whole 31-byte advertisement
    basic(m, "1581F5FKD229400FB2");
    memcpy(ad + 6, m, 25);
    assert(rid_ble_adv(mac1, -62, ad, 31, 1000) == 2);
    location(m, 351234567, -861234567, 350, 120, 48, 90, true);   // 12 m/s, track 270
    memcpy(ad + 6, m, 25);
    assert(rid_ble_adv(mac1, -60, ad, 31, 2000) == 1);
    assert(rid_newest(&d) && !strcmp(d.id, "1581F5FKD229400FB2") && d.has_loc && d.lat == 351234567 &&
           d.lon == -861234567 && d.alt_m == 350 && d.height_m == 120 && d.speed_dms == 120 && d.dir == 270 &&
           d.src == RID_SRC_BT && d.rssi == -60);
    assert(rid_active(3000) == 1 && rid_total() == 1);

    // a plain BT device: nothing
    uint8_t other[] = {0x02, 0x01, 0x06, 0x05, 0x16, 0x0F, 0x18, 0x55, 0x01};
    assert(rid_ble_adv(mac2, -50, other, sizeof(other), 3000) == 0 && rid_total() == 1);

    // Wi-Fi beacon: counter, then a message pack of basic + location + system
    uint8_t pay[1 + 3 + 3 * 25] = {0x11, 0xF2, 25, 3};
    basic(pay + 4, "DRONEWIFI123");
    location(pay + 29, 351200000, -861300000, 200, 60, 10, 45, false);
    systemm(pay + 54, 351210000, -861290000);
    const uint8_t oui[3] = {0xFA, 0x0B, 0xBC}, wrong[3] = {0x00, 0x50, 0xF2};
    assert(rid_wifi_ie(mac2, -70, wrong, 0x0D, pay, sizeof(pay), 4000) == 0);
    rid_forward(true);
    assert(rid_wifi_ie(mac2, -70, oui, 0x0D, pay, sizeof(pay), 4000) == 2);
    assert(rid_newest(&d) && !strcmp(d.id, "DRONEWIFI123") && d.has_op && d.op_lat == 351210000 && d.dir == 45 &&
           d.speed_dms == 25 && d.src == RID_SRC_WIFI);
    uint32_t dist; int brg;
    rid_range(d.lat, d.lon, d.op_lat, d.op_lon, &dist, &brg);
    printf("pilot %u m at %d deg\n", (unsigned)dist, brg);
    assert(dist > 100 && dist < 160 && brg > 20 && brg < 60);

    // the wire: three forwarded lines, decoded on the other side as heard by the C5
    char lines[3][200];
    for (int i = 0; i < 3; i++) assert(rid_next_line(lines[i], sizeof(lines[i])));
    printf("%s", lines[2]);
    rid_reset();
    for (int i = 0; i < 3; i++) assert(rid_parse_line(lines[i], 5000) >= 1);
    assert(rid_newest(&d) && !strcmp(d.id, "DRONEWIFI123") && d.has_op && d.src == (RID_SRC_WIFI | RID_SRC_C5));
    assert(rid_total() == 1);
    lines[1][20] ^= 1;   // a damaged line is refused
    assert(rid_parse_line(lines[1], 5000) == 0);
    assert(rid_parse_line("WDPEER v=1 aps=3*00", 5000) == 0);

    // eight drones fill the table; a ninth replaces the oldest
    rid_reset();
    for (int i = 0; i < 9; i++) { uint8_t a[6] = {1, 1, 1, 1, 1, (uint8_t)i}; basic(m, "X"); assert(rid_msg(a, -80, RID_SRC_BT, m, 25, 100 + i) == 2); }
    assert(rid_total() == 9 && rid_active(200) == RID_MAX);
    puts("rid ok");
    return 0;
}
