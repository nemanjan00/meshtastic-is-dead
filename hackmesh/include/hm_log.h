#pragma once
//
// Logging: printf-style to Serial, mirrored to WS clients as {"t":"log",...}
// JSON events. Call from task context (loop), not from an ISR.

namespace hm {
void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logfW(const char *fmt, ...) __attribute__((format(printf, 1, 2)));  // LOG_WARN
}
