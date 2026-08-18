#pragma once
//
// Two independent radio settings, like Meshtastic:
//   * region     — the frequency band (EU_868, US, …). Sets start/end.
//   * modulation  — the modem preset (LongFast, …). Sets bw/sf/cr.
// The operating frequency is DERIVED from region + modulation (+ channel slot),
// never stored directly.

#include <Arduino.h>

namespace hm {

// --- modulation (modem preset): bandwidth / spreading factor / coding rate ---
struct Modem {
  const char *name;
  float bwKHz;
  uint8_t sf;
  uint8_t cr;  // coding-rate denominator (5..8 => 4/5..4/8)
};
static const Modem MODEMS[] = {
    {"LongFast", 250.0f, 11, 5},
    {"LongSlow", 125.0f, 12, 8},
    {"MediumSlow", 250.0f, 10, 5},
    {"MediumFast", 250.0f, 9, 5},
    {"ShortSlow", 250.0f, 8, 5},
    {"ShortFast", 250.0f, 7, 5},
    {"ShortTurbo", 500.0f, 7, 5},
};
static const uint8_t MODEM_COUNT = sizeof(MODEMS) / sizeof(MODEMS[0]);

// --- region: frequency band ---
struct Region {
  const char *name;
  float startMHz;
  float endMHz;
};
static const Region REGIONS[] = {
    {"EU_868", 869.4f, 869.65f},
    {"EU_433", 433.0f, 434.0f},
    {"US", 902.0f, 928.0f},
    {"ANZ", 915.0f, 928.0f},
    {"CN", 470.0f, 510.0f},
    {"JP", 920.5f, 923.5f},
    {"IN", 865.0f, 867.0f},
};
static const uint8_t REGION_COUNT = sizeof(REGIONS) / sizeof(REGIONS[0]);

// djb2 string hash — byte-identical to Meshtastic's RadioInterface::hash().
static inline uint32_t presetHash(const char *s) {
  uint32_t h = 5381;
  while (*s) h = ((h << 5) + h) + (uint8_t)*s++;  // h * 33 + c
  return h;
}

// Operating frequency for region + modulation, matching how real Meshtastic
// picks the default frequency slot: numSlots = round(bandSpan / bw), then
// slot = hash(presetName) % numSlots, freq = start + bw/2 + slot*bw. (All the
// regions here have spacing=padding=0, so the fuller Meshtastic formula reduces
// to this.) The old code hard-coded slot 0 — correct only for single-slot bands
// like EU_868, wrong by slots*bw on every wide band (US LongFast = slot 19, off
// by ~4.75 MHz), so hackmesh neither heard nor was heard on those regions.
static inline float radioFreqMHz(uint8_t region, uint8_t modem) {
  const Region &r = REGIONS[region < REGION_COUNT ? region : 0];
  const Modem &m = MODEMS[modem < MODEM_COUNT ? modem : 0];
  const float bwMHz = m.bwKHz / 1000.0f;
  uint32_t numSlots = (uint32_t)((r.endMHz - r.startMHz) / bwMHz + 0.5f);  // round
  if (numSlots < 1) numSlots = 1;
  uint32_t slot = presetHash(m.name) % numSlots;
  return r.startMHz + bwMHz / 2.0f + slot * bwMHz;
}

}  // namespace hm
