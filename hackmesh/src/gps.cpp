#include "gps.h"
#include "power.h"  // outside namespace hm — power.h already declares namespace hm
#include <Preferences.h>  // MUST be at file scope: inside namespace hm it'd become hm::Preferences

namespace hm {

#ifndef HAS_GPS
// Boards without GPS (Heltec Paper, devkit): no-op. Crucially avoids grabbing
// the default GPS UART pins, which collide with other peripherals elsewhere
// (e.g. pin 4 = e-ink CS on the Heltec). lat/lon stay 0 → geotag simply absent.
void gpsBegin() {}
void gpsLoop() {}
GpsFix gpsFix() { return GpsFix{}; }
uint32_t gpsLastRxMs() { return 0; }
void gpsSetEnabled(bool) {}
bool gpsEnabled() { return false; }
#else

#include <Arduino.h>
#include <string.h>
#include <time.h>

#include "board.h"  // GPS_RX_PIN / GPS_TX_PIN / GPS_BAUDRATE (per-board section)

static HardwareSerial gpsSerial(1);
static GpsFix fix;
// Software GPS on/off, persisted in the SAME NVS key the power-rail choice uses
// ("hm-pwr"/"gps"), so the gated (T-Pager) and rail-shared (T-Deck) paths agree.
static bool s_gpsOn = true;
bool gpsEnabled() { return s_gpsOn; }

// Auto-baud: the T-Deck Plus ships with EITHER a u-blox or an L76K GPS (buyer's
// choice), and the T-Pager's u-blox is pre-set to 38400 — so no single baud is
// right for every board/unit. Start at the board default, and if we haven't
// recognized an NMEA sentence within a few seconds, rotate through the candidates
// until one locks. Once locked we never switch again. (Declared before the
// on/off + wake helpers below, which reference these.)
static const uint32_t GPS_BAUDS[] = {GPS_BAUDRATE, 9600, 38400, 115200};
static const int GPS_BAUD_N = sizeof(GPS_BAUDS) / sizeof(GPS_BAUDS[0]);
static int s_baudIdx = 0;
static uint32_t s_baudSince = 0;
static bool s_nmeaLocked = false;

// The T-Deck can't cut GPS power (shared BOARD_POWERON rail), so to actually save
// the receiver's ~20-30mA we tell the MODULE to sleep. We don't know which variant
// is fitted (u-blox or L76K), so send both commands — each ignores the other's.
static void gpsSleep() {
  gpsSerial.print("$PMTK161,0*28\r\n");  // MTK/L76K: standby (wakes on any UART byte)
  // u-blox UBX-RXM-PMREQ: backup, duration 0 = until woken on UART.
  static const uint8_t ubxPmreq[] = {0xB5, 0x62, 0x02, 0x41, 0x08, 0x00, 0x00, 0x00,
                                     0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x4D, 0x3B};
  gpsSerial.write(ubxPmreq, sizeof(ubxPmreq));
  gpsSerial.flush();
}
static void gpsWake() {
  gpsSerial.write((uint8_t)0xFF);  // any byte wakes L76K standby / u-blox from PMREQ backup
  gpsSerial.flush();
}

void gpsSetEnabled(bool on) {
  s_gpsOn = on;
  { Preferences p; if (p.begin("hm-pwr", false)) { p.putBool("gps", on); p.end(); } }
  if (!on) {
    fix = GpsFix{};   // drop the last fix: no stale geotag / position display
    gpsSleep();       // real power-save: the module stops the receiver
  } else {
    gpsWake();
    s_nmeaLocked = false;  // re-lock the baud after a cold wake
    s_baudSince = millis();
  }
}
static char line[100];
static uint8_t pos = 0;
static uint32_t s_lastRx = 0;  // millis of the last byte off the UART (link liveness)

// NMEA ddmm.mmmm + hemisphere -> decimal degrees.
static float nmeaCoord(const char *v, const char *hemi) {
  if (!*v) return 0.0f;
  float raw = atof(v);
  int deg = (int)(raw / 100);
  float min = raw - deg * 100;
  float d = deg + min / 60.0f;
  if (hemi[0] == 'S' || hemi[0] == 'W') d = -d;
  return d;
}

static bool timeSynced = false;  // GPS has set the clock at least once

// Split an NMEA sentence in place; f[i] = the i-th comma-separated field AFTER
// the sentence id (f[0] = first field). Returns the field count.
static int nmeaSplit(char *s, char **f, int max) {
  int n = 0;
  for (char *p = s; *p && n < max; p++) {
    if (*p == ',') { *p = 0; f[n++] = p + 1; }
  }
  return n;
}

// $GxGGA: f0=time f1=lat f2=N/S f3=lon f4=E/W f5=quality f6=sats.
static void parseGGA(char *s) {
  char *f[16] = {nullptr};
  if (nmeaSplit(s, f, 16) < 7) return;
  int quality = f[5] ? atoi(f[5]) : 0;
  fix.sats = f[6] ? (uint8_t)atoi(f[6]) : 0;
  if (quality > 0 && f[1] && f[1][0] && f[3] && f[3][0]) {
    fix.lat = nmeaCoord(f[1], f[2]);
    fix.lon = nmeaCoord(f[3], f[4]);
    fix.valid = true;
  } else {
    fix.valid = false;
  }
}

// $GxRMC: f0=time(hhmmss) f1=status(A/V) ... f8=date(ddmmyy). RTC is UTC.
static void parseRMC(char *s) {
  char *f[16] = {nullptr};
  if (nmeaSplit(s, f, 16) < 9) return;
  const char *tm = f[0], *st = f[1], *date = f[8];
  if (!st || st[0] != 'A' || !tm || strlen(tm) < 6 || !date || strlen(date) < 6) {
    fix.timeValid = false;
    return;
  }
  struct tm t = {};
  t.tm_hour = (tm[0] - '0') * 10 + (tm[1] - '0');
  t.tm_min = (tm[2] - '0') * 10 + (tm[3] - '0');
  t.tm_sec = (tm[4] - '0') * 10 + (tm[5] - '0');
  t.tm_mday = (date[0] - '0') * 10 + (date[1] - '0');
  t.tm_mon = (date[2] - '0') * 10 + (date[3] - '0') - 1;
  t.tm_year = (date[4] - '0') * 10 + (date[5] - '0') + 100;  // 20xx
  time_t epoch = mktime(&t);  // TZ=UTC0 (powerBegin) -> mktime == timegm
  fix.timeValid = epoch > 0;
  if (fix.timeValid && !timeSynced) {  // set the clock once from GPS
    powerSetTime(epoch);
    timeSynced = true;
  }
}

void gpsBegin() {
  { Preferences p; if (p.begin("hm-pwr", true)) { s_gpsOn = p.getBool("gps", true); p.end(); } }
  s_baudIdx = 0;
  s_baudSince = millis();
  s_nmeaLocked = false;
  gpsSerial.begin(GPS_BAUDS[0], SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  if (!s_gpsOn) { delay(100); gpsSleep(); }  // persisted off -> sleep the module now, don't draw power
}

void gpsLoop() {
  if (!s_gpsOn) { while (gpsSerial.available()) gpsSerial.read(); return; }  // disabled: drain + ignore
  // Not locked yet and quiet for a while -> try the next candidate baud.
  if (!s_nmeaLocked && millis() - s_baudSince > 3000) {
    s_baudIdx = (s_baudIdx + 1) % GPS_BAUD_N;
    gpsSerial.updateBaudRate(GPS_BAUDS[s_baudIdx]);
    s_baudSince = millis();
    pos = 0;
  }
  while (gpsSerial.available()) {
    char c = gpsSerial.read();
    s_lastRx = millis();  // bytes flowing => we ARE talking to the module

    if (c == '\n' || pos >= sizeof(line) - 1) {
      line[pos] = 0;
      if (!strncmp(line, "$GPGGA", 6) || !strncmp(line, "$GNGGA", 6)) { parseGGA(line); s_nmeaLocked = true; }
      else if (!strncmp(line, "$GPRMC", 6) || !strncmp(line, "$GNRMC", 6)) { parseRMC(line); s_nmeaLocked = true; }
      pos = 0;
    } else if (c != '\r') {
      line[pos++] = c;
    }
  }
}

GpsFix gpsFix() { return fix; }
uint32_t gpsLastRxMs() { return s_lastRx; }

#endif  // HAS_GPS

}  // namespace hm
