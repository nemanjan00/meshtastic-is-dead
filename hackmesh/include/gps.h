#pragma once
//
// GPS (u-blox MIA-M10Q, UART). Minimal NMEA parse for a lat/lon fix used to
// geotag captured frames (wardriving). Safe with no module (no fix → valid
// stays false, lat/lon 0).

#include <Arduino.h>

namespace hm {

struct GpsFix {
  bool valid = false;
  float lat = 0.0f;
  float lon = 0.0f;
  uint8_t sats = 0;        // satellites in use (from GGA)
  bool timeValid = false;  // a valid UTC date+time was seen (from RMC)
};

void gpsBegin();
void gpsLoop();      // call from loop(): drain UART, parse
GpsFix gpsFix();
uint32_t gpsLastRxMs();  // millis() of the last byte from the module (0 = never) — "are we talking to it?"
// Software GPS on/off (persisted). Boards with a power gate (T-Pager XL9555)
// also cut the rail; boards that share the rail (T-Deck) can still stop parsing
// + geotagging via this. Off drops the last fix so nothing geotags stale data.
void gpsSetEnabled(bool on);
bool gpsEnabled();

}  // namespace hm
