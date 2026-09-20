#pragma once
//
// RTC + battery for the T-Pager (both I2C). PCF8563 sets the ESP32 system clock
// at boot (so logs get real wall-clock timestamps); BQ27220 gives voltage / SoC
// and charging state (current sign). Safe with no chips present (reads fail →
// zeros), so the devkit build still links and runs.

#include <Arduino.h>

namespace hm {

struct Power {
  uint16_t mv = 0;         // battery millivolts
  uint8_t soc = 0;         // state of charge %
  bool charging = false;   // current flowing into the battery
  bool present = false;    // gauge responded
  int16_t currentMa = 0;   // signed: + charging, - consumption
  int16_t tempC = 0;       // gauge temperature, °C
  uint16_t tteMin = 0;     // time-to-empty, minutes (0xFFFF = N/A)
  uint16_t ttfMin = 0;     // time-to-full, minutes (0xFFFF = N/A)
};

// Raw BQ25896 charger status (diagnostic). present=false if the chip doesn't ACK.
struct ChargerStatus {
  bool present;      // BQ25896 answered
  uint8_t vbusStat;  // REG0B[7:5]: 0 none,1 SDP,2 CDP,3 DCP,5 adapter,6 nonstd,7 OTG
  uint8_t chrgStat;  // REG0B[4:3]: 0 idle,1 pre-charge,2 fast-charge,3 done
  bool powerGood;    // REG0B[2]
  uint8_t fault;     // REG0C fault flags
};
ChargerStatus powerChargerStatus();  // UI task (shared I2C)

void powerBegin();     // read RTC (PCF85063) -> settimeofday (UTC); TZ=UTC0
Power powerRead();     // read BQ27220 (UI task only — shared I2C bus)
Power powerLast();     // last cached reading, I2C-free (safe from the web task)

// Time. The device clock is kept in UTC; timezone is a display concern (web).
// powerSetTime() is safe from any task: it sets the system clock immediately
// and QUEUES the battery-backed RTC chip write, which powerServiceRtc() flushes
// on the UI task (I2C is shared with the keyboard/gauge there — no bus race).
void powerSetTime(time_t epochUtc);
void powerServiceRtc();  // call from the UI task; flushes a queued RTC write + services shutdown
bool powerRtcPresent();  // did the PCF85063 answer at boot?

// True power-off. Safe from any task: it only sets a flag; the actual BQ25896
// PMU write (ship mode — opens BATFET, cutting battery power) runs on the UI
// task via powerServiceRtc(), because I2C is shared there and Wire isn't
// thread-safe. (esp_deep_sleep, the old behaviour, left the radio/display/GPS
// rails powered and drained a full battery overnight.)
void powerRequestShutdown();

int32_t powerTzMin();          // display timezone offset (minutes), persisted (NVS)
void powerSetTzMin(int32_t m);

// GPS power rail (XL9555 expander pin). enable it at boot so the GPS runs at all.
void powerGpsEnable(bool on);
bool powerGpsEnabled();
void powerAmpEnable(bool on);  // ES8311 audio amplifier rail (XL9555 bit1)
void powerSdEnable(bool on);   // microSD power rail (XL9555 pin 12) — call before SD.begin()

void powerHaptic();  // pulse the DRV2605 motor (UI-task only — shared I2C)

// Reset the BQ27220 fuel-gauge cal (Control RESET) when SoC is stuck below 100%
// on a full pack. UI-task only (shared I2C). No-op on boards without the gauge.
void powerGaugeReset();

}  // namespace hm
