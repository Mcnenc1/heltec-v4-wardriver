// Display + touch setup for the "Cheap Yellow Display" (Sunton ESP32-2432S028 family).
//   default build  : ESP32-2432S028R, ILI9341 panel (single micro-USB)
//   -D CYD_ST7789  : dual-USB (USB-C + micro-USB) CYD, ST7789 panel
//   -D CYD_INVERT=1: flip colour inversion if the colours look like a photo negative
//                    (it can also be toggled on the device: hold the title bar for 2 s)
// SPDX-License-Identifier: MIT
#pragma once
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#ifndef CYD_INVERT
#ifdef CYD_ST7789
#define CYD_INVERT 1          // the dual-USB CYD's ST7789 panel needs inversion on
#else
#define CYD_INVERT 0
#endif
#endif
#define CYD_PIN_BL 21

class LGFX_CYD : public lgfx::LGFX_Device {
#ifdef CYD_ST7789
  lgfx::Panel_ST7789 _panel;
#else
  lgfx::Panel_ILI9341 _panel;
#endif
  lgfx::Bus_SPI _bus;
  lgfx::Touch_XPT2046 _touch;

 public:
  LGFX_CYD() {
    {  // display on HSPI
      auto cfg = _bus.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 14;
      cfg.pin_mosi = 13;
      cfg.pin_miso = 12;
      cfg.pin_dc = 2;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = 15;
      cfg.pin_rst = -1;
      cfg.pin_busy = -1;
      cfg.memory_width = 240;
      cfg.memory_height = 320;
      cfg.panel_width = 240;
      cfg.panel_height = 320;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = true;
      cfg.invert = CYD_INVERT;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      _panel.config(cfg);
    }
    // Backlight (GPIO21) is driven straight HIGH in setup(): no PWM/LEDC, one less thing that can leave it dark.
    {  // XPT2046 touch on its own SPI pins (VSPI)
      auto cfg = _touch.config();
      cfg.x_min = 300;
      cfg.x_max = 3900;
      cfg.y_min = 200;
      cfg.y_max = 3700;
      cfg.pin_int = 36;
      cfg.bus_shared = false;
      cfg.offset_rotation = 0;
      cfg.spi_host = SPI3_HOST;
      cfg.freq = 1000000;
      cfg.pin_sclk = 25;
      cfg.pin_mosi = 32;
      cfg.pin_miso = 39;
      cfg.pin_cs = 33;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};
