# hackmesh — Meshtastic multitool firmware

A Swiss-army multitool for Meshtastic debugging/hacking (BalCCon demo). ESP32-S3,
LoRa, WiFi AP + web dashboard, on-screen UI (LilyGo T-Pager). Demonstrates the
NodeDB-poisoning / identity-wipe research (see ../why-id-changed.md).

## >>> READ FIRST: qrp SHARP-EDGES <<<

Before writing or changing ANY dashboard/qrp code, read
`web/node_modules/@nemanjan00/qrp/docs/SHARP-EDGES.md` (and API.md). It is not
optional — the reactivity model has traps that look fine and rot silently:
`state()` does NOT track `Map`/`Set` or post-assign mutation (store decode state
as tracked plain objects, never a Map); a function child/prop `() =>` is reactive
while a bare value is a frozen snapshot; never write tracked state during a render
that reads it; async writes that resolve later must guard their own dependency
(the keyGen pattern). This file's packet path was rebuilt around these rules —
don't reintroduce a version-counter hack or a plain-mutable decode field.

## Build

- **Fresh clone: `git clone --recursive <repo>`** (or `git submodule update
  --init`). The web proto-gen reads `../../protobufs` (a submodule); that's the
  only external build dep. `firmware`/`meshtastic-js` are reference submodules.
  `device-ui` is NOT vendored — its LGFX config is copied into
  `include/lgfx_pager.h`; clone it to /tmp only if re-checking the e-ink panel.
- Envs: **`tlora-pager`** (default; LR1121 + LVGL screen), **`heltec-paper`**
  (SX1262 + e-ink, headless — FIRST REAL HARDWARE, see bring-up plan below),
  **`esp32-s3`** (devkit fallback, SX1276 stub, boots radio-less).
- `pio run -e <env>`; flash `-t upload`. All three compile clean.
- **Pins live in `include/board.h`, nowhere else.** An env selects a board with
  ONE `-D HACKMESH_BOARD_<NAME>`; the board's section defines every pin
  (radio, ext-radio header, GPS, display header, input, I2C, audio, battery,
  SD, e-ink) + capability flags. Code tests capability/pin *presence*
  (`#ifdef KB_BL_PIN`, `BOARD_HAS_GT911`…), never board names. Adding a board =
  one board.h section + one ini env.

## >>> TOMORROW'S HOST: real Arch PC, sudo, 3 nodes on USB <<<

NOT the docker sandbox. A real Arch machine with **sudo** and the Heltec nodes
plugged in. **THE ONE RULE: do not break the Arch install — the user must never
have to reinstall.** So:
- **The user fully upgrades Arch right before the session**, so the pkg db is
  current: just `sudo pacman -S --needed <pkg>`. **NEVER `pacman -Sy...`** — that
  re-syncs the db and turns the next install into a partial upgrade (the one way
  to break a freshly-upgraded Arch). No need to `-Syu` again; it's already done.
- Never hand-edit/remove pacman, glibc, the kernel, or the bootloader. No `rm -rf`
  near system paths. No AUR/makepkg surprises unless asked.
- **Python is PEP-668 externally-managed** (like the sandbox): use `pipx install
  meshtastic` (or a venv) for the Meshtastic CLI — don't `pip install` into system.
- **Serial perms**: `/dev/ttyACM*` is group `uucp` on Arch →
  `sudo usermod -aG uucp $USER` (needs re-login) or just run flashing with `sudo`.
- Tools likely to install: `platformio-core` (or pip/pipx), `esptool`,
  `python-pyserial`, and `sdl2` (now QEMU *could* run if wanted — sudo available).

## >>> NEXT SESSION: Heltec Wireless Paper V2 bring-up (2 units) <<<

First real hardware. `heltec-paper` env is ready and compiles. Board = ESP32-S3
+ SX1262 + 2.13" e-ink; 8 MB flash, no PSRAM. This validates everything that's
been compile-only: radio on-air, WiFi AP + HTTP API, serial bus, decode on real
packets, Node Blast on-air.

Flash: `pio run -e heltec-paper -t upload` (USB; native USB-CDC).

**Test topology — you need a stock-Meshtastic ground-truth node.** hackmesh vs
hackmesh proves nothing about the real protocol. Flash **one** Heltec with
**stock Meshtastic** (official target `heltec-wireless-paper`, use the web
flasher) as the RX/decode oracle + attack target; the **other** runs hackmesh.
A **third** real node is better still — two stock nodes actually talking gives
real inter-node traffic (routing/DMs/telemetry) to sniff passively. Match their
region/modem to hackmesh's settings.

**Flashing 3 nodes from CLI (no web flasher in a headless session).** Default
roles: **2× stock Meshtastic** (traffic + victim) + **1× hackmesh**.
- Identify ports: `pio device list` (or `esptool.py --port /dev/ttyACMx read_mac`)
  — 3 devices show as `/dev/ttyACM0..2`; note which MAC is which.
- hackmesh: `pio run -e heltec-paper -t upload --upload-port /dev/ttyACMx`.
- stock Meshtastic: download the variant bundle from
  `github.com/meshtastic/firmware/releases` →
  `firmware-heltec-wireless-paper-<ver>.zip`; run its `device-install.sh -f
  firmware-heltec-wireless-paper-<ver>.bin -p /dev/ttyACMx` (wraps esptool: erase
  + bootloader 0x0 / partitions 0x8000 / app 0x10000 / littlefs). Then set region
  to match: `meshtastic --port /dev/ttyACMx --set lora.region EU_868`
  (pip `meshtastic` CLI) — or match hackmesh's region to theirs.
- All are ESP32-S3 native-USB; hold BOOT if a port won't take the flash.

Verify in this order:
1. **Boot** — open the USB-CDC serial monitor. Expect: `hackmesh booting`,
   `SoftAP 'hackmesh': up ip=192.168.4.1`, `radio: SX1262 up, EU_868 / LongFast
   @ 869.5250 MHz`, `N tool(s) registered`, `hackmesh ready`. (If radio begin
   fails → check SX1262 wiring/pins; it should NOT fail on real HW.)
2. **Web** — join AP `hackmesh` / pw `hackmesh`, open `http://192.168.4.1`.
   Dashboard loads (gzipped from flash); WS connects; log lines appear (typed
   `Envelope`); status = connected.
3. **RX on-air** — set region/modem to match the local mesh (Settings; default
   EU_868 LongFast = 869.525). Watch frames hit the analyzer; decrypt with the
   default key (`AQ==`) → NodeInfo/Position/Text decode. **If nothing is heard,
   check FIRST: region/frequency match, then Meshtastic PHY params** — sync word
   0x2b, explicit header, CRC on, preamble 16. RadioLib SX1262 may need these
   tweaked to match Meshtastic exactly; that's the most likely on-air gotcha.
4. **TX / Node Blast** — node A = hackmesh, node B = stock Meshtastic (or the
   other Heltec). Run Node Blast (rickroll names) → node B's node list should
   fill with the fake nodes. Proves TX-verbatim + craft + on-air + the spoofing
   demo (the poisoning primitive from ../why-id-changed.md).
5. **Serial bus** — host reads USB-CDC: text log lines + `0xCECA`-framed packets
   interleaved; a host tool syncs on the magic. Can inject frames host→device.
6. **Dual-core** — the e-ink scrolling log (UI task, core 0) updates while the
   web/serial show live traffic (radio+loop, core 1). Watching both move at once
   is the visible dual-core confirmation. (If e-ink is blank, see the panel-class
   note below — the dual-core wiring is still correct.)

Gotchas to remember (Heltec Paper ≠ T-Pager):
- **USB-CDC shares logs + framed packet bus** on one port — sync on `0xCECA`.
- **No PCF8563 RTC and no BQ27220 gauge on this board** → `powerBegin()`/
  `powerRead()` I2C reads fail gracefully (system time stays uptime-based, no
  battery). Heltec Paper battery is **ADC**: `BATTERY_PIN 20`, `ADC_CTRL 19`
  (enable active-low), ADC2 ch9, multiplier 2 — add an ADC battery path if
  wanted (the BQ27220 path is T-Pager only).
- **No microSD on this board** (T-Pager only) → SD capture/replay features don't
  apply here; capture would be in-flash or streamed to the host.
- **E-ink = dual-core proof, and that's its only job.** `HAS_EINK` builds a
  minimal GxEPD2 **scrolling log** (`eink_log.cpp`), driven by the UI task on
  **core 0** while radio/web/protocol run on core 1 — so watching it scroll live
  IS the dual-core confirmation. Own soft-SPI (CS 4 / BUSY 7 / DC 5 / RES 6 /
  SCLK 3 / MOSI 2, not shared with LoRa → no SPI lock), `VEXT_ENABLE 45`
  active-low powers it, batched partial refresh (~1.5 s). **The GxEPD2 panel
  class is a guess (`GxEPD2_213_GDEY0213B74`, SSD1680 2.13")** — if the display
  is blank/garbled on the bench, swap the class in `src/eink_log.cpp`; that's the
  one thing that needs the board.
- Region must match the units' band (ordered 433/868/915).
- PlatformIO runs under **asdf Python** (has pip). If a fresh container lacks it:
  `python -m pip install -U platformio protobuf grpcio-tools && asdf reshim python`.
- Dashboard: `cd web && npm install && npm run build` (regenerates the nanopb-less
  JS schema via pbjs, bundles qrp+protobufjs, gzips into include/dashboard_html_gz.h).
- No OTA → `huge_app` single-app partition; settings persist in NVS (survive app
  reflash, not a full chip erase).

## Architecture (one breath)

- **Typed event bus** (`frame.h`): items have a `kind` — RF / LOG / CONFIG /
  CONTROL. RF payloads stay opaque (no message layer). `publish()` is mutex-guarded
  (logs come from many tasks); handlers must be quick.
- **Bus legs**: WebSocket (typed protobuf `Envelope`), serial (USB CDC, `0xCE 0xCA`
  framing, RF only), on-screen UI (IN ring), radio. Consumers filter by kind
  (SD/analyzer = RF; log views = LOG).
- **Control plane is OFF the bus**: web (AsyncTCP) + UI post commands to the loop
  task via an RPC queue (`control.h`), so commands are never captured/replayed.
  The loop task is the SOLE bus publisher (single-producer).
- **Tools are self-contained packages**: `tools/<name>/` holds BOTH the device
  code (`<name>.h`, `<name>.cpp`) AND its web UI (`ui.js`) in one folder. A tool
  rx/tx on the bus, logs, sees CONFIG/CONTROL events. Adding a tool:
    1. drop `tools/<name>/` with `.h`/`.cpp`/`ui.js`;
    2. C is auto-compiled (`build_src_filter += ../tools/*/*.cpp`, `-I tools`);
       register the instance in main.cpp (`tools.add(&x)`), include
       `"<name>/<name>.h"`;
    3. `ui.js` exports `{ id, label, view }`; `web/app.js` imports it and adds it
       to `TOOLS` (esbuild `nodePaths:["node_modules"]` lets the tool import qrp);
    4. the UI talks to the device via the shared `client.js` (same commands as
       serial/display). `node_blast` is the reference package.
- **C is protobuf-only** (nanopb). TWO schemas: our own `proto/hackmesh.proto`
  (transport/commands, and MeshData/MeshUser for TX crafting — tags match
  upstream, crafted packets byte-verified) + the UPSTREAM meshtastic schema
  (nanopb-generated from the `../protobufs` submodule into `src/ogpb/` by
  `scripts/gen_og_proto.sh`) used for ALL RF packet PARSING — packets from
  newer nodes keep decoding. Central packet API: `include/meshpkt.h`
  (meshSendPacket TX, meshUnpack + meshDataDecode RX). JS may use JSON freely.
- **Key/channel store** (`channels.h`, NVS): named keys + channels-reference-key.
  Decrypt tries EVERY key against EVERY message (wildcard/keyring).
- **One command set, all three front-ends.** `CmdType` (control.h) is the whole
  control surface (set config/keys/channels, tx, node-blast, reboot, shutdown).
  Serial carries any command generically (`0xCE 0xCA | 3 | cmdType | len | body`),
  web via one REST endpoint each, display via a menu. **Add a feature = one
  CmdType + one dispatch case in main.cpp** and all three transports reach it.
- **WiFi AP+STA** (`main.cpp` + gitignored `include/wifi_secrets.h`): if STA
  creds present it joins your network AND keeps the `hackmesh` AP; STA-join
  failure falls back to AP-only. Lets the dev box stay on internet (1 WiFi) and
  reach the device on the LAN. Copy `wifi_secrets.h.example` to set creds.
- **JS client lib** (`web/src/client.js`): one API over HTTP + USB serial,
  browser and Node, all commands + WS stream + serial framing. The dashboard and
  any host script share it. (`http(base).setConfig(...)`, `serial.command(...)`.)

## LilyGo T-Pager hardware reference

Sources (clone to /tmp if needed; not vendored):
- `github.com/meshtastic/firmware` → `variants/esp32s3/tlora-pager/` (pins, rfswitch.h)
- `github.com/meshtastic/device-ui` → `include/graphics/LGFX/LGFX_T_LORA_PAGER.h`

**Radio — LR1121** (multi-band 433/868, also 2.4 GHz): `CS 36`, `DIO1(IRQ) 14`,
`BUSY 48`, `RST 47`. RF switch on chip `DIO5/DIO6` (table in variant rfswitch.h),
TCXO 3.0 V. RadioLib `LR1121` class.

**Display — ST7796 via LovyanGFX 1.2.21**: `SPI2_HOST`, `SCK 35 / MOSI 34 / MISO 33`,
`DC 37`, `CS 38`, `RST -1`, `BL 42` (PWM). freq_write 75 MHz, freq_read 16 MHz.
Panel 222×480, `offset_x 49`, `offset_rotation 3`, `invert=true`, `rgb_order=false`,
`bus_shared=false`, `use_lock=false`.

**SHARED SPI BUS** — display + LoRa + SD all on `SCK 35/MOSI 34/MISO 33`, CS only
differs (display 38, LoRa 36, SD 21). Display flush (UI task) and RadioLib RX/TX
(loop task) hit the same bus → **must serialize** (SPI mutex, or one SPI-owning
task). Meshtastic runs `RADIOLIB_SPI_PARANOID=0` + `CONFIG_DISABLE_HAL_LOCKS=1`.

**I2C** (`SDA 3 / SCL 2`): XL9555 GPIO expander (gates LoRa/KB/SD enable —
init before using them), TCA8418 keyboard (`KB_INT 6`), DRV2605 haptics, BQ27220
fuel gauge, ES8311 audio, IMU. **Rotary encoder**: A 40, B 41, press 7.

**Other**: 16 MB flash, OPI PSRAM (`memory_type = qio_opi`), microSD (CS 21).
**RTC** PCF8563 (I2C 0x51) → set system time at boot. **Battery** BQ27220
(I2C 0x55): voltage 0x08, SoC 0x2C, current 0x0C (sign = charging). **GPS**
u-blox MIA-M10Q: UART RX 4 / TX 12, PPS 13, 38400 baud.

## Status (checkpoint)

### 2026-08-18 night session — T-Pager HARDWARE-VALIDATED, big fixes landed

Real T-Pager on the bench this session (no longer compile-only for these):
- **Radio RX-deaf-after-TX fixed** — the LR11x0 loses its RX **preamble** config
  after every transmit; re-apply `setPreambleLength()` on the TX re-arm (matches
  Meshtastic `LR11x0Interface::startReceive`). Root-caused with a USB serial
  harness (see memory `reference_tpager_usb_serial_debug`). DF now gets replies.
- **Garbled display fixed** — LovyanGFX **DMA** on the shared FSPI bus collides
  with RadioLib's Arduino-SPI; the factory drives the ST7796 non-DMA. Set
  `dma_channel = 0` in `lgfx_pager.h`. Confirmed vs a factory-firmware flash.
- **DF works end-to-end**: real on-wire traceroute probe (dest + bitfield +
  want_ack + next_hop/relay + spoof source), adjustable interval (default 1s,
  set in the picker), passive/probe toggle.
- **BQ25896 charger** now configured like factory (4.288V/704mA/ADC) —
  `power.cpp`. **UNVERIFIED on-bench** (charging behaviour) — check first.
- UX: green focus highlight (border for buttons, green-text for read-only rows),
  emoji menu icons, per-menu focus memory (Back re-selects), Backspace mirrors
  the page Back button, on-device Node DB list, Serbian Latin font glyphs,
  keyboard LED backlight (System > Keyboard light, GPIO46 LEDC).

**Pending — need the bench (can't verify blind):**
- **Keyboard "act like factory"**: DONE — modifiers now LATCH (tap to toggle a
  mode) with a top-bar sym/CAP indicator, matching stock feel. Grid confirmed =
  factory (our idx == factory 0-based k: our SYM=idx20=factory ALT, SHIFT=idx28=
  CAPS, BSP=idx29, 'b'=idx25). STILL bench-pending: full 3-modifier parity
  (factory has separate ALT vs symbol keys; we have one orange = one-modifier
  conflict) and **ALT+B = keyboard LED** (char_b=0x19) — keyboard LED is meanwhile
  on System > Keyboard light. Verify key positions on-bench before any deeper
  remap. Ref: `LilyGoLib/src/LilyGoKeyboard.cpp`.
- **DF audio** (RSSI→pitch on headphone): IMPLEMENTED (`src/audio.cpp`) but
  **UNTESTED on-bench** — ES8311 16kHz/16-bit/slave, ESP MCLK=256fs, tone task,
  DF maps RSSI→200-2000Hz. Pins: I2S BCK 11 / WS 18 / DOUT 45 / DIN 17 / MCLK 10,
  ES8311 @ 0x18, AMP_EN = XL9555 bit 1. ES8311 clocking is finicky — if silent,
  check MCLK present, reg 0x32 volume, headphone vs speaker path, format regs.
  Ref: `LilyGoLib/src/bsp_codec/device/es8311/es8311.c`.

Built and **compiling clean** (`pio run -e tlora-pager`, Flash ~1.44 MB / RAM ~32%):

- LR1121 radio path (rfswitch/TCXO), region=band; SX1276 stub on the devkit env.
- Typed event bus + mutex; shared-SPI lock; UI task pinned to core 0.
- Control/RPC queue (commands off-bus); `POST /api/tx`; CONFIG/keys/channels CRUD.
- LVGL on-screen UI (ST7796/LovyanGFX + encoder + TCA8418), consumes the IN ring.
- RTC→system time (real log `epoch`), BQ27220 battery+charging, GPS geotags (lat/lon
  on every RF frame → wardriving).
- Node Blast tool (NodeInfo spoofing w/ foreign macaddr — the poisoning lever;
  names list, channel/key), keys+channels store in NVS.
- Web dashboard (qrp, Dracula): live stream, packet analyzer (RF-wrapper dissect +
  decrypt + schema decode with keyring, 1-byte PSK bruteforce), Node Blast +
  trkill (traceroute crash) tabs. Protobuf `Envelope` wire.

Both front-ends (web/AsyncTCP + on-screen UI task) are **commands-only**: they
POST to the control queue and read state non-blocking (writes unified through
the loop task; no RPC-with-reply anywhere). Web GETs read globals directly
(benign small-data race); the UI caches snapshots from bus events.

**Verified**: compiles/links; web decrypt+schema-decode against a real capture;
happy-dom render + Envelope/NodeBlast round-trips; **API wire contract** —
browser-encoded bodies decoded by the *real nanopb C decoder* natively (config,
node-blast, tx, keys 16B PSK, channels; confirmed nanopb rejects name > max_size
40 → browser caps length).

Also verified: **JS client → serial command frame → real nanopb C decode**
(SET_CONFIG, NODEBLAST, zero-len REBOOT) + serial parser RF round-trip; web
dashboard is responsive (stacks sidebar < 640px).

QEMU note: Espressif's qemu-system-xtensa needs libSDL2 (no root here) and, even
booted, emulates no WiFi/LoRa/I2C — so it can't exercise the HTTP API. The JS
client lib + native nanopb decoder is how the wire/API is tested off-device.

**NOT hardware-tested** (no board here) — needs bench validation:
- LVGL display timing/rotation/offset, TCA8418 keymap, XL9555 enable sequence.
- LR1121 on-air (sync word, RF paths), shared-SPI arbitration under load.
- I2C peripheral reads (PCF8563/BQ27220), GPS NMEA.

**Open / TODO**:
- **On-screen UI must mirror the web UI, simplified for the small screen**
  (analyzer summary, node-blast, settings, reboot/shutdown, log) — driven by
  encoder/keyboard, posting the same commands. Big; T-Pager LVGL, untestable
  until hardware. Heltec has only the e-ink dual-core log (no menu UI).
- Web Settings tab (keys/channels + region/modem + reboot/shutdown buttons) —
  schema + client.js ready, tab UI unbuilt. Consider refactoring app.js onto
  client.js so UI and lib share one path.
Packet list (web) — final model: **decode-at-ingest**, full decode kept in
**tracked state** (`dec` keyed by id — NOT plain fields; qrp doesn't track
Map/Set or post-assign mutation, so reads must go through the proxy). No
cache/eviction (~120 MB worst case, fine on target). **keyGen token**: on key
change every packet re-decodes; stale-key async decodes bail before writing, so
the sweep workflow can't stripe the distinct sets with mixed-key results.
Filters are **SELECT DISTINCT** (`seen` presence sets → dropdowns, no counts).
`nodes` (tracked) is the NodeInfo→name registry. Sidebar is **scroll-virtualized**
(fixed row height, one derived pass → tracked `view.list`, windowed by scrollTop;
top spacer + window share `winFirst()` so rows align with the scrollbar). Batched
ingest. Reactivity is by construction: producers are effects, the render reads
tracked state — no version-counter hacks, no side-channel between effects.
WS auto-reconnects with exponential backoff (1 s → 10 s cap, reset on open) — no
1 Hz storm at a rebooting ESP32-S3. Key-change re-decode snapshots byId first
(correct by design, not rAF timing). See qrp docs/SHARP-EDGES.md.
- Second USB-CDC (TinyUSB composite, `CFG_TUD_CDC=2`) for raw NMEA out → gpsd/kismet.
- ~~SD append-only capture + replay (bus leg #4)~~ DONE (`sdcap.cpp`, Apps > SD
  Capture) — untested on-bench (real card needed; shared-SPI SD write latency
  under heavy RX is the risk). ~~RF backfill ring~~ DONE (`main.cpp`) — new web
  clients get the last 128 RF frames from a PSRAM ring.
- Point Node Blast at a stored channel/key by id instead of raw fields.
- On-device (C) decrypt path using the key store (currently browser-side only).
- Packet editing (per-bit / hex / protobuf editors) + craft/replay.
- Heltec bench: verify GxEPD2 panel class (`src/eink_log.cpp`); add ADC battery
  path (BATTERY_PIN 20 / ADC_CTRL 19) — BQ27220/PCF8563 are T-Pager-only.
- Meshtastic PHY match on SX1262/LR1121 if RX hears nothing (sync word 0x2b,
  explicit header, CRC, preamble) — verify against real traffic.
