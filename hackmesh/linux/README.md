# hackmesh on the M5Stack CardputerZero (native Linux)

A userspace port of hackmesh to the **CardputerZero** (Raspberry Pi CM0, Debian
trixie) with the **Cap LoRa‑1262** head — not an ESP firmware, but the same
`../src/` fabric (`radio → bus → { nodedb, UI, tools, web }`) compiled for Linux.

## What it is

The shared firmware is portable C++; this tree supplies the **board** it was
missing: a Linux backend behind thin Arduino/ESP shims.

| Firmware subsystem | Linux implementation |
|--------------------|----------------------|
| SX1262 radio       | `src/cm0_hal.cpp` — `RadioLibHal` over `/dev/spidev0.1` + `/dev/gpiochip0` (gpio‑cdev v2); PI4IO antenna gate, EXT5V cap power. `src/radio_cm0.cpp` wires RX→bus, queued TX. |
| Display (LVGL)     | `../src/screen.cpp` on `/dev/fb0` via lv_drivers fbdev (`#if HACKMESH_LINUX`). |
| Keyboard           | `linuxKbReadCb` reads evdev `/dev/input/event3`: arrows **and** vim hjkl nav, edit‑mode text fields, dropdown value‑change, back‑nav. |
| Audio              | `src/hm_audio.cpp` — PipeWire (`pw-cat`) tone synth → ES8389. |
| GPS                | `src/hm_gps.cpp` — u‑blox NMEA on `/dev/ttyS0` @115200 (EXT5V‑powered). |
| Battery            | `src/hm_stubs.cpp` — bq27220 via `/sys/class/power_supply`. |
| NVS / SD           | `platform/Preferences.h` + `platform/SD.h` — file‑backed under `~/.hackmesh/`. |
| Tools              | `src/hm_tools.cpp` — instantiates the attack suite, driven from the control queue. |
| FreeRTOS/Arduino   | `platform/` shims (threads = `std::thread`, semaphores = `std::mutex`, …). |

## Build

Cross‑compiled for aarch64 in Docker (qemu binfmt). Vendored deps are **not**
committed (see `.gitignore`) — fetch them once:

```bash
mkdir -p third_party && cd third_party
git clone --depth 1 -b release/v8.4 https://github.com/lvgl/lvgl
git clone --depth 1 https://github.com/lvgl/lv_drivers
git clone --depth 1 -b 7.1.2 https://github.com/jgromes/RadioLib
cd ..
./build.sh        # -> build/hm-screen  (aarch64 ELF)
```

## Run / install

Copy `build/hm-screen` to the device and run it, or package it as the APPLaunch
app `m5cardputerzero-hackmesh` (a `.deb` with the binary at
`/usr/share/hackmesh/bin/hackmesh`, a `.desktop`, and an 8‑bit‑RGBA icon — the
launcher's PNG loader rejects 16‑bit). It then appears in the carousel.

Env flags: `HM_NORADIO=1` (skip the SX1262), `HM_FUZZ=1` (flood the bus with
malformed RF frames — decode‑path smoke test).

Entry point: `src/hm_screen_main.cpp`.
