#pragma once
//
// Direction finding: periodically TX a 1-hop traceroute to a target node to
// elicit a direct reply, and track the RSSI of frames heard FROM that node.
// Sweep a directional antenna / walk around and follow the RSSI (screen + audio
// pitch). 1-hop so only the target's own transmissions count, not relays.

#include "frame.h"

namespace hm {

void dfBegin(PacketBus &bus);                    // subscribe to RF RX (rssi)
void dfSetTarget(uint32_t num, uint8_t channel); // pick a node (+ its channel hash)
void dfSetActive(bool on);
bool dfActive();
void dfTick();          // call from loop(): TX a traceroute every ~5s while active
int dfRssi();           // last RSSI heard from the target (dBm)
uint32_t dfAgeMs();     // ms since last heard (large if never / stale)
uint32_t dfTarget();    // current target node id
uint8_t dfTargetChan(); // channel hash of the current target
uint32_t dfSource();    // spoofed source id last set (0 = default)
void dfSetHop(uint8_t h);
uint8_t dfHop();
void dfSetPeriod(uint32_t ms);  // probe interval in ms (default 1000)
uint32_t dfPeriod();
uint32_t dfMinPeriodMs();       // preset-derived floor (LongFast ~2.3s) — dfTick won't probe faster
void dfSetProbe(bool on);  // active traceroute probes (default OFF; can crash buggy nodes)
bool dfProbe();
void dfSetSource(uint32_t n);  // spoofed source id for probes (pick a real node)

}  // namespace hm
