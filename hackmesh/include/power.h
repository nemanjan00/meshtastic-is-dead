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

void powerBegin();     // read RTC (PCF85063) -> settimeofday (UTC); TZ=UTC0
Power powerRead();     // read BQ27220

// Time. The device clock is kept in UTC; timezone is a display concern (web).
// powerSetTime() is safe from any task: it sets the system clock immediately
// and QUEUES the battery-backed RTC chip write, which powerServiceRtc() flushes
// on the UI task (I2C is shared with the keyboard/gauge there — no bus race).
void powerSetTime(time_t epochUtc);
void powerServiceRtc();  // call from the UI task; writes a queued RTC update
bool powerRtcPresent();  // did the PCF85063 answer at boot?

int32_t powerTzMin();          // display timezone offset (minutes), persisted (NVS)
void powerSetTzMin(int32_t m);

}  // namespace hm
