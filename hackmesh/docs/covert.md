# Covert chat — talk OVER a mesh you aren't part of

Two hackmesh nodes hold a conversation riding *someone else's* mesh
infrastructure — without knowing that mesh's PSK, without any node there
choosing to carry them. The full attack rationale is in
`docs/impersonate.md` ("the covert channel"); this is the tool doc.

## How it works

- Every message is a **PKI-shaped DM**: `from=X, to=Y` — two identities
  borrowed from nodes the foreign mesh *knows* (harvested from plaintext
  headers, which are never encrypted), **channel hash 0**, payload encrypted
  with the pair's own shared key.
- Relays can't decrypt PKI DMs anyway, so KNOWN_ONLY/LOCAL_ONLY relays just
  check the shape (`maybePKI`: encrypted ∧ channel 0 ∧ DM) and that one
  endpoint is known (`RoutingModule.cpp:12-20`) — and **flood it**.
- The real Y attempts PKI decrypt, fails, drops the packet as routine
  key-mismatch noise. No alarm.
- The peer's hackmesh listens promiscuously and decrypts with the shared key.

Wire shape: `Data{portnum=PRIVATE_APP(256), payload="CV"+text}`. PRIVATE_APP
makes real nodes drop it quietly; the `CV` magic is the validity check
(AES-CTR has no auth — wrong-key decrypts are garbage, portnum+magic filters
that out). Both directions of the pair are accepted, dedup by `(from,id)`
against relay floods.

## Usage (two devices, A and B)

1. Both: listen to the target mesh for a bit (Node DB fills with its nodes).
2. Both: Utils → **Covert** → gear. Pick the borrowed pair — **send as** (X)
   and **to** (Y) — from the heard nodes. A and B must configure the *same*
   pair, just opposite directions... or the same direction: traffic is
   matched on the pair, not on who is "really" sending.
3. Both: enter the same **shared key** (base64, 16/32 bytes) — exchanged
   out-of-band. This is NOT the foreign mesh's PSK; it's your own.
4. Apply & Listen, then chat. Messages flood through the foreign relays.

Relay reach: the packet travels exactly as far as a real PKI DM between X
and Y would — the whole point.

## Implementation pointers

- `tools/covert/covert.{h,cpp}` — session (pair + key), TX via
  `meshSendPacket` (channel 0), RX filter + decrypt + ring; modeled on
  `tools/chat`.
- Command: `CMD_COVERT` / `hackmesh_Covert` (proto); endpoint
  `POST /api/tools/covert`.
- Page: `src/screen.cpp` (`openCovert` + `openCovertOptions`), Utils menu.
