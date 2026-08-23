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
- Pages: `src/screen.cpp` (`openGhostAck`, `openRoutePoison`), both
  confirm-gated.
