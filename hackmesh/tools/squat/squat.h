#pragma once
//
// Squat — preemptive dedup poisoning (docs/routing-forgery.md). For every
// heard packet we instantly re-send a frame with the IDENTICAL 16-byte header
// (same from/id/hops — the dedup key) but a garbage payload. Relays record
// (from,id) in PacketHistory BEFORE decryption (FloodingRouter::
// shouldFilterReceived), so when the real packet shows up a moment later —
// relays rebroadcast only after a random back-off, and we transmit on RX,
// so we always win — it's dropped as "dupe" and never propagates.
//
// No key needed for anything: the header is plaintext and the payload never
// has to decode. Dense meshes need the squat to reach every relay in range;
// sparse/single-path topologies die surgically.

#include "tool.h"

namespace hm {

class Squat : public Tool {
 public:
  const char *name() const override { return "squat"; }
  void begin(PacketBus &bus, Api &api) override;
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task
  bool running() const { return active_; }

 private:
  void onFrame(const Frame &f);

  PacketBus *bus_ = nullptr;
  bool active_ = false;
  uint32_t victim_ = 0;   // only squat packets FROM this node (0 = all)
  bool dmsOnly_ = false;  // true = only DMs (leave broadcasts alone)
};

bool squatRunning();

}  // namespace hm
