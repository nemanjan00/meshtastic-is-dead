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
2. Both: Attack utils → **Covert** → gear. Pick the borrowed pair — **send as** (X)
   and **to** (Y) — from the heard nodes. A and B must configure the *same*
   pair, just opposite directions... or the same direction: traffic is
   matched on the pair, not on who is "really" sending.
3. Both: enter the same **shared key** (base64, 16/32 bytes) — exchanged
   out-of-band. This is NOT the foreign mesh's PSK; it's your own.
4. Apply & Listen, then chat. Messages flood through the foreign relays.

Relay reach: the packet travels exactly as far as a real PKI DM between X
and Y would — the whole point.

## Variant: channel-PSK + custom portnum (mesh key known)

The PKI shape is only needed when you DON'T have the mesh's channel key. If
you do (public default, 1B-bruteforced, or shared), the simpler cloak works
too: an ordinary channel-encrypted DM between the borrowed pair with an
**unusual portnum**. The real Y decrypts it fine, but no module claims an
unknown portnum (`MeshModule::callModules` dispatches by `wantPacket` — no
takers, packet silently dropped; at most a benign phone notification). The
peer with the same convention reads it.

So there are two covert modes, by key situation:

- **No mesh key** → this tool's PKI shape (channel hash 0, PRIVATE_APP+magic)
  — relays flood it unread.
- **Mesh key known** → plain channel-PSK DM with a changed portnum — and the
  regular **Chat** tool already does exactly this (its portnum is
  configurable): chat on port 42 and the mesh sees nothing but a DM that
  goes nowhere.

Both ride borrowed identities; both are invisible to the relayed mesh beyond
"two known nodes exchanging DMs that fail to decode/use."

## Variant 3: stego telemetry (protobuf forward compatibility)

The subtlest cloak: protobuf decoders **skip unknown fields** — that's the
forward-compat contract, and both nanopb (nodes) and protobufjs (analyzers)
honor it silently. So an ordinary broadcast Telemetry with plausible metrics
plus the message in an **unknown field** (tag 99, wire type 2) is:

- shown on real nodes' screens as perfectly normal environment telemetry,
- **invisible in every debug tool** (verified: protobufjs `Telemetry.decode`
  returns the plain metrics, unknown bytes gone without a trace),
- flooded by every relay like any broadcast — no borrowed identities, no DM
  shape, no unusual portnum.

The peer scans telemetry frames for the tag + `CV` magic and lifts the text.
Needs the mesh channel key (the payload rides the mesh channel; the hiding
is steganographic, not cryptographic — anyone who *knows the trick* can read
it, but nobody's tooling shows it).

Select the method from the dropdown in Covert options — the page rebuilds to
show only that method's fields: **Covert DM** = PKI-DM (borrowed from/to pair
+ your own shared key; no mesh key needed), **Stego telemetry** = broadcast
(channel hash + the mesh channel PSK; sender optional — random each message
when "(random sender)" is picked, no recipient).

**Detection side:** a defensive parser sees straight through it.
[protokai](https://github.com/nemanjan00/protokai) compiles the schema into
Kaitai Struct specs whose parsers *keep* unknown fields as raw bytes — tag 99
shows up as an `unknown_field` entry with the `CV` text intact (and the
Kaitai Web IDE visualizes it with real field names). Same tool is the right
post-mortem inspector for our own hostile captures (stray bytes, wrong wire
types, tampered frames) that strict runtimes refuse to parse at all. **Our
own web packet analyzer also surfaces them**: the decode view walks the raw
payload with a generic wire parser (`hiddenFields()` in
`web/src/meshschema.js`) and lists every field the schema doesn't declare
under "HIDDEN FIELDS" — number, wire type, hex, and printable preview. The
stego channel is invisible to standard tooling, not to this one.

## Implementation pointers

- `tools/covert/covert.{h,cpp}` — session (pair + key), TX via
  `meshSendPacket` (channel 0), RX filter + decrypt + ring; modeled on
  `tools/chat`. Stego: `sendStego()` appends tag 99 to an ogpb-encoded
  Telemetry; RX scans for `9A 06 <len> "CV"`.
- Command: `CMD_COVERT` / `hackmesh_Covert` (proto; `mode`, `channel` fields);
  endpoint `POST /api/tools/covert`.
- Page: `src/screen.cpp` (`openCovert` + `openCovertOptions`), Attack utils menu.
