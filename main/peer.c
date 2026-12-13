// Second board on a wire: the Heltec's side (receive only). See peer.h and C5LINK.md.
// SPDX-License-Identifier: MIT
#include "peer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/// The integer after ` key=` in s. False when absent or not a number.
static bool kv_int(const char *s, const char *key, long *out) {
    size_t kl = strlen(key);
    for (const char *p = s; (p = strstr(p, key)) != NULL; p += kl) {
        if ((p != s && p[-1] != ' ') || p[kl] != '=') continue;
        char *end;
        long v = strtol(p + kl + 1, &end, 10);
        if (end == p + kl + 1 || (*end != ' ' && *end != '*' && *end != '\0')) return false;
        *out = v;
        return true;
    }
    return false;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool peer_parse(const char *line, peer_rec_t *out) {
    const char *s = strstr(line, "WDPEER ");
    if (!s) return false;
    const char *star = strchr(s, '*');
    if (!star || hexval(star[1]) < 0 || hexval(star[2]) < 0) return false;
    uint8_t x = 0;
    for (const char *p = s; p < star; p++) x ^= (uint8_t)*p;
    if (x != (uint8_t)(hexval(star[1]) << 4 | hexval(star[2]))) return false;
    char body[200];
    size_t n = (size_t)(star - s);
    if (n >= sizeof(body)) return false;
    memcpy(body, s, n);
    body[n] = '\0';
    long v, link, scan, aps, a2, a5, best, bch, sweeps, seen, live, t;
    if (!kv_int(body, "v", &v) || v != 1) return false;
    if (!kv_int(body, "link", &link) || !kv_int(body, "scan", &scan) || !kv_int(body, "aps", &aps) ||
        !kv_int(body, "a2", &a2) || !kv_int(body, "a5", &a5) || !kv_int(body, "best", &best) ||
        !kv_int(body, "bch", &bch) || !kv_int(body, "sweeps", &sweeps) || !kv_int(body, "seen", &seen) ||
        !kv_int(body, "live", &live) || !kv_int(body, "t", &t))
        return false;
    if (aps < 0 || a2 < 0 || a5 < 0 || sweeps < 0 || seen < 0 || live < 0 || bch < 0 || bch > 255) return false;
    out->link = link != 0;
    out->scan = scan != 0;
    out->aps = (uint32_t)aps;
    out->a2 = (uint32_t)a2;
    out->a5 = (uint32_t)a5;
    out->best = best < -127 ? -127 : best > 0 ? 0 : (int)best;
    out->bch = (uint8_t)bch;
    out->sweeps = (uint32_t)sweeps;
    out->seen = (uint32_t)seen;
    out->live = (uint32_t)live;
    out->temp = t < -128 ? -128 : t > 127 ? 127 : (int)t;
    return true;
}

#ifndef PEER_HOST_TEST
#include "sdkconfig.h"
#endif
#if !defined(PEER_HOST_TEST) && CONFIG_WARDRIVEESP_HELTEC_V4_PEER   // the Heltec listens; a C5 only sends
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "display.h"
#include "rid.h"

#define PEER_UART UART_NUM_2

static const char *TAG = "peer";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_built;
static int s_gpio = -1;
static bool s_heard;
static uint32_t s_last_ms, s_lines, s_bad;
static peer_rec_t s_rec;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void line_in(const char *line) {
    if (strstr(line, "WDRID ")) {   // a drone the C5 heard (rid.c): a new one flashes DRONE
        if (rid_parse_line(line, now_ms()) == 2) display_alert("DRONE", 4000);
        return;
    }
    if (!strstr(line, "WDPEER ")) return;   // the C5's boot and log output shares the wire: not ours
    peer_rec_t r;
    bool ok = peer_parse(line, &r);
    portENTER_CRITICAL(&s_mux);
    if (ok) { s_rec = r; s_heard = true; s_last_ms = now_ms(); s_lines++; }
    else s_bad++;
    portEXIT_CRITICAL(&s_mux);
}

static void peer_task(void *arg) {
    (void)arg;
    char line[224];
    size_t li = 0;
    bool overflow = false;
    uint8_t buf[128];
    for (;;) {
        int n = uart_read_bytes(PEER_UART, buf, sizeof(buf), pdMS_TO_TICKS(200));
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\r' || c == '\n') {
                if (li && !overflow) { line[li] = '\0'; line_in(line); }
                li = 0;
                overflow = false;
            } else if (li < sizeof(line) - 1) {
                line[li++] = c;
            } else {
                overflow = true;
            }
        }
    }
}

bool peer_start(int rx_gpio, int baud) {
    s_built = true;
    s_gpio = rx_gpio;
    uart_config_t cfg = {
        .baud_rate = baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_driver_install(PEER_UART, 1024, 0, 0, NULL, 0) != ESP_OK) { ESP_LOGW(TAG, "UART2 unavailable"); return false; }
    uart_param_config(PEER_UART, &cfg);
    uart_set_pin(PEER_UART, UART_PIN_NO_CHANGE, rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    gpio_set_pull_mode(rx_gpio, GPIO_PULLUP_ONLY);   // no wire: the line idles high instead of picking up noise
    if (xTaskCreate(peer_task, "wd_peer", 4096, NULL, 3, NULL) != pdPASS) {
        uart_driver_delete(PEER_UART);
        ESP_LOGW(TAG, "task create failed");
        return false;
    }
    ESP_LOGI(TAG, "listening for a C5 on GPIO %d @ %d baud", rx_gpio, baud);
    return true;
}

void peer_get(peer_stats_t *st) {
    portENTER_CRITICAL(&s_mux);
    st->built = s_built;
    st->gpio = s_gpio;
    st->heard = s_heard;
    st->age_s = s_heard ? (now_ms() - s_last_ms) / 1000 : 0;
    st->lines = s_lines;
    st->bad = s_bad;
    st->rec = s_rec;
    portEXIT_CRITICAL(&s_mux);
}
#endif
