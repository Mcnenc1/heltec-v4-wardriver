# Wardrive Machine for the Heltec WiFi LoRa 32 V4

Heltec V4 Wardriver that pairs smoothly to the Wardrive Go app.

This firmware turns a Heltec WiFi LoRa 32 V4 into a Wi-Fi and Bluetooth wardriving scanner for the iPhone. It is
a port of RocketGod's [WardriveESP](https://rocketgod.dev/WardriveESP/) 1.7.12 (MIT). It speaks the same Bluetooth
protocol, so the **Wardrive Go** iPhone app links to it with no pairing.

The phone supplies the GPS, the map and the uploads (WiGLE, **WDGWars** and Wardrift). The Heltec does the
scanning that an iPhone can't do: iOS has no Wi-Fi scanning API.

The Heltec also listens on its own **LoRa** radio for Meshtastic and MeshCore nodes, keeps them in flash, and
`tools/lora_upload.py` sends them to WDGWars. See [LORA.md](LORA.md).

```
 Heltec V4 ──Bluetooth LE──► iPhone (Wardrive Go) ──► wdgwars.pl / WiGLE
 scans 2.4 GHz Wi-Fi           GPS-stamps every network
 and BLE, shows stats          uploads with one tap
```

## What the Heltec adds over stock WardriveESP

Stock WardriveESP runs on any ESP32-S3, but on a Heltec it has no screen, no button and no battery reading. This
port adds:

| | |
|---|---|
| **OLED, 128x64** | Vext is switched on and the panel reset at boot. Three pages: dashboard, 2.4 GHz channel activity, board info |
| **PRG button** | Tap for the next page (it also ends an alert). Hold 1.2 s for stealth: screen and LED go dark (the setting is saved) |
| **White LED** | Flashes when new networks turn up. Blips every 4 s so you know it's alive |
| **Battery** | Read on GPIO 1 every 30 s. Shown on screen and sent to the app (`batt=` / `batt_mv=`) |
| **GNSS kit (optional)** | Heltec's L76K GNSS add-on is powered and read on GPIO 39. Without it, the iPhone's GPS is used |
| **App alerts** | Alerts from Wardrive Go (e.g. a notable device) flash full-screen on the OLED |
| **LoRa wardriving** | The SX1262 listens to Meshtastic and MeshCore (US, receive only), with its own screen page. See [LORA.md](LORA.md) |
| **Keeps this firmware** | The app's stock updates are refused, so the Heltec features can't be overwritten by accident |

The dashboard shows APs in range now (big number), new APs in the last 10 s, the channel being scanned, the
session's unique APs, BLE devices, uptime, and a 2.4 GHz activity strip. The top bar shows who is linked and the
battery.

## Which board

**WiFi LoRa 32 V4** (ESP32-S3R2, the original V4.2 / V4.3). **Not the V4-R8**: it uses the ESP32-S3R8 with a
different pinout (Vext on 40, LED on 46). Check the chip marking or Heltec's product page before you flash.

## Flash it

The ready-built images are single files, written at address **0x0**:

| Image | What it does |
|---|---|
| `release/wardrive-machine-heltec-v4-lora-c5.bin` | **Recommended.** The LoRa image below, plus a screen page for a XIAO ESP32-C5 wired to the board ([C5LINK.md](C5LINK.md)). Works the same with no C5. Also shows drones (Remote ID) on a page of its own |
| `release/wardrive-machine-heltec-v4-lora.bin` | Wi-Fi and Bluetooth at once (the hybrid below) plus LoRa wardriving |
| `release/older/wardrive-machine-heltec-v4-hybrid.bin` | Older: Wi-Fi and Bluetooth at once, no LoRa |
| `release/older/wardrive-machine-heltec-v4-merged.bin` | Older, the first release: Wi-Fi, or Bluetooth when the app switches modes |

**From a browser (Chrome or Edge):**

1. Open https://espressif.github.io/esptool-js/ and press **Connect**. Pick the Heltec's port.
2. Set the flash address to `0x0`, choose the .bin, and press **Program**.
3. Press the board's RST button when it's done.

If it won't connect, hold **PRG**, tap **RST**, then let go of PRG. That puts the board in download mode.

**From a terminal:**

```sh
pip install esptool
esptool --chip esp32s3 -p <PORT> erase_flash
esptool --chip esp32s3 -p <PORT> -b 460800 write_flash 0x0 release/wardrive-machine-heltec-v4-lora.bin
```

`<PORT>` is something like `/dev/cu.usbmodem1101` on a Mac, `/dev/ttyACM0` on Linux, or `COM5` on Windows.

You'll see the **WARDRIVE MACHINE** splash, then `NO LINK` until a phone links.

Every image runs on its own. A LoRa image has a LoRa page on the screen; if PRG never shows one, an older image is on
the board.

**A second board for 5 GHz:** `release/wardrive-machine-xiao-c5-link.bin` goes on a **Seeed XIAO ESP32-C5** (not the
Heltec), wired to the Heltec with three wires. Its finds show on the Heltec's screen. See [C5LINK.md](C5LINK.md).

![Heltec V4 and XIAO ESP32-C5 wiring](docs/images/c5-wiring.png)

## Use it with the iPhone

1. Install **Wardrive Go** from the App Store (iOS 17+). Allow Bluetooth and Location ("Always" lets it keep
   logging with the screen locked).
2. Open it with the Heltec powered on. The board advertises as `WardriveESP-XXXX` and the app links to it by
   itself. The OLED flashes **LINKED** and the top bar shows `BT` plus your phone's name.
3. Drive. Every network the Heltec hears is stamped with the phone's GPS position.
4. For WDGWars: generate an API key on your profile at wdgwars.pl, add it in Wardrive Go's upload settings, and
   upload the session.

   Another route is to export the session CSV (WiGLE 1.6 format) and upload it with the WDG Wars Lite iOS app
   or on the website.

## Wi-Fi and Bluetooth at once (test image)

A WardriveESP board scans Wi-Fi **or** Bluetooth: the app's Bluetooth mode stops Wi-Fi, and each reconnect puts it
back to Wi-Fi. So with one board the app's **BT** counter stays at 0 unless you switch modes. (The Bluetooth icons on
Wardrive Go's radar come from the phone's own scan.)

`release/older/wardrive-machine-heltec-v4-hybrid.bin` (and every LoRa image) makes one Heltec do both. It stays in Wi-Fi mode, and at most every
4 s, after a Wi-Fi sweep, it listens for Bluetooth LE for 0.5 s. It sends what it hears as the same records Bluetooth
mode sends. That timing is the one JustCallMeKoko's ESP32 Dual Band Wardriver uses to interleave Wi-Fi and Bluetooth
on one chip. Wi-Fi pauses during each window (about an eighth of the time), so the longest gap between visits to a
channel is about 2 s.

**Testing it.** Flash it like the standard image (address `0x0`), leave the app in Wi-Fi mode and drive.

- **Working:** the app's **BT** counter climbs while the Wi-Fi counts keep rising. The Heltec's **BLE** number
  updates every window.
- **Not working:** if BT stays at 0, the app ignores Bluetooth records in Wi-Fi mode. Go back to the standard image
  (or switch modes in the app).

**Tuning:** `idf.py menuconfig` → WardriveESP → *Hybrid: Bluetooth window length* and *start a Bluetooth window at
most this often*. Build it with `idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hybrid" build`.

## Make it more of a machine

- **More boards, more coverage.** Wardrive Go can link several boards at once and splits the channels between
  them. Two Heltecs = each one hops half the 2.4 GHz band, so it revisits each channel twice as often.
- **Antenna.** The Wi-Fi/BLE antenna is the small onboard chip antenna. The LoRa SMA connector is **not** used
  for Wi-Fi. Mount the board where it can see out (dash, not glovebox).
- **Power.** A 1S LiPo on the JST connector charges over USB-C, and the battery level shows in the app. Any USB
  power bank also works.
- **5 GHz.** The ESP32-S3 radio is 2.4 GHz only. For 5 GHz, add an ESP32-C5 board running stock WardriveESP
  alongside the Heltec, and the app treats it as one more linked board. Or build the
  [CYD + C5 cluster](#cyd--c5-cluster-dual-band-touchscreen): three C5s behind one touchscreen.

## CYD + C5 cluster (dual-band, touchscreen)

The [`cyd-c5-hub/`](cyd-c5-hub/) folder is a second build in this repo: a **Cheap Yellow Display** running **three
ESP32-C5 boards** as one 2.4 + 5 GHz wardriver.

- **The C5s:** one scans 2.4 GHz, and the other two split 5 GHz. They send their finds to the CYD over ESP-NOW and
  need only 5V and GND, no data wires.
- **The CYD:** shows a live dashboard, per-node controls and a list of the latest networks on its touchscreen, plus
  the Wardriver Wizard boot animation.
- **The app:** sees the CYD as **one WardriveESP board**, so it GPS-tags everything from all three radios. Run it
  next to the Heltec for Bluetooth.

```
 C5 2.4 GHz ─┐
 C5 5G low  ─┼─ ESP-NOW ─► CYD (touchscreen) ─► BLE ─► iPhone (Wardrive Go)
 C5 5G high ─┘
```

Ready-to-flash images, wiring, the 18650 power setup and build steps are in **[cyd-c5-hub/README.md](cyd-c5-hub/README.md)**.

## Good to know

- **Firmware updates from the app.** The app's updates are stock WardriveESP, which has no Heltec screen, button,
  battery or LoRa. From the LoRa image on, the Heltec tells the app it takes no updates (`ota=0`) and refuses any
  image that isn't a Heltec build (`WD:OTA error=not_heltec_firmware`), so it stays on this firmware. Update it over
  USB as above. (The older images still accept the app's update; re-flash over USB if one got installed.)
- **Battery reading without a battery.** With USB only and no cell plugged in, the charger's output can float,
  so the reading may show a number instead of `USB`. Plug in a cell for real readings.
- **LoRa radio.** Receive only: this firmware never transmits on LoRa. Use the LoRa SMA antenna (915 MHz) for it.
- **Screen orientation.** If your case holds the board upside down, enable *Heltec V4: turn the OLED picture 180
  degrees* in `idf.py menuconfig` → WardriveESP, and rebuild.
- **Tested on hardware:** Wi-Fi, Bluetooth, the hybrid, the screen and the app link. The LoRa radio starts and
  receives packets on a real V4. Node decoding was tested off-device against packets built with Meshtastic's own
  protobufs and checked with heimdall's MeshCore parser. If the radio doesn't start, the LoRa page says why.

## Build it yourself

You need ESP-IDF 5.5 (`release/v5.5`).

```sh
cd heltec-v4-wardriver
idf.py set-target esp32s3
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hybrid" build   # the LoRa image; plain `idf.py build` drops the hybrid
esptool.py --chip esp32s3 merge_bin -o wardrive-machine-heltec-v4-lora.bin --flash_mode dio --flash_size 4MB \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xe000 build/ota_data_initial.bin \
  0x20000 build/wardrive_bridge.bin
```

The Heltec options live in `idf.py menuconfig` → **WardriveESP**: the Heltec V4 build (on by default via
`sdkconfig.defaults`), the screen flip, GNSS-kit power, keeping this firmware, and the LoRa settings. The 4 MB
partition layout is kept, with the last 128 KB (`lora`) holding the LoRa finds. It runs fine on the V4's 16 MB
flash.

## Where the Heltec changes are

See [PORT.md](PORT.md). Upstream's own README and protocol are in [UPSTREAM-README.md](UPSTREAM-README.md) and
[PROTOCOL.md](PROTOCOL.md).

## License

MIT, as upstream. WardriveESP is Copyright 2026 RocketGod. This tree builds on the community StickS3 /
Cardputer ADV / T-Embed ports by Lunarhop and adds the Heltec V4. See [LICENSE](LICENSE) and [NOTICE.md](NOTICE.md).
