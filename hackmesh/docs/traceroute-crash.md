# Traceroute Crash (trkill) — the C6 watchdog DoS

Fires the minimal traceroute request — `Data{portnum=TRACEROUTE_APP(70),
want_response=true}`, **empty** RouteDiscovery, no bitfield (`08 46 18 01`) —
from an unknown source id at a chosen victim. On vulnerable nodes (confirmed
ESP32-C6, e.g. Heltec CT62) the reply-to-unknown-source path wedges the CPU
and the interrupt watchdog reboots the node. Repeating holds it down as a
sustained DoS.

**Only run this on a mesh you are authorized to test.** The on-screen flow is
confirm-gated for a reason.

## Why it crashes (what we know)

The victim tries to build+send a reply (`want_response`) addressed to a source
it cannot route to (a fresh unknown id), and that path wedges the CPU on the
affected builds — death by `TG0_WDT_HPSYS` (interrupt watchdog). The crafted
request keeps `hop_start == hop_limit` so the victim sees 0 hops and never
inserts unknown hops. See `memory/project_traceroute_c6_dos.md` for the
research trail, and `tools/crashdecode/samples/c6-traceroute-wdt.txt` for a
real dump.

## Usage

- Target from the Node DB ("Use for attacks" prefill) or the dropdown; from
  is a fresh random unknown id per packet by default (a pinned source is
  settable). Channel hash + key from the store picker or raw fields.
- Interval default 500 ms; count 0 = continuous. Stop via the same page or
  CONTROL/END.
- Web tab ("tr-crash") offers the same parameters via `POST /api/tools/trkill`.

## After the crash

Grab the victim's serial dump and symbolize it with
`tools/crashdecode/crashdecode.py` (RISC-V + Xtensa) against a matching ELF —
that's the bug-report workflow.

## Implementation pointers

- `tools/trkill/trkill.cpp` — pacing in `tick()`, packet via `meshSendPacket`.
- On-screen page + confirm gate: `src/screen.cpp` (`openTrkill`).
- Web tab: `tools/trkill/ui.js` (node-db picker fed by the shared registry).
