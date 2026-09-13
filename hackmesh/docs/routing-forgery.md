# Routing-layer forgery: ghost acks, next-hop poison, time poison

Hypothesis-tested (2026-08) against the tree: the routing layer trusts
`from`, `request_id`, `route[]`, and Position time exactly as far as the
channel key reaches — and no further. Three forgeries, one dead end.

## Ghost ACK — forged delivery states (tool: Attack utils → Ghost ACK)

`ReliableRouter::sniffReceived` treats any decoded packet with a matching
`request_id` (and `error_reason == NONE`) as an ACK and calls
`stopRetransmission(to, request_id)` — **the `from` is never checked against
the real recipient** (`ReliableRouter.cpp:137-158`). So a forged
`Data{ROUTING_APP, request_id=<their id>}` from the spoofed "recipient":
- stops the sender's retransmissions immediately,
- marks the message **delivered ✓** — whether or not the real recipient heard
  anything. Invisible conversation suppression.
- NAK mode (`Routing{error_reason=NO_RESPONSE}`) flips it to a false failure.

Sniffing needs no key: the want_ack flag, `from`, `to`, and packet id are all
in the plaintext header. The forged ack is channel-PSK encrypted, so it works
on any channel whose key is held (LongFast = public). Optional victim filter:
only ghost DMs addressed to one node (their senders all see ✓).

**Cross-channel: the ack need NOT be on the DM's channel.** The pending-TX map
is keyed by `GlobalPacketId{node, id}` whose `operator==` compares **only
`node && id`** (`NextHopRouter.h`), and `sniffReceived` cancels on
`stopRetransmission(p->to, request_id)` with **no channel check** — the channel
is used only to *decrypt* the ack, never to match it (`ReliableRouter.cpp:153`).
So an ack decoded on **any** channel the victim holds cancels the pending DM.
Consequence: forge the ✓ on **public LongFast** and it kills / false-delivers a
DM the target sent on a **private** channel whose key you never had — you need
only the plaintext `(sender, id)` from the header plus any channel the victim
can decrypt.

**2.8 packet signing does NOT fix this.** The attack never impersonates the
recipient, so no forged signature is needed: ack Bob's DM-to-Mary **as John, a
node you actually run** — a genuine, valid XEdDSA signature. `sniffReceived`
never checks the ack's sender against the DM's addressee, and the pending key
`(node, id)` doesn't even record the destination, so `(Bob, X)` matches
regardless of who the DM was for. The real missing check is
`ack.from == original.to`, absent in **every** version; signing only stops
impersonating a *specific* node whose key you lack, which Ghost ACK never
requires. (The only actual guard on the path is the `isFromUs && MQTT`
self-ack filter.)

**Bonus effect — relay cancellation**: relays *overhearing* our forged ACK
also cancel their own queued rebroadcast of the original DM
(`ReliableRouter::sniffReceived` → `cancelSending` on ackId, and
`FloodingRouter`'s isAckorReply early-cancel). The suppression isn't just
the sender's retransmission state — the message stops propagating through
the mesh around us, while every client UI says ✓ delivered.

## Route Poison — next_hop table rewrite (tool: Attack utils → Route Poison)

On fw with next-hop routing (2.6+), `TraceRouteModule::updateNextHops` runs
for any traceroute *response* a node hears that contains itself in `route[]`:
it sets `node->next_hop` for every node after it (and the destination) to
whatever byte follows — **attacker-written content, no validation of the next
hop** (`TraceRouteModule.cpp:269-326`). Broadcast a forged response with
`route[] = [victim, US, target...]` and the victim now routes DMs for the
tail via our byte:
- **interception position**: DMs are still encrypted for the real recipient,
  but we see metadata, and can relay selectively or drop;
- **blackhole**: a byte that belongs to nobody cooperative.

The response is from an unknown source (like the traceroute crash) — the
processing path doesn't care.

## Time poison — mesh time adoption (documented, not toolified)

`PositionModule::trySetRtc` adopts mesh time from any Position with `time`
on the PRIMARY channel and `location_source >= LOC_INTERNAL` — but only when
the victim has had no quality timesource (GPS/RTC/phone/NTP) in the past day
(`PositionModule.cpp:129-146`). Against those nodes the attacker owns the
clock, and with it `last_heard` aging (eviction steering — flood-evict
chains get faster when legit nodes look ancient), the 12h traceroute
suppression window, S&F history windows, and message ordering. Medium value,
config-dependent; documented, not a tool.

## Dead end (checked, for the record)

- **Unauthenticated admin GETs**: `AdminModule::handleReceivedProtobuf`
  rejects remote non-admin-channel, non-PKI-admin-key requests with
  NOT_AUTHORIZED before any dispatch — no config/PSK disclosure that way.
- **Traceroute-reply inflation → OOM**: bounded everywhere. Route lists are
  capped at 8 by nanopb; on-node results are a single `resultText` replaced
  per reply and only armed by local UI (no packet-reachable setter); route
  node ids are looked up, never created (`getMeshNode`, not
  `getOrCreateMeshNode`) — so forged replies can't inflate the NodeDB
  either. App-side traceroute history is the *app's* database, outside the
  radio's memory model. Not a vector.
- **Broadcast + want_ack amplification**: dead — `isToUs` is strict
  nodenum equality, broadcasts never enter the ACK path. No storm.
- **RemoteHardware GPIO without admin**: dead on current fw — the
  CVE-2024-47079 fix holds: `boundChannel = "gpio"` (packets only accepted
  on a channel NAMED gpio), module disabled by default, and a pin allowlist
  (`allow_undefined_pin_access` off by default). Config-gated on every axis.
- **`NODENUM_BROADCAST_NO_LORA`**: dead — the TX path drops it ("Drop
  no-LoRa pkt"); it's a phone-local broadcast marker with no special RX
  properties. No stealth shaping available.
- **`via_mqtt` flag**: dead for attack use — only drops packets when the
  victim sets `config.lora.ignore_mqtt` (default off). (Operational note in
  reverse: never set it on crafted packets destined for such nodes.)
- **History-learned next-hops**: doesn't exist — `getNextHop` reads only
  `node->next_hop` (the traceroute-written field); PacketHistory's
  `relayed_by` records don't feed routing decisions. RoutePoison remains
  the *only* next-hop steering vector.
- **Duty-cycle starvation**: CONFIRMED, but it's a flood effect, not a new
  tool — relay TX counts toward the victim's duty budget
  (`logAirtime(TX_LOG)` on every transmit), so a sustained relayable flood
  (Node Blast) silences EU_868 nodes for the rolling hour. Documented in
  `docs/node-blast.md`.
- **Removed-assert mining (forged-ACK crash / queue-flood crash)**: BOTH
  falsified by the guard context. `assert(numErased == 1)` in
  `stopRetransmission` (≤2.5.x) sits inside `if (findPendingPacket(key))` —
  erase only runs on a hit, so a forged ACK for a non-pending id never
  reaches it (harness-verified: `attack-forged-ack` survives v2.5.23).
  `assert(toPhone*Queue.enqueue(...))` (≤2.6.2) is preceded by
  drop-oldest-on-full in every one of the three call sites — unreachable.
  Consistency asserts, not vulnerabilities.

## The MQTT multiplier (delivery, not a new class)

Every attack in this battery gets a fast lane: nodes with MQTT uplink relay
ServiceEnvelopes between the broker and RF, and the public broker is
anonymous-publish. So anything we can craft can be **injected from the
internet** — no radio, no proximity — as long as the payload is encrypted
with a channel key we hold (LongFast = public). Two notes:

- **Squat at network speed**: the RF race (our squat vs relay back-off) is
  already rigged; via MQTT it's not a race at all — broker latency vs
  hundreds of ms of LoRa airtime.
- **GhostAck/RoutePoison globally**: forged acks and traceroutes land on
  every gateway-connected mesh at once instead of one RF neighborhood.
- CVE-2025-21608 (forged non-PKI packets over MQTT appear as DMs) is the
  same door from the advisory side.

### And the LAN lane: UDP multicast (config-gated)

`UdpMulticastHandler` (2.6.2+, builds with `HAS_UDP_MULTICAST`, active when
`config.network.enabled_protocols & UDP_BROADCAST` and WiFi is up) listens on
224.0.0.69:4403 and feeds any serialized encrypted-variant MeshPacket from
any LAN host straight into `router->enqueueReceivedMessage` — the only
checks are "encrypted variant" and `!isFromUs`. Consequences:

- **Full Router pipeline from the LAN**: decode, modules, the `%f` telemetry
  logging wedge, old-fw crash classes — everything we fire over RF also
  fires from a laptop on the same WiFi.
- **Free RF rebroadcast**: `Router::send` also multicasts every TX, and the
  flood path radios injected packets out — a LAN injector makes every WiFi
  node in the building *transmit* attacker traffic over LoRa, with its own
  radio identity on the air.
- The would-be UDP↔RF echo loop self-terminates via PacketHistory dedup
  (the LOG_ERROR-only "guard" is cosmetic; dedup is the real one).

### PacketCache (dead end)

`src/mesh/PacketCache.cpp` has **no callers at this HEAD** — dead code. Its
`load()`/`rehydrate()` trust `payload_len` from the loaded buffer (OOB read
on load, fixed-array overflow on rehydrate if ever fed hostile data) — noted
in case it gets wired to storage or the network later.

## Squat — preemptive dedup poisoning (tool: Attack utils → Squat)

Dedup is a weapon. `FloodingRouter::shouldFilterReceived` records every heard
packet in PacketHistory by `(from, id)` — read from the **plaintext header,
before decryption** — and drops later copies as dupes. So for every heard
packet, instantly re-send its verbatim 16-byte header with a garbage payload:

- the squat is recorded first (we transmit on RX; relays rebroadcast only
  after a **random back-off** — we win the race every time),
- the real packet arrives a moment later → "Ignore dupe incoming msg" →
  dropped, never processed, never relayed. Propagation dies.
- No key needed for anything: the header is plaintext and the payload never
  has to decode. Hop fields are copied verbatim so the real packet can't
  escape via the hop_limit-upgrade path.

Caveats: the original sender's *direct* neighbors already have the real one
(squatting kills hops ≥ 1). Reliable (want_ack) retransmissions partially
resist via the isRepeated reprocess path — squat each retransmission too.
Dense meshes need the squat to reach every relay in range (ours floods);
sparse/single-path topologies die surgically. MQTT-speed squatting (inject
onto the broker) wins by an even wider margin — LoRa back-off vs network
latency.

**Second kill mechanism (role cancel logic)**: hearing our squat also makes
CLIENT-role nodes *cancel their own pending rebroadcast* of the real packet
(`FloodingRouter::perhapsCancelDupe` — any heard copy of (from,id) cancels
the queued relay). So the real packet is suppressed twice: dedup-filtered on
arrival AND never re-flooded because the queued copy was cancelled.
ROUTER/ROUTER_LATE never cancel (`roleAllowsCancelingDupe` returns false) —
dedup alone handles them.

## Version notes

All three forgeries ride channel-PSK authenticity only — version-independent
on current fw. Whether 2.8's XEdDSA covers ROUTING_APP/traceroute/position
packets (and whether unsigned legacy ones stay accepted) decides their
future; flag for the bench when 2.8 lands.

## Implementation pointers

- `tools/ghostack/` — bus sniff (plaintext header) + forged Routing via
  `meshSendPacket` (`MeshSendOpts.requestId`, added for this).
- `tools/routepoison/` — RouteDiscovery crafting via upstream nanopb
  (`meshtastic/mesh.pb.h`), paced in `tick()`.
- `tools/squat/` — verbatim-header re-broadcast with garbage payload on RX.
- Pages: `src/screen.cpp` (`openGhostAck`, `openRoutePoison`, `openSquat`),
  all confirm-gated.
