# BINGO — proximity alert + direct-contact discovery

A full-screen proximity alert (plus haptic buzz) that fires when a **direct**
frame arrives — someone is right here. Plus the active half: a beacon that
provokes nearby nodes into revealing themselves.

Per-feature docs live in `hackmesh/docs/` (this is the first one).

## The directness test

A frame counts as direct when `hop_limit == hop_start` (flags byte @12, low 3
bits vs bits 5-7) — zero hops taken, heard straight from the sender. Relayed
copies fail the test on purpose:

- a relayed copy carries the **relay's** RSSI, not the target's — it would
  poison the alert and the DF reading;
- flood/replay noise from the wider mesh never fires BINGO.

Our own TX (`dir == TX`) never triggers it (crafted packets claim 0/0 hops).

## Options (Utils > BINGO, all persisted in NVS)

- **threshold dBm** (default −50) — minimum signal for the alert.
- **any direct packet (no threshold)** — skip the RSSI check; every direct
  frame fires. For close-quarters work where "direct at all" is the signal.
- **announce NodeInfo /10s (direct)** — the beacon, below.

A 3 s global cooldown keeps a burst of direct frames from strobing the alert,
and a per-node debounce lets any one node fire BINGO at most **once per 10
minutes** (`BINGO_NODE_COOLDOWN_MS`, 32-slot table of node→last-trigger). The
table is RAM-only: a reboot re-arms every node.

## Persistent history

Every trigger appends one line to a 24-entry RAM ring AND to `/bingo.log`
when a card is present (`epoch  node  rssi dBm  lat,lon` — our GPS position
at the moment of the direct contact, when there's a fix; name resolved from
the Node DB). At boot the ring is seeded back from the last ≤24 lines of
`/bingo.log` (`sdcapTail`), so the on-screen history survives reboots too.
The BINGO page lists the last 8 ring entries — works with no
card (Heltec included); the SD log is append-only and survives reboots for
the full trail.

## The beacon — why it is the way it is

Every 10 s we broadcast our own NodeInfo with **hop_limit/hop_start = 0/0**
and **want_response = true**. Three deliberate properties:

1. **hop 0/0 = physically local, mesh-quiet.** A packet with zero hops left is
   never relayed, so the question "who's here?" can only travel one hop. No
   flood, no amplification, nobody beyond earshot knows we're asking.

2. **want_response bypasses the ~10-minute voluntary-broadcast throttle — but
   only ONCE per 12 hours per node.** Nodes don't volunteer NodeInfo often,
   and a request *is* answered on demand. BUT current firmware suppresses
   replies to a sender it already answered within **12 hours**
   (`NodeInfoReplySuppressSeconds`, per-sender `lastNodeInfoSeen`), plus a
   >40% channel-utilization block. The suppression landed in **v2.7.17**
   (PR #9014, 2025-12-19): older firmware replies to EVERY beacon, so
   continuous confirmation works against pre-2.7.17 nodes. Against newer
   nodes the beacon's value is **first-contact discovery**: a node entering
   direct range replies within one 10 s cycle. Continuous re-confirmation
   does NOT come from the beacon on new firmware — it comes from the node's
   ordinary traffic caught by "any direct packet".

3. **The reply is the proof (of presence-at-first-contact).** A direct neighbor must answer with its own
   NodeInfo, and that answer arrives directly, seconds after our beacon. So:
   direct-only question out → fresh direct answer back = the node is *here,
   now* — not a stale NodeDB entry, not transit traffic. The reply is also a
   genuine direct-path RSSI measurement, which is exactly what BINGO (and DF)
   want to see.

Net effect: fast, polite, active FIRST-CONTACT discovery instead of passive
waiting; "still here?" after that rides on passive direct frames.

**The suppression composes with hop 0/0 in our favor.** The 12 h budget burns
only on nodes that HEAR the beacon — and only direct neighbors ever do. A
distant node never receives it, never replies, never gets suppressed: it
stays "virgin" for us until it enters range, and then it is GUARANTEED to
answer its first beacon. A relayed (mesh-wide) beacon would do the opposite —
every node would spend its one reply while still far away and sit out the
12 h window exactly when it finally got close.

### Honest caveat

Directness is a header claim, not a proof — a crafted frame can claim 0/0
hops, and a loud adversary can forge a "direct" reply from far away. The
beacon/reply dance only forces them to be *live and responsive* inside the
10 s cadence rather than replaying a recording. A real guarantee would need a
challenge-response nonce (buildable: crafter + keyring are already there).

## Implementation pointers

- Trigger + alert overlay: `src/screen.cpp` (`screenPush` BINGO block,
  `showBingo`, dismiss-by-any-input with a 500 ms grace).
- Beacon ticker: `screenService()` (10 s) → `hackmesh_Chat{action=NODEINFO,
  direct_only=true}` → `tools/chat` builds the packet via `meshSendPacket`.
- `direct_only` sets `MeshSendOpts.hop = 0` (literal; the default is `0xFF` =
  `config.hop`) and `want_response = true`.
- DF applies the same directness test (`src/df.cpp`).
