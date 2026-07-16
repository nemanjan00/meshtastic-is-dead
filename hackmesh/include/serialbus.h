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

#include "frame.h"

namespace hm {

class SerialBus {
 public:
  void begin(PacketBus &bus);
  void poll(); // call from loop(): parse inbound frames -> bus

 private:
  void onFrame(const Frame &f); // bus subscriber: frame outbound

  PacketBus *bus_ = nullptr;
  bool echoGuard_ = false; // don't re-emit a frame we just injected from serial

  // inbound parser state machine
  uint8_t st_ = 0;
  uint8_t dir_ = 0;
  uint8_t cmdType_ = 0;
  uint16_t len_ = 0, got_ = 0;
  uint8_t buf_[256];
};

extern SerialBus serialBus;

}  // namespace hm
