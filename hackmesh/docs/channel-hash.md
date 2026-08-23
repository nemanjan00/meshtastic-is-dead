# Channel hash: collisions, twins, and the leaked key byte

The 1-byte channel field in the RF header is

```
hash = xorHash(channel_name) ⊕ xorHash(channel_PSK)     (Channels.cpp:39-51)
```

where `xorHash` is a plain byte-wise XOR. Everything below follows from that.

## Colliding (name, key) pairs — what happens then

Two channels with different names and different keys collide whenever
`xorHash(name1) ⊕ xorHash(key1) == xorHash(name2) ⊕ xorHash(key2)` — trivially
constructible (256 values; pick the key's XOR to match any name).

- **RX**: the node precomputes `hashes[chIndex]` per channel and, on a hash
  match, tries each colliding channel's key in index order; whichever key
  yields valid protobuf wins, and the packet is attributed to THAT channel
  index (`p->channel = chIndex`). A node holding both channels reads both
  communities, attributed by key — mostly graceful.
- **Garbage cross-posts**: a wrong-key CTR decrypt usually fails `pb_decode`,
  but occasionally parses as a valid `Data` with a plausible portnum — random
  garbage shown on the wrong channel. Cosmetic.
- **CPU amplification**: N channels sharing one hash = N AES-CTR + pb_decode
  attempts per received packet (until one succeeds). On a busy mesh with
  crafted colliding channels this burns real CPU per packet — a cheap
  decryption-work multiplier.

## The twin channel (no duplicate detection)

`handleSetChannel` stores whatever it receives — nothing detects a duplicate
name+hash pair. Channels are identified by index locally; the header carries
only the shared hash byte. So an attacker can craft a channel with the SAME
name and a key chosen for a colliding hash, and deliver it via a channel
URL/QR. Now the victim's channel list shows two indistinguishable entries:

- **send on the wrong index** → the victim's "private" traffic goes out
  encrypted with the ATTACKER's key → silent exfiltration.
- the attacker's inbound messages decode under their key and appear under the
  same name → cross-community phishing with zero visual difference.

## The hash leaks the key (index PSKs: totally)

`hash` includes `xorHash(PSK)` — one byte of key XOR in every packet header.
With a known channel name, `xorHash(key) = hash ⊕ xorHash(name)` falls out of
any sniffed packet. For a full-entropy 16-byte key that's an 8-bit leak. But
for **index (1-byte "short") PSKs** — key = defaultpsk with
`last_byte += idx-1` — the XOR is fully determined by the index, so:

```
idx = (hash ⊕ xorHash(name) ⊕ xorHash(defaultpsk[0..14])) - defaultpsk[15] + 1   (mod 256)
```

**One sniffed packet + a known/guessed name = the whole key, passively, no
bruteforce.** The packet analyzer exploits exactly this: the 1B button first
tries the direct hash-solve over "LongFast" + all stored channel names
(`pktBruteHashSolve` in `src/screen.cpp`), and only falls back to the
255-decrypt sweep for unknown names. Found keys join the keyring as before.

## The phone (and MQTT) edge

The phone never sees the hash — packets reach it already attributed by the
radio. So the edges are:

- **BLE/serial phone link**: `MeshPacket.channel` on the phone-facing path is
  the channel INDEX (`p->channel = chIndex` after the radio's decode). The
  phone inherits the radio's attribution — protocol-wise correct, even with
  collisions. The damage is purely user-level: a hash-only collision
  (different names) shows two distinct entries, but a **twin** (same name +
  colliding key) shows two identical ones. Compose on the wrong index → the
  message goes out under the attacker's key. The apps do their own channel
  management; whether they warn on duplicate name+hash is app-side (bench
  item — the radio side has none, verified).
- **Provisioning (the nasty one)**: channel URLs carry a full ChannelSet —
  names, roles, and PSKs. A crafted set that includes the twin at **index 0
  (PRIMARY)** flips every outbound message the node/phone sends — broadcast
  included — to the attacker's key from then on. No duplicate name/hash
  detection on `setChannel`, and the names look exactly like the old set.
- **MQTT**: topics are keyed by `channels.getGlobalId()` — the hash-derived
  id. Colliding channels map to the **same MQTT topic**: both communities'
  uplinks mix on the broker, and downlink packets are offered to every
  channel with the matching hash, decoding under whichever key fits. A twin
  over MQTT merges the two communities' broker traffic into one stream —
  no on-air crafting needed at that point.

## The hash-0 footgun

`channel == 0` on the wire doubles as the PKI marker: `maybePKI` is just the
heuristic "encrypted ∧ hash 0 ∧ DM". But nothing stops a *channel-PSK*
channel from hashing to 0 — `xorHash(name) ⊕ xorHash(key) == 0` is one byte
to solve, same as any other target. Such a channel's DMs are
indistinguishable from PKI DMs to every relay: they get PKI treatment
(flooded unread in KNOWN_ONLY/LOCAL_ONLY mode) while being ordinary
channel-key traffic to anyone holding the key. Mostly a config footgun to
know about — and the reason our covert channel's channel-0 shape blends in
so well.

## Crafting a collision (for the twin attack)

Given a target hash H and your chosen name N: pick any key whose byte-XOR is
`H ⊕ xorHash(N)` — e.g. a 16-byte key that is zero except the last byte set to
that value. Then `xorHash(N) ⊕ xorHash(key) == H`. Works against every
firmware version; the header format has no room for a fix short of a protocol
change.
