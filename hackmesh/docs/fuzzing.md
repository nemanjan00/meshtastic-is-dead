# Fuzzing the Meshtastic router locally (attack regression tests)

Meshtastic builds and runs on Linux (portduino, `pio run -e native`), and
upstream ships a libFuzzer harness in `firmware/.clusterfuzzlite/` — but the
OSS-Fuzz container scripts assume that container's toolchain (clang + libc++,
llvm-ar, static glibc, /usr/lib paths). `scripts/fuzz-local.sh` replicates it
on a normal box, **without touching the firmware submodule** (a git worktree +
glue scripts in /tmp), so you can jump versions freely.

## Usage

```sh
hackmesh/scripts/fuzz-local.sh            # fuzz-test the submodule's HEAD
hackmesh/scripts/fuzz-local.sh v2.7.15    # ...or any tag/branch/commit
```

Each run: builds deps once (`/tmp/fuzzprefix`), checks the ref into
`/tmp/fw-fuzz-<ref>`, builds a libFuzzer+ASan `meshtasticd`, then runs the
attack corpus (`/tmp/corpus/*`) — one pass per packet. **An input that aborts
the target = the attack lands on that version.** A crash artifact written by
the fuzzer unserializes to the offending MeshPacket (decode with the web
schema, inject to a real node over the serial bus for an on-air PoC).

## The corpus = our attacks

`scripts/gen_attack_corpus.mjs` serializes MeshPackets via the web dashboard's
protobufjs schema (offline, no Python meshtastic lib needed):

- `attack-trkill` — the C6 traceroute crash (empty RouteDiscovery +
  want_response from an unknown source).
- `attack-routing-wantresp` — GHSA-4q84-546j-3mf5 (Routing error +
  want_response, broadcast).
- `attack-nodeblast` — NodeInfo with a foreign MAC (poisoning primitive;
  a *survive* control for the User path).
- `attack-union-overflow` — CVE-2025-24797: ENCRYPTED variant, default
  LongFast key. Decrypts fine, then pb_decode writes Data.portnum=10320 into
  the decoded/encrypted union (overlapping `encrypted.size`) and fails on a
  stray 0xFF — the victim's rebroadcast memcpy overflows radioBuffer.
- `control-text`, `control-self-nodeinfo` — must never crash.
- **Sequences (`seqNN{a,b}-*`)** — the fuzzer runs the whole corpus in one
  process (argv order = alphabetical glob) and NodeDB persists between
  inputs, so ordered pairs ARE multi-packet sequences. Each registers its
  sender with a NodeInfo first (`seqNNa`), then attacks from that KNOWN id
  (`seqNNb`) — covering branches invisible to single-packet sweeps:
  known-source traceroute replies (named printRoute path), named-sender `%f`
  telemetry logging, known-source routing replies, changed-name NodeInfo
  (`updateUser` hasChanged -> allocCopy -> sendToPhone), union-overflow from
  a known sender, and want_ack DM ack generation.

Add new attacks there when a tool gains one. (Crash vector 4, the telemetry
float broadcast, has no corpus case on purpose: it crashes the screen-render
and ESP32-stdio paths, neither of which exists in the screenless native
build — the decode path itself is already swept by gen_field_sweep.mjs.)

## Results so far

| version | attack corpus | note |
|---|---|---|
| v2.7.15 | survives | + 32 B ASan leak on the want_response reply path |
| v2.7.16 | survives | same 32 B leak |
| v2.7.17 | survives | clean executions |
| HEAD (2.8.0-pre) | survives | routing case reaches deep into the reply path and lives |
| v2.6.1 | **routing + union-overflow CRASH** | see below |
| v2.6.2 | survives | both fixed; ASan leaks only (18 KB/153 allocs, benign class) |

## Version-boundary proof: dc100e4d3 fixed BOTH 2025 router CVEs

Commit `dc100e4d3` ("Cleanup", 2025-03-16, first released in **2.6.2**) is the
single fix for both router crash CVEs: it removed the `assert(0)` in
`RoutingModule::allocReply()` (GHSA-4q84) AND refactored `perhapsDecode()` to
decode into a temp struct, committing to the packet only on success
(CVE-2025-24797, plus a new DECODE_FATAL drop for oversized ciphertext).

Harness runs (corpus packet + one follow-up loop iteration, so the
rebroadcast path actually fires):

| case | v2.6.1 (parent era) | v2.6.2 (fixed) |
|---|---|---|
| `attack-routing-wantresp` | **aborts** (assert) | survives |
| `attack-union-overflow` | **crashes** (deadly signal) | survives |
| everything else | survives | survives |

The union-overflow case needs the extra loop iteration: the corrupted packet
is queued for rebroadcast, and `RadioInterface::beginSending`'s
`memcpy(radioBuffer.payload, p->encrypted.bytes, 10320)` into the 240-byte
buffer only runs when the TX path drains the queue — matching the ASan trace
in the researchers' PoC (github.com/Alainx277/CVE-2025-24797).

- The routing `want_response` assert (GHSA-4q84) does NOT fire on any of
  these — the NULL-tolerant `sendResponse` predates 2.7.15. The vulnerable
  window (if any) is older; the advisory's repro used a build without the
  tolerance.
- **Field sweep (11,440 cases, full proto coverage: every wire-relevant
  payload message x all-fields/empty/minus-one/only-one x Data routing
  fields x to/from): ZERO crashes on HEAD.** Structure alone doesn't crash
  current code; findings live in hardware-specific paths (the C6 traceroute
  wedge) or pre-2.7.15 history.
- The 32-byte leak (2.7.15/2.7.16) is a real ASan finding from the attack
  input — a leak on the reply path even where the crash can't fire.

## Known-positive reproduction (harness validated end-to-end)

GHSA-4q84's vulnerable code is `assert(0)` in `RoutingModule::allocReply()`
(fires on any ROUTING_APP packet with want_response); commit `dc100e4d3`
("Cleanup", 2025-03-16) removed it. Building its parent `1640fb105` and
running the corpus:

- `attack-routing-wantresp.bin` -> **ABORTS** (`libFuzzer: deadly signal`)
- the other four inputs -> survive.

So the harness builds from source, feeds packets through the real Router,
crashes exactly on the vulnerable version, and passes on fixed versions —
it's a working attack-regression suite, not a "survives everything" toy.

## Deadlock hunting (instrumented locks + hang watchdog + single-core)

The traceroute C6 wedge taught us the worst crash class is *deadlocks* — and
the native harness couldn't see them at all: **portduino stubs
`concurrency::Lock` out entirely** (`#else` no-ops in Lock.cpp; HAS_FREE_RTOS
is undefined on Linux). No locks => no deadlock reproduction, no matter the
CPU count. So the script now (all worktree-only):

- **Overwrites `src/concurrency/Lock.{h,cpp}`** with a pthread
  `PTHREAD_MUTEX_ERRORCHECK` implementation: a same-thread re-lock returns
  `EDEADLK` -> abort = the self-deadlock surfaces as a harness crash. A
  cross-thread wedge now blocks for real and is caught by the alarm below.
- **Per-input `alarm(20)`** in the fuzzer: any hang (cross-thread deadlock,
  infinite loop) dies with SIGALRM = a libFuzzer "deadly signal", attributed
  to the current input.
- **`taskset -c 0`** pins the run to one CPU — deterministic interleavings,
  no true-parallel slack for races to hide in; closest we can get to a
  single-core C6 on Linux.

Detector proven standalone: self-deadlock aborts with our FATAL line, a
`sleep(30)` under `alarm(1)` dies by SIGALRM. Regression: with the
instrumented build the corpus still runs clean on HEAD (no false positives)
and still crashes v2.6.1 — the instrumentation masks nothing. Known limit:
the actual C6 wedge is newlib `%f`/dtoa vs the FreeRTOS-critical-section
stdio lock — glibc's printf doesn't deadlock the same way, so
ESP32-stdio-specific wedges still need hardware. What the harness now
catches: firmware-internal lock misuse (re-entrancy, wedges between firmware
threads, stuck loops).

Motivating find: the telemetry RX path (`handleReceivedProtobuf` in
Environment/Power/HealthTelemetry) logs ~15 attacker floats per packet with
`LOG_INFO` `%f`, default config — the same stdio-lock wedge class as the
traceroute crash, reachable by plain broadcast. Crash vector 4 exploits both
that and the nRF52 render overflow with one packet.

## Notes / gotchas baked into the script

- **portduino package bug found by the harness setup**: WiFiServer.cpp wraps
  the C++ `logging.h` in `extern "C"`, giving `arduino::log` C linkage —
  collides with libm's `log` under clang (the OSS-Fuzz Dockerfile works
  around it by sed-ing the SYSTEM mathcalls.h). We patch the package cache
  (idempotently in the script), never any repo.

- Upstream's `router_fuzzer.cpp` is **stale vs ≥2.8 HEAD** (touches
  `NodeInfoLite.position`, removed in 94bb21ecc) — the script drops those two
  lines in the worktree copy. (Good upstream PR fodder.)
- PlatformIO's native builder force-selects gcc after pre: scripts; the post
  script swaps to clang. gcc/g++ shims in /tmp/fuzzbin cover the rest.
- libFuzzer main drives the firmware via `--redefine-sym=main=portduino_main`
  (upstream post script, kept).
- Screen code is excluded (`HAS_SCREEN=0`) — clang rejects GNU VLA
  initializers in NotificationRenderer.cpp and the fuzzer doesn't need UI.
