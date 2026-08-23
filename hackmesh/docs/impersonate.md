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

Full chain: spoof NodeInfo (from=X, attacker pubkey) → selective relays carry
it (layer 1) → victim stores the poisoned key (layer 2 or 3) → spoof PKI DMs
from X → relays carry them, victim decrypts. You chat **as X**, through
**their** infrastructure, with **zero** of their keys.

### What hackmesh does today vs what's missing

- From-spoof NodeInfo with an arbitrary `public_key` is one field away (the
  User crafting in `tools/node_blast` / the corpus sequences already sets
  `public_key`). Poisoning alone is also an identity-DoS: victims holding the
  wrong key for X can no longer verify the real X's PKI traffic.
- Missing for the end-to-end chain: X25519 (ECDH + AES-CCM) to actually
  *encrypt* PKI DMs — hackmesh currently only does channel AES-CTR
  (`meshcrypto`). Until then the PKI-chat half is documented, not weaponized.

## Implementation pointers

- `tools/impersonate/impersonate.cpp` — single packet via `meshSendPacket`.
- Page: `src/screen.cpp` (`openImpersonate`); web tab: `impersonate` in
  `web/app.js`.
