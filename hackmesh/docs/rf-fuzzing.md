# RF fuzzing real targets (conducted setup)

The native libFuzzer harness (`docs/fuzzing.md`) covers the Linux-visible
crash classes. The classes it structurally **cannot** see — newlib `%f`
stdio-lock wedges, OLED render overflows, WDT starvation, ISR-context bugs —
need a real radio on real silicon. This is the over-the-wire version.

## The bench

```
bench PC ──USB/WiFi──> hackmesh (TX modem, this firmware)
bench PC <──USB serial── victim node (stock meshtastic fw)

hackmesh SMA ── 30–40 dB attenuator ── victim SMA
```

- **Conducted, not radiated**: a coax run through a 30–40 dB attenuator
  instead of antennas (an RF chamber works too, the cable is cheaper and
  deterministic). No duty-cycle/legal concerns inside the cable; link budget
  is still comfortably above the noise floor at these distances.
- The victim's **USB serial on the same PC** is the whole point: a stack
  trace with addresses beats a "node went quiet" every time. Run
  `pio device monitor -b 115200` (or `tools/crashdecode/crashdecode.py`
  later against the matching ELF) in a second terminal.
- One hackmesh device fuzzes one victim at a time; the fuzzer is the PC.

## Architecture

The fuzzer brain is **off-device** (`scripts/rf-fuzz.mjs`, plain Node, no
deps beyond the repo) because iteration is free there and the crash evidence
lands on the same box. hackmesh is a dumb TX modem: `POST /api/tx` already
accepts a complete raw RF frame (16-byte header + encrypted payload), and the
WS stream (`/ws`) echoes all RF for the liveness probe. Nothing to reflash
for new fuzzing strategies — edit the script, rerun.

- **Seeds**: 14 valid Data plaintexts spanning the dispatch surface (text,
  position, nodeinfo, routing, admin, telemetry x4 incl. FLT_MAX, traceroute,
  waypoint, detection, rangetest, store&forward).
- **Mutation**: 1–3 ops per case — interesting byte values, bit flips,
  truncation, stray-byte append, slice duplication, varint continuation
  injection. All packets are properly encrypted (mutations hit the *decode
  and dispatch* paths, not the decrypt-reject path).
- **Crypto**: AES-CTR with the meshtastic nonce (`id‖from`) and the 4-byte
  big-endian counter quirk — known-answer-tested at startup against the
  harness-verified union-overflow corpus bytes (refuses to run on mismatch).
- **Liveness**: every 25 cases, a DM with `want_ack` to the victim; the
  victim's routing layer must ACK. Silence within the timeout = suspected
  crash → the last 8 cases (seed, mutations, full plaintext hex) go to the
  JSONL log and the run stops (unless `--keep-going`).

## Run it

```sh
node hackmesh/scripts/rf-fuzz.mjs --host http://192.168.4.1 \
    --victim 0x1234abcd --rate 5 --log victim-c6.jsonl
```

Ctrl-C for a clean stop (the log says how many cases ran). After a
`SUSPECTED-CRASH`, grab the victim's serial trace, then minimize by hand:
replay the logged `plain` hexes one at a time (`--rate 1 --probe-every 1`)
until the wedge reproduces — the log is the reproducer.

## Notes

- Targets by platform: ESP32-C6/C3 (single-core stdio wedges — telemetry
  seeds), nRF52/RP2040/STM32 with screens (render overflow — bigfloat
  telemetry seeds), anything pre-2.6.2 (union/assert classes — already
  weaponized in the Crash tool).
- False positives happen (a busy victim can miss an ack); the serial trace is
  the ground truth. The log's `recent` window exists for that judgement.
- The fuzzer id is fixed (`0x600df00d`) so acks route back; case `from` ids
  are random-high-bit (unknown-source paths get exercised, like the
  traceroute wedge needs).
- `--channel`/`--key` default to LongFast defaults; point them at whatever
  the victim actually uses.
