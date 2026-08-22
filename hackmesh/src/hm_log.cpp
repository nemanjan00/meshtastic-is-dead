#include "hm_log.h"

#include <Arduino.h>

#include <cstdarg>
#include <string.h>

#include "frame.h"

namespace hm {

static void vlogf(uint8_t level, const char *fmt, va_list ap) {
  char buf[160];
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  if (n < 0) return;

  Serial.println(buf);  // human-readable console on the serial line

  // And onto the bus as a typed LOG event -> reaches WS, both UIs, SD.
  Frame f;
  f.kind = Frame::LOG;
  f.level = level;
  f.timestampMs = millis();
  f.payload = (const uint8_t *)buf;
  f.len = strlen(buf);
  bus.publish(f);
}

void logf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vlogf(0, fmt, ap);  // LOG_INFO
  va_end(ap);
}

void logfW(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vlogf(1, fmt, ap);  // LOG_WARN
  va_end(ap);
}

}  // namespace hm
