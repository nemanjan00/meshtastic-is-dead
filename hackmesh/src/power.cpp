#include "power.h"

#include <Wire.h>
#include <sys/time.h>
#include <time.h>

namespace hm {

#define PCF8563_ADDR 0x51
#define BQ27220_ADDR 0x55

static uint8_t bcd2dec(uint8_t b) { return (b >> 4) * 10 + (b & 0x0f); }

static bool i2cReadN(uint8_t addr, uint8_t reg, uint8_t *out, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)addr, (int)n) != n) return false;
  for (uint8_t i = 0; i < n; i++) out[i] = Wire.read();
  return true;
}

static uint16_t bqWord(uint8_t reg) {
  uint8_t b[2];
  if (!i2cReadN(BQ27220_ADDR, reg, b, 2)) return 0;
  return (uint16_t)b[0] | ((uint16_t)b[1] << 8);  // LSB first
}

void powerBegin() {
  Wire.begin(3, 2);  // SDA 3, SCL 2 (idempotent if already begun by screen)
  uint8_t r[7];
  if (i2cReadN(PCF8563_ADDR, 0x02, r, 7)) {  // sec,min,hour,day,wday,mon,year
    struct tm t = {};
    t.tm_sec = bcd2dec(r[0] & 0x7f);
    t.tm_min = bcd2dec(r[1] & 0x7f);
    t.tm_hour = bcd2dec(r[2] & 0x3f);
    t.tm_mday = bcd2dec(r[3] & 0x3f);
    t.tm_mon = bcd2dec(r[5] & 0x1f) - 1;
    t.tm_year = bcd2dec(r[6]) + 100;  // years since 1900; PCF8563 is 20xx
    time_t epoch = mktime(&t);
    if (epoch > 0) {
      struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
      settimeofday(&tv, nullptr);
    }
  }
}

Power powerRead() {
  Power p;
  uint16_t mv = bqWord(0x08);  // Voltage (mV)
  if (mv) {
    p.present = true;
    p.mv = mv;
    p.soc = (uint8_t)bqWord(0x2c);         // StateOfCharge (%)
    int16_t cur = (int16_t)bqWord(0x0c);   // Current (signed mA)
    p.charging = cur > 0;                  // positive = into battery
  }
  return p;
}

}  // namespace hm
