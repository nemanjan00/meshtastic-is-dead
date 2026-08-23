# Direction Find (DF) — RSSI fox-hunting

Find a node by signal strength: point the antenna, walk, watch the RSSI. Works
passively (listen for the target's traffic) or actively (probe it and measure
the reply).

## Direct frames only

Only frames with `hop_limit == hop_start` count — a relayed copy carries the
**relay's** RSSI, not the target's, and would poison the reading. Consequence:
a target reachable *only* through relays reads as silence, which is the truth
for a direction finder.

## Probing

The probe is a byte-exact 1-hop traceroute request (`TRACEROUTE_APP`,
`want_response`, `dest = target`, `bitfield = 3`) with the target's own
channel PSK from the store (store lookup by hash — probing a non-default
channel with the default key just goes deaf). Source id is spoofable; pick a
real node so the target can route its reply back without the traceroute-reply
crash path. Hop limit adjustable (default 1 = direct only).

## The audio (dual-coded, full -120..0 dBm)

- **Pitch**: 4 octaves, log-spaced (150 Hz @ -120 → 2400 Hz @ 0). Ears resolve
  pitch logarithmically, so every ~10 dB is a distinct ~4-semitone step with
  no dead zones.
- **Rate**: inverse-square gap — `gap_ms ≈ 10^(-dBm/20)` (P = 10^(dBm/10) mW,
  1/√P tracks distance since P ∝ 1/d²). Near-solid tone at contact range,
  2 s clamp when far.
- The pulse envelope advances **per sample** in the tone task — the old
  per-I2S-buffer check quantized the gap to ~16 ms steps ("5 speeds").
- Square-wave blips (sine stays for jingle/beeps); speaker/headphones route
  applies (Settings > System > Controls).

## External radio

A second LR1121/SX1262 module on the pager's nRF24 header (CS44/IRQ9/BUSY43)
can be selected in Meshtastic settings > Radio — for a directional/Yagi
antenna. Reboot to switch.

## Implementation pointers

- `src/df.cpp` — target tracking, directness filter, probe builder
  (`txTraceroute` via `meshSendPacket`).
- UI + chart + audio mapping: `src/screen.cpp` (openDF/openDFView, the 250 ms
  service block), `src/audio.cpp` (tone task, square wave, melody sequencer).
