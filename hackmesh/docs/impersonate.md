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

## Implementation pointers

- `tools/impersonate/impersonate.cpp` — single packet via `meshSendPacket`.
- Page: `src/screen.cpp` (`openImpersonate`); web tab: `impersonate` in
  `web/app.js`.
