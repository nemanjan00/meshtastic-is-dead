#include "config.h"

#include "presets.h"

namespace hm {

Config config;

void configFill(hackmesh_Config *out) {
  out->region = config.region;
  out->modem = config.modem;
  out->radio = config.radio;
  out->hop = config.hop;
}

void configApply(const hackmesh_Config &c) {
  config.region = c.region < REGION_COUNT ? c.region : 0;
  config.modem = c.modem < MODEM_COUNT ? c.modem : 0;
  config.radio = c.radio <= 2 ? c.radio : 0;  // 0 built-in, 1 ext LR, 2 ext SX
  config.hop = c.hop <= 7 ? c.hop : 3;        // crafted-packet hop limit
}

}  // namespace hm
