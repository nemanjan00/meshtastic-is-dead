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
- `control-text`, `control-self-nodeinfo` — must never crash.

Add new attacks there when a tool gains one.

## Results so far

| version | attack corpus | note |
|---|---|---|
| v2.7.15 | survives | + 32 B ASan leak on the want_response reply path |
| v2.7.16 | survives | same 32 B leak |
| v2.7.17 | survives | clean executions |
| HEAD (2.8.0-pre) | survives | routing case reaches deep into the reply path and lives |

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
