#pragma once
//
// The third bus leg: frame the RF bus over UART for host tooling and testing.
// Wire format:
//   RF frame:  0xCE 0xCA | dir(1: 1=RX,2=TX) | len(2, LE) | payload(len)
//   command:   0xCE 0xCA | 3 | cmdType(1) | len(2, LE) | protobuf-body(len)
// The magic lets the host find packet boundaries and resync past interleaved
// log text. (0xCECA — hi, Travis.)
//
// So a host can, over USB serial with no WiFi: inject RF frames (1/2) AND change
// settings (type 3 → CmdType + protobuf body → the control queue). Same control
// plane as web/UI. Every RF bus frame is framed back out.

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "frame.h"

namespace hm {

// Guards every write to the serial line — the framed frames below AND logf's
// console line (hm_log) — so nothing interleaves mid-frame (a big screen frame
// was getting shredded by a concurrent log/frame from another task). null until
// serialBus.begin(); callers no-op on null (pre-boot, nothing else writes yet).
SemaphoreHandle_t serialTxMux();

class SerialBus {
 public:
  void begin(PacketBus &bus);
  void poll(); // call from loop(): parse inbound frames -> bus

  // Serial dashboard stream: after a CMD_HELLO the host wants the SAME typed
  // Envelopes the WebSocket sends. sendEnvelope frames one out (0xCE 0xCA | 4 |
  // len | bytes); streamOn() gates it so we don't waste USB bandwidth encoding
  // for nobody until a serial dashboard says hello. All serial writes happen on
  // the loop task (bus subscriber + control handler), so they never interleave.
  void sendEnvelope(const uint8_t *buf, uint16_t len);
  void enableStream() { streamOn_ = true; }
  bool streamOn() const { return streamOn_; }
  // Screen mirror over serial: 0xCE 0xCA | 5 | len | [w:2LE][h:2LE][rle16 bytes].
  // Sent on demand in reply to CMD_SCREEN_REQ (loop task).
  void sendScreen(uint16_t w, uint16_t h, const uint8_t *rle, uint16_t len);

 private:
  void onFrame(const Frame &f); // bus subscriber: frame outbound

  PacketBus *bus_ = nullptr;
  bool echoGuard_ = false; // don't re-emit a frame we just injected from serial
  bool streamOn_ = false;  // serial Envelope stream armed by CMD_HELLO

  // inbound parser state machine
  uint8_t st_ = 0;
  uint8_t dir_ = 0;
  uint8_t cmdType_ = 0;
  uint16_t len_ = 0, got_ = 0;
  uint8_t buf_[256];
};

extern SerialBus serialBus;

}  // namespace hm
