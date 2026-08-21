#pragma once
//
// Settings — deliberately tiny: region and modulation (modem preset). No JSON
// on the C side; the wire form is the protobuf hackmesh.Config. Broadcasting on
// change (in main) keeps every client and a future on-screen UI in sync.

#include <Arduino.h>

#include "hackmesh.pb.h"

namespace hm {

struct Config {
  uint8_t region = 0;  // index into REGIONS (0 = EU_868)
  uint8_t modem = 0;   // index into MODEMS  (0 = LongFast)
  uint8_t radio = 0;   // active radio: 0 built-in, 1 ext LR1121, 2 ext SX1262 (reboot to switch)
  uint8_t hop = 3;     // hop limit for crafted packets (blast/impersonate/chat/nodeinfo)
};

extern Config config;

void configFill(hackmesh_Config *out);      // struct -> protobuf
void configApply(const hackmesh_Config &c); // protobuf -> struct (clamped)

}  // namespace hm
