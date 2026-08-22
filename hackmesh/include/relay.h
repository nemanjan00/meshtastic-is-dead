#pragma once
//
// Relay app: a rogue Meshtastic repeater. Every RX'd RF frame with a fresh
// packet id (deduped against the last 100 ids) is re-transmitted after a short
// random backoff (CSMA-ish, avoids collisions) with hop_limit decremented —
// packets arriving at hop_limit 0 are dropped, like a legit relay. A background
// service: toggled from Utils > Relay or the quick menu; the on/off choice is
// persisted in NVS and re-applied at boot. Extends/joins meshes; the id FIFO
// stops re-forward loops.

#include "frame.h"

namespace hm {

void relayBegin(PacketBus &bus);  // subscribe the relay handler
void relaySetActive(bool on);
bool relayActive();
uint32_t relayForwarded();        // count forwarded (for the UI)
void relayTick();                 // forward due frames; call from loop()

}  // namespace hm
