# CYD + C5 cluster: a dual-band wardriver with a touchscreen

A Cheap Yellow Display (ESP32-2432S028) runs **three ESP32-C5 boards** as one 2.4 + 5 GHz wardriver.

- **The C5s:** they do the scanning and send what they find to the CYD wirelessly over ESP-NOW.
- **The CYD:** shows everything on its touchscreen and passes it to **Wardrive Go**. To the app the CYD is a single
  WardriveESP board, so the iPhone GPS-tags every network from all three radios and handles the uploads, the same
  way it does for the Heltec.

```
 C5 #1  2.4 GHz 1-11      ─┐
 C5 #2  5 GHz 36-64        ├─ ESP-NOW (ch 1) ─►  CYD hub  ─► BLE ─► iPhone (Wardrive Go) ─► WiGLE / WDGWars
 C5 #3  5 GHz 100-165     ─┘                     touchscreen          GPS-stamps every network
```

Splitting the channels gives each radio a third of the sweep, so it comes back to each channel about three
times as often as a single board would. You catch more networks per mile, especially at driving speed.

![Wardriver Wizard boot animation](docs/wardriver-wizard-boot.gif)

*On boot, the Wardriver Wizard dances on a night street, casts a spell, and warps to 8-bit space while his three
C5 satellites (N1-N3) orbit him. Tap to skip.*

## Parts

| Part | Notes |
|---|---|
| CYD, ESP32-2432S028 | Built and tested on the **dual-USB** version (USB-C + micro-USB, XH-32S module, ST7789 screen). The original single micro-USB ILI9341 version has its own image |
| 3x ESP32-C5 dev boards | Built on DOIT "ESPC5-32" boards (`ESP32-C5-KITC-A V1.2` on the silkscreen). Any ESP32-C5 board works. The status LED code assumes the WS2812 on GPIO27 |
| Protoboard (optional) | A Flipper Zero ProtoBoard, or any 9 x 15 cm (90 x 150 mm) perfboard, as the 5V/GND power strip |
| Power | A USB power bank, **or** 2x 18650 + a 5V buck converter (see [Power](#power)) |
| Female-female jumpers | 3 red + 3 black, or a spliced Y lead |

## Wiring

The C5s need **power only**: 5V and GND. They have no data wires, because ESP-NOW is wireless.

On these C5 boards, **5V** is on the header that starts with **3V3**, third pin from the USB end (NC, G, 5V counting
up). **G** is the pin right below 5V. Never put 5V on the 3V3 pin.

```
              ┌──────────── 5V rail (protoboard strip / spliced Y) ─────────────┐
 C5 #1 5V ────┤                                                                  ├──── CYD P1 VIN
 C5 #2 5V ────┤                                                                  │
 C5 #3 5V ────┘                                                                  │
              ┌──────────── GND rail ───────────────────────────────────────────┐│
 C5 #1 G  ────┤                                                                  ├──── CYD P1 GND
 C5 #2 G  ────┤                                                                  │
 C5 #3 G  ────┘                                                                  │
                                        power in: 5V + GND (power bank or buck) ─┘
```

- **The CYD's P1 connector** is the 4-pin JST 1.25 next to the USB ports, marked **VIN · TX · RX · GND**. Use
  only VIN and GND.
- **Ground:** every board must share one ground.
- **No soldering:** plug a power bank into any one C5's USB-C port. Its 5V pin then feeds the rail and the other
  two boards. Power the CYD from a second output on the bank, or through P1.
- **Antennas:** plastic cases are fine. Keep each C5's black antenna tab at least 1 cm from the case walls, the
  battery and any wiring, and away from metal.

## Power

The whole cluster draws about **0.6 A at 5V (about 3 W)**.

**USB power bank:** a 10,000 mAh bank runs it for about 10-12 hours.

**2x 18650 in a two-wire holder:** the cells are usually **in series**, giving **7.4-8.4 V**. Do **not** connect
the holder straight to the boards.

```
18650 holder (+) ──► 2 A fuse ──► SWITCH ──► 5V buck IN+          buck OUT+ (5.0 V) ──► 5V rail
             (–) ────────────────────────► 5V buck IN–          buck OUT– ──────────► GND rail
```

- Measure the holder first. **6-8.4 V** means series: use a step-down (buck) converter such as a Mini560 5V.
  **3-4.2 V** means parallel: use a step-up (boost) converter.
- If the buck module is adjustable, set its output to **5.0-5.1 V** and measure it **before** connecting any board.
- Use protected, matching cells and keep the fuse. A 2S pack needs a **2S** charger or BMS, not a single-cell TP4056.
- Switch the battery off whenever a board is plugged into a computer.
- Runtime with two 3,000 mAh cells is about 6-7 hours.

## Flash it

| File | Flash to | Chip |
|---|---|---|
| [`bin/node_c5_factory.bin`](bin/node_c5_factory.bin) | **all three** C5 boards (the same image on each) | ESP32-C5 |
| [`bin/hub_cyd_st7789_factory.bin`](bin/hub_cyd_st7789_factory.bin) | dual-USB CYD (ST7789) | ESP32 |
| [`bin/hub_cyd_st7789_flipped_factory.bin`](bin/hub_cyd_st7789_flipped_factory.bin) | dual-USB CYD, screen turned 180° from boot | ESP32 |
| [`bin/hub_cyd_factory.bin`](bin/hub_cyd_factory.bin) | original single micro-USB CYD (ILI9341) | ESP32 |

Each image is **one file written at `0x0`**. Flash the `.bin` itself, never the zip. Other addresses (`0x1000`,
`0x10000`) leave the board in a reset loop that prints `invalid header: 0xffffffff`.

**macOS / Linux (recommended):**

```sh
python3 -m venv ~/esptool-env
source ~/esptool-env/bin/activate
pip install esptool
cd ~/Downloads
```

**CYD** (shows up as `/dev/cu.usbserial-*`):

```sh
esptool --chip esp32 -p /dev/cu.usbserial-10 -b 115200 write-flash 0x0 hub_cyd_st7789_factory.bin
```

**Each C5**, one at a time, with the battery or power bank disconnected. This finds the port by itself:

```sh
PORT=$(ls /dev/cu.usbmodem* /dev/cu.usbserial* /dev/cu.wchusbserial* 2>/dev/null | head -1); echo "Using $PORT"
esptool --chip esp32c5 -p "$PORT" -b 460800 write-flash 0x0 node_c5_factory.bin
```

- Each flash should end with **`Hash of data verified.`**
- If it fails to connect, hold **BOOT**, tap **RESET**, release BOOT and run it again.
- In a browser, [esptool-js](https://espressif.github.io/esptool-js/) also works. Set the baud rate to 115200 and
  type the address as `0x0`.

The node image **replaces stock WardriveESP** on the C5s. After that, Wardrive Go talks to the CYD instead of the
C5s. To go back, flash WardriveESP again from rocketgod.dev.

## Use it

1. **Power the CYD.** After the boot animation, the first boot asks you to tap the arrow in each corner to
   calibrate touch. To redo it, hold the screen while powering on.
2. **Power the C5s.** Each takes the next free slot, in the order they check in, with its own band:
   - NODE 1: 2.4 GHz 1-11
   - NODE 2: 5 GHz 36-64
   - NODE 3: 5 GHz 100-165

   The slots are saved.
3. **Open Wardrive Go** and turn on the Wi-Fi bridge. It links to the CYD as `WardriveESP-XXXX` and scanning
   starts. In the app, the whole cluster is **one board** whose channel list covers all three nodes.
4. **Don't tap "Update"** on the CYD's card in the app. That's a stock C5 update. The CYD refuses it.

### The screen

**DASH**
- Unique networks, 2.4 GHz / 5 GHz / open counts, new networks per minute
- A status dot for each node:
  - green: scanning
  - amber: idle
  - red: offline
- **START / STOP** for the whole cluster
- **hottest NN F:** the hottest C5 chip. Gray is normal, amber at 65 °C (149 °F), red at 80 °C (176 °F)

**NODES**, one card per C5:
- MAC tail, state, sweeps, APs in the last sweep (with the 5 GHz count), records received, chip temperature (°F)
- **Plan button:** tap to cycle the node's channels:
  - 2.4G 1-11
  - 5G 36-64
  - 5G 100-165
  - 5G all
  - 2.4G+5G
  - 2.4G 1-13
  - Off
- **ON/OFF:** takes that node out of the scan
- **ID:** blinks the node's LED white so you can match the card to the board

**LIST**
- The latest new networks: SSID, channel (cyan for 2.4 GHz, purple for 5 GHz), signal, security
- Open networks show in green

**Gestures**
- **Hold the bottom tab bar 2 s:** flip the screen 180°
- **Hold the title bar 2 s:** switch color inversion, if colors look like a photo negative

Both settings are saved.

### LEDs

**CYD**

| LED | Meaning |
|---|---|
| red, stays red | firmware started but froze before the display came up |
| blue | display up, radios starting (or the boot animation is playing) |
| green, then off | everything is up |

**C5 node**

| LED | Meaning |
|---|---|
| slow red blink | no hub heard (CYD off or out of range) |
| dim blue | linked to the hub, idle |
| green flicker | scanning (one flick per channel) |
| white blink | identify (ID button) |

## How it works

- **The hub:** stays on 2.4 GHz channel 1.
- **The nodes:** each sweeps its plan. Open channels get an active scan. Radar/DFS channels (52-144) are
  listen-only for 120 ms each.
- **Handoff:** about every 400 ms, a node hops to channel 1, sends its new finds to the hub (unicast and
  MAC-acknowledged, so anything missed is retried), and picks up its config: run, channel plan, identify.
- **Repeats:** a node re-reports an AP at most every 15 s, or sooner if it gets 8 dB stronger.
- **App link:** the hub sends Wardrive Go the same lines a WardriveESP board does (`WD:CAPS`, `WD:AP`,
  `WD:STATUS`, `WD:PLAN`, `WD:HEALTH`, protocol v1.6; see [PROTOCOL.md](../PROTOCOL.md)). It accepts
  `wdstream start/stop`, `ch ...`, `status`, `info`, `bye` and the rest.
- **Temperature:** the hottest C5's chip temperature goes to the app as `temp=` in `WD:HEALTH` every 15 s, and in
  the status beacon (byte 2) every 5 s while no phone is linked. Wardrive Go shows it on the board's card. The CYD's
  own ESP32 has no usable temperature sensor, so it isn't reported. `status` lists every node's temperature.
- **Not supported:** OTA, Bluetooth scanning and capture. The hub reports `ota=0 bt=0 cap=0`. Pair it with the
  Heltec V4 for Bluetooth.

## Build it yourself

The project uses [PlatformIO](https://platformio.org), pinned to pioarduino `55.03.313` (Arduino core 3.3 /
ESP-IDF 5.5). The newer IDF 6.x core leaves the CYD's screen dark. Libraries: LovyanGFX 1.3.1 and NimBLE-Arduino
2.6.0.

```sh
cd cyd-c5-hub
pio run -e node_c5                       # C5 nodes
pio run -e hub_cyd_st7789                # dual-USB CYD
pio run -e hub_cyd_st7789_flipped        # dual-USB CYD, flipped 180
pio run -e hub_cyd                       # single-USB CYD (ILI9341)
pio run -e hub_cyd_st7789 -t upload      # build + flash
```

| File | What's in it |
|---|---|
| `include/wh_proto.h` | ESP-NOW packets and channel plans shared by both images (change `HUB_CHANNEL` here, then rebuild **both**) |
| `src/node/node_main.cpp` | C5 scanner |
| `src/hub/hub_main.cpp` | hub: ESP-NOW, Wardrive Go BLE bridge, touch UI |
| `src/hub/lgfx_cyd.h` | CYD display and touch pins |
| `src/hub/wizard_boot.h` | the Wardriver Wizard boot animation (16-color paletted frame buffer, 38 KB) |

## Troubleshooting

| What you see | Fix |
|---|---|
| CYD screen dark, serial shows `invalid header: 0xffffffff` | The image was written at the wrong address, or a zip was flashed. Flash the `.bin` at `0x0` |
| CYD LED goes blue/green but the screen is white or garbled | Flash the other CYD image (ST7789 or ILI9341) |
| Node card stays "waiting for a C5" | That C5 still runs stock WardriveESP (it shows up in the app as its own board), or has no power |
| Node shows OFFLINE | Power or range. Nodes stop scanning by themselves 8 s after losing the hub |
| Node shows NO CHANNELS | The app limited the channels (`-ch`) and none of that node's plan is left. Pick another plan |
| Only 2.4 GHz networks | Only NODE 1 is running. Flash and power the other two, or set NODE 1's plan to `2.4G+5G` |
| `drop N` on the dashboard | The phone link couldn't keep up with a burst. Move the phone closer |
