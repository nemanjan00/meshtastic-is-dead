# Node Blast — NodeDB poisoning / identity spoofing

Floods the mesh with spoofed NodeInfo packets — one per name on the list —
each from a distinct (random or sequential) node id with a **random foreign
MAC address**. It is the poisoning lever from the talk: every hearing node
records each fake node in its NodeDB, and the NodeDB is bounded
(`MAX_NUM_NODES`), so a blast can evict real entries.

## Why the fields matter

- **Random `macaddr` per fake node** — the foreign-MAC lever. On vulnerable
  firmware, a self-NodeInfo with a foreign MAC aimed at a victim drives the
  forced-renumber identity wipe (`why-id-changed.md` in the repo root).
- **`hw_model = HELTEC_V3`** — nodes with `hw_model UNSET` are treated as
  incomplete placeholders and hidden from node lists; a real model keeps the
  fakes visible.
- **want_response** (toggle) — hearing nodes reply with their *own* NodeInfo,
  turning the blast into an active harvest of every node in earshot.
  (Reply suppression on ≥ v2.7.17 applies per sender — rotating `from` ids
  get fresh answers; that's also why blasting fills their DBs.)

## Side effect: duty-cycle starvation (a soft-DoS of its own)

Every relay a victim performs is logged as TX airtime
(`airTime->logAirtime(TX_LOG, …)` on every transmit, RadioLibInterface:519)
and counts against its regional duty-cycle budget (`isTxAllowedAirUtil` —
EU_868 limits by default). A sustained blast of *relayable* traffic
(hops > 0) makes the victim spend its budget retransmitting until the limit
trips — then its own NodeInfo/telemetry/messages get "Skip send" for the
rest of the rolling hour. The blast is the delivery mechanism for this
whether or not you care about the NodeDB poisoning; on EU meshes the
starvation effect alone silences a node. (See also: `docs/routing-forgery.md`
dead ends — channel-utilization politeness is the RX-side cousin.)

## Parameters

Names list (one per line, ≤40 chars each, ≤64 entries — nanopb caps), short
name, interval, count (0 = continuous), base id (0 = fresh random id per
packet), channel hash + key (picker prefills from the store). Start is
confirm-gated; stop via the page or CONTROL/END.

## Implementation pointers

- `tools/node_blast/node_blast.cpp` — `blastOne` crafts User + wraps in
  NODEINFO Data via `meshSendPacket`.
- On-screen page: `src/screen.cpp` (`openBlast`); web tab:
  `tools/node_blast/ui.js`. Both post `hackmesh_NodeBlast` — one command path
  for all front-ends.
