# Crash (trkill) — crash-vector battery

Sends packets that are known to crash specific Meshtastic firmware/platform
combinations at a chosen victim — one after another (round-robin per
interval) when several vectors are enabled, or just one when a single
checkbox is ticked. Repeating holds a vulnerable node down as a sustained
DoS.

**Only run this on a mesh you are authorized to test.** The on-screen flow is
confirm-gated for a reason.

## Vector 1: traceroute — the C6 watchdog wedge (v2.5.0+, ESP32-C6 confirmed)

Fires the minimal traceroute request — `Data{portnum=TRACEROUTE_APP(70),
want_response=true}`, **empty** RouteDiscovery, no bitfield (`08 46 18 01`) —
from an unknown source id at a chosen victim. On vulnerable nodes (confirmed
ESP32-C6, e.g. Heltec CT62) the reply-to-unknown-source path wedges the CPU
and the interrupt watchdog reboots the node.

### Why it crashes (what we know)

The victim tries to build+send a reply (`want_response`) addressed to a source
it cannot route to (a fresh unknown id), and that path wedges the CPU on the
affected builds — death by `TG0_WDT_HPSYS` (interrupt watchdog). The crafted
request keeps `hop_start == hop_limit` so the victim sees 0 hops and never
inserts unknown hops. See `memory/project_traceroute_c6_dos.md` for the
research trail, and `tools/crashdecode/samples/c6-traceroute-wdt.txt` for a
real dump.

## Vector 2: routing want_response assert — GHSA-4q84-546j-3mf5 (fw < 2025-03-16)

Fires `Data{portnum=ROUTING_APP(5), payload=Routing{error_reason=NO_RESPONSE(8)}
(bytes 18 08), want_response=true}`. On firmware **before dc100e4d3
(2025-03-16)**, `RoutingModule::allocReply()` hits `assert(0)` when a ROUTING_APP
packet asks for a response. Reproduced in the fuzz harness at 1640fb105 — only
this corpus case aborts; 2.7.15+ survive. Broadcast works, so it reaches every
vulnerable node in range. See `docs/fuzzing.md`.

## Vector 3: decoded/encrypted union overflow — CVE-2025-24797 (fw < 2.6.2)

Fires an **encrypted** broadcast carrying the malformed Data plaintext
`08 90 51 ff` — `Data{portnum=10320}` followed by a stray 0xFF. On firmware
before 2.6.2 the victim decrypts it (default channel key), `pb_decode` writes
`portnum` into the `decoded`/`encrypted` **union** — overlapping
`encrypted.size` — then FAILS on the stray byte. `which_payload_variant` stays
`encrypted_tag` with `encrypted.size = 10320`, and when the victim rebroadcasts,
`RadioInterface::beginSending()` runs `memcpy(radioBuffer.payload /*240 B*/,
p->encrypted.bytes, 10320)` — an attacker-sized heap overflow that can reach
the worker thread's vtable pointer (RCE per the researchers' PoC,
[Alainx277/CVE-2025-24797](https://github.com/Alainx277/CVE-2025-24797)).

Broadcast-only by design: the crash is on the victim's **own rebroadcast**
path, so it needs hops (`hop 3/3`) and a flood — a DM would never be
forwarded. Every vulnerable neighbor in range goes down. Fixed by the same
`dc100e4d3` as vector 2 (decode into a temp, commit only on success), first
released in 2.6.2. Harness-verified: crashes v2.6.1, survives v2.6.2
(`docs/fuzzing.md`).

## Usage

- Target from the Node DB ("Use for attacks" prefill) or the dropdown; from
  is a fresh random unknown id per packet by default (a pinned source is
  settable). Channel hash + key from the store picker or raw fields.
- Vectors are checkboxes (on-screen switches / web checkboxes); none ticked
  = traceroute only (the classic). Several ticked = alternate one after
  another per packet.
- Interval default 500 ms; count 0 = continuous. Stop via the same page or
  CONTROL/END.
- Web tab ("crash") offers the same parameters via `POST /api/tools/trkill`.

## Forensics (2026-08): traceroute crash confirmed on CURRENT official firmware

The sample dump (`tools/crashdecode/samples/c6-traceroute-wdt.txt`) was
reverse-pinned by address containment against official `debug-elfs-esp32c6`
release zips:

- victim: **M5Stack Unit C6L, official v2.7.26.54e0d8d** (Saved PC inside
  `NetworkInterface::macAddress()` only in that version; 2.7.24/2.7.19 ruled
  out by containment).
- MEPC inside `vPortEnterCritical` + `TG0_WDT_HPSYS` reset => the CPU was
  spinning on a lock when the **interrupt watchdog** fired.
- RA inside `_dtoa_r` (dtoa.c) => it was stuck in a **`%f` printf** — matching
  the reply path's float SNR logging (`printRoute` "%.2fdB"). The wedge is a
  stdio/lock deadlock during float formatting on the single-core C6, not a
  hop-logic loop.

## Vulnerability matrix (traceroute vector: versions + hardware)

**Versions:** the `%f` route logging (`printRoute` "%.2fdB") landed in
`33ced7e87` ("Add two-way traceroute result with SNR per hop", 2024-08-18),
first released in **v2.5.0**. So: **v2.5.0 .. present (v2.7.26 confirmed
crashing)**. Anything pre-2.5.0 lacks the float-format wedge path.
Gating: the float logging is behind `DEBUG_PORT && !DEBUG_MUTE` — both
defaults on ESP32 builds.

**Hardware:**

- **ESP32-C6 — CONFIRMED** (M5Stack Unit C6L, official v2.7.26). Single core:
  a stuck critical section starves the interrupt watchdog (`TG0_WDT_HPSYS`).
- **ESP32-C3 / C2 — likely**: same single-core RISC-V + TG0_WDT shape.
- **ESP32 / S2 / S3 (dual-core) — uncertain**: TG0_WDT exists, but a
  single-held lock usually just blocks a task on the other core rather than
  starving interrupts. (Earlier bench notes said "notably ESP32-C6".)
- **nRF52 / RP2040 / STM32 — not this crash**: no ESP-IDF/newlib/WDT path.

## Other advisories surveyed (not crash vectors)

Full sweep of the meshtastic/firmware security advisories (2026-08):

- **CVE-2026-42566** (GHSA-7ph5): malformed `User.long_name` poisons the node
  DB and breaks the **iOS app's** BLE sync — degrades app management, does not
  crash radios. (Potential node-poisoning attack, not a crash vector.)
- **CVE-2024-45038** (GHSA-3x3r): crash via malformed **MQTT** packet, fw <=
  2.4.0, needs MQTT downlink enabled and a hostile broker — not RF-craftable.
- **CVE-2025-55293** (GHSA-95pq): NodeInfo overwrites any saved publicKey in
  the NodeDB — an attack primitive (key overwrite), not a crash.
- CVE-2024-51500 (broadcast-from amplification), CVE-2024-47065 (traceroute
  not rate-limited), CVE-2025-53627 / CVE-2025-21608 (forged DMs),
  CVE-2024-47078/47079 (MQTT authz / remote-hardware checks),
  CVE-2025-52464 (repeated keypairs), CVE-2025-55292 (licensed-flag spoof) —
  protocol/auth issues, no radio crash.

## After the crash

Grab the victim's serial dump and symbolize it with
`tools/crashdecode/crashdecode.py` (RISC-V + Xtensa) against a matching ELF —
that's the bug-report workflow.

## Implementation pointers

- `tools/trkill/trkill.cpp` — vector round-robin in `tick()`, `fireOne()`
  (traceroute), `fireRouting()` (routing assert) and `fireUnionOverflow()`
  (CVE-2025-24797, via `MeshSendOpts.rawData` verbatim Data plaintext).
- On-screen page + confirm gate + vector switches: `src/screen.cpp`
  (`openTrkill`, page titled "Crash").
- Web tab: `tools/trkill/ui.js` (node-db picker fed by the shared registry).
