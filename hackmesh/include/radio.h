#pragma once
//
// LoRa radio control (RadioLib). Publishes received frames to the bus and
// transmits TX frames from the bus verbatim — a dumb pipe, every bit as given.
// Robust to no chip present (bare devkit): logs and runs radio-less so the AP,
// WebSocket, dashboard and serial bus still work for testing.

#include <cstdint>

namespace hm {

void radioBegin();          // init + start RX; safe to call with no radio wired
void radioLoop();           // call from loop(): drain RX -> bus
void radioApplyConfig();    // re-apply region + modulation from config
bool radioReady();
uint32_t radioLastRxMs();    // millis() of the last RX / TX (top-bar activity dots)
uint32_t radioLastTxMs();
void radioCwTest(uint32_t ms);  // transmit an unmodulated carrier for ms (PA/antenna radiate check)

}  // namespace hm
