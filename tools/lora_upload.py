#!/usr/bin/env python3
"""Heltec V4 LoRa finds -> WDGWars.

Reads the Meshtastic and MeshCore nodes the board heard (`lora dump` over its USB cable, or a saved dump) and uploads
the ones WDGWars takes to your account, in the same signed format the community feeders use (ratatoskr for
Meshtastic, heimdall for MeshCore): the "meshcore_nodes" slot of the upload envelope, told apart by "network".

    pip install pyserial                          # only for --port
    export WDGWARS_API_KEY=...                    # your key from wdgwars.pl
    python3 tools/lora_upload.py --port /dev/ttyACM0 --dry-run    # see what would go
    python3 tools/lora_upload.py --port /dev/ttyACM0              # upload
    python3 tools/lora_upload.py --port COM5 --save drive.txt     # keep the raw dump too
    python3 tools/lora_upload.py --file drive.txt                 # upload a saved dump later

The phone can stay linked while you do this: `lora dump` works on the USB console without opening a session.
A node goes up only with a name (Meshtastic: its own NodeInfo), its own position and a time (the board's clock is set
by the app's `time` or the GPS kit; nodes heard before that get their time once it is). Everything else is listed
with the reason it was held back. Signal strength goes up only for nodes heard directly, never through a relay.
"""
from __future__ import annotations

import argparse
import base64
import datetime
import hashlib
import hmac
import json
import os
import secrets
import sys
import time
import urllib.error
import urllib.request

UPLOAD_URL = "https://wdgwars.pl/endpoint/upload/"
ME_URL = "https://wdgwars.pl/endpoint/me"
USER_AGENT = "heltec-v4-wardriver-lora/1.0"
TS_FLOOR = 1_577_836_800   # 2020-01-01: the server refuses anything earlier
BATCH = 1000


# ---------------------------------------------------------------- reading the board

def read_port(port: str, timeout: float = 20.0) -> list[str]:
    try:
        import serial  # pyserial
    except ImportError:
        sys.exit("--port needs pyserial: pip install pyserial")
    lines: list[str] = []
    with serial.Serial(port, 115200, timeout=0.5) as s:
        s.reset_input_buffer()
        s.write(b"\nlora dump\n")
        end = time.time() + timeout
        buf = b""
        started = False
        while time.time() < end:
            buf += s.read(4096)
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").strip()
                i = line.find("WD:L")   # a log line can share the port: start where ours does
                if i < 0:
                    continue
                line = line[i:]
                if line.startswith("WD:LORA dump"):
                    started = True
                    lines = [line]
                elif started:
                    lines.append(line)
                    if line.startswith("WD:LORA end"):
                        return lines
                elif line.startswith("WD:LORA up=0"):
                    sys.exit("the board says its LoRa radio isn't running: " + line)
    if not started:
        sys.exit(f"no answer to `lora dump` on {port}: is it the Heltec, running the LoRa build?")
    print(f"warning: the dump didn't finish within {timeout:.0f} s; using what arrived", file=sys.stderr)
    return lines


def parse_dump(lines: list[str]) -> tuple[dict, list[dict]]:
    head: dict = {}
    nodes: list[dict] = []
    for line in lines:
        line = line.strip()
        if line.startswith("WD:LORA dump"):
            for kv in line.split()[2:]:
                k, _, v = kv.partition("=")
                head[k] = v
        elif line.startswith("WD:LN "):
            try:
                nodes.append(json.loads(line[6:]))
            except json.JSONDecodeError:
                print(f"skipping a garbled line: {line[:60]}...", file=sys.stderr)
    return head, nodes


# ---------------------------------------------------------------- WDGWars records

def fmt_time(t: int) -> str:
    return datetime.datetime.fromtimestamp(t, datetime.timezone.utc).strftime("%Y-%m-%d %H:%M:%S")


def to_record(n: dict, now: int) -> tuple[dict | None, str]:
    net = n.get("net")
    if net not in ("meshtastic", "meshcore"):
        return None, "unknown network"
    if net == "meshtastic" and not n.get("has_name"):
        return None, "no NodeInfo heard yet (name)"
    if not n.get("has_pos"):
        return None, "no position heard"
    lat, lon = float(n["lat"]), float(n["lon"])
    if (lat == 0 and lon == 0) or not (-90 <= lat <= 90 and -180 <= lon <= 180):
        return None, "bad position"
    first = int(n.get("first_seen") or 0)
    if first < TS_FLOOR or first > now + 86400:
        return None, "no time (the board's clock wasn't set when it was heard)"
    node_id = str(n["id"]).lower()
    rec = {
        "node_id": node_id,
        "node_type": n.get("role") or ("CLIENT" if net == "meshtastic" else "UNKNOWN"),
        "name": (n.get("name") or "").strip() or node_id,
        "lat": round(lat, 7),
        "lon": round(lon, 7),
        "first_seen": fmt_time(first),
        "type": "MESHTASTIC" if net == "meshtastic" else "MESHCORE",
        "network": net,
    }
    hops = n.get("hops", -1)
    if net == "meshtastic":
        if hops == 0 and n.get("rssi") is not None:   # heard the node itself, not a relay of it
            rec["rssi"] = int(n["rssi"])
    else:
        if n.get("rssi") is not None:
            rec["rssi"] = int(n["rssi"])
        key = str(n.get("public_key") or "").lower()
        if len(key) == 64 and key.startswith(node_id):
            rec["public_key"] = key
        if hops is not None and hops >= 0:
            rec["path_hops"] = int(hops)
            rec["path_length"] = int(n.get("path_len") or 0)
    return rec, ""


def envelope(records: list[dict], api_key: str) -> dict:
    payload = {"networks": [], "aircraft": [], "meshcore_nodes": records}
    # compact separators: the server checks the signature over exactly these bytes
    data_b64 = base64.b64encode(json.dumps(payload, separators=(",", ":")).encode()).decode()
    nonce = secrets.token_hex(8)
    sig = hmac.new(api_key.encode(), (nonce + data_b64).encode(), hashlib.sha256).hexdigest()
    return {"data": data_b64, "nonce": nonce, "sig": sig}


def request(url: str, api_key: str, body: bytes | None = None) -> tuple[int, str]:
    req = urllib.request.Request(url, data=body, method="POST" if body else "GET",
                                 headers={"Content-Type": "application/json", "X-API-Key": api_key,
                                          "Accept": "application/json", "User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, r.read().decode(errors="replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode(errors="replace")
    except urllib.error.URLError as e:
        return 0, f"connection failed: {e.reason}"


# ---------------------------------------------------------------- CLI

def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="Heltec V4 LoRa finds -> WDGWars",
                                formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    src = p.add_mutually_exclusive_group(required=True)
    src.add_argument("--port", help="the board's USB serial port (/dev/ttyACM0, COM5, ...)")
    src.add_argument("--file", help="a saved dump (lines starting WD:LORA / WD:LN)")
    p.add_argument("--save", help="also write the raw dump here")
    p.add_argument("--dry-run", action="store_true", help="show what would be uploaded, send nothing")
    p.add_argument("--json", action="store_true", help="with --dry-run, print the records as JSON")
    p.add_argument("--api-url", default=UPLOAD_URL, help=f"upload URL (default {UPLOAD_URL})")
    p.add_argument("--check-key", action="store_true", help="only check the API key with WDGWars")
    a = p.parse_args(argv)

    api_key = os.environ.get("WDGWARS_API_KEY", "").strip()
    if a.check_key:
        if not api_key:
            sys.exit("set WDGWARS_API_KEY first")
        status, text = request(ME_URL, api_key)
        print(status, text)
        return 0 if status == 200 else 1

    if a.port:
        lines = read_port(a.port)
    else:
        with open(a.file, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    if a.save:
        with open(a.save, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        print(f"saved the dump to {a.save}")

    head, nodes = parse_dump(lines)
    now = int(time.time())
    records, held = [], {}
    for n in nodes:
        rec, why = to_record(n, now)
        if rec:
            records.append(rec)
        else:
            held.setdefault(why, []).append(n)
    mt = sum(1 for r in records if r["network"] == "meshtastic")
    print(f"board: {len(nodes)} nodes heard (clock {'set' if head.get('clock') == '1' else 'NOT set'}); "
          f"{len(records)} ready for WDGWars ({mt} Meshtastic, {len(records) - mt} MeshCore)")
    for why, ns in held.items():
        names = ", ".join((x.get("name") or "!" + str(x.get("id"))) for x in ns[:5])
        print(f"  held back {len(ns)}: {why}  ({names}{', ...' if len(ns) > 5 else ''})")

    if not records:
        return 0
    if a.dry_run:
        if a.json:
            print(json.dumps(records, indent=2, ensure_ascii=False))
        else:
            for r in records:
                print(f"  {r['network']:<10} {r['node_id']:<16} {r['node_type']:<12} {r['lat']:>11.6f} "
                      f"{r['lon']:>11.6f}  {r['first_seen']}  {r['name']}")
        print("dry run: nothing sent")
        return 0
    if not api_key:
        sys.exit("set WDGWARS_API_KEY to your WDGWars API key (or use --dry-run)")
    failures = 0
    for i in range(0, len(records), BATCH):
        chunk = records[i:i + BATCH]
        body = json.dumps(envelope(chunk, api_key)).encode()
        status, text = request(a.api_url, api_key, body)
        print(f"POST {len(chunk)} nodes -> {status}\n  {text[:500]}")
        failures += status != 200
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
