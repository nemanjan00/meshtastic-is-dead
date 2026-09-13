# MQTT downlink attacks — bridging the internet to the mesh

MQTT provides bidirectional internet-to-mesh connectivity. This document
catalogs attack vectors specific to the downlink path (internet → RF).
All verified by code read (2026-08).

## The downlink path

**Flow:** MQTT broker → `onReceiveProto()` → packet reconstruction → `router->enqueueReceivedMessage()`

**Key code:** `mqtt/MQTT.cpp:54-160`

### Channel validation

```cpp
const meshtastic_Channel &ch = channels.getByName(e.channel_id);
if (!(strcmp(e.channel_id, "PKI") == 0 ||
      (strcmp(e.channel_id, channels.getGlobalId(ch.index)) == 0 && ch.settings.downlink_enabled))) {
    return;
}
```

**Checks:**
1. Channel name matches a configured channel's global ID, OR is "PKI"
2. For non-PKI: `downlink_enabled` must be true on that channel

**Attack surface:**

1. **PKI downlink without any downlink-enabled channel**
   - Code allows PKI messages even if no channel has `downlink_enabled` (line 76-79)
   - **Effect:** PKI DMs arrive via MQTT even on "RF-only" nodes
   - **Mitigation:** None; intentional design for PKI

2. **Channel name collision**
   - `getByName()` searches by `channel_id` string from MQTT topic
   - If attacker knows the channel name (often public, e.g., "LongFast"), can target it
   - **Effect:** Precise channel targeting via MQTT

### Gateway ID filtering

```cpp
std::string nodeId = nodeDB->getNodeId();
if (strcmp(e.gateway_id, nodeId.c_str()) == 0) {
    // Ignore our own uplinked packets
    return;
}
```

**Check:** Drop packets where `gateway_id` matches our node ID

**Attack surface:**

1. **Gateway ID spoofing**
   - `gateway_id` is the MQTT gateway's node ID, not the packet's `from`
   - Any MQTT publisher can set arbitrary `gateway_id` in the ServiceEnvelope
   - **Bypass:** Set `gateway_id` to any value except the victim's node ID
   - **Effect:** Trivial; the check only prevents self-loops

### PKI message acceptance

```cpp
if (router && p->which_payload_variant == meshtastic_MeshPacket_encrypted_tag && strcmp(e.channel_id, "PKI") == 0) {
    const meshtastic_NodeInfoLite *tx = nodeDB->getMeshNode(getFrom(p.get()));
    const meshtastic_NodeInfoLite *rx = nodeDB->getMeshNode(p->to);
    if (isToUs(p.get()) || (nodeInfoLiteHasUser(tx) && nodeInfoLiteHasUser(rx)))
        router->enqueueReceivedMessage(p.release());
}
```

**Checks for PKI (encrypted) messages:**
1. Message is addressed to us (`isToUs`), OR
2. Both sender (`from`) and recipient (`to`) exist in our NodeDB with user info

**Attack surface:**

1. **PKI DM injection via known-node relay**
   - Spoof `from=KNOWN_NODE_1`, `to=KNOWN_NODE_2` (both in victim's NodeDB)
   - Victim accepts the encrypted PKI packet even though it's not addressed to them
   - **Effect:** Victim relays PKI DMs between other nodes; can be used for
     covert channels or traffic analysis
   - **Composition:** Combine with NodeInfo poisoning to ensure both nodes
     are in the victim's DB

2. **PKI flood to us**
   - Send encrypted PKI packets with `to=victim` but wrong public key
   - Victim accepts (passes `isToUs` check), attempts decrypt, fails silently
   - **Effect:** CPU waste on decrypt attempts; airtime waste if rebroadcast

### Decoded message filtering

```cpp
if (p->which_payload_variant == meshtastic_MeshPacket_decoded_tag) {
    if (moduleConfig.mqtt.encryption_enabled) {
        LOG_INFO("Ignore decoded message on MQTT, encryption is enabled");
        return;
    }
    if (p->decoded.portnum == meshtastic_PortNum_ADMIN_APP) {
        LOG_INFO("Ignore decoded admin packet");
        return;
    }
    p->channel = ch.index;
}
```

**Checks for decoded (plaintext) messages:**
1. If `mqtt.encryption_enabled` is true, drop all decoded messages
2. Drop decoded ADMIN_APP packets (prevent unencrypted admin commands)

**Attack surface:**

1. **Decoded message injection when encryption disabled**
   - Default: `mqtt.encryption_enabled = false`
   - Attacker can send plaintext messages via MQTT
   - **Effect:** Any decoded packet type accepted (TEXT_MESSAGE, POSITION, etc.)
   - **Mitigation:** Enable `mqtt.encryption_enabled` on the victim

2. **Admin packet bypass via encryption**
   - Decoded admin packets are dropped, but *encrypted* admin packets are not
   - **Effect:** If attacker has the channel key, can send encrypted admin
     commands via MQTT (though admin still requires session key or PKI auth)

### Hop limit validation

```cpp
if (e.packet->hop_limit > HOP_MAX || e.packet->hop_start > HOP_MAX) {
    LOG_INFO("Invalid hop_limit(%u) or hop_start(%u)", e.packet->hop_limit, e.packet->hop_start);
    return;
}
```

**Check:** Drop packets with `hop_limit` or `hop_start` > `HOP_MAX` (7)

**Attack surface:** Minimal; just bounds checking. No overflow or wrap issues.

## Composed MQTT attacks

### Internet-to-RF impersonation

1. **Publish** ServiceEnvelope via MQTT with `from=VICTIM`, arbitrary payload
2. **Set** `gateway_id` to any value except target's node ID
3. **Target** accepts the packet, processes it as if from VICTIM over RF
4. **Effect:** Full impersonation via the internet bridge

### PKI covert channel over MQTT

1. **Attacker A** and **Attacker B** share a PKI keypair
2. **A publishes** PKI DMs via MQTT: `from=A, to=B`, encrypted with shared key
3. **Victim relay** has both A and B in NodeDB (from prior RF contact)
4. **Relay accepts** the PKI packet (both endpoints known), rebroadcasts over RF
5. **B receives** via RF, decrypts with shared key
6. **Effect:** A and B communicate via MQTT→RF→MQTT through victim infrastructure

### Cross-channel MQTT injection

1. **Victim** has channel A (downlink enabled) and channel B (downlink disabled)
2. **Attacker publishes** via MQTT on channel A's topic
3. **Victim accepts** (downlink enabled), processes the packet
4. **If packet is NodeInfo/Position/Telemetry:** State updates apply globally
5. **Effect:** Channel B's view of the mesh is poisoned via channel A's downlink

## Version notes

All attacks apply to current firmware (v2.7.x+). The PKI downlink path has
been stable; no recent changes to the acceptance logic.

## Implementation pointers

- **MQTT publisher:** Any MQTT client can publish to `msh/<region>/<channel_hash>/<channel_role>/<channel_name>/+`
- **ServiceEnvelope:** Protobuf with `channel_id`, `gateway_id`, `packet` fields
- **PKI encryption:** Requires X25519 + AES-CCM (not yet in hackmesh tools)
- **Channel names:** Often public (LongFast, etc.); global ID = hash of settings

## Mitigations

- Enable `mqtt.encryption_enabled` to require encrypted packets
- Disable `downlink_enabled` on channels that don't need internet bridging
- Use PKI for sensitive communications (though PKI has its own vectors)
- Monitor NodeDB for unexpected nodes (covert channel detection)
