<p align="center">
  <img src="tools/splash/hackmesh_logo.svg" alt="hackmesh" width="220">
</p>

# hackmesh

<p align="center"><em>“I solemnly swear that I am up to no good.”</em></p>

A Swiss-army **multitool firmware for Meshtastic** debugging, research and
mischief — custom ESP32‑S3 firmware (not a Meshtastic fork) that sniffs, decodes,
crafts and replays LoRa mesh traffic, with an on-screen UI, a WiFi web dashboard,
and a host serial bus. Built for the BalCCon demo of the NodeDB‑poisoning /
identity‑wipe research.

> ⚠️ For authorized security research, education and your own devices. Transmitting
> on the mesh, spoofing nodes and poisoning node databases affects other people's
> equipment — only do it where you're allowed to.

## What it does

- **Live capture + analyzer** — every RF frame on the bus, with RSSI/SNR, GPS
  geotag (wardriving), decrypt against a keyring, and protobuf schema decode.
- **Node Blast** — flood the mesh with crafted NodeInfo (the poisoning lever);
  name presets, channel/key, and a *want‑response* toggle that makes real nodes
  answer with their own NodeInfo (harvest the mesh).
- **Impersonate** — send a text message as any chosen node on any channel.
- **Chat** — join a channel as your *own* node and chat with the normal text
  protocol; portnum is configurable (chat over any port). Announces NodeInfo so
  real nodes list you.
- **Identity + clone** — the device is its own node (id generated on first boot,
  editable name); clone any heard node's identity as your own.
- **Direction Find** — active/passive RSSI direction finding with a live
  dBm‑vs‑time chart, RSSI→pitch audio, and optional external LoRa module on a
  GPIO header for a directional (Yagi) antenna.
- **BINGO** — full‑screen proximity alert when a strong, direct frame arrives.
- **microSD capture / Relay** — append‑only capture + replay; rogue repeater
  (deduped, random backoff, hop_limit decremented).
- **NVS backup/restore to SD** — portable settings that survive a reflash.
- **Web dashboard** — the same tools over WiFi (qrp UI, Dracula theme, protobuf
  `Envelope` over WebSocket).

## Supported boards

| Env             | Board                     | Radio   | Notes |
|-----------------|---------------------------|---------|-------|
| `tlora-pager`   | LilyGo T‑Pager            | LR1121  | Default target. ST7796 + rotary + keyboard. Hardware‑validated. |
| `tdeck`         | LilyGo T‑Deck **Plus**    | SX1262  | ST7789 + touch + trackball + I²C keyboard + I²S speaker + GPS. Compiles clean; **bench‑pending**. |
| `heltec-paper`  | Heltec Wireless Paper V2  | SX1262  | 2.13" e‑ink, headless (WiFi + serial + radio). |
| `esp32-s3`      | ESP32‑S3 devkit           | SX1276* | Radio‑less stub for API/UI testing. |

## Build & flash

PlatformIO (pioarduino platform fork). From `hackmesh/`:

```bash
pio run -e tlora-pager                       # build
pio run -e tlora-pager -t upload             # flash over USB
pio run -e tdeck -t upload                   # T-Deck Plus
```

Fresh clone: `git clone --recursive` (the web proto‑gen reads the `protobufs`
submodule; the firmware build itself is self‑contained).

### Tests

The hardware-free payload parsers (`src/meshparse.cpp`) have native unit tests —
they run on the host, no board needed, and hammer the parsers with truncated /
hostile frames to prove the bounds hold:

```bash
pio test -e native
```

CI runs these before every board build.

### Web dashboard

```bash
cd web && npm install && npm run build        # regenerates include/dashboard_html_gz.h
```

Then join the SoftAP **`hackmesh` / `hackmesh`** and open `http://192.168.4.1`.
Point it at your LAN (AP+STA) over serial/web to reach it on the network instead.

## Nightly builds

GitHub Actions builds every board on push to `master`, nightly, and on demand,
publishing a rolling **`nightly`** prerelease with each board's `firmware.bin`
(app image) + `firmware.elf`. Grab `hackmesh-<board>.bin` from the release.

## Multi-app launcher

The `firmware.bin` is a plain ESP32‑S3 app image at offset `0x10000`, so it's
installable by [bmorcelli/Launcher](https://github.com/bmorcelli/Launcher) (SD /
WebUI). **System → Return to Launcher** boots back to the launcher slot; **Backup
NVS to SD** preserves settings across a Launcher reflash.

## Architecture (one breath)

- **Typed event bus** (`frame.h`): items carry a `kind` (RF / LOG / CONFIG /
  CONTROL). RF payloads stay opaque — no message layer. `publish()` is
  mutex‑guarded; handlers must be quick.
- **Tools are self‑contained packages** under `tools/<name>/` — device code
  (`.h`/`.cpp`) *and* web UI (`ui.js`) together. `node_blast` is the reference.
- **Control plane is off the bus**: web (AsyncTCP) and the on‑screen UI post
  commands to the loop task via an RPC queue; the loop task is the sole bus
  publisher. **One `CmdType` set reaches all three front‑ends** (serial / web /
  display) — add a feature = one CmdType + one dispatch case.
- **C is protobuf‑only** (nanopb; our own small `proto/hackmesh.proto`, not the
  upstream Meshtastic schema). Key/channel store in NVS; decrypt tries every key.

See `CLAUDE.md` for the deep hardware notes, per‑board bring‑up plans, and the
qrp reactivity sharp‑edges that govern the web UI.

## Layout

```
hackmesh/
  src/          firmware (radio, bus, screen/LVGL, power, gps, nodedb, ...)
  tools/        self-contained tool packages (node_blast, impersonate, chat, ...)
  proto/        hackmesh.proto (+ .options) — nanopb codegen at build time
  web/          dashboard (qrp + protobufjs, bundled + gzipped into flash)
  include/      board configs (lgfx_*.h), generated fonts/splash, headers
  platformio.ini  board envs
```

---

<p align="center"><em>Mischief managed.</em></p>
