#pragma once
//
// Minimal e-ink scrolling log (Heltec Wireless Paper V2). NOT a UI — its job is
// a visible workload on the UI task (core 0) so dual-core is observable on real
// hardware while radio/web run on core 1. Compiled only when HAS_EINK is set.
// GxEPD2, own soft-SPI (not shared with LoRa), partial refresh, batched (slow).

namespace hm {
void einkBegin();
void einkPush(const char *line);
void einkService();  // batched partial refresh
}  // namespace hm
