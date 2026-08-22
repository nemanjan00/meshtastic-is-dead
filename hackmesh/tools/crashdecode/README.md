# crashdecode

Symbolize an ESP32 panic / watchdog dump against a firmware ELF — turn a wall
of hex registers into `function @ file:line`.

Built for the hackmesh workflow: a crafted packet knocks over a victim node,
you grab its serial crash dump, and this tells you exactly where it died so it
can go into a bug report to the Meshtastic crew (or a fix of our own).

Handles both CPU families:
- **RISC-V** (ESP32-C6 / C3 / H2 / P4) — parses the `MEPC`/`RA` register dump,
  `mcause`/`mtval`, and stack-scanned return addresses.
- **Xtensa** (ESP32 / S2 / S3) — parses `Backtrace: 0x..:0x..` pairs and the
  `PC`/`A0` registers.

It also decodes the ROM reset reason (e.g. `TG0_WDT_HPSYS` = interrupt/task
watchdog → CPU stuck) so you know *what kind* of death it was before you even
have the ELF.

## Usage

```sh
# paste the dump on stdin
./crashdecode.py --elf firmware.elf < dump.txt

# just parse — see the addresses & reset reason without an ELF
./crashdecode.py --no-resolve < dump.txt

# best-effort: fetch a matching stock ELF from meshtastic/firmware releases
./crashdecode.py --fetch --version 2.7.15 --board heltec-ct62 < dump.txt
```

No dependencies (Python 3 stdlib only). The `addr2line` toolchains are located
automatically from `PATH` and `~/.platformio/packages` (PlatformIO installs
`riscv32-esp-elf-*` and `xtensa-esp32s3-elf-*`). Override with `--addr2line`.

## Getting the right ELF

**The ELF must match the victim's firmware exactly — same version *and* board.**
A mismatched ELF resolves to garbage (or `??`). Two ways to get it:

1. **Build stock Meshtastic for that env** (most reliable):
   ```sh
   cd firmware            # the upstream submodule
   git checkout v2.7.15   # the victim's version
   pio run -e heltec-ct62 # the victim's board env
   # -> .pio/build/heltec-ct62/firmware.elf
   ```
   then `./crashdecode.py --elf firmware/.pio/build/heltec-ct62/firmware.elf < dump.txt`

2. **`--fetch`** — queries the GitHub releases API for a `.elf` asset matching
   version+board. Meshtastic doesn't publish debug ELFs for every board, so this
   can miss; fall back to building.

## Output

- `<-- FAULT` marks the instruction the CPU was executing when it died (`MEPC`
  on RISC-V, `PC` on Xtensa).
- `<-- caller` marks the return address (`RA` / `A0`).
- Remaining frames are stack-scanned return addresses (a poor-man's backtrace);
  unresolved stack noise is hidden unless you pass `--all`.
- Inlined frames are shown indented under their call site.

## Flags

| flag | meaning |
|------|---------|
| `--elf PATH` | firmware ELF to symbolize against |
| `--dump PATH` | read dump from a file (default: stdin) |
| `--no-resolve` | parse & print addresses only, no symbolization |
| `--all` | show every frame incl. unresolved stack noise |
| `--max N` | cap frames resolved (default 40) |
| `--fetch` | download a matching stock ELF (needs `--version` + `--board`) |
| `--addr2line PATH` | override the toolchain binary |

## Samples

- `samples/c6-traceroute-wdt.txt` — the real ESP32-C6 interrupt-watchdog dump
  from the crafted-traceroute DoS (see `memory/project_traceroute_c6_dos.md`).
- `samples/s3-example.txt` — an Xtensa/S3 backtrace, addresses resolve against a
  local `tlora-pager` build.
