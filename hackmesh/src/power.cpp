#include "power.h"

#include <Preferences.h>
#include <Wire.h>
#include <esp_sleep.h>
#include <sys/time.h>
#include <time.h>

#include "board.h"  // I2C_SDA_PIN/I2C_SCL_PIN, KB_POWERON, BOARD_HAS_ADC_BATT/XL9555/PMU/RTC
#include "hm_log.h"

namespace hm {

// T-Pager RTC is a PCF85063 (NOT a PCF8563 — different register map: time
// starts at 0x04, and a low-battery/oscillator-stop flag lives in bit7 of
// seconds). Same I2C address 0x51.
#define PCF85063_ADDR 0x51
#define PCF85063_SECONDS 0x04  // sec,min,hour,day,weekday,month,year (BCD)
#define BQ27220_ADDR 0x55

// XL9555 I2C GPIO expander (PCA9555 map) gates peripheral power rails. GPS_EN is
// port-0 bit 4; hackmesh must drive it or the GPS never powers on.
#define XL9555_ADDR 0x20
#define XL9555_OUT0 0x02  // output port 0 (pins 0..7)
#define XL9555_OUT1 0x03  // output port 1 (pins 8..15)
#define XL9555_CFG0 0x06  // direction port 0
#define XL9555_CFG1 0x07  // direction port 1
#define EXP_DRV_EN 0   // haptic driver power rail
#define EXP_GPS_EN 4
#define EXP_SD_EN 12   // microSD power/enable (XL9555 pin 12, port1 bit4) — HIGH = on
#define DRV2605_ADDR 0x5A
// BQ25896 charger/PMU (separate from the BQ27220 gauge). The factory (LilyGoLib)
// configures it at boot; we previously left it on power-on defaults (4.208V /
// 2048mA). Match the factory: 4.288V target, 704mA constant charge current,
// continuous ADC. Registers per the BQ25896 datasheet.
#define BQ25896_ADDR 0x6B
static bool s_gpsPowered = false;

static bool s_rtcPresent = false;
static volatile bool s_rtcPending = false;
static volatile time_t s_rtcEpoch = 0;
static volatile bool s_shutdownPending = false;
static int32_t s_tzMin = 0;

int32_t powerTzMin() { return s_tzMin; }
void powerSetTzMin(int32_t m) {
  s_tzMin = m;
  Preferences p;
  if (p.begin("hm-tz", false)) { p.putInt("tz", m); p.end(); }
}

#if defined(BOARD_HAS_RTC)
static uint8_t bcd2dec(uint8_t b) { return (b >> 4) * 10 + (b & 0x0f); }  // RTC-read only
#endif
static uint8_t dec2bcd(uint8_t d) { return ((d / 10) << 4) | (d % 10); }

// i2cReadN is only called from chip probes (XL9555 / PMU / RTC); bqWord and
// powerInitCharger only from BQxxxx paths. Guard their DEFINITIONS so boards
// without those chips (T-Deck, Heltec) don't get unused-function warnings.
#if defined(BOARD_HAS_XL9555) || defined(BOARD_HAS_PMU) || defined(BOARD_HAS_RTC)
static bool i2cReadN(uint8_t addr, uint8_t reg, uint8_t *out, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)addr, (int)n) != n) return false;
  for (uint8_t i = 0; i < n; i++) out[i] = Wire.read();
  return true;
}
#endif

#if defined(BOARD_HAS_PMU)
static uint16_t bqWord(uint8_t reg) {
  uint8_t b[2];
  if (!i2cReadN(BQ27220_ADDR, reg, b, 2)) return 0;
  return (uint16_t)b[0] | ((uint16_t)b[1] << 8);  // LSB first
}
#endif

static void i2cWrite(uint8_t addr, uint8_t reg, const uint8_t *data, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  for (uint8_t i = 0; i < n; i++) Wire.write(data[i]);
  Wire.endTransmission();
}

// Drive one XL9555 output pin (read-modify-write: other rails/pins are left
// exactly as they are — LoRa/keyboard/display run on their power-up defaults).
// No-op on boards without the expander (T-Deck/Heltec) — probing it would just
// NACK-spam the I2C error log.
static void xlSetPin(uint8_t pin, bool on) {
#if defined(BOARD_HAS_XL9555)
  const uint8_t cfgReg = pin < 8 ? XL9555_CFG0 : XL9555_CFG1;  // port0 (0..7) / port1 (8..15)
  const uint8_t outReg = pin < 8 ? XL9555_OUT0 : XL9555_OUT1;
  const uint8_t bit = pin & 7;
  uint8_t cfg, out;
  if (!i2cReadN(XL9555_ADDR, cfgReg, &cfg, 1)) return;  // no expander -> skip
  cfg &= ~(1 << bit);  // as output
  i2cWrite(XL9555_ADDR, cfgReg, &cfg, 1);
  if (!i2cReadN(XL9555_ADDR, outReg, &out, 1)) return;
  if (on) out |= (1 << bit);
  else out &= ~(1 << bit);
  i2cWrite(XL9555_ADDR, outReg, &out, 1);
#else
  (void)pin; (void)on;
#endif
}
// Power the microSD slot via the XL9555 (pin 12). Must run before SD.begin(),
// or the card is unpowered and SD.begin fails (the "no SD" bug). I2C, so call it
// at boot (setup, single-task) — not from the web task.
void powerSdEnable(bool on) { xlSetPin(EXP_SD_EN, on); }
void powerGpsEnable(bool on) {
  xlSetPin(EXP_GPS_EN, on);
  s_gpsPowered = on;
  Preferences p;  // persist so the choice survives reboots
  if (p.begin("hm-pwr", false)) { p.putBool("gps", on); p.end(); }
}
bool powerGpsEnabled() { return s_gpsPowered; }
void powerAmpEnable(bool on) { xlSetPin(1, on); }  // XL9555 bit1 = ES8311 speaker/HP amp

// Fire a short haptic buzz via the DRV2605 (waveform sequencer, effect 14).
// T-Pager only — its driver is powered by the XL9555 haptic rail.
void powerHaptic() {
#if defined(BOARD_HAS_XL9555)
  uint8_t v;
  v = 0x00; i2cWrite(DRV2605_ADDR, 0x01, &v, 1);  // MODE: internal trigger (out of standby)
  v = 0x01; i2cWrite(DRV2605_ADDR, 0x03, &v, 1);  // LIBRARY 1 (ERM A)
  v = 14;   i2cWrite(DRV2605_ADDR, 0x04, &v, 1);  // WAVESEQ1 = effect 14 (strong buzz)
  v = 0x00; i2cWrite(DRV2605_ADDR, 0x05, &v, 1);  // WAVESEQ2 = end
  v = 0x01; i2cWrite(DRV2605_ADDR, 0x0C, &v, 1);  // GO
#endif
}

// Reset the BQ27220 fuel-gauge calibration. UI-task only (shared I2C, same as
// powerRead). The gauge learns Full-Charge-Capacity over cycles; if that value
// gets stuck wrong the reported SoC saturates below 100% (e.g. a full pack reads
// 36%). Control() lives at reg 0x00 and takes a 16-bit subcommand, LSB first;
// 0x0041 = RESET, a full POR that re-seeds SoC from the open-circuit voltage and
// drops the bad learned cal. It re-learns true capacity over the next full
// charge -> discharge cycle. No-op on boards without the gauge.
void powerGaugeReset() {
#if defined(BOARD_HAS_PMU)
  const uint8_t reset[2] = {0x41, 0x00};  // Control() RESET subcommand (0x0041)
  i2cWrite(BQ27220_ADDR, 0x00, reset, 2);
#endif
}

// Configure the BQ25896 charger to the factory profile. Read-modify-write so we
// only touch the fields we mean to and keep the chip's other/safety bits.
// Compiled only where the chip exists (BOARD_HAS_PMU) — probing an absent chip
// spams the I2C NACK error log.
#if defined(BOARD_HAS_PMU)
static void powerInitCharger() {
  uint8_t v;
  if (!i2cReadN(BQ25896_ADDR, 0x0B, &v, 1)) return;  // REG0B status = probe; absent -> skip
  if (i2cReadN(BQ25896_ADDR, 0x04, &v, 1)) {  // REG04 ICHG, 64mA/bit in [6:0]
    v = (v & 0x80) | 11;                       // 11*64 = 704 mA (keep EN_PUMPX bit7)
    i2cWrite(BQ25896_ADDR, 0x04, &v, 1);
  }
  if (i2cReadN(BQ25896_ADDR, 0x06, &v, 1)) {  // REG06 VREG [7:2], 16mV/bit, offset 3.840V
    v = (v & 0x03) | (28 << 2);                // (4288-3840)/16 = 28 -> 4.288 V (keep low bits)
    i2cWrite(BQ25896_ADDR, 0x06, &v, 1);
  }
  if (i2cReadN(BQ25896_ADDR, 0x02, &v, 1)) {  // REG02 CONV_RATE bit6 = continuous ADC
    v |= 0x40;
    i2cWrite(BQ25896_ADDR, 0x02, &v, 1);
  }
  if (i2cReadN(BQ25896_ADDR, 0x03, &v, 1)) {  // REG03 bit4 CHG_CONFIG = 1 -> enable charging
    v |= 0x10;
    i2cWrite(BQ25896_ADDR, 0x03, &v, 1);
  }
  if (i2cReadN(BQ25896_ADDR, 0x07, &v, 1)) {  // REG07 [5:4] WATCHDOG = 00 -> disable, so the
    v &= ~0x30;                                // config (and BATFET) can't silently revert to POR
    i2cWrite(BQ25896_ADDR, 0x07, &v, 1);
  }
  // CRITICAL: clear BATFET_DIS (REG09 bit5). Ship-mode/shutdown sets it to open
  // the battery FET; if it's still set at boot the board runs ONLY on USB and
  // dies the instant USB is unplugged. We're booting -> the battery MUST feed SYS.
  if (i2cReadN(BQ25896_ADDR, 0x09, &v, 1)) {
    v &= ~0x20;
    i2cWrite(BQ25896_ADDR, 0x09, &v, 1);
  }
  logf("power: BQ25896 charger set (4.288V/704mA, ADC on, charge+BATFET on, WD off)");
}
#endif  // BOARD_HAS_PMU

void powerBegin() {
#ifdef KB_POWERON
  // Boards with a peripheral power gate (T-Deck: GPIO10 — keyboard, GPS,
  // trackball, radio, display) need it HIGH first, before any I2C.
  pinMode(KB_POWERON, OUTPUT);
  digitalWrite(KB_POWERON, HIGH);
#endif
#if defined(I2C_SDA_PIN)
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);  // board.h pins (idempotent if begun already)
#else
  Wire.begin();  // board has no I2C peripherals pinned out — core defaults
#endif
#if defined(BOARD_HAS_PMU)
  powerInitCharger();  // BQ25896 — probing a chip the board lacks = NACK spam
#endif
  setenv("TZ", "UTC0", 1);  // device clock is UTC; timezone is a display concern
  tzset();
  Preferences pr;
  if (pr.begin("hm-tz", true)) { s_tzMin = pr.getInt("tz", 0); pr.end(); }
#if defined(BOARD_HAS_RTC)
  uint8_t r[7];
  if (i2cReadN(PCF85063_ADDR, PCF85063_SECONDS, r, 7)) {
    s_rtcPresent = true;
    if (!(r[0] & 0x80)) {  // OS bit clear => oscillator ran, time is valid
      struct tm t = {};
      t.tm_sec = bcd2dec(r[0] & 0x7f);
      t.tm_min = bcd2dec(r[1] & 0x7f);
      t.tm_hour = bcd2dec(r[2] & 0x3f);
      t.tm_mday = bcd2dec(r[3] & 0x3f);
      t.tm_mon = bcd2dec(r[5] & 0x1f) - 1;
      t.tm_year = bcd2dec(r[6]) + 100;  // years since 1900; RTC holds 20xx
      time_t epoch = mktime(&t);        // TZ=UTC0 (set above) -> mktime == timegm
      if (epoch > 0) {
        struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
        settimeofday(&tv, nullptr);
      }
    }
  }
#endif  // BOARD_HAS_RTC
  bool gpsOn = true;  // restore the persisted GPS-rail choice (default on)
  { Preferences p; if (p.begin("hm-pwr", true)) { gpsOn = p.getBool("gps", true); p.end(); } }
  powerGpsEnable(gpsOn);       // power the GPS rail (XL9555) per saved preference
  xlSetPin(EXP_DRV_EN, true);  // power the haptic driver rail
}

// Write the battery-backed RTC (UTC). UI-task only (I2C shared with kbd/gauge).
static void rtcWrite(time_t epoch) {
  if (!s_rtcPresent) return;
  struct tm t;
  gmtime_r(&epoch, &t);
  uint8_t r[7] = {
      dec2bcd(t.tm_sec),           // clears the OS bit (bit7) as a side effect
      dec2bcd(t.tm_min),  dec2bcd(t.tm_hour), dec2bcd(t.tm_mday),
      dec2bcd(t.tm_wday), dec2bcd(t.tm_mon + 1), dec2bcd((t.tm_year - 100) % 100)};
  i2cWrite(PCF85063_ADDR, PCF85063_SECONDS, r, 7);
}

void powerSetTime(time_t epochUtc) {
  struct timeval tv = {.tv_sec = epochUtc, .tv_usec = 0};
  settimeofday(&tv, nullptr);  // system clock now (safe from any task)
  s_rtcEpoch = epochUtc;       // queue the RTC chip write for the UI task
  s_rtcPending = true;
}

// True power-off (UI-task only — I2C). Drop the peripheral rails, then tell the
// BQ25896 to open BATFET (ship mode) so the battery is disconnected and the board
// powers down. REG09 bit5 = BATFET_DIS (force off), bit3 = BATFET_DLY (0 = now).
// On USB the system stays up on VBUS and on Heltec there's no BQ25896, so fall
// back to deep sleep to at least halt the CPU. Power button re-enables BATFET.
static void doPowerOff() {
  xlSetPin(EXP_GPS_EN, false);   // GPS rail off
  xlSetPin(EXP_DRV_EN, false);   // haptic driver rail off
  powerAmpEnable(false);         // audio amp off
#if defined(BOARD_HAS_PMU)
  uint8_t v;
  if (i2cReadN(BQ25896_ADDR, 0x09, &v, 1)) {
    v = (uint8_t)((v | 0x20) & ~0x08);  // BATFET_DIS=1, BATFET_DLY=0
    i2cWrite(BQ25896_ADDR, 0x09, &v, 1);
  }
#endif
#ifdef KB_POWERON
  // Boards with a peripheral rail gate have no BQ25896 ship-mode — cut the whole
  // rail (powers display, radio, GPS, keyboard, speaker) so deep sleep is a real
  // low-power off, not a lit screen draining the pack.
  digitalWrite(KB_POWERON, LOW);
#endif
  delay(120);               // let the FET open on the battery path
  esp_deep_sleep_start();   // fallback (USB / no PMU): halt the CPU
}

void powerRequestShutdown() { s_shutdownPending = true; }

void powerServiceRtc() {
  if (s_rtcPending) {
    s_rtcPending = false;
    rtcWrite(s_rtcEpoch);
  }
  if (s_shutdownPending) {  // serviced here so the PMU I2C write stays on the UI task
    s_shutdownPending = false;
    doPowerOff();
  }
}

bool powerRtcPresent() { return s_rtcPresent; }

ChargerStatus powerChargerStatus() {
  ChargerStatus s = {};
#if defined(BOARD_HAS_PMU)
  uint8_t r0b, r0c;
  if (i2cReadN(BQ25896_ADDR, 0x0B, &r0b, 1)) {  // REG0B system status
    s.present = true;
    s.vbusStat = (r0b >> 5) & 0x07;
    s.chrgStat = (r0b >> 3) & 0x03;
    s.powerGood = (r0b >> 2) & 0x01;
    if (i2cReadN(BQ25896_ADDR, 0x0C, &r0c, 1)) s.fault = r0c;  // REG0C fault flags
  }
#endif
  return s;
}

static Power s_lastPower;  // last reading, so other tasks can read battery w/o I2C

Power powerRead() {
  Power p;
#if defined(BOARD_HAS_ADC_BATT)
  // No fuel gauge — read the battery via the ADC divider (TDECK_BAT_ADC,
  // ratio 2.11 per the variant). SoC is a rough linear 3.3-4.2V map (no gauge).
  uint32_t raw = analogReadMilliVolts(TDECK_BAT_ADC);
  uint16_t mv = (uint16_t)(raw * 2.11f);
  if (mv > 2500) {
    p.present = true;
    p.mv = mv;
    if (mv >= TDECK_CHG_MV) {  // VBAT above a full cell => on USB/charger
      p.charging = true;       // no charge-status chip; voltage is the only signal
      p.soc = 100;             // real cell % isn't visible while the rail is pushed high
    } else {
      int soc = (int)((mv - 3300) * 100 / (4200 - 3300));
      p.soc = (uint8_t)(soc < 0 ? 0 : soc > 100 ? 100 : soc);
    }
  }
  s_lastPower = p;
  return p;
#elif defined(BOARD_HAS_PMU)
  uint16_t mv = bqWord(0x08);  // Voltage (mV)
  if (mv) {
    p.present = true;
    p.mv = mv;
    p.soc = (uint8_t)bqWord(0x2c);         // StateOfCharge (%)
    p.currentMa = (int16_t)bqWord(0x0c);   // Current (signed mA): + charge, - load
    // Charging state: prefer the BQ25896 charger's own CHRG_STAT (REG0B bits
    // [4:3]: 0 none, 1 pre-charge, 2 fast-charge, 3 done) — authoritative and
    // present the instant USB is plugged. The gauge's current sign alone is
    // flaky (reads ~0/negative even while charging, so the bolt vanished). Fall
    // back to the current sign only if the charger chip doesn't answer.
    uint8_t cst;
    if (i2cReadN(BQ25896_ADDR, 0x0B, &cst, 1)) {
      uint8_t chrg = (cst >> 3) & 0x03;
      p.charging = (chrg == 1 || chrg == 2);
    } else {
      p.charging = p.currentMa > 0;
    }
    uint16_t dk = bqWord(0x06);            // Temperature (0.1 K)
    if (dk) p.tempC = (int16_t)(dk / 10) - 273;
    p.tteMin = bqWord(0x16);               // TimeToEmpty (min, 0xFFFF = N/A)
    p.ttfMin = bqWord(0x18);               // TimeToFull  (min, 0xFFFF = N/A)
  }
  s_lastPower = p;  // cache for powerLast() (called from the web/AsyncTCP task)
  return p;
#else
  // No gauge and no ADC divider (Heltec Paper, devkit): no battery telemetry —
  // and no chips to probe, so don't NACK-spam the log trying.
  return p;
#endif
}

// Last cached reading. I2C-free, so it's safe to call off the UI task (the web
// server task) — powerRead() itself must stay UI-task only (shared I2C bus).
Power powerLast() { return s_lastPower; }

}  // namespace hm
