# Impersonate — one forged message as any node

Sends a single TEXT_MESSAGE with an arbitrary `from` — as any node in the Node
DB (picker or "Use for attacks" prefill), or a fresh random id. It is the
smallest live proof of the talk's first law: nothing on the RF header is
verified, `from` is just a claim.

## Parameters

- **from**: any node heard (dropdown), or blank/random for an unknown id.
- **to**: broadcast by default (a unicast target id is settable in the proto).
- **channel hash + key**: the channel picker prefills both from the store —
  the forged message must be encrypted with the *victim channel's* key to be
  read by its members. (Cross-channel NodeDB poisoning needs no shared key;
  readable text does.)

The send is confirm-gated on-device.

## The bigger chain: KNOWN_ONLY/LOCAL_ONLY bypass + PKI impersonation

`from` being just a claim compounds into infrastructure abuse. Three layers:

1. **Relay-mode bypass (design property, ALL versions, unpatched).** The
   selective-relay checks are all *plaintext*-`from`-vs-NodeDB, never
   authenticated:
   - `perhapsDecode` in KNOWN_ONLY mode drops any packet whose `from` isn't a
     known node (`Router.cpp:471-475`) — before decryption is even tried.
   - The routing sniff for undecryptable (PKI) packets in LOCAL_ONLY/
     KNOWN_ONLY mode relays only if **from OR to** is a known node
     (`RoutingModule.cpp:13-20`).
   Spoof `from` as any node the relay already knows → your packets transit
   someone else's relay infrastructure **without knowing any keys** (needed
   only when the relay knows neither endpoint). With a public channel PSK
   (LongFast default) the content is fully readable to recipients; either way
   every relay in earshot amplifies the forged packet. XEdDSA packet signing
   (not in any release yet) is the intended fix.

1b. **The covert channel (user-corrected variant): two malicious nodes talk
   *over* a mesh they aren't part of at all.** They never need the mesh's
   PSK — only its *identities*, which the plaintext 16-byte header broadcasts
   for free. A and B listen, learn two known nodes X and Y, then A sends
   "PKI-shaped" DMs: `from=X, to=Y, channel hash 0, encrypted payload`.
   Relays can't decrypt PKI DMs anyway — they check `maybePKI` (encrypted ∧
   channel 0 ∧ DM) plus from-OR-to known (`RoutingModule.cpp:12-20`) and
   **flood it**. The real Y attempts PKI decrypt, fails, drops it —
   indistinguishable from routine key-mismatch noise. B, listening
   promiscuously, decrypts with the A–B shared key. The pair converses
   uninterrupted over LOCAL_ONLY/KNOWN_ONLY infrastructure that should have
   rejected them, while the borrowed nodes see only junk DMs they refuse.
   **Executable today**: Impersonate with `to=Y`, channel hash `0x00`, and
   the shared key; B's packet analyzer decrypts with the same key in its
   keyring. (The payload is AES-CTR rather than true PKI AES-CCM — relays
   never check, and the real Y's decrypt fails identically.)

2. **Pubkey overwrite — GHSA-95pq (fw < 2.6.3).** A two-step spoofed NodeInfo
   (empty `public_key` clears the stored one, then a new key is stored)
   rewrites node X's publicKey in the victim's NodeDB. After that, PKI DMs
   spoofed from X and encrypted with the *attacker's* private key decrypt
   cleanly at the victim — full PKI impersonation of X, relays included
   (layer 1 carries them: X is known).

3. **First-seen variant (ALL versions — the 2.6.3 fix only protects EXISTING
   keys).** If the victim has never met X, a spoofed NodeInfo from X with the
   attacker's pubkey registers as trust-on-first-use; subsequent PKI DMs as X
   decrypt. So on **current firmware** you can still fully PKI-impersonate
   any node *the victim hasn't seen yet* — and KNOWN_ONLY relays only need to
   know X themselves. The real X's later NodeInfo creates a key-mismatch
   conflict, but first-seen wins until then.

   **Eviction upgrade:** "hasn't seen yet" can be *manufactured*. Non-
   favorited nodes are evicted oldest-first when the NodeDB fills — and
   incoming messages do NOT auto-favorite (verified: only outgoing-DM
   recipients get favorited, `CannedMessageModule:1114`, plus phone/UI
   add_contact). So a Node Blast of fake nodes flushes the real X out of the
   victim's DB (unless X is a chat partner), and the attacker's next spoofed
   NodeInfo for X is first-seen again. Flood → evict → respawn as X.

Full chain: spoof NodeInfo (from=X, attacker pubkey) → selective relays carry
it (layer 1) → victim stores the poisoned key (layer 2 or 3) → spoof PKI DMs
from X → relays carry them, victim decrypts. You chat **as X**, through
**their** infrastructure, with **zero** of their keys.

### What hackmesh does today vs what's missing

- From-spoof NodeInfo with an arbitrary `public_key` is one field away (the
  User crafting in `tools/node_blast` / the corpus sequences already sets
  `public_key`). Poisoning alone is also an identity-DoS: victims holding the
  wrong key for X can no longer verify the real X's PKI traffic.
- Bonus spoof (verified, current fw): `TextMessageModule::handleReceived`
  has no self-filter — a text with `from = victim's own id` lands in the
  victim's message store as if THEY sent it (thread-view gaslighting).
  Cosmetic, no favorite/DB effect.
- Missing for the end-to-end chain: X25519 (ECDH + AES-CCM) to actually
  *encrypt* PKI DMs — hackmesh currently only does channel AES-CTR
  (`meshcrypto`). Until then the PKI-chat half is documented, not weaponized.

## Tampering WITHOUT keys: CTR malleability + the plaintext header

Channel crypto is AES-CTR with **no authentication**: flipping a bit in the
ciphertext flips the same bit at the same offset in the decrypted plaintext.
Combined with the fully-plaintext 16-byte header, an attacker who has **no
channel key at all** can still weaponize a foreign mesh's own traffic:

- **Dedup is free to bypass**: the packet id lives at header bytes 8–11,
  unencrypted. Rewrite it, and the tampered packet is "fresh" to every relay
  and recipient.
- **Field offsets are predictable**: a NodeInfo is
  `Data{portnum=4, payload=User{...}}`, and `User.public_key` (field 8: tag
  `0x42`, len `0x20`, 32 high-entropy bytes) is the last substantial field —
  the KEY BYTES sit at **end−32** (or end−34 when `is_unmessagable` trails
  as a 2-byte bool). Hit end−34/end−36 by mistake and you're XORing the
  tag/length framing instead — `pb_decode` fails and the packet is dropped,
  not parsed. (Offsets VERIFIED by roundtrip: exact vs heuristic matched in
  both layouts.)
- **Corrupt the key (blind identity-DoS)**: XOR random bytes into the
  public_key region of a sniffed NodeInfo, shuffle the id, re-broadcast.
  Recipients — who *do* have the channel key — decrypt a valid NodeInfo with
  a garbage key and store it (< 2.6.3: overwrite; any version: first-seen /
  post-eviction). X's PKI identity dies on every node that hears it. Repeat
  per node → mesh-wide PKI failure, executed by someone who was never on
  the mesh. **Roundtrip-verified**: blind XOR at end−32 flips exactly the
  key bytes; long_name/hw_model/everything else parses untouched.
- **Substitute a KNOWN key (cross-channel impersonation)**: nodes reuse one
  keypair across channels, so X's real public key is readable on LongFast
  (public). Knowing the original plaintext bytes at the key offset, XOR
  `real_key ⊕ attacker_key` into the tampered packet — recipients now store
  the *attacker's* key for X. Then PKI-chat as X on a private mesh whose PSK
  you never possessed. **Roundtrip-verified**: the tampered packet decodes
  with `public_key == attacker_key` and the rest of the User intact.
- **Tamper the id/name too**: the same bit-flips forge User.id/long_name —
  NodeDB fills with attacker-shaped ghosts (see Node Blast for the keyed
  version; this one works keyless).

The Packets page has the primitive: **Tamper** on any captured (encrypted)
frame — offset + XOR-hex, fresh id, verbatim TX. The id-shuffle and re-key
actions need the channel key; Tamper doesn't.

## Forged DMs vs the PKI downgrade fix (CVE-2025-53627)

What happens to a channel-PSK (non-PKI) DM spoofed as a pubkey-having node
depends sharply on the recipient's version:

- **fw < 2.7.15**: accepted and displayed as a normal DM from the spoofed
  node — no downgrade indication anywhere (device UI *or* phone apps, which
  couldn't tell PKI from legacy at all). Full DM forgery; this tool does it
  out of the box (channel-PSK text to the target).
- **fw ≥ 2.7.15**: dropped at decode — `perhapsDecode` logs "Rejecting legacy
  DM" and returns DECODE_FAILURE (Router.cpp:542). **But the check is narrow:**
  only `TEXT_MESSAGE_APP` DMs to the node, and licensed-ham recipients are
  exempt. Every other portnum (position, waypoint, admin probes, telemetry)
  and every *broadcast* text still processes via channel crypto. So the
  forgery surface shrank to "no fake texts on current fw" — the rest of the
  DM-shaped game (and all broadcast spoofing) is unchanged.

## The legacy DM lockout (poison a pre-2.5 node's key — permanent)

The meanest composition of the hardening fixes, user-described and verified
against the tree: spoof a **legacy (pre-2.5, no-PKI) node's** NodeInfo with a
random `public_key`, and it never gets to DM anyone again.

- **Deafness (the poison's part)**: the TX side only "Use PKI!"s when the
  sender has a stored pubkey for the destination — keyless destination gets
  the legacy fallback (Router.cpp, `node->user.public_key.size == 32` gate).
  Plant a random key for X and every ≥2.5 sender encrypts DMs to X with a
  key X can't possibly hold → X receives nothing.
- **Muteness (comes free)**: on ≥2.7.15 recipients, *all* legacy text DMs
  are rejected unconditionally ("Rejecting legacy DM") — X's own sends were
  already dead there, no poison needed.
- **Permanence (the 2.6.3 pin turns fix into weapon)**: recipients ≥ 2.6.3
  don't clear an existing key on a keyless NodeInfo, and drop a *different*
  real key as "Public Key mismatch". So the random key is stuck — even if X
  later upgrades to a PKI firmware and broadcasts its REAL key, it's
  rejected. **Upgrade-proof, permanent DM lockout.** (Recipients < 2.6.3 heal
  on X's next keyless NodeInfo — needs periodic re-poisoning.)

The wipe packet now carries both poisons in one send: foreign mac (forced
renumber on the victim's ≤2.7.4 fw) **and** a random pubkey (the lockout on
≥2.6.3 recipients) — `sendNodeInfoWipe` device-side, wipe checkbox on the
web tab.

## Replay: authenticity is not freshness (works on 2.8 signed packets too)

Packet signing (XEdDSA, 2.8-era) proves a packet came from the key holder —
but a **replayed** packet IS a genuine signed packet. Nothing in the scheme
binds freshness: packets carry no enforceable timestamp (`rx_time` is set by
the *receiver*; `Data.time` is informational), so an old captured packet
verifies forever.

The only replay defense is dedup, and it is deliberately weak:

- `PacketHistory` is a **fixed-size RAM array** keyed by `(sender, id)` —
  gone on reboot, evicted under traffic. Reboot the victim (a crash vector
  works) or just wait out the eviction window, and any captured packet is
  fresh again — to every relay too, so it re-floods the whole mesh.
- After an **identity wipe**, the victim renumbers: its new id has no
  dedup state at all, and the old id's packets can be replayed by the
  attacker who claimed it.
- Even the *key material* replays: a captured NodeInfo carries the real
  node's public key, so replaying the NodeInfo restores the "correct"
  first-seen key association before replaying its signed content.

What hackmesh already has (Packets page): **TX** replays any captured frame
verbatim — replay after dedup expiry. **🎲 id** shuffles the packet id and
re-encrypts under the matched channel key, which makes a replay *instantly*
fresh (new `(sender,id)` pair) — no eviction wait needed. That works for
channel-PSK packets; on genuinely *signed* packets an id shuffle would
invalidate the signature unless the scheme excludes the id from the signed
blob (verify when 2.8 signing lands — verbatim replay is the safe mode
there).

### Scaling it: capture files, amplification, and the perpetual loop

- **The recorder already exists**: microSD capture writes every RF frame
  (with rssi/snr/geotag) to HMC1 files, and any saved file replays on-air at
  500 ms/frame (`docs/sd-capture.md`). Record a busy mesh for hours, replay
  later — at file scale, not 24-frame-ring scale.
- **Replayed *requests* re-stimulate the mesh**: replay a want_response
  NodeInfo/Position and every node answers *again*. A captured corpus of
  request packets is a broadcast stimulus generator — free amplification,
  and it doubles as feedstock for the pool-exhaustion crash vector (every
  re-answered reply churns the victim's pool and PacketHistory).
- **The loop is self-sustaining**: replaying fills PacketHistory just like
  live traffic. With a corpus larger than the history capacity, by the time
  you finish replaying it, the *first* packets you replayed have already
  been evicted again — so the same file can be looped forever. No waiting
  for expiry; the replay itself is the expiry.

### The 2.8 downgrade angle + the permanent lockout

Mixed meshes must interoperate, so 2.8 nodes will keep accepting *unsigned*
traffic from pre-2.8 nodes (signing isn't in our tree to verify the exact
policy — flag for bench) — and unsigned is what an attacker crafts without
keys. So signing protects signed-node ↔ signed-node traffic, but the
tamper/evict/key-swap game below the signing layer stays open. And the
lockout is permanent once a key lands: since 2.6.3, `updateUser` refuses to
overwrite an existing public key with a *different* one — "if the key
doesn't match, don't update nodeDB at all". So if the attacker's key for X
gets in first (first-seen, post-eviction, or post-wipe), **the real X's own
NodeInfo is rejected from then on** — the real node cannot reclaim its
identity short of a manual DB clear. Evict → respawn → the victim is
locked out of their own name permanently.

## Identity wipe: forced renumber (fw ≤ 2.7.4)

The `identity wipe` mode (switch on the page / checkbox on the tab) sends a
NodeInfo **from the victim's own id** with a random foreign macaddr. On
firmware ≤ 2.7.4 the victim's `NodeInfoModule::handleReceivedProtobuf` has no
self guard, so `nodeDB->updateUser(victimId, ...)` plants the foreign mac (and
names) in the victim's **own** NodeDB entry. On its next boot,
`NodeDB::pickNewNodeNum()` finds an entry at its nodenum whose macaddr
doesn't match its own — "Our desired nodenum is invalid or in use" — and
**picks a new random id**. The victim's identity is gone; DMs to the old id
die; the abandoned id is claimable.

Version window (pinned by tag inspection, not guesswork):

- **≤ 2.5.x**: vulnerable — no self guard in `updateFrom` either.
- **2.6.0 – 2.7.4**: vulnerable — `updateFrom` gained a self guard in 2.6,
  but `updateUser` is called by the module *directly*, bypassing it; the
  module-level guard was still missing.
- **≥ 2.7.5**: fixed — `NodeInfoModule` ignores packets "from our own node".

**The full chain:** identity-wipe the victim → fire a crash vector (2 or 3
work on everything < 2.6.2, inside the wipe window) to force the reboot → the
victim comes back as a random stranger → **claim the abandoned id** (this
tool, or Node DB → clone identity). Per the first-seen rule (previous
section), nodes that never met the real victim also trust *your* first
NodeInfo at that id — pubkey included. Complete identity theft: the mesh
keeps talking to the old id, which is now you.

## Implementation pointers

- `tools/impersonate/impersonate.cpp` — single packet via `meshSendPacket`;
  `sendText` (forged text) and `sendNodeInfoWipe` (forced-renumber wipe).
- Page: `src/screen.cpp` (`openImpersonate`, wipe switch + separate confirm);
  web tab: `impersonate` in `web/app.js` (wipe checkbox, crafts the NodeInfo
  client-side via `encodeData`).
