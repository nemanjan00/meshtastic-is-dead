#pragma once
//
// RoutePoison — forged traceroute responses that rewrite next_hop tables
// (docs/routing-forgery.md). On fw with next-hop routing (2.6+), any node
// that hears a traceroute RESPONSE and finds itself in route[] sets
// node->next_hop for every node after it in the route (and the destination)
// to whatever byte follows it (TraceRouteModule::updateNextHops /
// maybeSetNextHop — no validation of the next hop). Broadcast
// route[] = [victim, US, targets...]: the victim now routes DMs for those
// targets via our byte (interception position — DMs are still encrypted for
// the real recipient, but we see metadata and can drop or relay) or via a
// dead byte (blackhole).
//
// Same shape as the other repeating tools: applyCmd() arms, tick() paces.

#include "tool.h"

namespace hm {

class RoutePoison : public Tool {
 public:
  const char *name() const override { return "routepoison"; }
  void begin(PacketBus &bus, Api &api) override;
  void tick() override;
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task
  bool running() const { return active_; }

 private:
  void fireOne(uint32_t from);

  PacketBus *bus_ = nullptr;
  bool active_ = false;
  uint32_t us_ = 0;       // steer traffic to this node (its low byte)
  uint32_t victim_ = 0;   // poison this node's table (0 = a generic route)
  uint32_t target_ = 0;   // steer traffic FOR this node (0 = blackhole byte)
  uint8_t channel_ = 0x08;
  uint8_t key_[32];
  size_t keyLen_ = 0;
  int count_ = 0;         // 0 = continuous
  int interval_ = 2000;
  uint32_t last_ = 0;
};

bool routePoisonRunning();

}  // namespace hm
