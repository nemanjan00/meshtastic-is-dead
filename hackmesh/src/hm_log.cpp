#include "hm_log.h"

#include <Arduino.h>

#include <cstdarg>
#include <string.h>

#include "frame.h"

namespace hm {

void logf(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return;

  Serial.println(buf);  // human-readable console on the serial line

  // And onto the bus as a typed LOG event -> reaches WS, both UIs, SD.
  Frame f;
  f.kind = Frame::LOG;
  f.level = 0;  // LOG_INFO
  f.timestampMs = millis();
  f.payload = (const uint8_t *)buf;
  f.len = strlen(buf);
  bus.publish(f);
}

}  // namespace hm
