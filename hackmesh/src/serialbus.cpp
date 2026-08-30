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

void SerialBus::begin(PacketBus &bus) {
  if (!s_txMux) s_txMux = xSemaphoreCreateMutex();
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
  if (len) Serial.write(buf, len);
}

void SerialBus::sendScreen(uint16_t w, uint16_t h, const uint8_t *rle, uint16_t len) {
  uint16_t total = 4 + len;  // [w:2][h:2][rle]
  uint8_t hdr[5] = {MAGIC0, MAGIC1, 5, (uint8_t)(total & 0xff), (uint8_t)((total >> 8) & 0xff)};
  uint8_t dims[4] = {(uint8_t)(w & 0xff), (uint8_t)(w >> 8), (uint8_t)(h & 0xff), (uint8_t)(h >> 8)};
  TxLock lk;
  Serial.write(hdr, sizeof(hdr));
  Serial.write(dims, sizeof(dims));
  if (len) Serial.write(rle, len);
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
