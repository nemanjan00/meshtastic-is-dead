#include "serialbus.h"

#include <Arduino.h>

#include "control.h"

namespace hm {

SerialBus serialBus;

// Frame magic. 0xCE 0xCA — for Travis Goodspeed, who likes this one (best
// enjoyed with rakija, Ceca and Goga Sekulić). See you at BalCCon.
static const uint8_t MAGIC0 = 0xCE;
static const uint8_t MAGIC1 = 0xCA;

static SemaphoreHandle_t s_txMux = nullptr;
SemaphoreHandle_t serialTxMux() { return s_txMux; }
// RAII-ish helper: serialize a serial write against all other writers.
struct TxLock {
  bool held;
  TxLock() : held(s_txMux && xSemaphoreTake(s_txMux, portMAX_DELAY) == pdTRUE) {}
  ~TxLock() { if (held) xSemaphoreGive(s_txMux); }
};

// Write a (possibly large) buffer to the USB-CDC in host-digestible chunks.
// A single 80 KB Serial.write (the NodeDb dump on HELLO) blasts the CDC bulk-IN
// faster than the host drains -> overruns the browser's serial read buffer /
// babbles the endpoint, which Web Serial reports as "device has been lost" even
// though the ESP never leaves the bus (nothing in dmesg). Pace it to the FS bulk
// max-packet (64 B): only wait when the TX ring is actually full, and bail after
// a deadline so a stalled host drops bytes instead of wedging the loop task
// (a partial frame just makes the host framer resync on the next 0xCECA magic).
static void writeChunked(const uint8_t *p, size_t n) {
  const size_t CHUNK = 64;
  const uint32_t deadline = millis() + 1000;
  for (size_t off = 0; off < n;) {
    size_t want = n - off < CHUNK ? n - off : CHUNK;
    while (Serial.availableForWrite() < (int)want) {
      if ((int32_t)(millis() - deadline) >= 0) return;  // host stalled: drop the rest
      delay(1);                                          // yield: let the USB task flush the ring
    }
    Serial.write(p + off, want);
    off += want;
  }
}

void SerialBus::begin(PacketBus &bus) {
  if (!s_txMux) s_txMux = xSemaphoreCreateMutex();
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(20);  // HWCDC only (native USB): don't let a write block the loop task.
                              // On UART-Serial boards (heltec-paper, CDC_ON_BOOT=0) this doesn't exist.
#endif
  bus_ = &bus;
  bus.subscribe([this](const Frame &f) { onFrame(f); });
}

// Frame a typed Envelope out for the serial dashboard: 0xCE 0xCA | 4 | len | bytes.
// dir 4 is distinct from RF (1/2) and command (3), so host framers pick their own
// channel and ignore the rest. Called on the loop task only (see header).
void SerialBus::sendEnvelope(const uint8_t *buf, uint16_t len) {
  uint8_t hdr[5] = {MAGIC0, MAGIC1, 4, (uint8_t)(len & 0xff), (uint8_t)((len >> 8) & 0xff)};
  TxLock lk;
  Serial.write(hdr, sizeof(hdr));
  if (len) writeChunked(buf, len);  // envelopes (esp. NodeDb) can be tens of KB — pace it
}

void SerialBus::sendScreen(uint16_t w, uint16_t h, const uint8_t *rle, uint16_t len) {
  uint16_t total = 4 + len;  // [w:2][h:2][rle]
  uint8_t hdr[5] = {MAGIC0, MAGIC1, 5, (uint8_t)(total & 0xff), (uint8_t)((total >> 8) & 0xff)};
  uint8_t dims[4] = {(uint8_t)(w & 0xff), (uint8_t)(w >> 8), (uint8_t)(h & 0xff), (uint8_t)(h >> 8)};
  TxLock lk;
  Serial.write(hdr, sizeof(hdr));
  Serial.write(dims, sizeof(dims));
  if (len) writeChunked(rle, len);  // RLE screen frames are large — pace them too
}

void SerialBus::onFrame(const Frame &f) {
  if (echoGuard_) return; // don't echo a frame we just injected from serial
  uint8_t hdr[5] = {
      MAGIC0, MAGIC1, (uint8_t)f.dir,
      (uint8_t)(f.len & 0xff), (uint8_t)((f.len >> 8) & 0xff),
  };
  TxLock lk;
  Serial.write(hdr, sizeof(hdr));
  if (f.len) Serial.write(f.payload, f.len);
}

void SerialBus::poll() {
  while (Serial.available()) {
    uint8_t b = Serial.read();
    switch (st_) {
      case 0: st_ = (b == MAGIC0) ? 1 : 0; break;
      case 1: st_ = (b == MAGIC1) ? 2 : (b == MAGIC0 ? 1 : 0); break;
      case 2:
        dir_ = b;
        st_ = (dir_ == 3) ? 6 : 3;  // 3 = command frame (extra cmdType byte)
        break;
      case 6: cmdType_ = b; st_ = 3; break;  // command type
      case 3: len_ = b; st_ = 4; break;
      case 4:
        len_ |= (uint16_t)b << 8;
        got_ = 0;
        // len 0 is valid for a command (e.g. reboot); RF frames need a payload.
        st_ = (len_ <= sizeof(buf_) && (dir_ == 3 || len_)) ? 5 : 0;
        if (st_ == 5 && len_ == 0) {  // zero-length command completes now
          controlPostBody((CmdType)cmdType_, nullptr, 0);
          st_ = 0;
        }
        break;
      case 5:
        buf_[got_++] = b;
        if (got_ >= len_) {
          if (dir_ == 3) {
            controlPostBody((CmdType)cmdType_, buf_, len_);  // -> control queue
          } else {
            Frame f;
            f.dir = (dir_ == 2) ? Frame::TX : Frame::RX;
            f.timestampMs = millis();
            f.payload = buf_;
            f.len = len_;
            echoGuard_ = true;
            bus_->publish(f);
            echoGuard_ = false;
          }
          st_ = 0;
        }
        break;
    }
  }
}

}  // namespace hm
