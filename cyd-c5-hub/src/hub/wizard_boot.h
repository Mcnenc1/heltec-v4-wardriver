// CYD C5 Hub - boot animation: the Wardriver Wizard.
// He dances on a night street with Wi-Fi beaming from his staff, casts a spell, warps you into 8-bit outer space,
// and floats there while his three C5 satellites (N1-N3) orbit him. Original pixel art. Tap to skip.
// Renders into a 16-colour paletted full-screen sprite (38 KB) so there's no flicker.
// SPDX-License-Identifier: MIT
#pragma once
#include <math.h>
#include "lgfx_cyd.h"

// Generated from the pixel-art frames (24 x 27). One char per pixel, '.' = transparent.
static const char *const WIZ_IDLE[27] = {
  "..........KK............",
  ".........KHHK...........",
  "........KHYHK...........",
  "........KHHHK...........",
  ".......KHHHHHK..........",
  ".......KHHhHHK..........",
  "......KHHHHHhHK.....KK..",
  "......KHYHHHhHK....KoOK.",
  "....KKKKKKKKKKKKK..KOOK.",
  "...KhhhhhhhhhhhhhK..KK..",
  "....KKKKKKKKKKKKK...KT..",
  "......KSSSSSSSK.....KT..",
  "......KSESSSESK.....KT..",
  "......KSSSsSSSK.....KT..",
  ".....KWWWWWWWWWK....KT..",
  "....KBKWWwWWwWKBK..KSSK.",
  "...KBBBKWWWWWKBBBKKSSK..",
  "...KBBBBKWwWKBBYBBBKT...",
  "...KSSKBBKWKBBBYBBKKT...",
  "...KSSKBBBBBBBYBBK..KT..",
  "....KK.KBBBBBBYBBK..KT..",
  ".......KBbBBBYBBbK..KT..",
  "......KBBbBBBYBbBBK.KT..",
  "......KBbBBBBYBBbBK.KT..",
  ".....KbBBBBBBYBBBBbKKT..",
  ".....KKKKKKKKKKKKKKK.K..",
  "......KKKKK...KKKKK.....",
};
static const char *const WIZ_WAVE[27] = {
  "..........KK............",
  ".........KHHK...........",
  "........KHYHK...........",
  "........KHHHK...........",
  ".......KHHHHHK..........",
  ".......KHHhHHK......KK..",
  "......KHHHHHhHK....KoOK.",
  "......KHYHHHhHK....KOOK.",
  "....KKKKKKKKKKKKK...KK..",
  "...KhhhhhhhhhhhhhK..KT..",
  "..KSKKKKKKKKKKKKK...KT..",
  ".KSSK.KSSSSSSSK.....KT..",
  ".KSSK.KSESSSESK.....KT..",
  "..KBK.KSSSsSSSK.....KT..",
  "..KBBKWWWWWWWWWK....KT..",
  "...KBBKWWwWWwWKBK..KSSK.",
  "...KBBBKWWWWWKBBBKKSSK..",
  "....KBBBKWwWKBBYBBBKT...",
  ".....KBBBKWKBBBYBBKKT...",
  "......KBBBBBBBYBBK..KT..",
  ".......KBBBBBBYBBK..KT..",
  ".......KBbBBBYBBbK..KT..",
  "......KBBbBBBYBbBBK.KT..",
  "......KBbBBBBYBBbBK.KT..",
  ".....KbBBBBBBYBBBBbKKT..",
  ".....KKKKKKKKKKKKKKK.K..",
  ".....KKKKK....KKKKK.....",
};
static const char *const WIZ_CAST[27] = {
  "..........KK.........KK.",
  ".........KHHK.......KoOK",
  "........KHYHK.......KOOK",
  "........KHHHK........KK.",
  ".......KHHHHHK.......KT.",
  ".......KHHhHHK.......KT.",
  "......KHHHHHhHK.....KSSK",
  "......KHYHHHhHK.....KSSK",
  "....KKKKKKKKKKKKK..KBKT.",
  "...KhhhhhhhhhhhhhK.KBKT.",
  "..KSKKKKKKKKKKKKK.KBK.T.",
  ".KSSK.KSSSSSSSK..KBBK.T.",
  ".KSSK.KSESSSESK..KBK..T.",
  "..KBK.KSSSMSSSK.KBBK..T.",
  "..KBBKWWWWWWWWWKBBK...T.",
  "...KBBKWWwWWwWKBBK....T.",
  "...KBBBKWWWWWKBBBK....T.",
  "....KBBBKWwWKBBYBK....T.",
  ".....KBBBKWKBBBYBK....T.",
  "......KBBBBBBBYBBK....T.",
  ".......KBBBBBBYBBK....T.",
  ".......KBbBBBYBBbK....T.",
  "......KBBbBBBYBbBBK...T.",
  "......KBbBBBBYBBbBK...T.",
  ".....KbBBBBBBYBBBBbK..T.",
  ".....KKKKKKKKKKKKKKK..K.",
  "....KKKK......KKKK......",
};
struct WizColor { char c; uint8_t r, g, b; };
static const WizColor WIZ_PAL[] = {
  {'K', 24, 18, 40},
  {'H', 124, 58, 237},
  {'h', 76, 29, 149},
  {'Y', 250, 204, 21},
  {'S', 253, 186, 140},
  {'s', 214, 130, 100},
  {'W', 241, 245, 249},
  {'w', 170, 182, 200},
  {'B', 37, 99, 235},
  {'b', 30, 58, 138},
  {'T', 150, 95, 45},
  {'O', 34, 211, 238},
  {'o', 224, 252, 255},
  {'E', 24, 18, 40},
  {'M', 190, 60, 60},
};

namespace wizboot {

// ---- 16-colour palette
enum : uint8_t { P_SPACE, P_OUT, P_HAT, P_HATD, P_GOLD, P_SKIN, P_SKIND, P_WHITE, P_GRAY, P_BLUE, P_NAVY, P_BROWN,
                 P_CYAN, P_DIM, P_GREEN, P_RED };
static const uint8_t PAL[16][3] = {{8,10,28},{24,18,40},{124,58,237},{76,29,149},{250,204,21},{253,186,140},
  {214,130,100},{241,245,249},{140,150,170},{37,99,235},{30,58,138},{150,95,45},{34,211,238},{40,46,90},
  {34,197,94},{239,68,68}};
static uint8_t cmap(char c) {
  switch (c) {
    case 'K': case 'E': return P_OUT; case 'H': return P_HAT; case 'h': return P_HATD; case 'Y': return P_GOLD;
    case 'S': return P_SKIN; case 's': return P_SKIND; case 'W': case 'o': return P_WHITE; case 'w': return P_GRAY;
    case 'B': return P_BLUE; case 'b': return P_NAVY; case 'T': return P_BROWN; case 'O': return P_CYAN;
    case 'M': return P_RED; default: return P_SPACE;
  }
}
static const char *const *const FRAMES[3] = {WIZ_IDLE, WIZ_WAVE, WIZ_CAST};
static const uint8_t ORB[3][2] = {{21, 7}, {21, 6}, {22, 1}};
static const char *const SAT[5] = {".....F.....", ".....8.....", "CCCC888CCCC", "CcCc8W8cCcC", "CCCC888CCCC"};

struct Step { uint8_t pose, mirror, hop; };
static const Step SEQ[] = {{0,0,0},{0,0,1},{1,0,0},{1,0,1},{0,1,0},{0,1,1},{1,1,0},{1,1,1},{0,0,0},{1,0,1},{0,0,0},{1,0,0}};
static const int N_GROUND = sizeof(SEQ) / sizeof(SEQ[0]), N_CAST = 7, N_WARP = 12, N_SPACE = 34;
static const int TOTAL = N_GROUND + N_CAST + N_WARP + N_SPACE;
static const int W = 320, H = 240, FRAME_MS = 100;

struct Rng { uint32_t v; int operator()(int n) { v = (v * 1103515245u + 12345u) & 0x7fffffff; return (v >> 16) % n; } };
struct Part { float x, y, vx, vy; int8_t life; uint8_t gold; };

static LGFX_Sprite *S;
static int16_t stars[40][3], space[70][3], land[9][3], build[24][3];
static int n_build = 0;
static float warp[70][2];
static Part parts[64];
static int n_parts = 0;

static void rect(int x, int y, int w, int h, uint8_t c) { S->fillRect(x, y, w, h, c); }
static void wizard(int pose, bool mirror, int x0, int y0, int sc) {
  const char *const *f = FRAMES[pose];
  for (int y = 0; y < 27; y++)
    for (int x = 0; x < 24; x++) {
      char c = f[y][x];
      if (c == '.') continue;
      int xx = mirror ? 23 - x : x;
      rect(x0 + xx * sc, y0 + y * sc, sc, sc, cmap(c));
    }
}
static void satellite(int x0, int y0, int sc, bool blink) {
  for (int y = 0; y < 5; y++)
    for (int x = 0; x < 11; x++) {
      char c = SAT[y][x];
      if (c == '.') continue;
      uint8_t col = c == 'C' ? P_CYAN : c == 'c' ? P_BLUE : c == '8' ? P_GRAY : c == 'W' ? P_WHITE : (blink ? P_RED : P_DIM);
      rect(x0 + x * sc, y0 + y * sc, sc, sc, col);
    }
}
static void wifi_arcs(int cx, int cy, int phase, uint8_t col, bool mirror) {
  for (int k = 0; k < 3; k++) {
    int r = 6 + ((phase + k * 3) % 9) * 3;
    for (int a = -70; a < -10; a += 4) {
      float t = a * (float)M_PI / 180.f;
      float dx = r * cosf(t);
      if (mirror) dx = -dx;
      int x = (int)(cx + dx), y = (int)(cy + r * sinf(t));
      S->drawPixel(x, y, col);
      S->drawPixel(x + 1, y, col);
    }
  }
}
static void sparkles(float cx, float cy, Rng &rng) {
  for (int k = 0; k < 6 && n_parts < 64; k++)
    parts[n_parts++] = {cx, cy, (float)(rng(13) - 6), (float)-(rng(6) + 3), 8, (uint8_t)rng(2)};
  int keep = 0;
  for (int i = 0; i < n_parts; i++) {
    Part &p = parts[i];
    p.x += p.vx; p.y += p.vy; p.vy += 0.6f; p.life--;
    if (p.life <= 0) continue;
    uint8_t c = p.gold ? P_GOLD : P_CYAN;
    int s = p.life > 4 ? 3 : p.life > 2 ? 2 : 1;
    rect((int)p.x - s, (int)p.y, 2 * s + 1, 1, c);
    rect((int)p.x, (int)p.y - s, 1, 2 * s + 1, c);
    parts[keep++] = p;
  }
  n_parts = keep;
}

/// Night street: returns the orb position.
static void ground(int i, int pose, bool mirror, bool hop, int &cx, int &cy) {
  rect(0, 0, W, H, P_SPACE);
  for (auto &s : stars) rect(s[0], s[1], 2, 2, (i + s[2]) % 4 == 0 ? P_WHITE : P_DIM);
  S->fillCircle(268, 40, 16, P_GRAY); S->fillCircle(262, 36, 4, P_DIM); S->fillCircle(274, 46, 3, P_DIM);
  const int gy = 190;
  for (int b = 0; b < n_build; b++) {
    int bx = build[b][0], bw = build[b][1], bh = build[b][2];
    rect(bx, gy - bh, bw, bh, P_DIM);
    for (int wy = gy - bh + 6; wy < gy - 6; wy += 9)
      for (int wx = bx + 4; wx < bx + bw - 5; wx += 7)
        if ((wx * 7 + wy * 3 + bx) % 5 < 2) rect(wx, wy, 3, 4, P_GOLD);
  }
  rect(0, gy, W, H - gy, P_OUT); rect(0, gy, W, 2, P_GRAY);
  int off = (i * 6) % 40;
  for (int dx = -40; dx < W; dx += 40) rect(dx + off, gy + 24, 20, 3, P_GOLD);
  const int sc = 5, x0 = 70, y0 = gy - 27 * sc - (hop ? 8 : 0);
  wizard(pose, mirror, x0, y0, sc);
  int ox = ORB[pose][0]; if (mirror) ox = 23 - ox;
  cx = x0 + ox * sc + 2; cy = y0 + ORB[pose][1] * sc + 2;
}

static void text(const char *s, int x, int y, uint8_t col, bool big) {
  S->setFont(big ? (const lgfx::IFont *)&fonts::FreeSansBold18pt7b : (const lgfx::IFont *)&fonts::Font2);
  S->setTextDatum(middle_center);
  S->setTextColor(col);
  S->drawString(s, x, y);
}

static void render(int i, Rng &prng) {
  if (i < N_GROUND) {
    Step s = SEQ[i];
    int cx, cy;
    ground(i, s.pose, s.mirror, s.hop, cx, cy);
    wifi_arcs(cx, cy, i, P_CYAN, s.mirror);
    text("WARDRIVER WIZARD", W / 2, 14, P_GOLD, false);
  } else if (i < N_GROUND + N_CAST) {
    int k = i - N_GROUND, cx, cy;
    ground(i, 2, false, k % 2, cx, cy);
    sparkles(cx, cy, prng);
    wifi_arcs(cx, cy, i, P_GOLD, false);
    if (k == N_CAST - 1) rect(0, 0, W, H, P_WHITE);   // the spell lands
  } else if (i < N_GROUND + N_CAST + N_WARP) {
    int k = i - N_GROUND - N_CAST;
    rect(0, 0, W, H, P_SPACE);
    for (auto &st : warp) {
      float a = st[0], d0 = st[1], d = d0 * 1.35f + 2;
      st[1] = d;
      float x0 = 160 + cosf(a) * d0, y0 = 118 + sinf(a) * d0 * 0.8f;
      float x1 = 160 + cosf(a) * d, y1 = 118 + sinf(a) * d * 0.8f;
      int n = (int)fmaxf(fabsf(x1 - x0), fabsf(y1 - y0)) + 1;
      for (int t = 0; t < n; t++) S->drawPixel((int)(x0 + (x1 - x0) * t / n), (int)(y0 + (y1 - y0) * t / n), t > n / 2 ? P_WHITE : P_CYAN);
      if (d > 260) st[1] = 2 + prng(10);
    }
    wizard(2, false, 160 - 48, 118 - 54 + (k % 2), 4);
    text("WHOOOSH", W / 2, 214, P_CYAN, true);
  } else {
    int k = i - N_GROUND - N_CAST - N_WARP;
    rect(0, 0, W, H, P_SPACE);
    for (auto &s : space) {
      int p = s[2];
      uint8_t c = (k + p) % 5 == 0 ? P_WHITE : (p % 2 ? P_GRAY : P_DIM);
      rect(s[0], s[1], 1 + (p == 3), 1 + (p == 3), c);
    }
    const int ex = 46, ey = 236, er = 78;                 // Earth, bottom left
    S->fillCircle(ex, ey, er + 3, P_CYAN);
    S->fillCircle(ex, ey, er, P_BLUE);
    for (auto &l : land) if (l[0] * l[0] + l[1] * l[1] < (er - l[2]) * (er - l[2])) S->fillCircle(ex + l[0], ey + l[1], l[2], P_GREEN);
    S->fillCircle(286, 34, 12, P_GRAY); S->fillCircle(282, 31, 3, P_DIM); S->fillCircle(290, 38, 2, P_DIM);
    int bob = (int)lroundf(sinf(k * 0.45f) * 4);
    int wx = 160 - 48, wy = 112 - 54 + bob;
    for (int a10 = 0; a10 < 628; a10 += 6) S->drawPixel((int)(160 + cosf(a10 / 100.f) * 118), (int)(106 + sinf(a10 / 100.f) * 34), P_DIM);
    struct Sat { float z, x, y; int n; } sats[3];
    for (int n = 0; n < 3; n++) {
      float ang = k * 0.16f + n * 2 * (float)M_PI / 3;
      sats[n] = {sinf(ang), 160 + cosf(ang) * 118, 112 + sinf(ang) * 34 - 6, n};
    }
    for (auto &s : sats) if (s.z < 0) satellite((int)s.x - 16, (int)s.y - 7, 3, (k + s.n) % 4 < 2);
    int pose = (k / 4) % 2 ? 1 : 0;
    wizard(pose, false, wx, wy, 4);
    wifi_arcs(wx + ORB[pose][0] * 4 + 2, wy + ORB[pose][1] * 4 + 2, k, P_CYAN, false);
    for (auto &s : sats) if (s.z >= 0) satellite((int)s.x - 16, (int)s.y - 7, 3, (k + s.n) % 4 < 2);
    for (auto &s : sats) {
      char b[4]; snprintf(b, sizeof(b), "N%d", s.n + 1);
      text(b, (int)s.x, (int)s.y + 16, s.z >= 0 ? P_GOLD : P_GRAY, false);
    }
    text("WARDRIVER WIZARD", W / 2, 10, P_GOLD, false);
    if (k > 6) {
      char t[8] = {0};
      int n = (k - 6) / 2; if (n > 6) n = 6;
      strncpy(t, "C5 HUB", n);
      text(t, W / 2, 214, P_CYAN, true);
    }
  }
}

/// Plays the boot animation. Returns true if it was skipped with a tap.
static bool play(LGFX_CYD &tft) {
  LGFX_Sprite spr(&tft);
  spr.setColorDepth(4);
  if (!spr.createSprite(W, H)) { Serial.println("wizard: no memory for the frame buffer, skipping"); return false; }
  spr.createPalette();
  for (int c = 0; c < 16; c++) spr.setPaletteColor(c, PAL[c][0], PAL[c][1], PAL[c][2]);
  S = &spr;

  Rng r{12345};
  for (auto &s : stars) { s[0] = r(W); s[1] = r(150); s[2] = r(4); }
  n_build = 0;
  for (int x = 0; x < W && n_build < 24;) { int w = 18 + r(26), h = 30 + r(60); build[n_build][0] = x; build[n_build][1] = w; build[n_build][2] = h; n_build++; x += w + 2; }
  r(1000);
  for (auto &s : warp) { s[0] = r(628) / 100.f; s[1] = 2 + r(30); }
  for (auto &s : space) { s[0] = r(W); s[1] = r(H); s[2] = r(4); }
  for (auto &l : land) { l[0] = r(140) - 70; l[1] = r(140) - 70; l[2] = 6 + r(14); }
  n_parts = 0;
  Rng prng{999};

  bool skipped = false;
  for (int i = 0; i < TOTAL; i++) {
    uint32_t t0 = millis();
    render(i, prng);
    spr.pushSprite(0, 0);
    int32_t tx, ty;
    if (i > 3 && tft.getTouch(&tx, &ty)) { skipped = true; break; }
    int left = FRAME_MS - (int)(millis() - t0);
    if (left > 0) delay(left);
  }
  if (!skipped) delay(700);
  spr.deleteSprite();
  S = nullptr;
  return skipped;
}

}  // namespace wizboot
