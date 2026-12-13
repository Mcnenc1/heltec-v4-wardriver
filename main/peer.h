// Second board on a wire (Heltec V4): a XIAO ESP32-C5 running WardriveESP with CONFIG_WARDRIVEESP_PEER_TX sends one
// status line after every Wi-Fi sweep (and every 5 s when idle) on its UART0 TX (D6, GPIO 11). The Heltec listens on
// one GPIO and shows what the C5 sees, 5 GHz included, on a screen page of its own. Receive only: nothing is ever
// sent back, so a wrong wire can't upset the C5. See C5LINK.md.
//
// The line (ASCII, CR LF, 115200 8N1, XOR checksum of everything between "WDPEER" and '*'):
//   WDPEER v=1 link=1 scan=1 aps=30 a2=21 a5=9 best=-41 bch=36 sweeps=12 seen=88 live=27 t=40*2B
// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     link;      // the C5 is linked to a phone (it only scans then)
    bool     scan;      // it's sweeping
    uint32_t aps;       // APs heard in its last sweep
    uint32_t a2, a5;    // of which on 2.4 GHz / on 5 GHz
    int      best;      // strongest AP in the last sweep, dBm (-127 = none)
    uint8_t  bch;       // and its channel
    uint32_t sweeps;    // sweeps since it linked
    uint32_t seen;      // unique APs since it booted
    uint32_t live;      // APs heard in the last 20-30 s
    int      temp;      // chip temperature, C (-128 = unknown)
} peer_rec_t;

typedef struct {
    bool       built;   // this firmware listens for a C5
    int        gpio;    // on this pin
    bool       heard;   // a good line arrived since boot
    uint32_t   age_s;   // seconds since the last good line
    uint32_t   lines;   // good lines
    uint32_t   bad;     // lines that started "WDPEER" but failed the checksum or didn't parse
    peer_rec_t rec;     // the last good line
} peer_stats_t;

/// Parses one line (no CR LF). True for a well-formed WDPEER line with a matching checksum.
bool peer_parse(const char *line, peer_rec_t *out);

/// Listens for the C5 on `rx_gpio` (UART2). False when the UART couldn't be set up.
bool peer_start(int rx_gpio, int baud);
void peer_get(peer_stats_t *st);
