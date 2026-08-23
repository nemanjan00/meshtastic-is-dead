# Soft-DoS classes — the accounting layer (power, airtime, rate, sleep)

No crashes here: these starve the *budgets* a node enforces on itself. All
verified by code read (2026-08); all compose with existing tools (mostly
Node Blast) rather than needing new ones.

## 1. Duty-cycle starvation (TX budget)

Every relay is logged as TX airtime (`logAirtime(TX_LOG)` on every transmit,
`RadioLibInterface:519`) and counts against the regional duty budget
(`isTxAllowedAirUtil`; EU_868 enforces by default). A sustained relayable
flood → the victim spends its budget retransmitting → its own
NodeInfo/telemetry/messages get "Skip send" for the rolling hour.
**Delivery: Node Blast, any relayable content.**

## 2. Channel-utilization politeness (RX budget)

`channelUtilizationPercent()` above ~25% ("polite") makes modules skip
sending. Sustained channel noise suppresses everyone's TX independently of
their own duty budget. Same flood, second effect for free.

## 3. Traffic-management abuse (config-gated: `traffic_management.enabled`)

The TrafficManagementModule adds per-sender accounting — all keyed by the
plaintext, spoofable `from`:

- **Rate-limit spoofing**: `entry->rate_count > threshold → DROP`
  (`TrafficManagementModule.cpp:1345`). Blast packets **as the victim**
  (pinned `from`) and traffic-managed meshes start dropping the *real*
  victim's packets as rate violations. Node Blast's pinned-from mode is
  exactly this attack.
- **Congestion-induced hop exhaustion**: when the channel is busy (the same
  airtime checks), telemetry/position broadcasts get `hop_limit=0` forced
  (`alterReceived`, exhaust_hop_telemetry/position configs). Our flood
  *creates* the congestion → on managed meshes, all telemetry/position
  propagation stops network-wide.
- **Drop-unknown marking**: undecodable packets from one `from` over a
  threshold are consumed (`shouldDropUnknown`) — spoof garbage as the victim
  to tag them "misbehaving". Partial: only the undecodable subset drops.

## 4. Sleep starvation (battery budget)

`EVENT_RECEIVED_MSG` transitions the power FSM from light-sleep/dark states
back to ON and **restarts the sleep timer** (`PowerFSM.cpp:369-372`), fired
by received text messages. Spoofed texts at any interval below the sleep
timeout — a handful of packets per hour — hold a power-saving node awake
indefinitely. Solar/battery nodes drain; nobody notices except the battery
gauge. Cheapest attack in this file per unit of effect.

## Version/config notes

1–2 apply wherever region/firmware enforces duty cycle + polite channel
util (EU_868 especially). 3 needs `traffic_management.enabled` (off by
default, on at busy/managed meshes). 4 needs `power.is_power_saving` or a
sleep-enabled role — common on battery nodes, exactly the ones that hurt.

## Implementation pointers

- Floods: `tools/node_blast` (pinned `from` = the rate-limit spoof).
- Texts for sleep starvation: `tools/impersonate` (or chat) paced under the
  victim's sleep timeout.
- Cross-refs: `docs/node-blast.md` (effect #1), `docs/routing-forgery.md`
  (propagation kills that compose: Squat, RoutePoison).
