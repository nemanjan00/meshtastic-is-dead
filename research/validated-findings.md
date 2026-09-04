# New vulnerabilities — validated against source

Every claim below was re-verified by hand against `/work/project/firmware`
(develop, post-v2.7.26). Version windows from `git log` in the firmware
submodule. Already-known material from the talk/docs is explicitly excluded.

---

## V2 (CRITICAL): MQTT downlink lacks the `from == 0` guard → unauthenticated remote admin

**The 2023 vuln that was fixed on LoRa but never fixed on MQTT.**

In Jan 2023 upstream fixed (`3eaa054c6`, "Fix vulnerability with h.from == 0",
first shipped v2.0.14) an unauthenticated remote-admin bypass: a packet with
`from == 0` is treated as locally-originated by `AdminModule`, skipping all
auth. The fix was applied **only** to the LoRa RX path:

```cpp
// src/mesh/RadioLibInterface.cpp:583 — RF path (guarded)
// altered packet with "from == 0" can do Remote Node Administration without permission
if (radioBuffer.header.from == 0) {
    LOG_WARN("Ignore received packet without sender");
    return;
}
```

The MQTT downlink path — which the RF code explicitly says to keep in sync
with ("Keep the assigned fields in sync with src/mqtt/MQTT.cpp:onReceiveProto")
— has **no such check**, to this day:

```cpp
// src/mqtt/MQTT.cpp onReceiveProto (~:137)
p->from = e.packet->from;      // attacker-controlled, straight from the envelope
...
router->enqueueReceivedMessage(p.release());
```

No `from == 0` check exists anywhere downstream either (`Router::perhapsHandleReceived`,
`Router::handleReceived`), and `MeshModule.cpp:133` even *waives* the per-module
`boundChannel` restriction for `mp.from == 0`:

```cpp
bool rxChannelOk = !pi.boundChannel || (mp.from == 0) || (ch matches name);
```

**Why `from == 0` is the skeleton key** — `AdminModule::handleReceivedProtobuf`:

```cpp
// src/modules/AdminModule.cpp:102
} else if (mp.from == 0) {
    if (config.security.is_managed) { ... return; }   // is_managed defaults FALSE
}
// → falls through: treated as local phone-originated admin
...
// :134 — session passkey is only required for REMOTE messages:
if (mp.from != 0 && !messageIsRequest(r) && !messageIsResponse(r)) {
    if (!checkPassKey(r)) { ... reject ... }
}
```

So a from==0 ADMIN_APP packet skips: the admin-channel check, the admin_key PKI
check, **and** the session passkey. Every AdminMessage variant is reachable
(`set_config`, `set_channel`, `set_owner`, `begin_edit_settings`, `factory_reset`,
`reboot_seconds`, `ota_request`, nodedb ops, …).

**Attack chain (no admin credentials, no radio even needed at the decisive step):**

1. Victim gateway runs MQTT with any channel that has `downlink_enabled`
   (attacker needs that channel's key to encrypt — the public default PSK is
   enough) and publishes/subscribes to any broker the attacker can post to
   (the default public broker qualifies).
2. Attacker builds a `ServiceEnvelope` (`mqtt.proto:21` — embeds a full
   attacker-crafted `MeshPacket`) with `packet.from = 0`,
   `packet.channel = <hash of the downlink channel>`, `hop_limit = 1`, and an
   AES-CTR-encrypted `Data{portnum=ADMIN_APP, payload=AdminMessage{...}}` whose
   IV is `id || 0 || 0` (from==0 — attacker-computable).
3. Publish to the gateway's per-channel downlink topic
   (`msh/<region>/…/<globalId>/+`, subscribed in `MQTT::sendSubscriptions`
   `MQTT.cpp:466-483`).
4. Gateway: `onReceiveProto` → no from==0 guard → `perhapsDecode` decrypts with
   the known PSK → modules dispatch → `AdminModule` sees `mp.from == 0` → local
   path → executed.
5. First payload: `set_config` adding the attacker's public key to
   `security.admin_key`. From then on the attacker has **authenticated PKI
   admin over plain RF**, including `get_channel_request` → all channel PSKs,
   `get_node_remote_hardware_pins`, etc. Full takeover. (Steps 2-4 alone already
   allow bricking: `factory_reset`, bad region config, `reboot` loops.)

Notes:
- `get_*_request` responses are addressed to `getFrom(mp)` which masks 0→self,
  so exfil needs step 5's pivot to RF admin; destructive writes need no pivot.
- The decoded-envelope branch explicitly drops plaintext ADMIN
  (`MQTT.cpp:127-131` "Ignore decoded admin packet") — the bypass deliberately
  uses the *encrypted* envelope so the gateway decrypts it itself.
- `config.lora.ignore_mqtt` would block this but defaults false.

**Fix:** same guard as RadioLibInterface: drop `from == 0` in `onReceiveProto`
(and audit every other ingress: SIM/TCP). Better: stop treating from==0 as
implicitly local — pass an explicit origin flag.

**Window:** present in every version with MQTT downlink (v2.0+); the sibling RF
hole was fixed in v2.0.14 — this is a 3.5-year-old variant bypass.

---

## V1 (HIGH): TrafficManagementModule is a volunteered NodeInfo-spoofing proxy

Introduced #9358 (2026-03-11), shipped v2.7.2x, present in 2.8 develop.
Verified in source (`src/modules/TrafficManagementModule.cpp`):

1. `:761 cacheNodeInfoPacket()` — every *decoded* NODEINFO_APP is cached in PSRAM
   keyed by `getFrom(&mp)` (`from` is unauthenticated), no signature/freshness:
   ```cpp
   snprintf(user.id, sizeof(user.id), "!%08x", getFrom(&mp));
   ```
2. `:930` + `:1258 shouldRespondToNodeInfo()` — a unicast NodeInfo request for a
   third node is answered **by the TM node itself, impersonating the target**:
   ```cpp
   // Spoof the sender as the target node so the requestor sees a valid NodeInfo response.
   reply->from = p->to;
   ```
   and the request is consumed (`return ProcessMessage::STOP`, `:943`) — the real
   node never sees it.
3. Cache entries have **no TTL** (`:1253-1257` logs age, answers regardless) —
   routers keep attesting identities (incl. public keys) of long-gone nodes.

Beyond the talk's passive NodeDB poisoning, this is *active, on-demand* delivery
of attacker-chosen public keys under the victim's node_num, indistinguishable
from the victim's own answer (valid `request_id`, direct response) — a second,
independent TOFU-assist primitive that survives the v2.7.6 cached-key guard.

**Preconditions:** `traffic_management.enabled` + `nodeinfo_direct_response`
(both off by default), ESP32+PSRAM, router-family role for >1-hop answering
(default 3; reply is `hop_limit=0` so requestor is a direct neighbor).
Attacker needs decodability on *some* channel the TM node carries (default
public channel suffices).

**Fix:** never serve keys from this cache; TTL + re-verification; don't STOP the
request; sign NodeInfo (standing recommendation).

---

## V3 (HIGH): Key-verification "security number" is forgeable — SAS fails as the MITM defense

`src/modules/KeyVerificationModule.cpp`. The talk says MITM is "defeated only by
SAS verification" — the implementation doesn't hold up:

1. **Responder-generated, never bound out-of-band.** The 6-digit number is
   `:181 currentSecurityNumber = random(1, 999999)` — generated by the
   *responder's* device and shown on the *responder's* screen. In the talk's
   MITM-relay scenario the responder on each leg is the MITM itself: it sees its
   own number, completes Alice's verification against Mallory-key-Alice and
   Bob's against Mallory-key-Bob. Both victims get
   `NODEINFO_BITFIELD_IS_KEY_MANUALLY_VERIFIED_MASK` set (`:53`, `:112`) —
   the exact bit that (per the talk) makes a node immune to eviction takeover.
   The protocol never forces the humans to compare anything the MITM doesn't
   control.
2. **Offline brute-force even without the screen.** Everything that goes into
   the commitment is public to the remote party:
   ```cpp
   // :186-193  hash1 = SHA256(number || nonce || responderNode || requesterNode || requesterPubkey || responderPubkey)
   // :196-198  hash2 = SHA256(nonce || hash1)     → hash2 is sent over the mesh
   ```
   nonce is in the same message; node nums and pubkeys are in NodeInfo. So any
   remote party (MITM) recovers the ~20-bit number from hash2 in <1 s and
   answers `processSecurityNumber` correctly with zero human involvement
   (`:246-262` — memcmp(hash1-derived) then the verified bit is set).

**Impact:** the only advertised MITM defense is a UI illusion; a MITM can
permanently cement itself as "manually verified" on both victims.

**Fix:** derive the number from the shared secret (SHA256(DH result)) so a MITM
cannot produce matching values on both legs, and require the comparison over an
independent channel; add KDF stretching (the 20-bit space must never be
offline-guessable from a network-visible commitment).

---

## V4 (MEDIUM-HIGH): Store-Forward router — history disclosure + request-flood DoS

`src/modules/StoreForwardModule.cpp` (verified):
- `:411` — the server archives **every** decodable `TEXT_MESSAGE_APP` it hears
  (promiscuous, `:577`), no sender/`isToUs` filter: the router's history is the
  channel's public traffic (plus DMs addressed to the router itself), including
  messages sent before a client joined.
- `:463-476` — `CLIENT_HISTORY` is served to **any node on the channel**, on any
  non-default channel, with **no per-client rate limit**: the only back-pressure
  is one global `busy` boolean; `window` is attacker-chosen and unclamped.
- Flood: each request ties the router's TX path for ~25 × 5 s ≈ 2 min
  (`runOnce`), and the requester index (`lastRequest`) is keyed by spoofable
  `NodeNum`, so spoofed IDs re-pull the same history repeatedly.

**Impact:** retroactive traffic disclosure to any current channel member; cheap
multi-minute TX starvation of SAF routers.
**Fix:** per-source rate limit, require DM-to-router requests, clamp `window`.

---

## V5 (MEDIUM): XModem path traversal → arbitrary file write over the unauthenticated phone API

`src/xmodem.cpp:115-140` (verified): the NULL-packet filename is taken verbatim:
```cpp
strncpy(filename, (const char *)xmodemPacket.buffer.bytes, sizeof(filename) - 1);
if (FSCom.exists(filename)) FSCom.remove(filename);
file = FSCom.open(filename, FILE_O_WRITE);
```
No `..`/separator sanitization → `../prefs/db.proto` (NodeDB),
`../config/config.proto`, etc. Reached via `ToRadio_xmodemPacket_tag` with **no
auth** (`PhoneAPI.cpp:198-201`) over USB serial, Bluetooth, or LAN TCP:4403.
Overwrite NodeDB/config → persistent identity/config takeover or brick. (The
talk covers "local USB unprotected" as a surface; this is the concrete
arbitrary-file-write primitive.)
**Fix:** basename-only, restrict to a dedicated dir, gate behind admin.

---

## V6 (LOW): Admin OTA request verifies only a self-chosen SHA-256, no signature

`AdminModule.cpp:264-301` (verified): `ota_request` checks only `ota_hash.size
== 32` + partition presence, then reboots into the OTA loader. The hash is
attacker-supplied, so with admin access any image hash is "valid" — arbitrary
firmware flash / brick via the OTA download path. No signing.
**Fix:** Ed25519-sign OTA images; loader verifies before flashing.

---

## Dead ends (checked, rejected — with evidence)

| Lead | Verdict |
|---|---|
| MessageStore `strnlen` info leak (`MessageStore.cpp:170`) | **Safe**: both decode paths `memset(&decodedtmp, 0, ...)` before `pb_decode` (`Router.cpp:513,536`) — bytes past `payload.size` are always NUL. |
| unishox2 decompression bomb | **Dead code**: both RX decompress (`Router.cpp:568-590`) and TX compress (`:640-668`) are commented out "Not actually ever used". |
| `checkLowEntropyPublicKey` (`NodeDB.cpp:2779`) | Self-check of *own* generated key against baked weak-key hashes; not attacker-influenceable into accepting attacker keys. |
| Admin passkey brute force | 8 bytes from `random()`; not the weak link. Admin-channel flow (name=="admin" + `admin_channel_enabled`) is documented legacy behavior. |
| SAF historyAdd memcpy OOB / PSRAM overflow, xmodem buffer OOB | Nanopb bounds: `pb_size_t` caps at the `PB_BYTES_ARRAY_T` sizes; no OOB path. |
| CCM nonce handling for PKI DMs | `id‖extraNonce‖from‖0` with 32-bit random extraNonce — sound; header unauthenticated is already talk material. No new finding. |
| RF `from==0` direct | Guarded since v2.0.14 (`RadioLibInterface.cpp:583`). The hole is MQTT-only (V2). |

---

*Research notes: raw audit reports in `research/audit-*.md`; this file is the
validated subset. For authorized security research — BalCCon 2026.*
