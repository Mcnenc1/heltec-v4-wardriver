// LoRa wardriving for the Heltec WiFi LoRa 32 V4 (see lora.h and LORA.md). Receive only: nothing here ever puts the
// SX1262 in transmit, and the front end's PA is never enabled.
//
// Radio settings, checked against the projects' own sources:
//   Meshtastic US LongFast: 906.875 MHz (slot 19 of 104, djb2("LongFast") % 104), SF11, BW 250 kHz, CR 4/5,
//     preamble 16, sync word 0x2B. 16-byte clear header (to, from, id, flags, channel hash, next hop, relay), then
//     AES-128-CTR with the default channel key, nonce = packet id (8 bytes LE) + from (4 bytes LE) + 4 zero bytes.
//     The plaintext is a Data protobuf: portnum 3 = Position, 4 = NodeInfo (User).
//   MeshCore US (the app's "USA/Canada (Recommended)"): 910.525 MHz, SF7, BW 62.5 kHz, CR 4/5, preamble 16, private
//     sync word 0x12. Only ADVERT packets name a node; they are not encrypted, parsed the way heimdall
//     (meshcore-to-wdgwars) parses raw adverts.
// Front end, from Meshtastic's LoRaFEMInterface for this board: VFEM (GPIO 7) on, then GPIO 2 read as an input tells
// the KCT8103L (V4.3, reads high) from the GC1109 (V4.2, low). Both: CSD (GPIO 2) high. GC1109: CPS (GPIO 46) low.
// KCT8103L: CTX (GPIO 5) low = receive through the LNA. DIO2 switches the RF path, DIO3 powers the 1.8 V TCXO.
// SPDX-License-Identifier: MIT

#include "sdkconfig.h"
#if CONFIG_WARDRIVEESP_HELTEC_V4_LORA

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "mbedtls/aes.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "lora.h"

static const char *TAG = "lora";

// ---- pins (Heltec's V4 pin table, cross-checked against Meshtastic's heltec_v4 variant) ----
#define P_NSS   8
#define P_SCK   9
#define P_MOSI  10
#define P_MISO  11
#define P_RST   12
#define P_BUSY  13
#define P_DIO1  14
#define P_VFEM  7
#define P_CSD   2
#define P_CPS   46
#define P_CTX   5
#define LORA_SPI SPI3_HOST   // SPI2 belongs to the screens and SD card of other boards

// ---- SX126x commands, registers, IRQ bits ----
#define OP_SET_STANDBY      0x80
#define OP_SET_PACKET_TYPE  0x8A
#define OP_SET_RF_FREQ      0x86
#define OP_SET_TCXO         0x97
#define OP_SET_RF_SWITCH    0x9D
#define OP_CALIBRATE        0x89
#define OP_CALIBRATE_IMAGE  0x98
#define OP_SET_REGULATOR    0x96
#define OP_SET_BUF_BASE     0x8F
#define OP_SET_MOD_PARAMS   0x8B
#define OP_SET_PKT_PARAMS   0x8C
#define OP_SET_DIO_IRQ      0x08
#define OP_SET_RX           0x82
#define OP_GET_IRQ          0x12
#define OP_CLR_IRQ          0x02
#define OP_GET_RX_BUF       0x13
#define OP_GET_PKT_STATUS   0x14
#define OP_READ_BUF         0x1E
#define OP_WRITE_REG        0x0D
#define OP_READ_REG         0x1D
#define OP_GET_ERRORS       0x17
#define OP_CLR_ERRORS       0x07

#define REG_SYNC_HI   0x0740
#define REG_SYNC_LO   0x0741
#define REG_RX_GAIN   0x08AC   // 0x96 = boosted receive gain
#define REG_IQ_POL    0x0736   // errata 15.4: bit 2 set for standard IQ

#define IRQ_RX_DONE    0x0002
#define IRQ_PREAMBLE   0x0004
#define IRQ_HDR_VALID  0x0010
#define IRQ_HDR_ERR    0x0020
#define IRQ_CRC_ERR    0x0040
#define IRQ_TIMEOUT    0x0200
#define IRQ_ALL        0x03FF

typedef struct {
    char     tag;        // 'M' / 'C'
    uint32_t freq_hz;
    uint8_t  sf;
    uint32_t bw_hz;
    uint8_t  sync;       // the one-byte LoRa sync word, as RadioLib takes it
    uint16_t preamble;
    uint32_t hold_ms;    // keep listening this long after a preamble at the end of a slice: one long packet's airtime
} preset_t;

static const preset_t PRESETS[2] = {
    { 'M', CONFIG_WARDRIVEESP_LORA_MT_FREQ_KHZ * 1000UL, 11, 250000, 0x2B, 16, 2500 },
    { 'C', CONFIG_WARDRIVEESP_LORA_MC_FREQ_KHZ * 1000UL, CONFIG_WARDRIVEESP_LORA_MC_SF,
      CONFIG_WARDRIVEESP_LORA_MC_BW_HZ, 0x12, 16, 1200 },
};

// ---- node table ----
#define T_MT 1
#define T_MC 2
#define NF_NAME     0x01
#define NF_POS      0x02
#define NF_TIME     0x04   // first_seen is real UTC
#define NF_KEY      0x08   // key[] holds a MeshCore public key
#define NF_THISBOOT 0x80   // heard since this boot: first_up / last_up mean something (cleared when loaded)
#define NODE_VER    1

typedef struct {
    uint8_t  ver, type, role, flags;
    uint8_t  hops;       // fewest hops seen (0 = heard the node itself), 0xFF unknown
    uint8_t  path_len;   // MeshCore: path bytes of that sighting
    int16_t  rssi;       // of the best sighting (fewest hops, then strongest)
    int8_t   snr4;       // SNR x4
    uint8_t  pad[3];
    uint8_t  id[8];      // Meshtastic: node number, big-endian, in id[0..3]; MeshCore: the key's first 8 bytes
    uint8_t  key[32];
    char     name[40];
    int32_t  lat_e7, lon_e7;
    uint32_t first_seen, last_seen;   // UTC seconds, 0 = not known
    uint32_t first_up, last_up;       // seconds since boot, for nodes heard before the clock was set
    uint16_t heard;
    uint16_t pad2;
} lnode_t;

_Static_assert(sizeof(lnode_t) == 120, "stored blob layout");

static lnode_t  *s_nodes;
static uint8_t  *s_dirty;
static int       s_cap;
static SemaphoreHandle_t s_lock;
static spi_device_handle_t s_spi;
static TaskHandle_t s_task;
static bool (*s_clock_ok)(void);
static volatile bool s_up, s_paused, s_reapply;
static volatile char s_listen;
static volatile uint32_t s_pkts, s_crc, s_dropped;
static volatile uint32_t s_pkts_net[2];   // good packets per network: [0] Meshtastic, [1] MeshCore
static int s_mt_port;                     // what mt_packet made of the last Meshtastic packet (see recent_add)

// The last packets heard, whatever they were, for `lora recent`: shows what's on the air even when none of it
// names a node.
#define RECENT_N 16
typedef struct { uint32_t ms; char net; int16_t rssi; int8_t snr4; uint8_t len; char desc[44]; } rpkt_t;
static rpkt_t s_recent[RECENT_N];
static int s_recent_next, s_recent_count;
static uint16_t s_dwell_s[2] = { CONFIG_WARDRIVEESP_LORA_MT_SECONDS, CONFIG_WARDRIVEESP_LORA_MC_SECONDS };
static int      s_last = -1;
static uint32_t s_last_ms;
static nvs_handle_t s_nvs;
static bool     s_stored;
static bool     s_kct;
static char     s_fail[32];   // why the radio didn't start, for the screen and `lora` ("" = it did)
#define FAIL(...) snprintf(s_fail, sizeof(s_fail), __VA_ARGS__)

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static uint32_t up_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }
static bool clock_ok(void) { return s_clock_ok && s_clock_ok(); }

// ============================================================ SX1262

static bool busy_wait(uint32_t ms) {
    int64_t t0 = esp_timer_get_time();
    int spins = 0;
    while (gpio_get_level(P_BUSY)) {
        if ((esp_timer_get_time() - t0) / 1000 > ms) return false;
        if (++spins < 200) esp_rom_delay_us(10);
        else vTaskDelay(1);
    }
    return true;
}

static bool xfer(const uint8_t *tx, uint8_t *rx, size_t n) {
    if (!busy_wait(100)) return false;
    spi_transaction_t t = { .length = n * 8, .tx_buffer = tx, .rx_buffer = rx };
    return spi_device_polling_transmit(s_spi, &t) == ESP_OK;
}

static bool sx_cmd(uint8_t op, const uint8_t *d, size_t n) {
    uint8_t b[12];
    if (n > sizeof(b) - 1) return false;
    b[0] = op;
    if (n) memcpy(b + 1, d, n);
    return xfer(b, NULL, n + 1);
}

// Read commands: opcode, `npre` parameter bytes, one status byte, then the data.
static bool sx_read(uint8_t op, const uint8_t *pre, size_t npre, uint8_t *out, size_t nout) {
    static uint8_t tx[264], rx[264];
    size_t n = 1 + npre + 1 + nout;
    if (n > sizeof(tx)) return false;
    memset(tx, 0, n);
    tx[0] = op;
    if (npre) memcpy(tx + 1, pre, npre);
    if (!xfer(tx, rx, n)) return false;
    memcpy(out, rx + 1 + npre + 1, nout);
    return true;
}

static bool reg_write(uint16_t addr, uint8_t v) {
    const uint8_t d[3] = { (uint8_t)(addr >> 8), (uint8_t)addr, v };
    return sx_cmd(OP_WRITE_REG, d, 3);
}

static bool reg_read(uint16_t addr, uint8_t *v) {
    const uint8_t a[2] = { (uint8_t)(addr >> 8), (uint8_t)addr };
    return sx_read(OP_READ_REG, a, 2, v, 1);
}

static uint16_t irq_get(void) {
    uint8_t b[2] = { 0 };
    if (!sx_read(OP_GET_IRQ, NULL, 0, b, 2)) return 0;
    return (uint16_t)(b[0] << 8 | b[1]);
}

static void irq_clear(uint16_t m) {
    const uint8_t d[2] = { (uint8_t)(m >> 8), (uint8_t)m };
    sx_cmd(OP_CLR_IRQ, d, 2);
}

static uint8_t bw_code(uint32_t hz) {
    switch (hz) {
        case 7800: return 0x00;   case 10400: return 0x08;  case 15600: return 0x01;
        case 20800: return 0x09;  case 31250: return 0x02;  case 41700: return 0x0A;
        case 62500: return 0x03;  case 125000: return 0x04; case 500000: return 0x06;
        default: return 0x05;     // 250 kHz
    }
}

static bool apply_preset(const preset_t *p) {
    const uint8_t stby = 0x00;   // STDBY_RC
    bool ok = sx_cmd(OP_SET_STANDBY, &stby, 1);
    uint32_t f = (uint32_t)(((uint64_t)p->freq_hz << 25) / 32000000ULL);
    const uint8_t fr[4] = { (uint8_t)(f >> 24), (uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f };
    ok &= sx_cmd(OP_SET_RF_FREQ, fr, 4);
    // low data-rate optimisation when a symbol lasts 16.38 ms or more
    bool ldro = ((1UL << p->sf) * 1000UL) / (p->bw_hz / 1000UL) >= 16380UL;
    const uint8_t mod[4] = { p->sf, bw_code(p->bw_hz), 0x01 /* CR 4/5 */, ldro ? 1 : 0 };
    ok &= sx_cmd(OP_SET_MOD_PARAMS, mod, 4);
    const uint8_t pkt[6] = { (uint8_t)(p->preamble >> 8), (uint8_t)p->preamble, 0x00 /* explicit header */,
                             0xFF, 0x01 /* CRC on */, 0x00 /* standard IQ */ };
    ok &= sx_cmd(OP_SET_PKT_PARAMS, pkt, 6);
    uint8_t iq = 0;
    if (reg_read(REG_IQ_POL, &iq)) reg_write(REG_IQ_POL, iq | 0x04);
    // RadioLib's setSyncWord(sw, 0x44): MSB = sw[7:4] then 4, LSB = sw[3:0] then 4
    ok &= reg_write(REG_SYNC_HI, (uint8_t)((p->sync & 0xF0) | 0x04));
    ok &= reg_write(REG_SYNC_LO, (uint8_t)(((p->sync & 0x0F) << 4) | 0x04));
    ok &= reg_write(REG_RX_GAIN, 0x96);
    irq_clear(IRQ_ALL);
    const uint8_t cont[3] = { 0xFF, 0xFF, 0xFF };   // continuous receive
    ok &= sx_cmd(OP_SET_RX, cont, 3);
    return ok;
}

static void radio_standby(void) {
    const uint8_t stby = 0x00;
    sx_cmd(OP_SET_STANDBY, &stby, 1);
}

static void IRAM_ATTR dio1_isr(void *arg) {
    (void)arg;
    BaseType_t woke = pdFALSE;
    if (s_task) vTaskNotifyGiveFromISR(s_task, &woke);
    if (woke) { portYIELD_FROM_ISR(); }
}

static void fem_on(void) {
    gpio_reset_pin(P_VFEM);
    gpio_set_direction(P_VFEM, GPIO_MODE_OUTPUT);
    gpio_set_level(P_VFEM, 1);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_reset_pin(P_CSD);
    gpio_set_direction(P_CSD, GPIO_MODE_INPUT);
    gpio_set_pull_mode(P_CSD, GPIO_FLOATING);
    esp_rom_delay_us(1000);
    s_kct = gpio_get_level(P_CSD) == 1;   // the KCT8103L pulls its CSD up; the GC1109's reads low
    gpio_set_direction(P_CSD, GPIO_MODE_OUTPUT);
    gpio_set_level(P_CSD, 1);
    int other = s_kct ? P_CTX : P_CPS;   // KCT8103L: CTX low = LNA; GC1109: CPS low (no PA)
    gpio_reset_pin(other);
    gpio_set_direction(other, GPIO_MODE_OUTPUT);
    gpio_set_level(other, 0);
}

static bool radio_init(void) {
    fem_on();

    gpio_reset_pin(P_RST);
    gpio_set_direction(P_RST, GPIO_MODE_OUTPUT);
    gpio_reset_pin(P_BUSY);
    gpio_set_direction(P_BUSY, GPIO_MODE_INPUT);
    gpio_reset_pin(P_DIO1);
    gpio_set_direction(P_DIO1, GPIO_MODE_INPUT);

    spi_bus_config_t bc = { .mosi_io_num = P_MOSI, .miso_io_num = P_MISO, .sclk_io_num = P_SCK,
                            .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 300 };
    esp_err_t be = spi_bus_initialize(LORA_SPI, &bc, SPI_DMA_CH_AUTO);
    if (be != ESP_OK) { FAIL("SPI BUS ERR %d", be); return false; }
    spi_device_interface_config_t dc = { .clock_speed_hz = 8 * 1000 * 1000, .mode = 0, .spics_io_num = P_NSS,
                                         .queue_size = 1 };
    if (spi_bus_add_device(LORA_SPI, &dc, &s_spi) != ESP_OK) { FAIL("SPI DEVICE ERR"); spi_bus_free(LORA_SPI); return false; }

    // Reset and look for the chip, three tries. Present = the version string at 0x0320 starts "SX126", or the LoRa
    // sync word register holds its reset value 0x14.
    bool found = false;
    for (int attempt = 0; attempt < 3 && !found; attempt++) {
        gpio_set_level(P_RST, 0);
        vTaskDelay(pdMS_TO_TICKS(5));
        gpio_set_level(P_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(20 + attempt * 50));
        if (!busy_wait(300)) { FAIL("BUSY STUCK HIGH (GPIO13)"); continue; }
        const uint8_t stby = 0x00;
        sx_cmd(OP_SET_STANDBY, &stby, 1);
        uint8_t sw = 0, ver[16] = { 0 };
        const uint8_t va[2] = { 0x03, 0x20 };
        sx_read(OP_READ_REG, va, 2, ver, sizeof(ver));
        reg_read(REG_SYNC_HI, &sw);
        found = sw == 0x14 || !memcmp(ver, "SX126", 5);
        if (!found) {
            char v[9];
            for (int k = 0; k < 8; k++) v[k] = ver[k] >= 0x20 && ver[k] < 0x7F ? (char)ver[k] : '.';
            v[8] = '\0';
            FAIL("NO CHIP SYNC=%02X V=%s", sw, v);
            ESP_LOGW(TAG, "try %d: no SX1262 (sync 0x%02x, version '%s')", attempt + 1, sw, v);
        }
    }
    if (!found) goto fail;
    s_fail[0] = '\0';

    const uint8_t tcxo[4] = { 0x02 /* 1.8 V */, 0x00, 0x01, 0x40 /* 320 x 15.625 us = 5 ms */ };
    sx_cmd(OP_SET_TCXO, tcxo, 4);
    const uint8_t cal = 0x7F;
    sx_cmd(OP_CALIBRATE, &cal, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    busy_wait(50);
    uint8_t err[2] = { 0 };
    sx_read(OP_GET_ERRORS, NULL, 0, err, 2);
    const uint8_t zero2[2] = { 0, 0 };
    sx_cmd(OP_CLR_ERRORS, zero2, 2);
    if (err[0] || err[1]) ESP_LOGW(TAG, "SX1262 calibration errors 0x%02x%02x", err[0], err[1]);
    const uint8_t dcdc = 0x01;
    sx_cmd(OP_SET_REGULATOR, &dcdc, 1);
    const uint8_t on = 0x01;
    sx_cmd(OP_SET_RF_SWITCH, &on, 1);
    const uint8_t lora = 0x01;
    sx_cmd(OP_SET_PACKET_TYPE, &lora, 1);
    const uint8_t img[2] = { 0xE1, 0xE9 };   // image calibration for 902-928 MHz
    sx_cmd(OP_CALIBRATE_IMAGE, img, 2);
    busy_wait(50);
    sx_cmd(OP_SET_BUF_BASE, zero2, 2);
    const uint16_t all = IRQ_RX_DONE | IRQ_PREAMBLE | IRQ_HDR_VALID | IRQ_HDR_ERR | IRQ_CRC_ERR | IRQ_TIMEOUT;
    const uint16_t dio1 = IRQ_RX_DONE | IRQ_HDR_ERR | IRQ_CRC_ERR | IRQ_TIMEOUT;
    const uint8_t irq[8] = { (uint8_t)(all >> 8), (uint8_t)all, (uint8_t)(dio1 >> 8), (uint8_t)dio1, 0, 0, 0, 0 };
    sx_cmd(OP_SET_DIO_IRQ, irq, 8);

    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { FAIL("GPIO ISR ERR %d", e); goto fail; }
    gpio_set_intr_type(P_DIO1, GPIO_INTR_POSEDGE);
    gpio_isr_handler_add(P_DIO1, dio1_isr, NULL);
    ESP_LOGI(TAG, "SX1262 up, front end %s", s_kct ? "KCT8103L (V4.3)" : "GC1109 (V4.2)");
    return true;

fail:
    spi_bus_remove_device(s_spi);
    spi_bus_free(LORA_SPI);
    s_spi = NULL;
    gpio_set_level(P_CSD, 0);   // front end off again
    gpio_set_level(P_VFEM, 0);
    return false;
}

// ============================================================ node table

static uint32_t rd32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void mark_dirty(int i) { if (s_dirty) s_dirty[i] = 1; }

// Copies a name: control characters become spaces, a multi-byte character is never cut in half.
static void name_copy(char *dst, size_t cap, const uint8_t *src, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n && src[i];) {
        uint8_t c = src[i];
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || i + len > n) break;
        bool good = true;
        for (size_t k = 1; k < len; k++) if ((src[i + k] & 0xC0) != 0x80) good = false;
        if (!good) break;
        if (o + len >= cap) break;
        if (len == 1) dst[o++] = (c < 0x20 || c == 0x7F) ? ' ' : (char)c;
        else { memcpy(dst + o, src + i, len); o += len; }
        i += len;
    }
    while (o && dst[o - 1] == ' ') o--;
    dst[o] = '\0';
    size_t lead = 0;
    while (dst[lead] == ' ') lead++;
    if (lead) memmove(dst, dst + lead, o - lead + 1);
}

static bool ready(const lnode_t *n) {
    if (!(n->flags & NF_POS) || !(n->flags & NF_TIME)) return false;
    return n->type == T_MC || (n->flags & NF_NAME);   // Meshtastic needs the node's own NodeInfo
}

// Finds the node, or a slot for it: an empty one, else the stalest node WDGWars couldn't take anyway.
static int node_slot(uint8_t type, const uint8_t id[8], bool *fresh) {
    int empty = -1, victim = -1;
    uint32_t victim_age = 0;
    for (int i = 0; i < s_cap; i++) {
        lnode_t *n = &s_nodes[i];
        if (!n->type) { if (empty < 0) empty = i; continue; }
        if (n->type == type && !memcmp(n->id, id, 8)) { *fresh = false; return i; }
        if (ready(n)) continue;   // never pushed out: that's what WDGWars wants
        // stalest first: nodes from an earlier run before this run's, then the longest unheard
        uint32_t age = (n->flags & NF_THISBOOT) ? n->last_up + 1 : 0;
        if (victim < 0 || age < victim_age) { victim = i; victim_age = age; }
    }
    *fresh = true;
    if (empty >= 0) return empty;
    if (victim >= 0) return victim;
    s_dropped++;
    return -1;
}

// One sighting: the record's time and hearing fields. The best sighting (fewest hops, then strongest) keeps its RF.
static lnode_t *sighting(uint8_t type, const uint8_t id[8], uint8_t hops, int16_t rssi, int8_t snr4, int *idx) {
    bool fresh;
    int i = node_slot(type, id, &fresh);
    if (i < 0) return NULL;
    lnode_t *n = &s_nodes[i];
    uint32_t up = up_s();
    bool clk = clock_ok();
    uint32_t t = clk ? (uint32_t)time(NULL) : 0;
    if (fresh) {
        memset(n, 0, sizeof(*n));
        n->ver = NODE_VER;
        n->type = type;
        memcpy(n->id, id, 8);
        n->hops = 0xFF;
        n->first_up = up;
        n->flags = NF_THISBOOT;
        if (clk) { n->first_seen = t; n->flags |= NF_TIME; }
    }
    if (!(n->flags & NF_THISBOOT)) { n->flags |= NF_THISBOOT; n->first_up = up; }   // a node from an earlier run
    n->last_up = up;
    if (clk) n->last_seen = t;
    if (n->heard < 0xFFFF) n->heard++;
    if (fresh || hops < n->hops || (hops == n->hops && rssi > n->rssi)) {
        n->hops = hops;
        n->rssi = rssi;
        n->snr4 = snr4;
    }
    s_last = i;
    s_last_ms = now_ms();
    *idx = i;
    mark_dirty(i);
    return n;
}

// Nodes heard before the clock was set get their times once it is: now minus how long ago they were heard.
static void backfill_times(void) {
    if (!clock_ok()) return;
    uint32_t t = (uint32_t)time(NULL), up = up_s();
    for (int i = 0; i < s_cap; i++) {
        lnode_t *n = &s_nodes[i];
        if (!n->type || !(n->flags & NF_THISBOOT)) continue;
        if (!(n->flags & NF_TIME)) { n->first_seen = t - (up - n->first_up); n->flags |= NF_TIME; mark_dirty(i); }
        if (!n->last_seen) { n->last_seen = t - (up - n->last_up); mark_dirty(i); }
    }
}

// ============================================================ Meshtastic

#define MT_CHANNEL_HASH 0x08   // "LongFast" XOR the default key's bytes
static const uint8_t MT_KEY[16] = { 0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
                                    0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01 };
static const char *const MT_ROLES[] = { "CLIENT", "CLIENT_MUTE", "ROUTER", "ROUTER_CLIENT", "REPEATER", "TRACKER",
                                        "SENSOR", "TAK", "CLIENT_HIDDEN", "LOST_AND_FOUND", "TAK_TRACKER",
                                        "ROUTER_LATE", "CLIENT_BASE" };

typedef struct { const uint8_t *p, *end; bool bad; } pb_t;

static uint64_t pb_varint(pb_t *r) {
    uint64_t v = 0;
    for (int s = 0; s < 64; s += 7) {
        if (r->p >= r->end) { r->bad = true; return 0; }
        uint8_t b = *r->p++;
        v |= (uint64_t)(b & 0x7F) << s;
        if (!(b & 0x80)) return v;
    }
    r->bad = true;
    return 0;
}

// Next field: its number and wire type, and for length-delimited ones the bytes. False at the end or on bad input.
static bool pb_next(pb_t *r, uint32_t *field, uint8_t *wt, uint64_t *v, const uint8_t **buf, size_t *len) {
    if (r->bad || r->p >= r->end) return false;
    uint64_t key = pb_varint(r);
    *field = (uint32_t)(key >> 3);
    *wt = key & 7;
    if (!*field) { r->bad = true; return false; }
    switch (*wt) {
        case 0: *v = pb_varint(r); break;
        case 1: if (r->end - r->p < 8) { r->bad = true; return false; } r->p += 8; break;
        case 2: {
            uint64_t n = pb_varint(r);
            if (r->bad || n > (uint64_t)(r->end - r->p)) { r->bad = true; return false; }
            *buf = r->p; *len = (size_t)n; r->p += n; break;
        }
        case 5: if (r->end - r->p < 4) { r->bad = true; return false; } *v = rd32le(r->p); r->p += 4; break;
        default: r->bad = true; return false;
    }
    return !r->bad;
}

static void mt_packet(const uint8_t *b, int len, int16_t rssi, int8_t snr4) {
    s_mt_port = -1;
    if (len < 16) return;
    uint32_t from = rd32le(b + 4), id = rd32le(b + 8);
    uint8_t flags = b[12], chan = b[13];
    if (!from || from == 0xFFFFFFFF) return;
    if (flags & 0x10) { s_mt_port = -2; return; }   // came in over MQTT: the node isn't necessarily anywhere near here
    uint8_t hop_limit = flags & 7, hop_start = flags >> 5;
    uint8_t hops = hop_start && hop_start >= hop_limit ? hop_start - hop_limit : 0xFF;

    int portnum = -1;
    int32_t lat = 0, lon = 0;
    bool has_lat = false, has_lon = false;
    const uint8_t *lname = NULL, *sname = NULL;
    size_t lname_n = 0, sname_n = 0;
    uint32_t role = 0;
    uint8_t plain[256];
    int n = len - 16;
    if (chan == MT_CHANNEL_HASH && n > 0) {
        uint8_t nonce[16] = { 0 }, stream[16];
        memcpy(nonce, &id, 4);         // packet id as a 64-bit little-endian number
        memcpy(nonce + 8, &from, 4);
        size_t off = 0;
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        mbedtls_aes_setkey_enc(&aes, MT_KEY, 128);
        mbedtls_aes_crypt_ctr(&aes, (size_t)n, &off, nonce, stream, b + 16, plain);
        mbedtls_aes_free(&aes);

        pb_t r = { plain, plain + n, false };
        uint32_t f; uint8_t wt; uint64_t v = 0; const uint8_t *pl = NULL; size_t pln = 0;
        const uint8_t *payload = NULL; size_t payload_n = 0;
        while (pb_next(&r, &f, &wt, &v, &pl, &pln)) {
            if (f == 1 && wt == 0) portnum = (int)v;
            else if (f == 2 && wt == 2) { payload = pl; payload_n = pln; }
        }
        if (r.bad || r.p != r.end) portnum = -1;   // a wrong key reads as garbage: don't trust any of it
        if ((portnum == 3 || portnum == 4) && payload) {
            pb_t q = { payload, payload + payload_n, false };
            while (pb_next(&q, &f, &wt, &v, &pl, &pln)) {
                if (portnum == 3 && f == 1 && wt == 5) { lat = (int32_t)(uint32_t)v; has_lat = true; }
                else if (portnum == 3 && f == 2 && wt == 5) { lon = (int32_t)(uint32_t)v; has_lon = true; }
                else if (portnum == 4 && f == 2 && wt == 2) { lname = pl; lname_n = pln; }
                else if (portnum == 4 && f == 3 && wt == 2) { sname = pl; sname_n = pln; }
                else if (portnum == 4 && f == 7 && wt == 0) role = (uint32_t)v;
            }
            if (q.bad) portnum = -1;
        }
    }

    s_mt_port = portnum;
    uint8_t key[8] = { (uint8_t)(from >> 24), (uint8_t)(from >> 16), (uint8_t)(from >> 8), (uint8_t)from, 0, 0, 0, 0 };
    int i;
    lnode_t *node = sighting(T_MT, key, hops, rssi, snr4, &i);
    if (!node) return;
    if (portnum == 3 && has_lat && has_lon && (lat || lon) && lat >= -900000000 && lat <= 900000000 &&
        lon >= -1800000000 && lon <= 1800000000) {
        node->lat_e7 = lat;
        node->lon_e7 = lon;
        node->flags |= NF_POS;
    } else if (portnum == 4) {
        char nm[40];
        name_copy(nm, sizeof(nm), lname ? lname : sname, lname ? lname_n : sname_n);
        if (!nm[0] && sname) name_copy(nm, sizeof(nm), sname, sname_n);
        if (nm[0]) { strcpy(node->name, nm); node->flags |= NF_NAME; }
        node->role = role < sizeof(MT_ROLES) / sizeof(MT_ROLES[0]) ? (uint8_t)role : 0;
    }
}

// ============================================================ MeshCore

static const char *const MC_ROLES[] = { "UNKNOWN", "COMPANION", "REPEATER", "ROOM_SERVER", "SENSOR" };

static void mc_packet(const uint8_t *b, int len, int16_t rssi, int8_t snr4) {
    if (len < 2) return;
    uint8_t header = b[0];
    if (((header >> 2) & 0x0F) != 0x04) return;   // ADVERTs only: everything else names nodes by a 1-byte hash
    int off = 1;
    uint8_t route = header & 0x03;
    if (route == 0x00 || route == 0x03) off += 4;  // transport codes
    if (off >= len) return;
    uint8_t path = b[off];
    int hops = path & 0x3F;
    int path_bytes = hops * ((path >> 6) + 1);
    off += 1 + path_bytes;
    const uint8_t *pl = b + off;
    int n = len - off;
    if (n < 32 + 4 + 64 + 1) return;
    const uint8_t *key = pl;
    bool same = true;
    for (int k = 1; k < 32; k++) if (key[k] != key[0]) same = false;
    if (same) return;   // all-zero / all-FF is not a key
    const uint8_t *app = pl + 100;
    int an = n - 100;
    uint8_t aflags = app[0];
    uint8_t role = aflags & 0x0F;
    if (role < 1 || role > 4) return;
    int pos = 1;
    int32_t lat = 0, lon = 0;
    bool has_pos = false;
    if (aflags & 0x10) {
        if (an < pos + 8) return;
        lat = (int32_t)rd32le(app + pos);
        lon = (int32_t)rd32le(app + pos + 4);
        pos += 8;
        has_pos = (lat || lon) && lat >= -90000000 && lat <= 90000000 && lon >= -180000000 && lon <= 180000000;
    }
    if (aflags & 0x20) pos += 2;
    if (aflags & 0x40) pos += 2;
    if (pos > an) return;

    int i;
    lnode_t *node = sighting(T_MC, key, (uint8_t)hops, rssi, snr4, &i);
    if (!node) return;
    memcpy(node->key, key, 32);
    node->flags |= NF_KEY;
    node->role = role;
    if (node->hops == hops) node->path_len = (uint8_t)path_bytes;
    if (has_pos) { node->lat_e7 = lat * 10; node->lon_e7 = lon * 10; node->flags |= NF_POS; }
    if ((aflags & 0x80) && pos < an) {
        char nm[40];
        name_copy(nm, sizeof(nm), app + pos, (size_t)(an - pos));
        if (nm[0]) { strcpy(node->name, nm); node->flags |= NF_NAME; }
    }
}

// ============================================================ storage

static void store_open(void) {
    esp_err_t e = nvs_flash_init_partition("lora");
    if (e != ESP_OK && e != ESP_ERR_NOT_FOUND) {   // first boot on this layout, or flash left by older firmware
        nvs_flash_erase_partition("lora");
        e = nvs_flash_init_partition("lora");
    }
    if (e != ESP_OK) { ESP_LOGW(TAG, "no lora partition (%s): finds stay in RAM", esp_err_to_name(e)); return; }
    if (nvs_open_from_partition("lora", "nodes", NVS_READWRITE, &s_nvs) != ESP_OK) return;
    s_stored = true;
    int loaded = 0;
    nvs_iterator_t it = NULL;
    for (e = nvs_entry_find("lora", "nodes", NVS_TYPE_BLOB, &it); e == ESP_OK; e = nvs_entry_next(&it)) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        int slot = -1;
        if (sscanf(info.key, "n%d", &slot) != 1 || slot < 0 || slot >= s_cap) continue;
        size_t sz = sizeof(lnode_t);
        lnode_t n;
        if (nvs_get_blob(s_nvs, info.key, &n, &sz) != ESP_OK || sz != sizeof(lnode_t) || n.ver != NODE_VER) continue;
        n.flags &= (uint8_t)~NF_THISBOOT;
        s_nodes[slot] = n;
        loaded++;
    }
    nvs_release_iterator(it);
    uint32_t split = 0;
    if (nvs_get_u32(s_nvs, "split", &split) == ESP_OK && split) {
        s_dwell_s[0] = (uint16_t)(split >> 16);
        s_dwell_s[1] = (uint16_t)split;
    }
    ESP_LOGI(TAG, "%d nodes from flash", loaded);
}

static void store_flush(void) {
    if (!s_stored) return;
    int wrote = 0;
    for (int i = 0; i < s_cap; i++) {
        if (!s_dirty[i]) continue;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        lnode_t n = s_nodes[i];
        s_dirty[i] = 0;
        xSemaphoreGive(s_lock);
        char k[16];
        snprintf(k, sizeof(k), "n%d", i);
        n.flags &= (uint8_t)~NF_THISBOOT;
        if (n.type) nvs_set_blob(s_nvs, k, &n, sizeof(n));
        else nvs_erase_key(s_nvs, k);
        wrote++;
    }
    if (wrote) nvs_commit(s_nvs);
}

// ============================================================ the listening task

static const char *mt_port_name(int port) {
    switch (port) {
        case -2: return "via MQTT (ignored)";
        case -1: return "can't decode";
        case 1:  return "TEXT";
        case 3:  return "POSITION";
        case 4:  return "NODEINFO";
        case 5:  return "ROUTING";
        case 67: return "TELEMETRY";
        case 70: return "TRACEROUTE";
        case 71: return "NEIGHBORINFO";
        case 73: return "MAP_REPORT";
        default: return NULL;
    }
}

static void recent_add(int p, const uint8_t *b, int len, int16_t rssi, int8_t snr4) {
    rpkt_t *r = &s_recent[s_recent_next];
    s_recent_next = (s_recent_next + 1) % RECENT_N;
    if (s_recent_count < RECENT_N) s_recent_count++;
    r->ms = now_ms();
    r->net = PRESETS[p].tag;
    r->rssi = rssi;
    r->snr4 = snr4;
    r->len = (uint8_t)len;
    if (r->net == 'M') {
        if (len < 16) { snprintf(r->desc, sizeof(r->desc), "too short"); return; }
        uint32_t from = rd32le(b + 4);
        uint8_t flags = b[12], chan = b[13];
        uint8_t hl = flags & 7, hs = flags >> 5;
        const char *what = chan != MT_CHANNEL_HASH && s_mt_port == -1 ? "private channel" : mt_port_name(s_mt_port);
        char port[12];
        if (!what) { snprintf(port, sizeof(port), "port %d", s_mt_port); what = port; }
        if (hs && hs >= hl) snprintf(r->desc, sizeof(r->desc), "from=%08lx hops=%d %s", (unsigned long)from, hs - hl, what);
        else snprintf(r->desc, sizeof(r->desc), "from=%08lx %s", (unsigned long)from, what);
    } else {
        static const char *const TYPES[16] = { "REQ", "RESPONSE", "TXT_MSG", "ACK", "ADVERT", "GRP_TXT", "GRP_DATA",
                                               "ANON_REQ", "PATH", "TRACE", "MULTIPART", "CONTROL", "TYPE_C",
                                               "TYPE_D", "TYPE_E", "RAW_CUSTOM" };
        static const char *const ROUTES[4] = { "tflood", "flood", "direct", "tdirect" };
        if (len < 2) { snprintf(r->desc, sizeof(r->desc), "too short"); return; }
        uint8_t h = b[0];
        int off = 1 + (((h & 3) == 0 || (h & 3) == 3) ? 4 : 0);
        int hops = off < len ? (b[off] & 0x3F) : -1;
        snprintf(r->desc, sizeof(r->desc), "%s %s hops=%d", TYPES[(h >> 2) & 0x0F], ROUTES[h & 3], hops);
    }
}

static void handle_rx(int p) {
    uint8_t st[2] = { 0 }, ps[3] = { 0 };
    static uint8_t buf[256];
    if (!sx_read(OP_GET_RX_BUF, NULL, 0, st, 2)) return;
    int len = st[0];
    const uint8_t start = st[1];
    if (!len || !sx_read(OP_READ_BUF, &start, 1, buf, (size_t)len)) return;
    sx_read(OP_GET_PKT_STATUS, NULL, 0, ps, 3);
    int16_t rssi = (int16_t)(-(int)ps[0] / 2);
    int8_t snr4 = (int8_t)ps[1];
    s_pkts++;
    s_pkts_net[p]++;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (PRESETS[p].tag == 'M') mt_packet(buf, len, rssi, snr4);
    else mc_packet(buf, len, rssi, snr4);
    recent_add(p, buf, len, rssi, snr4);
    xSemaphoreGive(s_lock);
}

static void lora_task(void *arg) {
    (void)arg;
    int p = s_dwell_s[0] ? 0 : 1;
    uint32_t last_flush = now_ms(), last_tick = 0;
    for (;;) {
        if (s_paused || (!s_dwell_s[0] && !s_dwell_s[1])) {
            radio_standby();
            s_listen = 0;
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (!s_dwell_s[p]) p ^= 1;
        s_reapply = false;
        if (!apply_preset(&PRESETS[p])) { ESP_LOGW(TAG, "radio didn't take %c settings", PRESETS[p].tag); }
        s_listen = PRESETS[p].tag;
        uint32_t start = now_ms(), act = 0;
        for (;;) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(40));
            uint32_t now = now_ms();
            uint16_t irq = irq_get();
            if (irq & (IRQ_PREAMBLE | IRQ_HDR_VALID)) { act = now; irq_clear(IRQ_PREAMBLE | IRQ_HDR_VALID); }
            if (irq & IRQ_RX_DONE) {
                if (!(irq & (IRQ_CRC_ERR | IRQ_HDR_ERR))) handle_rx(p);
                else s_crc++;
                irq_clear(IRQ_ALL);
                act = 0;
            } else if (irq & (IRQ_CRC_ERR | IRQ_HDR_ERR)) {
                s_crc++;
                irq_clear(IRQ_ALL);
                act = 0;
            }
            if (now - last_tick >= 1000) {
                last_tick = now;
                xSemaphoreTake(s_lock, portMAX_DELAY);
                backfill_times();
                xSemaphoreGive(s_lock);
            }
            if (now - last_flush >= 20000) { last_flush = now; store_flush(); }
            if (s_paused || s_reapply) break;
            uint32_t el = now - start, dwell = (uint32_t)s_dwell_s[p] * 1000;
            if (el >= dwell) {
                bool mid_packet = act && now - act < PRESETS[p].hold_ms && el < dwell + 3000;
                if (!mid_packet) break;
            }
        }
        if (s_dwell_s[p ^ 1]) p ^= 1;
    }
}

bool lora_start(bool (*clock_ok_fn)(void)) {
    if (s_task) return true;
    s_clock_ok = clock_ok_fn;
    static const int CAPS[] = { CONFIG_WARDRIVEESP_LORA_MAX_NODES, 96, 48 };
    for (size_t k = 0; k < sizeof(CAPS) / sizeof(CAPS[0]) && !s_nodes; k++) {
        s_nodes = heap_caps_calloc((size_t)CAPS[k], sizeof(lnode_t), MALLOC_CAP_8BIT);
        if (s_nodes) {
            s_dirty = calloc((size_t)CAPS[k], 1);
            if (!s_dirty) { free(s_nodes); s_nodes = NULL; continue; }
            s_cap = CAPS[k];
        }
    }
    if (!s_nodes) { FAIL("NO MEMORY"); ESP_LOGW(TAG, "no memory for the node table"); return false; }
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock || !radio_init()) {
        ESP_LOGW(TAG, "LoRa radio not started");
        return false;
    }
    store_open();
    if (xTaskCreate(lora_task, "wd_lora", 4096, NULL, 3, &s_task) != pdPASS) { FAIL("NO TASK"); s_task = NULL; return false; }
    s_up = true;
    ESP_LOGI(TAG, "listening: Meshtastic %us / MeshCore %us, table %d nodes", s_dwell_s[0], s_dwell_s[1], s_cap);
    return true;
}

bool lora_running(void) { return s_up; }

// Display-safe ASCII: multi-byte characters become '?'.
static void ascii(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    for (const unsigned char *s = (const unsigned char *)src; *s && o + 1 < cap; s++) {
        if (*s < 0x80) dst[o++] = (char)*s;
        else if ((*s & 0xC0) != 0x80) dst[o++] = '?';
    }
    dst[o] = '\0';
}

void lora_get_stats(lora_stats_t *st) {
    memset(st, 0, sizeof(*st));
    st->built = true;
    strlcpy(st->fail, s_fail, sizeof(st->fail));
    st->up = s_up;
    st->paused = s_paused;
    st->listening = s_listen;
    st->packets = s_pkts;
    st->packets_mt = s_pkts_net[0];
    st->packets_mc = s_pkts_net[1];
    st->crc_errors = s_crc;
    st->stored = s_stored;
    if (!s_up) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_cap; i++) {
        const lnode_t *n = &s_nodes[i];
        if (!n->type) continue;
        st->nodes++;
        if (n->type == T_MT) st->mt++; else st->mc++;
        if (ready(n)) st->ready++;
    }
    if (s_last >= 0 && s_nodes[s_last].type) {
        const lnode_t *n = &s_nodes[s_last];
        char idb[12];
        if (n->name[0]) ascii(st->last_name, sizeof(st->last_name), n->name);
        else { snprintf(idb, sizeof(idb), "!%02x%02x%02x%02x", n->id[0], n->id[1], n->id[2], n->id[3]);
               ascii(st->last_name, sizeof(st->last_name), idb); }
        st->last_type = n->type == T_MT ? 'M' : 'C';
        st->last_rssi = n->rssi;
        st->last_age_s = (now_ms() - s_last_ms) / 1000;
    }
    xSemaphoreGive(s_lock);
}

// ============================================================ commands

static int fmt_e7(char *b, size_t cap, int32_t v) {
    int64_t x = v;
    bool neg = x < 0;
    if (neg) x = -x;
    return snprintf(b, cap, "%s%ld.%07ld", neg ? "-" : "", (long)(x / 10000000), (long)(x % 10000000));
}

static int json_str(char *b, size_t cap, const char *s) {
    size_t o = 0;
    if (cap < 3) return 0;
    b[o++] = '"';
    for (; *s && o + 3 < cap; s++) {
        if (*s == '"' || *s == '\\') { b[o++] = '\\'; b[o++] = *s; }
        else b[o++] = *s;   // name_copy already turned control characters into spaces
    }
    b[o++] = '"';
    b[o] = '\0';
    return (int)o;
}

static void node_json(const lnode_t *n, char *b, size_t cap) {
    char id[20], lat[16], lon[16], nm[90], key[68] = "";
    if (n->type == T_MT) snprintf(id, sizeof(id), "%02x%02x%02x%02x", n->id[0], n->id[1], n->id[2], n->id[3]);
    else {
        for (int k = 0; k < 8; k++) snprintf(id + k * 2, 3, "%02x", n->id[k]);
        for (int k = 0; k < 32; k++) snprintf(key + k * 2, 3, "%02x", n->key[k]);
    }
    fmt_e7(lat, sizeof(lat), n->lat_e7);
    fmt_e7(lon, sizeof(lon), n->lon_e7);
    json_str(nm, sizeof(nm), n->name);
    const char *role = n->type == T_MT ? MT_ROLES[n->role < 13 ? n->role : 0] : MC_ROLES[n->role <= 4 ? n->role : 0];
    int s = n->snr4, sa = s < 0 ? -s : s;
    int o = snprintf(b, cap,
        "WD:LN {\"net\":\"%s\",\"id\":\"%s\",\"role\":\"%s\",\"name\":%s,\"has_name\":%d,\"has_pos\":%d,"
        "\"lat\":%s,\"lon\":%s,\"rssi\":%d,\"snr\":%s%d.%02d,\"hops\":%d,\"path_len\":%d,"
        "\"first_seen\":%lu,\"last_seen\":%lu,\"heard\":%u",
        n->type == T_MT ? "meshtastic" : "meshcore", id, role, nm, (n->flags & NF_NAME) ? 1 : 0,
        (n->flags & NF_POS) ? 1 : 0, lat, lon, n->rssi, s < 0 ? "-" : "", sa / 4, (sa % 4) * 25,
        n->hops == 0xFF ? -1 : n->hops, n->path_len, (unsigned long)((n->flags & NF_TIME) ? n->first_seen : 0),
        (unsigned long)n->last_seen, n->heard);
    if (o > 0 && (size_t)o < cap && key[0]) o += snprintf(b + o, cap - o, ",\"public_key\":\"%s\"", key);
    if (o > 0 && (size_t)o < cap) snprintf(b + o, cap - o, "}");
}

static void status_line(lora_emit_fn emit, void *ctx) {
    lora_stats_t st;
    lora_get_stats(&st);
    char b[256];
    snprintf(b, sizeof(b), "WD:LORA up=%d listen=%s nodes=%u mt=%u mc=%u ready=%u pkts=%lu pkts_mt=%lu pkts_mc=%lu crc=%lu split=%u,%u "
             "store=%s clock=%d fem=%s dropped=%lu", st.up ? 1 : 0,
             st.paused ? "off" : st.listening == 'M' ? "meshtastic" : st.listening == 'C' ? "meshcore" : "none",
             st.nodes, st.mt, st.mc, st.ready, (unsigned long)st.packets, (unsigned long)st.packets_mt,
             (unsigned long)st.packets_mc, (unsigned long)st.crc_errors, s_dwell_s[0],
             s_dwell_s[1], st.stored ? "flash" : "ram", clock_ok() ? 1 : 0, s_kct ? "kct8103l" : "gc1109",
             (unsigned long)s_dropped);
    emit(b, ctx);
}

void lora_cmd(const char *arg, lora_emit_fn emit, void *ctx) {
    while (arg && *arg == ' ') arg++;
    if (!s_up) {
        char b[80];
        snprintf(b, sizeof(b), "WD:LORA up=0 fail=%s", s_fail[0] ? s_fail : "not started");
        emit(b, ctx);
        return;
    }
    if (!arg || !*arg || !strcmp(arg, "status")) { status_line(emit, ctx); return; }
    if (!strcmp(arg, "dump")) {
        char b[384];
        int count = 0;
        for (int i = 0; i < s_cap; i++) if (s_nodes[i].type) count++;
        snprintf(b, sizeof(b), "WD:LORA dump nodes=%d now=%lu up=%lu clock=%d", count,
                 (unsigned long)(clock_ok() ? time(NULL) : 0), (unsigned long)up_s(), clock_ok() ? 1 : 0);
        emit(b, ctx);
        int sent = 0;
        for (int i = 0; i < s_cap; i++) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            lnode_t n = s_nodes[i];
            xSemaphoreGive(s_lock);
            if (!n.type) continue;
            node_json(&n, b, sizeof(b));
            emit(b, ctx);
            sent++;
        }
        snprintf(b, sizeof(b), "WD:LORA end nodes=%d", sent);
        emit(b, ctx);
        return;
    }
    if (!strcmp(arg, "clear")) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        memset(s_nodes, 0, sizeof(lnode_t) * (size_t)s_cap);
        memset(s_dirty, 0, (size_t)s_cap);
        s_last = -1;
        s_dropped = 0;
        xSemaphoreGive(s_lock);
        if (s_stored) {
            nvs_erase_all(s_nvs);
            uint32_t split = (uint32_t)s_dwell_s[0] << 16 | s_dwell_s[1];
            nvs_set_u32(s_nvs, "split", split);
            nvs_commit(s_nvs);
        }
        emit("WD:LORA cleared", ctx);
        return;
    }
    if (!strcmp(arg, "recent")) {
        char b[160];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int n = s_recent_count;
        rpkt_t copy[RECENT_N];
        for (int k = 0; k < n; k++) copy[k] = s_recent[(s_recent_next - n + k + RECENT_N) % RECENT_N];
        xSemaphoreGive(s_lock);
        snprintf(b, sizeof(b), "WD:LORA recent n=%d", n);
        emit(b, ctx);
        uint32_t now = now_ms();
        for (int k = n - 1; k >= 0; k--) {   // newest first
            const rpkt_t *r = &copy[k];
            int sn = r->snr4, sa = sn < 0 ? -sn : sn;
            snprintf(b, sizeof(b), "WD:LORA pkt ago=%lus net=%s rssi=%d snr=%s%d.%02d len=%u %s",
                     (unsigned long)((now - r->ms) / 1000), r->net == 'M' ? "meshtastic" : "meshcore", r->rssi,
                     sn < 0 ? "-" : "", sa / 4, (sa % 4) * 25, r->len, r->desc);
            emit(b, ctx);
        }
        snprintf(b, sizeof(b), "WD:LORA end recent");
        emit(b, ctx);
        return;
    }
    if (!strcmp(arg, "save")) { store_flush(); status_line(emit, ctx); return; }
    if (!strcmp(arg, "off")) { s_paused = true; status_line(emit, ctx); return; }
    if (!strcmp(arg, "on")) { s_paused = false; s_reapply = true; status_line(emit, ctx); return; }
    if (!strncmp(arg, "split", 5)) {
        unsigned a = 0, c = 0;
        if (sscanf(arg + 5, "%u %u", &a, &c) != 2 || a > 600 || c > 600 || (!a && !c)) {
            emit("WD:LORA error=usage (lora split <meshtastic s> <meshcore s>, 0-600 each)", ctx);
            return;
        }
        s_dwell_s[0] = (uint16_t)a;
        s_dwell_s[1] = (uint16_t)c;
        s_reapply = true;
        if (s_stored) { nvs_set_u32(s_nvs, "split", (uint32_t)a << 16 | c); nvs_commit(s_nvs); }
        status_line(emit, ctx);
        return;
    }
    emit("WD:LORA error=usage (lora [status|dump|recent|clear|save|on|off|split <mt_s> <mc_s>])", ctx);
}

#else   // no LoRa in this build

#include "lora.h"
#include <string.h>
bool lora_start(bool (*clock_ok)(void)) { (void)clock_ok; return false; }
bool lora_running(void) { return false; }
void lora_get_stats(lora_stats_t *st) { memset(st, 0, sizeof(*st)); }
void lora_cmd(const char *arg, lora_emit_fn emit, void *ctx) { (void)arg; emit("WD:LORA up=0 (not in this build)", ctx); }

#endif
