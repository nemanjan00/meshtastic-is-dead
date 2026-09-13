# New Meshtastic Vulnerabilities — September 2026 Hunt

This document summarizes newly-discovered vulnerabilities beyond the BalCCon
2026 presentation. All verified by code read against firmware v2.7.x+.

## Summary table

| Vulnerability | Type | Impact | Document |
|--------------|------|--------|----------|
| Cross-channel Position poisoning | State corruption | Location spoofing | state-poisoning.md |
| Cross-channel Telemetry poisoning | State corruption | Battery/metrics spoofing | state-poisoning.md |
| NeighborInfo graph inflation | State corruption | Routing heuristic poisoning | state-poisoning.md |
| Waypoint UI spam | UX/DoS | Screen takeover | state-poisoning.md |
| StoreForward history flood | DoS | History service starvation | memory-exhaustion.md |
| StoreForward amplification | Amplification | 2000%+ airtime amplification | memory-exhaustion.md |
| PKI nonce construction bug | Crypto | Potential nonce reuse | memory-exhaustion.md |
| MessageStore wrap corruption | Data corruption | Message text corruption | memory-exhaustion.md |
| MQTT PKI relay acceptance | Covert channel | Third-party DM relay | mqtt-downlink.md |
| MQTT decoded injection | Impersonation | Plaintext message injection | mqtt-downlink.md |

## Detailed findings

### 1. State Poisoning (state-poisoning.md)

The NodeDB maintains satellite maps (PositionDB, TelemetryDB, etc.) that are
**global, not per-channel**. Any state-updating message from any channel a
bridge node carries applies to the global state.

**Key handlers:**
- `PositionModule::handleReceivedProtobuf()` — position + time updates
- `DeviceTelemetryModule::handleReceivedProtobuf()` — device metrics
- `NeighborInfoModule::handleReceivedProtobuf()` — neighbor graph
- `WaypointModule::handleReceived()` — waypoint display
- `NodeInfoModule::handleReceivedProtobuf()` — user info + channel redirect

**Attack pattern:**
1. Attacker shares channel A with a bridge node
2. Bridge node also carries channel B (victim's channel)
3. Attacker spoofs `from=VICTIM` on channel A
4. Bridge applies state update globally
5. Victim on channel B sees poisoned state

**Notable effects:**
- Position: Victim appears at attacker's coordinates
- Telemetry: Victim shows 100% battery or dead
- NeighborInfo: Attacker appears as victim's direct neighbor
- NodeInfo: DMs to victim redirected to attacker's channel
- Time: Victim's clock set arbitrarily (if no GPS/RTC)

### 2. Memory Exhaustion (memory-exhaustion.md)

#### StoreForward history attacks

The StoreForward module maintains a ring buffer of received messages. Three
related vulnerabilities:

1. **History flood:** Continuous messages fill the buffer, wrapping and losing
   old history. Server spends cycles iterating full buffer on each request.

2. **HistorySend amplification:** Request history with large window → server
   sends all stored packets. Amplification: 500 packets × 200 bytes / 50 byte
   request = 2000%.

3. **Busy flag starvation:** While sending history, `busy` flag rejects new
   requests. Long sends (minutes on LoRa) deny service.

#### PKI nonce construction bug

In `CryptoEngine::encryptCurve25519()`, the nonce construction has overlapping
memcpys:

```cpp
memcpy(nonce, &packetNum, sizeof(uint64_t));           // nonce[0..7]
memcpy(nonce + sizeof(uint64_t), &fromNode, sizeof(uint32_t));  // nonce[8..11]
memcpy(nonce + sizeof(uint32_t), &extraNonceTmp, sizeof(uint32_t));  // nonce[4..7] OVERWRITES!
```

Result: `packetNum` high 32 bits are overwritten by `extraNonceTmp`. Effective
nonce = `packetNum[0..3] ‖ extraNonceTmp ‖ fromNode`.

**Impact:** Reduced uniqueness; two packets with different full `packetNum`
but same low 32 bits + same random value collide (probability 2^-32).

#### MessageStore wrap corruption

The message text pool wraps to offset 0 when full, but old `StoredMessage`
entries retain their original `textOffset`. Reading those offsets returns
corrupted text (partial overlap with new messages).

### 3. MQTT Downlink (mqtt-downlink.md)

MQTT downlink accepts packets from the internet bridge. Several acceptance
checks have gaps:

#### PKI relay acceptance

PKI (encrypted) messages are accepted if **both** `from` and `to` exist in the
NodeDB, even if not addressed to the victim:

```cpp
if (isToUs(p.get()) || (nodeInfoLiteHasUser(tx) && nodeInfoLiteHasUser(rx)))
    router->enqueueReceivedMessage(p.release());
```

**Attack:** Spoof PKI DM between two known nodes → victim relays it. Enables
covert channels through victim infrastructure.

#### Decoded injection

When `mqtt.encryption_enabled = false` (default), decoded (plaintext) messages
are accepted. Attacker with MQTT access can inject any plaintext packet type.

#### Gateway ID filtering

The `gateway_id` check only prevents self-loops (ignoring our own uplinks).
Any other value passes, including attacker-controlled gateways.

## Composed attack chains

### Full DM impersonation via MQTT

1. **Poison** victim's NodeDB via MQTT: NodeInfo (`from=TARGET`, attacker pubkey)
2. **Publish** PKI DM via MQTT: `from=TARGET`, encrypted with attacker's key
3. **Victim decrypts** successfully (pubkey matches), accepts the DM
4. **Result:** Attacker chats as TARGET via internet

### Cross-channel state triad

1. **Position:** Spoof victim at attacker's location (channel A → bridge → global)
2. **Telemetry:** Spoof victim as healthy relay (100% battery, low util)
3. **NeighborInfo:** Add attacker as victim's direct neighbor
4. **Result:** Victim appears as optimal relay; routing heuristics prefer attacker

### StoreForward amplification storm

1. **Flood** StoreForward server with 500 messages over 1 hour
2. **Request** 24-hour history window from the server
3. **Server sends** all 500 messages (~100KB) over LoRa
4. **Airtime:** ~500 × 1 second = 8+ minutes for one 50-byte request
5. **Amplification:** 2000%+

## What's not new (already documented)

- Channel collision (hash collision attacks)
- Replay DoS (dedup window exhaustion)
- NodeInfo takeover (first-seen TOFU, eviction)
- Ghost ACK (forged delivery confirmation)
- Route Poison (next-hop table rewrite)
- Traceroute crash (buffer overflow in route parsing)
- Duty-cycle starvation (relay TX counts toward victim's budget)

## Testing recommendations

1. **State poisoning:** Set up a 3-node test (attacker, bridge, victim) with
   overlapping channels. Spoof NodeInfo/Position/Telemetry and verify victim's view.

2. **StoreForward:** Deploy a StoreForward server, flood with messages, measure
   history response time and size.

3. **PKI nonce:** Capture PKI DMs, analyze nonce values for patterns or collisions.

4. **MQTT downlink:** Publish ServiceEnvelopes with various `from`/`to`/`gateway_id`
   combinations, verify acceptance on downlink-enabled nodes.

## Fix priorities

1. **High:** PKI nonce construction bug (crypto correctness)
2. **High:** Cross-channel state isolation (protocol design)
3. **Medium:** StoreForward rate-limiting (DoS mitigation)
4. **Medium:** MQTT PKI relay check (covert channel)
5. **Low:** MessageStore wrap handling (data integrity, cosmetic)

## Version tested

Firmware: v2.7.12+ (commit tree from August 2026)
All findings apply to current release unless noted otherwise.
