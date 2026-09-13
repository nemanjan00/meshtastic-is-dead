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

## V3 (CONDITIONAL / MEDIUM): Key-verification weaknesses — 20-bit number offline-recoverable; 48-bit SAS code only birthday-safe in the common role

`src/modules/KeyVerificationModule.cpp` (v2.8.0). Re-verified against the
module's own protocol comment (`KeyVerificationModule.h:20-44`). Earlier drafts
of this finding overclaimed a clean MITM break; the source does **not** support
that in the realistic relay. Two real weaknesses remain, and one conditional
break.

**What is actually the manual-verification value.** Not the 6-digit number — the
**48-bit 8-character code derived from `hash1`**, displayed and human-compared on
*both* screens:
- requester shows it via `KeyVerificationFinalPrompt` after entering the number
  (`:365`; header comment step 3);
- responder shows the same code + Accept/Reject after `hash1` matches
  (`:118`, `:120-133`; header comment step 4);
- `generateVerificationCode` (`:444`) = 4+4 chars, each `(hash1[i] >> 2) + 48`
  → 6 bits/char → **48 bits**;
- the verified bit is set (`:429`
  `bitfield |= …IS_KEY_MANUALLY_VERIFIED_MASK`) **only** inside
  `commitVerifiedRemoteNode`, reached only after the human hits Accept
  having seen that code. There is no path that sets it without a screen.

**Weakness 1 — the 6-digit number is 20 bits and offline-recoverable.**
```cpp
// :240  currentSecurityNumber = (securityEntropy % 999999) + 1     // ~20 bits
// :260-268  hash1 = SHA256(number ‖ nonce ‖ remoteNode ‖ ourNode ‖ senderKey ‖ ourPubkey)
// :270-274  hash2 = SHA256(nonce ‖ hash1)      → hash2 goes on the mesh (:278)
```
Every input except the number is public to the remote party (nonce is in the
same message; node nums and both pubkeys are in NodeInfo). So a remote party
recovers the number from `hash2` in <1 s (PoC: `research/poc/sas_bruteforce.py`).
2.8 only swapped `random()` for the hardware RNG — unpredictable, but still
20 bits, still no KDF. **This recovers the number; it does not by itself defeat
verification** — the anti-MITM step is the 48-bit code compare above.

**Weakness 2 — the code is only 48 bits, and a human enforces fewer.** No
stretching; derived directly from `hash1`. The alphabet
(`generateVerificationCode`, byte `(h>>2)+48`) is the 64 symbols
`0-9 :;<=>?@ A-Z [\]^_` a-o` — digits, *both* cases of A-O, and read-aloud-
ambiguous punctuation. It contains the classic confusables `0/O/o` and `1/I/l/i`,
case pairs, etc. No shipping UI normalizes it — the firmware banner
(`MenuHandler.cpp:2818`) shows the raw mixed-case string and the Android app has
no verification screen at all — but a *lenient / read-aloud* human folds those
classes together (case-insensitive by ear, plus the visual confusables), so the
*effective* compared width is ~**44 bits**, not 48. (A UI that uppercased the
code would make that reduction deterministic — the attacker would model it
exactly — but none currently does.) Measured
(`research/poc/sas_collide.py`, free/offline case): a byte-exact 48-bit collision
lands at ~2²⁶ (~1 min CPU); the human-indistinguishable (folded/uppercased)
collision lands at ~**2²³** — sub-second. Relevance is still role-dependent
(below): folding makes the responder-on-both collision cheaper but does **not**
let the realistic relay grind the far leg.

**Realistic relay does NOT break (MITM = responder to Alice, requester to Bob).**
- `code₁` (Alice's leg) binds {Alice_pub, MITM_pub}; `code₂` (Bob's leg) binds
  {MITM_pub, Bob_pub} — they differ, and the humans compare them over their own
  out-of-band channel.
- MITM can only move `code₁` via `number₁` (2²⁰ candidate codes; `nonce₁` is the
  requester's, fixed at M1). `code₂` is fixed once Bob picks `number₂`.
- Matching a fixed 48-bit `code₂` from 2²⁰ candidates ≈ **2⁻²⁸ per session →
  infeasible.** (This is Jonathan Bennett's objection, and it holds here.)

**Conditional break — MITM = responder on *both* legs** (requires *both* victims
to initiate verification toward the attacker). Then the MITM controls both
nonces as responder and grinds both codes freely → the two 48-bit codes collide
by birthday at **~2²⁶, offline** (measured: `research/poc/sas_collide.py`,
~2²⁶ hashes / ~1 min on a CPU). Unusual trigger; not the natural relay.

**Timeout bound.** `KEY_VERIFICATION_TIMEOUT_SECS = 60` (`:16`, enforced `:390`),
extended only on protocol progress. A targeted 2⁴⁸ grind on the responder leg is
GPU-plausible offline (~hours on one RTX 5080) but must land inside this window,
i.e. **~5 TH/s (~100× a 5080)** — infeasible unless the nonce deadline can be
held open. So compute is not the wall; **role is.**

**Practical caveat (human factors).** The 48-bit compare is a *manual* step, and
most users skip it — the flow already shows "verified," so if Alice and Bob don't
actually read the codes to each other and just tap Accept, a MITM that completes
both handshakes wins regardless of the code mismatch. That is a UX weakness of the
defense (the crypto is sound for the common relay only because a diligent human
would catch the mismatch); it is not a break of the crypto and is not something a
PoC can demonstrate.

**Impact:** the number is trivially recoverable, but the advertised MITM defense
(48-bit code compare) stands *cryptographically* for the common requester/responder
relay. It fails outright only in the responder-on-both scenario — and fails *in
practice* against any user who doesn't perform the compare. Not the clean "SAS
defeated in <1 s" break earlier drafts claimed.

**Not in the deck** (per decision) unless a lab confirms a MITM can force
responder-on-both and/or hold the nonce deadline open.

**Fix:** derive the compared value from the DH shared secret (SHA256 of the
X25519 result) so per-leg keys can't collide; widen and KDF-stretch it; never
expose an offline-guessable commitment (`hash2`) of a 20-bit secret on the mesh.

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
