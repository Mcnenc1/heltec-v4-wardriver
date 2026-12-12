# LoRa wardriving

The Heltec V4's LoRa radio (SX1262) listens for **Meshtastic** and **MeshCore** nodes while you drive. Wi-Fi and
Bluetooth keep going to the phone as before. LoRa runs on its own, linked or not, so the Heltec keeps logging mesh
nodes even when the phone drops. Finds are kept in flash, so a power cut doesn't lose them. `tools/lora_upload.py`
sends them to your WDGWars account.

**The board never transmits on LoRa.** It only listens.

## What it listens to

The radio takes turns: **20 s on Meshtastic, then 10 s on MeshCore**. If a packet is arriving when a turn ends, it
waits for that packet to finish.

| | Meshtastic | MeshCore |
|---|---|---|
| Frequency | 906.875 MHz (US LongFast, default slot) | 910.525 MHz (the app's "USA/Canada (Recommended)") |
| Modem | SF11, 250 kHz, CR 4/5, sync word 0x2B | SF7, 62.5 kHz, CR 4/5, sync word 0x12 |
| What names a node | NodeInfo (name, role) and Position, decrypted with the public default channel key | ADVERT packets (not encrypted): public key, role, position, name |
| Taken | the default LongFast channel only | every advert |

Every node heard counts, even on a private Meshtastic channel. But WDGWars needs a **name**, the node's own
**position** and a **time** before it accepts a node. On Meshtastic the name comes from NodeInfo (sent about every
3 hours) and the position from Position (about every 15 minutes on the default settings). So a node you pass once
may show up as heard but not ready. Parking near a busy mesh for a while fills these in.

Packets that came in over MQTT are ignored, because those nodes may be nowhere near you. Signal strength is kept from
the most direct sighting. Meshtastic signal goes to WDGWars only when the node was heard directly, never through a
relay.

## On the screen

Tap **PRG** to page: dashboard, **LoRa**, channels, board.

```
BT Nick iPhone    76%▮
29   LORA NODES          nodes heard (big), and how they split
     MT 23 MC 6
READY 17   PKT M380 C32  ready for WDGWars · good packets on Meshtastic (M) and MeshCore (C)
Nick's Node ?            the last node heard (? = a character the font lacks)
MT -97DBM 12S AGO
ON MESHTASTIC ▪          which network it's listening to now (dot blinks)
```

`RAM` in the corner means the flash store didn't open, so finds are lost at power off. Re-flash the full image at
0x0 to fix that.

## Getting the finds to WDGWars

Wardrive Go doesn't take LoRa nodes, so they go up from a computer over the USB cable. The phone can stay linked.

```sh
pip install pyserial
export WDGWARS_API_KEY=...        # from your WDGWars account
python3 tools/lora_upload.py --port /dev/ttyACM0 --dry-run    # list what's ready and what's held back, send nothing
python3 tools/lora_upload.py --port /dev/ttyACM0 --save drive.txt
```

It uses the same signed upload format as the community feeders (ratatoskr for Meshtastic, heimdall for MeshCore).
Nodes go into the `meshcore_nodes` slot, told apart by `"network"`. It prints why each held-back node was held back.
`--file drive.txt` uploads a saved dump later. `--check-key` checks the API key.

**Times:** the board has no clock of its own. The app sets it (`time`) when it links, as does the GPS kit when it
has a fix. Nodes heard before that get their time once the clock is set, as long as the board wasn't restarted in
between. Nodes with no time are listed and not uploaded.

## Commands

Over the USB console (115200 baud, no session needed) or in a session:

| Command | |
|---|---|
| `lora` | status: listening, nodes (Meshtastic / MeshCore / ready), packets (total and per network), CRC errors, split, store, front end |
| `lora recent` | the last 16 packets heard, newest first: network, signal, and what each was (Meshtastic sender and type, or "private channel"; MeshCore packet type, route and hops), including the ones that name no node |
| `lora dump` | every node as a `WD:LN {json}` line, between `WD:LORA dump ...` and `WD:LORA end` |
| `lora clear` | forget every node (after you've uploaded them) |
| `lora off` / `lora on` | stop / start listening |
| `lora split <mt_s> <mc_s>` | seconds per turn on each network, 0-600 (0 = never). Saved. `lora split 30 0` = Meshtastic only |
| `lora save` | write pending finds to flash now (otherwise every 20 s) |

## Other regions and channels

Frequencies, MeshCore's SF and bandwidth, the default split and the table size (160 nodes) are in `idf.py
menuconfig` → WardriveESP → *LoRa*. The Meshtastic settings are LongFast's. Another preset or region means a
different frequency, SF and bandwidth (and a non-US region also needs `CalibrateImage` changed in `main/lora.c`).
When the table is full, the stalest node that WDGWars couldn't take anyway makes room. Ready nodes are never pushed
out.

## Hardware notes

From Meshtastic's `heltec_v4` variant and its front-end driver:

- SX1262 on SPI: NSS 8, SCK 9, MOSI 10, MISO 11, RST 12, BUSY 13, DIO1 14.
- DIO2 switches the RF path, and DIO3 powers the 1.8 V TCXO. Receive uses boosted gain.
- Front-end power is VFEM (GPIO 7). The board tells the V4.3's KCT8103L (GPIO 2 reads high) from the V4.2's GC1109
  (reads low), then sets the receive LNA path:
  - CSD (GPIO 2) high.
  - On the V4.3, CTX (GPIO 5) low.
  - On the V4.2, CPS (GPIO 46) low. The PA is never switched on.

**On hardware:** the radio starts and receives packets on a real V4 (after a fix to wait longer after resetting the
chip, with three tries). If it doesn't start, the LoRa page shows **LORA RADIO NOT STARTED** and the reason. The
node decoders were tested off-device against packets built with Meshtastic's official Python protobufs and the
default-key AES-CTR, and against MeshCore adverts that heimdall's parser decodes the same way.
