#pragma once
//
// The event bus and its item, Frame.
//
// The bus carries typed events so a single fabric reaches every consumer (both
// UIs, serial, SD). `kind` is a transport tag, NOT a semantic layer: RF payloads
// stay fully opaque — no message routing, no node identity. Consumers filter by
// kind (RF for the analyzer/SD, LOG for the log views, etc.).
//
// publish() is mutex-guarded because logs (and injected frames) come from
// multiple tasks. Handlers run inside the lock — keep them quick and
// non-blocking (copy into a ring / hand to the async server; never block).

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <functional>
#include <vector>

namespace hm {

enum Control : uint8_t { CTRL_NONE = 0, CTRL_END = 1 };

struct Frame {
  enum Dir : uint8_t { RX = 1, TX = 2 };
  enum Kind : uint8_t { RF = 0, LOG = 1, CONFIG = 2, CONTROL = 3 };

  Kind kind = RF;
  Dir dir = RX;
  uint32_t timestampMs = 0;
  uint32_t epoch = 0;       // RF: wall-clock capture time (UTC seconds, RTC); 0 = no clock
  int16_t rssi = 0;         // RF: dBm
  float snr = 0.0f;         // RF: dB
  uint32_t frequency = 0;   // RF: Hz
  uint8_t preset = 0;       // RF: modem index
  bool txLowPower = false;  // RF TX: key the PA at reduced power (proximity beacon)
  uint8_t level = 0;        // LOG: LogLevel; CONTROL: Control code
  float lat = 0.0f;         // RF: receiver location at capture (wardriving)
  float lon = 0.0f;
  const uint8_t *payload = nullptr;  // RF: bytes; LOG: text; else unused
  size_t len = 0;
};

class PacketBus {
 public:
  using Handler = std::function<void(const Frame &)>;

  void begin() { lock_ = xSemaphoreCreateRecursiveMutex(); }
  void subscribe(Handler h) { handlers_.push_back(std::move(h)); }

  void publish(const Frame &f) {
    if (lock_) xSemaphoreTakeRecursive(lock_, portMAX_DELAY);
    for (auto &h : handlers_) h(f);
    if (lock_) xSemaphoreGiveRecursive(lock_);
  }

 private:
  std::vector<Handler> handlers_;
  SemaphoreHandle_t lock_ = nullptr;  // recursive: a handler may re-publish
};

extern PacketBus bus;

}  // namespace hm
