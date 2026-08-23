# Chat — be a citizen of the mesh

Two-way text chat as the device's **own identity** (the one from Meshtastic
settings > Identity) on a chosen channel — the device participates as a real
node, not a spoofer. Any portnum is allowed (default TEXT_MESSAGE_APP).

## Behaviors worth knowing

- **Dedup by (from, id)** — the mesh floods, so the same message arrives once
  per relay path; a 16-entry recency cache keeps the log clean. Our own TX id
  is recorded too, so a relayed copy of our message doesn't appear as an
  incoming bubble.
- **Announce** (Options > announce) sends our NodeInfo on the session channel;
  the BINGO beacon reuses this path with `direct_only` (see docs/bingo.md).
- **Off-page notifications**: a new incoming message toasts `name: text` and
  plays a two-blip beep (988 Hz). On-page it just renders as a bubble. Our own
  echoes never notify. Mute switch applies.
- **Backspace in the history pops focus back to the input** instead of leaving
  the chat; a second Backspace exits.

## Implementation pointers

- `tools/chat/chat.cpp` — send/receive, the dedup cache, the NodeInfo
  announce. Packets via `meshSendPacket`; RX via `meshUnpack` +
  `meshDataDecode` (upstream schema).
- UI: `src/screen.cpp` (openChat/openChatOptions, bubbles, toasts/beeps in
  `screenService`).
- Command surface: `hackmesh_Chat` (web/serial/UI all post it).
