# Packets — on-device packet history + analyzer

The device keeps the last 24 RF frames in a ring (raw bytes verbatim + RSSI/SNR
meta) and renders them on the **Packets** page — the on-device counterpart of
the web packet analyzer, minus the free-form editing.

## The store

- 24-entry ring, newest first. Flooded copies of the same packet (mesh
  relaying delivers one copy per relay path) fold into a `xN` counter on the
  row instead of filling the ring with relay noise. Dedup key: `(from, id)`.
- Page rebuilds are coalesced (500 ms after the last frame), so a busy mesh
  doesn't rebuild-storm the UI.

## Decoding (the keyring)

The detail view decrypts with, in order: an armed bruteforce key, the channel's
own key (hash match), the default key (`AQ==`), then every stored key. A key
only **matches** when the plaintext parses as Data with a real portnum —
wrong-key garbage "decodes" with portnum 0 and is rejected (strict match).

Parsing uses the **upstream meshtastic nanopb schema** (`src/ogpb/`,
regenerate with `scripts/gen_og_proto.sh` after a `protobufs` submodule bump),
so fields added by newer firmware keep showing up: the breakdown tables list
all non-default Data fields (dest/source/request_id/reply_id/emoji/bitfield)
plus per-portnum payload decoding (text / User / Position).

## Actions

The detail view works on a **snapshot** — the ring is live and can be
overwritten mid-inspection (that race produced "no matching key" ghosts early
on). Actions act on the snapshot:

- **TX** — replay the frame verbatim (control queue → radio). As an attack
  primitive this is replay-after-expiry: PacketHistory is RAM-only and
  finite, so a rebooted or busy victim accepts the same packet again —
  signatures (2.8 XEdDSA) don't help, they prove authenticity not freshness.
  See `docs/impersonate.md` for the replay class.
- **🎲 id** — randomize the packet id and **re-encrypt** under the matched key
  (id feeds the AES-CTR nonce; a bare id edit would corrupt the payload).
- **🔓 1B** — sweep all 255 one-byte PSKs (the Meshtastic key-index scheme).
  Fast path first: the header hash byte is `xorHash(name) ⊕ xorHash(key)`, so
  index PSKs solve directly from the hash + a known channel name (LongFast +
  stored names), verified with a single decrypt — see `docs/channel-hash.md`.
  A hit **joins the key store** (name `1B <base64>`, persisted to NVS) and
  stays armed as a session candidate, so TX'd copies of shuffled packets
  decrypt on open.

## Implementation pointers

- Ring + page + detail: `src/screen.cpp` (`screenPush` RF branch, `openPkts`,
  `openPacket`, `pktRefresh`, `pktDecode`).
- Craft/parse core: `include/meshpkt.h` (`meshSendPacket`, `meshUnpack`,
  `meshDataDecode`) — the single place packets are built and decoded.
- Live reload: `s_pktsDirtyAt` coalescing in `screenService()`.
