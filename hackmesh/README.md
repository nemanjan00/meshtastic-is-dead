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

## Three ways to drive it

Every tool and setting is reachable from **all three** front‑ends — one `CmdType`
control surface underneath, so nothing is exclusive to one:

- **On‑screen UI** — the full menu tree on the device (LVGL: rotary/trackball +
  keyboard).
- **WiFi web dashboard** — join the SoftAP (or your LAN) and open the qrp UI
  (Dracula theme), protobuf `Envelope` over WebSocket.
- **USB Web Serial** — drive the *same* dashboard over the USB cable with **no
  WiFi at all**. The page can even be served from anywhere over HTTPS (e.g. a
  static host) and talk to the device through the browser's Web Serial — handy at
  a noisy conference. Includes a live **screen mirror** with remote tap/keyboard
  (a web "touchscreen").

A **Simplified / Advanced** toggle (Simplified by default) hides raw channel
hashes and keys where a channel dropdown is enough.

## What it does

**Recon & analysis**

- **Live capture + analyzer** — every RF frame on the bus, with RSSI/SNR, GPS
  geotag (wardriving), decrypt against a keyring (1‑byte PSK bruteforce on demand),
  and protobuf schema decode. Searchable Node DB with per‑node actions.
- **Direction Find** — active/passive RSSI direction finding with a live
  dBm‑vs‑time chart, RSSI→pitch audio, and optional external LoRa module on a
  GPIO header for a directional (Yagi) antenna.
- **BINGO** — full‑screen proximity alert when a strong, direct frame arrives.

**Attacks** (the research payloads — see `docs/`)

- **Node Blast** — flood the mesh with crafted NodeInfo (the poisoning lever);
  name presets, channel/key, and a *want‑response* toggle that makes real nodes
  answer with their own NodeInfo (harvest the mesh).
- **Impersonate** — send text or a spoofed NodeInfo (incl. identity‑wipe) as any
  chosen node on any channel.
- **Crash** — targeted DoS via known crash vectors (traceroute `%f` watchdog wedge
  on ESP32‑C6, routing `allocReply` assert, union overflow, telemetry float, pool
  exhaust), single‑shot or sustained.
- **Ghost ACK** — forge ACK/NAK replies to want‑ack DMs.
- **Route Poison** — inject forged routing/traceroute to poison route tables.
- **Covert** — a covert channel (stego + borrowed‑identity DMs).
- **Position spoof** — plant a fake location for another node in every peer's DB.

**Utilities & operation**

- **Chat** — join a channel as your *own* node and chat with the normal text
  protocol; portnum configurable. Announces NodeInfo so real nodes list you.
- **Identity + clone** — the device is its own node (id generated on first boot,
  editable name); clone any heard node's identity as your own.
- **Relay** — rogue repeater (deduped, random backoff, hop_limit decremented).
- **microSD** — append‑only RF capture; **replay** (re‑TX on‑air) or **load**
  (inject a capture into the bus as RX for offline analysis, no transmit); format.
- **Auto screen‑sleep** (togglable) and **NVS backup/restore to SD** (portable
  settings that survive a reflash).

## Supported boards

| Env             | Board                     | Radio   | Notes |
|-----------------|---------------------------|---------|-------|
| `tlora-pager`   | LilyGo T‑Pager            | LR1121  | Default target. ST7796 + rotary + keyboard. Hardware‑validated. |
| `tdeck`         | LilyGo T‑Deck **Plus**    | SX1262  | ST7789 + touch + trackball + I²C keyboard + I²S speaker + GPS (u‑blox **or** L76K variant; auto‑baud). Hardware‑validated (RX + on‑air TX). |
| `heltec-paper`  | Heltec Wireless Paper V2  | SX1262  | 2.13" e‑ink, headless (WiFi + serial + radio). |
| `esp32-s3`      | ESP32‑S3 devkit           | SX1276* | Radio‑less stub for API/UI testing. |
| `linux/`        | **M5Stack CardputerZero** (Cap LoRa‑1262) | SX1262 | **Native Linux** (Raspberry Pi CM0, Debian). Not an ESP firmware — a userspace binary reusing the shared `src/` fabric: LVGL on `fbdev`, evdev keyboard (arrows + hjkl), PipeWire audio (ES8389), u‑blox GPS (NMEA/UART), bq27220 battery, SX1262 over `spidev`+`gpio-cdev`. Attack suite works. Hardware‑validated (RX + on‑air TX). See [`linux/`](linux/). |

## Build & flash

PlatformIO (pioarduino platform fork). From `hackmesh/`:

```bash
pio run -e tlora-pager                       # build
pio run -e tlora-pager -t upload             # flash over USB
pio run -e tdeck -t upload                   # T-Deck Plus
```

Fresh clone: `git clone --recursive` (the web proto‑gen reads the `protobufs`
submodule; the firmware build itself is self‑contained).

### Linux (M5Stack CardputerZero)

A native aarch64 binary that runs hackmesh directly on the CardputerZero's Linux
(no ESP flash). Cross‑compiled in Docker (qemu). From `hackmesh/linux/`:

```bash
# one‑time: fetch the vendored deps (not committed — see .gitignore)
mkdir -p third_party && cd third_party
git clone --depth 1 -b release/v8.4 https://github.com/lvgl/lvgl
git clone --depth 1 https://github.com/lvgl/lv_drivers
git clone --depth 1 -b 7.1.2 https://github.com/jgromes/RadioLib
cd ..

./build.sh                 # Docker arm64 build -> build/hm-screen
```

Deploy the binary to the device, or package it as an APPLaunch app:

```bash
# on the device it installs as `m5cardputerzero-hackmesh` (a .deb);
# the app then appears in the launcher carousel.
```

It reads the SX1262 on `/dev/spidev0.1` + `/dev/gpiochip0`, the panel on
`/dev/fb0`, the keyboard on `/dev/input/event3`, GPS on `/dev/ttyS0`, audio via
PipeWire, and battery from `bq27220` sysfs. Settings + node DB persist under
`~/.hackmesh/`. See [`linux/src/hm_screen_main.cpp`](linux/src/hm_screen_main.cpp)
for the entry point and [`linux/platform/`](linux/platform/) for the Arduino/ESP
shims.

### Web dashboard

```bash
cd web && npm install && npm run build        # regenerates include/dashboard_html_gz.h
```

The build gzips the dashboard into flash **and** emits a standalone `web/dist/`
copy (same UI) for hosting anywhere — that hosted page drives the device over USB
Web Serial with no WiFi.

Then join the SoftAP **`hackmesh` / `hackmesh`** and open `http://192.168.4.1`,
or point it at your LAN (AP+STA) to reach it on the network — or skip WiFi
entirely and hit **Connect USB** on the hosted page.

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
