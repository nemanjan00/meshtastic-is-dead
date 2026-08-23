#pragma once
//
// GhostAck — forge delivery confirmations (docs/routing-forgery.md). Watches
// the RF stream for DMs with the want_ack flag and instantly answers with a
// forged Routing packet from the "recipient": the sender's
// ReliableRouter::sniffReceived takes any decoded packet with a matching
// request_id (and no error) as an ACK and calls stopRetransmission — the
// sender shows delivered ✓ and stops retrying, whether or not the real
// recipient heard anything. NAK mode flips it to a false failure instead.
//
// Sniffing needs no key (the 16-byte header is plaintext: from/to/id/flags).
// The forged ack itself is channel-PSK encrypted, so it works on any channel
// whose key we hold (LongFast = public).
//
// Same tool shape as the others: applyCmd() configures, onFrame() does the work.

#include "tool.h"

namespace hm {

class GhostAck : public Tool {
 public:
  const char *name() const override { return "ghostack"; }
  void begin(PacketBus &bus, Api &api) override;
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task
  bool running() const { return active_; }

 private:
  void onFrame(const Frame &f);
  void forgeAck(uint32_t from, uint32_t to, uint32_t reqId);

  PacketBus *bus_ = nullptr;
  bool active_ = false;
  bool nak_ = false;      // false = ACK (false delivered), true = NAK (false failure)
  uint32_t victim_ = 0;   // only ghost DMs addressed TO this node (0 = all)
  uint8_t channel_ = 0x08;
  uint8_t key_[32];
  size_t keyLen_ = 0;
  // Small recency cache so a flooded want_ack DM is answered once, not per relay.
  static const int SEEN = 8;
  uint32_t seenFrom_[SEEN] = {0}, seenId_[SEEN] = {0};
  int seenNext_ = 0;
};

bool ghostAckRunning();

}  // namespace hm
