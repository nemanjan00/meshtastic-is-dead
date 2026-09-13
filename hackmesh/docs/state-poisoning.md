# State Poisoning — cross-channel attacks on per-node satellite DBs

The NodeDB maintains several "satellite" maps keyed by `node_num` — PositionDB,
TelemetryDB (device + environment), EnvironmentDB, StatusDB — that store
per-node state from incoming packets. These are **global, not per-channel**,
and updates apply from **any channel a bridge node carries**.

This document catalogs the state-updating message handlers and their attack
surface. All verified by code read (2026-08).

## The isolation gap

NodeDB's main `nodes` array is keyed by `node_num` alone. The `channelIndex`
field in each entry only records the *reply channel* (`info->channel`), not an
isolation boundary. Satellite maps (`nodePositions`, `nodeTelemetry`,
`nodeEnvironment`, `nodeStatus`) use the same global key.

**Implication:** Inject a state-updating message on channel A → any node
carrying both A and B applies the update → the victim on channel B sees the
poisoned state, even if they never share a channel with the attacker.

## Position poisoning (`PositionModule::handleReceivedProtobuf`)

**Handler:** `modules/PositionModule.cpp:54-109`

**State updated:**
- `nodePositions[nodeId]` — PositionLite map (satellite DB)
- `localPosition` — if `from == my_node_num` (self-update)
- RTC time — if `time` field set, PRIMARY channel, no quality timesource

**Attack vectors:**

1. **Cross-channel position spoofing**
   - Spoof `from=VICTIM`, send Position on channel A
   - Bridge node applies `updatePosition(VICTIM, spoofed_pos)`
   - Victim's position on channel B is now wrong
   - **Effect:** Map displays, direction-finding, routing heuristics all use
     the poisoned coordinates

2. **Self-position overwrite**
   - Send Position with `from=my_node_num` to the victim
   - `PositionModule::handleReceivedProtobuf` calls `setLocalPosition(p)` for
     self-packets (line 81-92)
   - **Effect:** Victim's own cached position overwrites; affects their
     broadcasts and replies

3. **Time poisoning** (config-gated)
   - Position with `time` on PRIMARY channel updates mesh RTC
   - Only if victim has no GPS/RTC/phone/NTP in past day
   - **Effect:** Controls `last_heard` aging, traceroute suppression windows,
     S&F history windows, message ordering

**Mitigation:** None in current firmware. Channel is not an isolation boundary.
Time poison requires config conditions (no quality timesource).

## Telemetry poisoning (`DeviceTelemetryModule::handleReceivedProtobuf`)

**Handler:** `modules/Telemetry/DeviceTelemetry.cpp:46-58`

**State updated:**
- `nodeTelemetry[nodeId]` — DeviceMetrics map (satellite DB)
- Only `device_metrics` and `environment_metrics` are stored; others dropped

**Attack vectors:**

1. **Cross-channel telemetry spoofing**
   - Spoof `from=VICTIM`, send DeviceMetrics on channel A
   - Bridge applies `updateTelemetry(VICTIM, spoofed_metrics)`
   - **Effect:** Battery level, voltage, air_util_tx, channel_utilization all
     poisoned. Victim appears dead/healthy/at-capacity arbitrarily.

2. **Environment metrics spoofing**
   - Same pattern for `environment_metrics` (temp, humidity, baro, etc.)
   - **Effect:** Sensor networks show fabricated readings

**Mitigation:** None. All fields from the spoofed packet overwrite atomically.

## NeighborInfo poisoning (`NeighborInfoModule::handleReceivedProtobuf`)

**Handler:** `modules/NeighborInfoModule.cpp:161-182`

**State updated:**
- `neighbors` vector — local neighbor graph (not persisted to NodeDB)
- Up to `MAX_NUM_NEIGHBORS` entries, oldest-first eviction

**Attack vectors:**

1. **Neighbor graph inflation**
   - Send NeighborInfo with `neighbors[]` full of fake node ids
   - `updateNeighbors` calls `getOrCreateNeighbor` for each entry
   - **Effect:** Neighbor DB fills with garbage; real neighbors evicted.
     Routing heuristics that use neighbor info (if any) are misled.

2. **Self-neighbor insertion**
   - Send NeighborInfo with `last_sent_by_id=US` and `from=SPOOFED`
   - Victim records SPOOFED as a direct neighbor with arbitrary SNR
   - **Effect:** Fake adjacency in the local graph

3. **Dummy packet bypass**
   - Packets with single neighbor `node_id=0, snr=0` are ignored (line 167)
   - **Bypass:** Use `node_id != 0` or `snr != 0.0f` or `neighbors_count > 1`

**Mitigation:** None. No validation of neighbor ids or SNR values.

## Waypoint poisoning (`WaypointModule::handleReceived`)

**Handler:** `modules/WaypointModule.cpp:18-48`

**State updated:**
- `devicestate.rx_waypoint` — last received waypoint packet
- `devicestate.has_rx_waypoint` — flag

**Attack vectors:**

1. **UI waypoint spam**
   - Send Waypoint messages addressed to victim
   - Each overwrites `rx_waypoint`; if `expire > getTime()`, UI shows it
   - **Effect:** Victim's screen cycles to waypoint frame; can be used for
     attention-grabbing or obscuring real waypoints

2. **Cross-channel waypoint injection**
   - Same as position/telemetry: bridge node applies from any channel
   - **Effect:** Victim on channel B sees waypoints from channel A

**Mitigation:** None. Waypoints are not signed or channel-bound.

## NodeInfo channelIndex redirect (`NodeInfoModule::handleReceivedProtobuf`)

**Handler:** `modules/NodeInfoModule.cpp:22-68`

**State updated:**
- `info->channel` — the reply channel for this node
- User fields (name, short, role, public_key, etc.)

**Attack vectors:**

1. **DM channel redirect** (documented in talk slides)
   - Spoof NodeInfo from VICTIM on attacker's channel A
   - Bridge updates `info->channel = A` for VICTIM
   - **Effect:** DMs to VICTIM are sent on channel A (attacker's channel)
     instead of VICTIM's real channel B. Attacker reads all incoming DMs.

2. **Public key overwrite** (fw < 2.6.3: GHSA-95pq)
   - Empty `public_key` clears stored key; new key stored on next packet
   - **Effect:** PKI DMs encrypted with attacker's key now decrypt at victim

3. **First-seen TOFU** (all versions)
   - If victim never saw VICTIM, attacker's NodeInfo registers first
   - **Effect:** Same as above, but only for "new" nodes

**Mitigation:** v2.6.3+ protects *existing* keys (TOFU). First-seen and
channel redirect remain unpatched.

## The TextMessageModule side channel

**Handler:** `modules/TextMessageModule.cpp:14-32`

**State updated:**
- `messageStore.addFromPacket(mp)` — stores text in MessageStore

**Attack vectors:**

1. **Self-message gaslighting** (verified, cosmetic)
   - Send TEXT_MESSAGE with `from=victim's own id`
   - `TextMessageModule` has no self-filter; stores it
   - **Effect:** Victim's message history shows messages they never sent.
     Thread view gaslighting. No NodeDB/favorite effect.

2. **Cross-channel message injection**
   - Same pattern: bridge applies from any channel
   - **Effect:** Victim receives messages on a channel they don't share with
     the sender

**Mitigation:** None. Self-messages are not filtered.

## Composed attacks

### Full node impersonation chain

1. **Evict** the real VICTIM from bridge's NodeDB (Node Blast flood)
2. **Inject** NodeInfo (`from=VICTIM`, attacker's pubkey) on channel A
3. **Bridge** stores poisoned pubkey, sets `info->channel = A`
4. **Send** PKI DMs as VICTIM, encrypted with attacker's key
5. **Bridge** relays (VICTIM is "known"); victim decrypts (key matches)
6. **Result:** Full DM impersonation of VICTIM on a channel attacker controls

### Position + Telemetry + NeighborInfo triad

1. **Position:** Spoof victim at attacker's location
2. **Telemetry:** Spoof victim as 100% battery, low channel util
3. **NeighborInfo:** Add attacker as victim's direct neighbor
4. **Result:** Victim appears as a healthy, nearby relay — routing heuristics
   (if any use these fields) prefer the attacker

### Time + Eviction steering

1. **Time poison** victim to an ancient timestamp
2. Victim's `last_heard` now looks old (derived from packet rx_time)
3. **Flood** with fake nodes to fill NodeDB
4. **Result:** Victim evicted faster (oldest `last_heard` first), enabling
   repeat takeover

## Version notes

All attacks apply to current firmware (v2.7.x+) unless noted. The Position
privacy fix (#8640) and NodeInfo self-guard (v2.7.5) close specific vectors
but not the cross-channel isolation gap.

## Implementation pointers

- **Position/Telemetry/NeighborInfo:** Craft protobuf payloads, set `from`,
  encrypt with channel PSK, transmit via Impersonate or Node Blast tools.
- **Waypoint:** Same; set `expire > current_time` for UI display.
- **NodeInfo:** Already supported in Node Blast (sets `public_key` field).
- **Cross-channel:** Requires a bridge node (any node with multiple channels).
  The attacker only needs to share *one* channel with the bridge.

## The fix (hard)

Per-channel satellite DBs: `nodePositions[channel][nodeNum]`, etc. Or sign
state-updating payloads and verify on first contact (protocol change). Both
break backward compatibility with existing nodes.
