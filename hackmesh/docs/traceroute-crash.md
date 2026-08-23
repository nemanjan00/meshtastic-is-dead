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

## Vector 5: packet-pool exhaustion — audit 2026-08 (no upstream fix, any version)

Flood-assisted, unlike the single-packet vectors. The victim's static packet
pool (46–70 entries on nRF52/RP2040/ESP32-without-PSRAM) returns NULL when
drained, and every RX/relay/ack call site derefs the allocation unchecked
(`RadioLibInterface:591` on first RX, `NextHopRouter:148/35` on relay,
`Router:210` via `allocForSending` on ack/nak, `MeshService:114` on
phone-forward, `NodeInfoModule:63` on changed-name NodeInfo). Two packet
shapes alternate (4:1):

- **PIN**: DM to a fake third party (`0xDEADBEEF`) with `next_hop` = the
  victim's low id byte and hops left. The victim relays it and parks a
  `PendingPacket` in its retransmission map (~4–12 s each), one per distinct
  from/id — unique every tick. TX-queue and toPhone slots fill alongside.
- **TRIGGER**: want_ack DM to the victim itself, forcing the ack path's
  `allocAckNak → allocForSending → allocZeroed()` deref. Once the pool is
  dry, every pin is also a trigger — the RX alloc derefs first.

Uses the **target** field (unlike vectors 3/4) — it is the next-hop victim.
Keep it running: this is probabilistic, not one-shot; time-to-kill depends on
airtime preset and how busy the victim's phone link is. PSRAM/STM32WL targets
abort on `assert(p)` under whole-heap exhaustion instead (much harder).
Found by the 2026-08 code audit; no upstream fix exists — the hardening
commits never touched the pool. This is the vector for **nRF52 screenless**
(T1000-E's previously empty cell) on any firmware version.

**Falsified accelerator (documented so nobody retries it):** the `p_encrypted`
recursive-overwrite leak (`87f1f9d34`, fw < 2.7.23) looked like a shortcut —
one permanently leaked pool entry per want_response NodeInfo. It does NOT work
over RF: the leak needs the victim to emit a *broadcast* reply while inside
`handleReceived`, and every RF module reply is a unicast DM via `setReplyTo`
(the only broadcast reply paths are periodic timers and UART/phone-driven
traffic). Differential ASan test at v2.7.15: 10× want_response NodeInfo vs
10× without — identical constant 32 B startup leak in both arms, zero
per-packet growth. The leak is real but API/phone-side only.

## Usage

- Target from the Node DB ("Use for attacks" prefill) or the dropdown; from
  is a fresh random unknown id per packet by default (a pinned source is
  settable). Channel hash + key from the store picker or raw fields.
- Vectors are checkboxes (on-screen switches / web checkboxes); none ticked
  = traceroute only (the classic). Several ticked = alternate one after
  another per packet.
- **Vectors 3 (union overflow) and 4 (telemetry) are broadcast-only** — the
  crash is on the victim's own rebroadcast/render/log path, so they ignore
  the target field and hit every vulnerable node in range. Vectors 1, 2 and 5
  use the picked target (5 needs it as the next-hop relay victim).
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

**The wedge class is wider than telemetry/traceroute**: `printPacket`
formats `rxSNR=%g` (`RadioInterface.cpp:755`) for EVERY received packet at
`LOG_DEBUG` — and official builds ship with DEBUG on (the C6 dump shows
DEBUG lines). dtoa is small for real SNR values, so the window per print is
narrow, but the rate is the lever: any high-rate flood exercises the float
path continuously on a single-core node. Squat/Node Blast at MediumFast
already deliver that — no special packet content needed, just volume.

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

## Vector 4: telemetry float — render overflow (nRF52/RP2040/STM32) + %f wedge (single-core ESP32)

Fires `TELEMETRY_APP` broadcasts with every metric float at ~FLT_MAX,
**cycling through all four variants** — environment, air quality, power,
health — because each has its own attacker-float code paths (render fix:
upstream #10862, only on 2.8-dev). A node that
renders the telemetry on its OLED formats the floats via `String(float)` —
on **nRF52/RP2040/STM32** that's `dtostrf` into a fixed `char[33]`, and a
value near FLT_MAX formats to ~41 chars → stack overflow on the render path.
ESP32 is immune there (heap-allocated String).
Broadcast: any in-range node displaying the telemetry frame dies. Found by
upstream's own adversarial fuzzing (commit `b4dd76a4d`, July 2026) — **no
released firmware contains the fix**, so this is the one vector that works
against current versions. Not harness-verifiable here (our fuzz build is
screenless, `HAS_SCREEN=0`); verified by upstream's ASan repro.

**Same packet, second bug class (single-core ESP32):** every telemetry
variant's RX path logs its metrics with `LOG_INFO` `%f` —
`handleReceivedProtobuf` in EnvironmentTelemetry (4 lines, ~15 floats),
AirQualityTelemetry (CO2/HCHO/PM), PowerTelemetry (ch1..ch3 V/I) and
HealthTelemetry (body temp), gated only by `DEBUG_PORT && !DEBUG_MUTE`
(both default). That's the same newlib dtoa stdio-lock wedge class as vector
1 — no screen, no config, no admin needed, and FLT_MAX values maximize dtoa
runtime (widest wedge window). Cycling the variants sweeps **all** `%f` RX
paths; Position RX logging is integer-only, so nothing else is missed. One
broadcast hits nRF52/RP2040/STM32 on the render path AND single-core ESP32
(C6 confirmed class, C3/C2 likely) on the logging path.

## Other advisories surveyed (not crash vectors)

Full sweep of the meshtastic/firmware security advisories (2026-08):

- **CVE-2026-42566** (GHSA-7ph5): malformed `User.long_name` poisons the node
  DB and breaks the **iOS app's** BLE sync — degrades app management, does not
  crash radios. (Potential node-poisoning attack, not a crash vector.)
- **CVE-2024-45038** (GHSA-3x3r): crash via malformed **MQTT** packet, fw <=
  2.4.0, needs MQTT downlink enabled and a hostile broker — not RF-craftable.
- **CVE-2025-55293** (GHSA-95pq): NodeInfo overwrites any saved publicKey in
  the NodeDB (fw < 2.6.3) — the key-poison half of the KNOWN_ONLY relay
  bypass + PKI impersonation chain; see `docs/impersonate.md` for the full
  chain (including the still-open first-seen variant on current fw).
- CVE-2024-51500 (broadcast-from amplification), CVE-2024-47065 (traceroute
  not rate-limited), CVE-2025-53627 / CVE-2025-21608 (forged DMs),
  CVE-2024-47078/47079 (MQTT authz / remote-hardware checks),
  CVE-2025-52464 (repeated keypairs), CVE-2025-55292 (licensed-flag spoof) —
  protocol/auth issues, no radio crash.

## Commit-history sweep (2026-08): crash fixes without advisories

Reviewed `git log` for crash/memory fixes beyond the published advisories.
Notable finds:

- **`b4dd76a4d` / `52f959c22` (July 2026, "Harden against crafted-packet
  crashes")** — upstream's own adversarial fuzzing of the RF decode → dispatch
  → render paths. Yielded vector 4 above, plus: GeoCoord UTM/MGRS OOB reads on
  extreme Position coords (UBSan findings — reads garbage on hardware, not a
  reliable crasher; skipped), TraceRouteModule `snr_back[-1]` OOB read
  (1-byte, benign; the same printRoute we exploit harder with vector 1),
  malformed-UTF-8 strings crashing *phone* decoders (app-side, see
  CVE-2026-42566), SerialModule NULL deref on malformed POSITION_APP (needs
  serial NMEA/CALTOPO mode — config-gated, skipped), RangeTest/StoreForward
  unterminated/past-size reads (benign on embedded memory; skipped).
- **`d846780a9` (admin E5 fuzzer findings)** — two remote DoS crashes, both
  **admin-gated** (need an authorized admin key / admin channel): SIGFPE from
  LoRaConfig{use_preset=false, bandwidth=0} (`hash(name) % 0`), and infinite
  recursion in `Channels::getKey` from a SECONDARY channel at the primary
  slot with empty PSK. Not unauthorized-RF craftable on current defaults;
  old nodes that die to these also die to vector 3.
- **`1dde97f80` (aes_ccm partial-block OOB write)** — real bug, but every
  caller already passes slack buffers ("nothing misbehaves today" per the
  commit) — not triggerable as a crash. Skipped.
- `5c5cb094e` (admin dispatcher loopTask stack overflow) — also admin-gated.

## Bug-class taxonomy (2026-08): what's covered vs ruled out

The five vectors map onto five crash *classes*; the rest of the taxonomy was
swept and is empty for unauthorized RF crashes. Coverage by version/platform:

| vector | class | versions | platforms |
|---|---|---|---|
| 1 traceroute | deadlock/WDT wedge (`%f` stdio lock) | v2.5.0 → latest | single-core ESP32 (C6 confirmed) |
| 2 routing | assertion failure | < 2.6.2 | all (shared router C++) |
| 3 union overflow | memory corruption (type confusion) | < 2.6.2 | all |
| 4 telemetry | stack overflow (dtostrf) + `%f` wedge | latest (fix 2.8-dev only) | nRF52/RP2040/STM32 (needs screen) + single-core ESP32 |
| 5 pool exhaust | missing NULL checks under exhaustion | any (unfixed) | nRF52/RP2040/ESP32-no-PSRAM (incl. screenless) |

Empty cells on latest firmware: **dual-core ESP32** (heap String, two cores
absorb the wedge, PSRAM pool) — nothing yet. Everything else is covered.

| class | status |
|---|---|
| deadlock / WDT wedge (stdio lock, `%f` printf) | **vectors 1 + 4** (single-core ESP32) |
| assertion failure (packet-driven `assert`) | **vector 2** (fw < 2.6.2) |
| memory corruption via type confusion | **vector 3** (decoded/encrypted union, fw < 2.6.2) |
| stack overflow via unsafe formatting | **vector 4** (dtostrf char[33], nRF52/RP2040/STM32) |
| SIGFPE / div-by-zero | empty for RF: only admin-gated (LoRaConfig `bandwidth=0`) or sensor-local (wind averaging, `726d53917`) |
| attacker-driven loop bounds → task WDT | empty: packet loops are bounded by payload.size (≤ 237 B) |
| recursion → stack exhaustion | admin-gated only (`Channels::getKey`) |
| NULL derefs | config-gated (SerialModule NMEA mode) or phone/API-side |
| races (AirTime etc., `f5314148c`) | real but not deterministically craftable; needs threaded stress, not packets |
| **missing NULL checks under pool/heap exhaustion** | **vector 5** (flood-assisted: pin retransmission entries until the static pool drains; nRF52/RP2040/ESP32-no-PSRAM, any version) |
| heap/queue/nodedb exhaustion | flood-class soft DoS, not a crafted-packet crash |
| app-side decode crashes | CVE-2026-42566 class — kills the *phone*, not the radio |

So: four classes weaponized, six ruled out with evidence, two out of scope
(floods, app-side). New classes will most likely come from upstream's own
adversarial-fuzzing commits — watch for more "harden crafted-packet" PRs.

## Code audit (2026-08): full RX-dispatch read, beyond fuzzing

Five audit packages read the complete RX path at HEAD (`14e998e6c`), focused
on what single-packet fuzzing cannot see: multi-packet state, default-config
combos, integer semantics, cross-thread interactions.

**Findings:**

- **Packet-pool exhaustion → NULL derefs** (the taxonomy row above) — the
  headline. Every `packetPool.allocCopy/allocZeroed` on the RX/relay/ack paths
  derefs unchecked: first RX (`RadioLibInterface:591`), relay
  (`NextHopRouter:148`), retransmission (`NextHopRouter:35`,
  `ReliableRouter:21`), ack/nak replies (`Router:210` via
  `MeshModule::allocAckNak` — reachable by any want_ack DM),
  phone-forwarding (`MeshService:114`), changed-name NodeInfo
  (`NodeInfoModule:63`). Pool = 46–70 static entries, pinnable via TX queue +
  pending retransmission map (~4–12 s per entry) + toPhone queue. No upstream
  fix; the hardening commits didn't touch the pool.
- **S&F cross-thread race** (`StoreForwardModule` `lastRequest`
  unordered_map mutated from router thread and PhoneAPI thread with no lock)
  + **permanent map growth** keyed by spoofed senders (~150 KB/h, converts to
  `assert(p)` abort on PSRAM targets). Needs S&F server + phone; ESP32.
- **NodeDB full-of-untouchables** → `meshNodes->at()` throws
  `std::out_of_range` → terminate. Remote trigger is trivial, but the
  precondition (every node favorite/ignored) is user-driven, not attacker-
  driven — verified: incoming messages do NOT auto-favorite (only
  outgoing-DM recipients, `CannedMessageModule:1114`, plus phone/UI
  add_contact), so an attacker cannot manufacture the favorites. Not a
  vector.

**Clean with evidence (do not re-audit):** crypto/PKI/admin (length guards,
weak-key checks, auth-before-dispatch all correct; XEdDSA does not exist at
this HEAD), traceroute route/snr arrays (self-bounding; `snr_back[-1]` is a
benign in-struct read), waypoint (PB_VALIDATE_UTF8 gates the renderer), MQTT
mesh-side + map report, MeshPacketSerializer (portduino-only, never on
hardware), position/nodeinfo string handling into NodeDB, PacketHistory
index arithmetic, phone queues (drop-oldest, self-limiting), PKI decrypt
underflow (gated by `rawSize > MESHTASTIC_PKC_OVERHEAD`).

## After the crash

Grab the victim's serial dump and symbolize it with
`tools/crashdecode/crashdecode.py` (RISC-V + Xtensa) against a matching ELF —
that's the bug-report workflow.

## Implementation pointers

- `tools/trkill/trkill.cpp` — vector round-robin in `tick()`, `fireOne()`
  (traceroute), `fireRouting()` (routing assert), `fireUnionOverflow()`
  (CVE-2025-24797, via `MeshSendOpts.rawData` verbatim Data plaintext),
  `fireTelemetryFloat()` (FLT_MAX metrics, cycling all four Telemetry
  variants) and `firePoolExhaust()` (pin/trigger flood, uses
  `MeshSendOpts.nextHop`).
- On-screen page + confirm gate + vector switches: `src/screen.cpp`
  (`openTrkill`, page titled "Crash").
- Web tab: `tools/trkill/ui.js` (node-db picker fed by the shared registry).
