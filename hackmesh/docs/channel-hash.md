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

## Crafting a collision (for the twin attack)

Given a target hash H and your chosen name N: pick any key whose byte-XOR is
`H ⊕ xorHash(N)` — e.g. a 16-byte key that is zero except the last byte set to
that value. Then `xorHash(N) ⊕ xorHash(key) == H`. Works against every
firmware version; the header format has no room for a fix short of a protocol
change.
