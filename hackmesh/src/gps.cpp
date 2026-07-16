#include "gps.h"

namespace hm {

#ifndef HAS_GPS
// Boards without GPS (Heltec Paper, devkit): no-op. Crucially avoids grabbing
// the default GPS UART pins, which collide with other peripherals elsewhere
// (e.g. pin 4 = e-ink CS on the Heltec). lat/lon stay 0 → geotag simply absent.
void gpsBegin() {}
void gpsLoop() {}
GpsFix gpsFix() { return GpsFix{}; }
#else

#include <Arduino.h>
#include <string.h>

#ifndef GPS_RX_PIN
#define GPS_RX_PIN 4
#endif
#ifndef GPS_TX_PIN
#define GPS_TX_PIN 12
#endif
#ifndef GPS_BAUDRATE
#define GPS_BAUDRATE 38400
#endif

static HardwareSerial gpsSerial(1);
static GpsFix fix;
static char line[100];
static uint8_t pos = 0;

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

// Parse a $GxGGA sentence: fields 2,3 = lat,N/S; 4,5 = lon,E/W; 6 = fix quality.
static void parseGGA(char *s) {
  char *f[15] = {nullptr};
  int n = 0;
  for (char *p = s; *p && n < 15; p++) {
    if (*p == ',') {
      *p = 0;
      f[n++] = p + 1;
    }
  }
  if (n < 6) return;
  int quality = f[5] ? atoi(f[5]) : 0;
  if (quality > 0 && f[0] && f[1] && f[2] && f[3]) {
    fix.lat = nmeaCoord(f[0], f[1]);
    fix.lon = nmeaCoord(f[2], f[3]);
    fix.valid = true;
  } else {
    fix.valid = false;
  }
}

void gpsBegin() {
  gpsSerial.begin(GPS_BAUDRATE, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
}

void gpsLoop() {
  while (gpsSerial.available()) {
    char c = gpsSerial.read();
    if (c == '\n' || pos >= sizeof(line) - 1) {
      line[pos] = 0;
      if (!strncmp(line, "$GPGGA", 6) || !strncmp(line, "$GNGGA", 6)) parseGGA(line);
      pos = 0;
    } else if (c != '\r') {
      line[pos++] = c;
    }
  }
}

GpsFix gpsFix() { return fix; }

#endif  // HAS_GPS

}  // namespace hm
