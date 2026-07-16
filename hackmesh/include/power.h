#pragma once
//
// RTC + battery for the T-Pager (both I2C). PCF8563 sets the ESP32 system clock
// at boot (so logs get real wall-clock timestamps); BQ27220 gives voltage / SoC
// and charging state (current sign). Safe with no chips present (reads fail →
// zeros), so the devkit build still links and runs.

#include <Arduino.h>

namespace hm {

struct Power {
  uint16_t mv = 0;       // battery millivolts
  uint8_t soc = 0;       // state of charge %
  bool charging = false; // current flowing into the battery
  bool present = false;  // gauge responded
};

void powerBegin();     // read PCF8563 -> settimeofday
Power powerRead();     // read BQ27220

}  // namespace hm
