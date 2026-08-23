# Relay — the rogue repeater

A one-toggle Meshtastic repeater: every heard frame with a fresh packet id is
re-transmitted after a short random backoff. Extends or joins meshes; also a
demonstration that nothing authenticates a relay.

## Behavior (stock-parity forwarding)

- **Dedup**: the last 100 packet ids are remembered; a seen id is never
  re-forwarded (loop prevention).
- **hop_limit is decremented** on forward; a packet arriving with
  `hop_limit == 0` is dropped — exactly what a legit relay does, so relayed
  traffic ages out instead of circulating behind the dedup FIFO.
- **Random backoff 50–500 ms** before re-TX (CSMA-ish collision avoidance).
- We deliberately do NOT stamp `relay_node` with our id — the rogue relay
  stays unsigned.

## Operation

Toggle from **Utils > Relay** (shows forwarded count) or the **quick menu**
tile. The on/off choice is persisted in NVS and re-applied at boot — the relay
is a background service, not a page.

## Caveats

- A repeater amplifies everything, including loops other tools create; the
  dedup FIFO is the only loop-breaker (same as upstream's PacketHistory, and
  just as overrun-able — see the Replay DoS in the talk).
- Duty cycle: forwarding doubles our airtime on a busy mesh.

## Implementation pointers

- `src/relay.cpp` — `onFrame` (dedup, hop decrement, backoff queue),
  `relayTick` (drains due frames from the loop task).
- Toggle plumbing: `src/screen.cpp` (quick menu tile + Relay page +
  `relaySave`/`brightnessLoad` NVS).
