# A XIAO ESP32-C5 on the Heltec: 5 GHz on the Heltec's screen

The Heltec's ESP32-S3 only hears 2.4 GHz. A Seeed XIAO ESP32-C5 running WardriveESP adds 5 GHz: it links to Wardrive
Go on its own, and the app gives it the Wi-Fi job while the Heltec scans Bluetooth and LoRa. Out of the box the two
boards never talk to each other, so the Heltec can't show what the C5 finds.

With the two images below and one extra wire, the C5 sends a status line to the Heltec after every sweep, and the
Heltec shows it on a page of its own (press PRG to page: dashboard, LoRa, **C5**, channels, board). Nothing changes
for the app: both boards still link and upload exactly as before.

## Images

| Board | Image (flash at `0x0`) |
|---|---|
| Heltec WiFi LoRa 32 V4 | `release/wardrive-machine-heltec-v4-lora-c5.bin` (`--chip esp32s3`) |
| Seeed XIAO ESP32-C5 | `release/wardrive-machine-xiao-c5-link.bin` (`--chip esp32c5`) |

Flash each board on its own USB-C with the other board's USB unplugged (see the power note below). In the browser
flasher (https://espressif.github.io/esptool-js/), pick the board's port, address `0x0`, the matching .bin, Program.
From a terminal:

```sh
esptool --chip esp32c5 -p <PORT> -b 460800 write_flash 0x0 release/wardrive-machine-xiao-c5-link.bin
```

If the C5 won't connect, hold its **B** (boot) button, tap **R** (reset), then let go of B.

Both images keep themselves: they tell the apps there's no update (`ota=0`) and refuse the apps' stock image, which
has no status line (on the C5) or no screen, battery or LoRa support (on the Heltec). Updating over USB still works.

## Wiring

Both boards face up, USB-C at the top.

| Wire | Heltec V4 | XIAO ESP32-C5 |
|---|---|---|
| Power | 5V (left header, 2nd hole) | 5V (right side, top pin) |
| Ground | GND (left header, top hole) | GND (right side, 2nd pin) |
| **Data (new)** | **GPIO 47** (left header, 13th hole from the top) | **D6 / TX** (left side, bottom pin, GPIO 11) |

Nothing goes on the C5's D7 (RX), 3V3 or BAT pads. The data wire only carries the C5's output, so a wrong wire
can't hurt either board.

**Power:** the Heltec's 5V pin is its USB-C's 5 V, so with USB-C in the Heltec both boards run (and the Heltec's
battery charges). On the Heltec's battery alone the 5V pin is off and the C5 stays dark. Plug USB-C into **one board
at a time, never both**: the 5V wire joins the two USB supplies. (Powering the C5 from the Heltec's 3V3 pin instead
was tried on a real pair: the C5 browned out during Wi-Fi sweeps and dropped off the app.)

## The C5 page

| Shown | Means |
|---|---|
| big number | APs the C5 heard in its last sweep |
| `5G` / `2.4G` | of which on 5 GHz / on 2.4 GHz |
| `BEST -41DBM CH36` | strongest AP in that sweep and its channel |
| `SEEN` / `SW` | unique APs since the C5 booted / sweeps since it linked |
| `C5 SCANNING` (blinking dot) | linked to the phone and sweeping |
| `C5 WAITING FOR PHONE` | powered and wired, but not linked: WardriveESP only scans while a phone holds it |
| `C5 QUIET 47S` | no line for 15 s or more: the C5 lost power or rebooted, or the wire came off |
| `C5 NOT HEARD` | nothing since the Heltec booted: check the data wire, and that the C5 has the link image |

Over USB on the Heltec, `peer` prints the same as a line (`WD:PEER heard=1 age_s=2 ... a5=9 ...`), with `bad=` counting
lines that failed their checksum (a loose or long wire).

## Safe mode (Heltec)

If the Heltec restarts on its own three times in a row (a crash, a watchdog or a power dip), the next start leaves
the C5 listener off and the screen shows **SAFE MODE** with the reason, for example `STACK WD_DISP` / `PC 4200ABCD`
or `BROWNOUT: POWER DIP`. Everything else runs as normal. Take a photo of that screen, then tap PRG to carry on. A
power cycle, or a minute without restarting, starts the count over. Over USB, `peer` prints it too (`WD:SAFE ...`).

## The line

The C5 writes it on UART0 TX (its console, 115200 8N1) after every sweep and every 5 s otherwise, so boot and log
output share the wire; the Heltec only takes lines with a good checksum (XOR of everything from `WDPEER` up to `*`):

```
WDPEER v=1 link=1 scan=1 aps=30 a2=21 a5=9 best=-41 bch=36 sweeps=12 seen=88 live=27 t=40*2B
```

## Build

Heltec: as in README.md (`sdkconfig.defaults;sdkconfig.hybrid`, target esp32s3); the C5 page is on by default
(`WARDRIVEESP_HELTEC_V4_PEER`, pin `WARDRIVEESP_HELTEC_V4_PEER_RX_GPIO`). C5:

```sh
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.c5link" set-target esp32c5
idf.py build
esptool.py --chip esp32c5 merge_bin -o wardrive-machine-xiao-c5-link.bin --flash_mode dio --flash_size 4MB \
  0x2000 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xe000 build/ota_data_initial.bin \
  0x20000 build/wardrive_bridge.bin
```
