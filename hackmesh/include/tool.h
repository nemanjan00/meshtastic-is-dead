#pragma once
//
// Tool: hackmesh's ONLY unit of organization.
//
// hackmesh is a Swiss-army multitool for Meshtastic debugging/hacking. Every
// capability — sniffers, packet generators, replayers, jammers, decoders — is a
// Tool. A Tool gets bit-level access to raw Frames off the bus and may inject
// raw Frames back. There is no higher abstraction: no message routing, no node
// identity. If a tool wants structure, it reaches for the packet-crafting
// library; the bus never imposes any.

#include <Arduino.h>
#include <vector>

#include "frame.h"

namespace hm {

class Api;  // fwd: thin Express-style router (api.h)

class Tool {
 public:
  virtual ~Tool() = default;

  // Stable identifier, e.g. "sniffer", "generator". Used in the UI and API.
  virtual const char *name() const = 0;

  // Called once at boot. Subscribe to the bus, register REST routes on `api`,
  // etc. Tools see every Frame with full bit-level access.
  virtual void begin(PacketBus &bus, Api &api) {}

  // Optional cooperative tick from loop().
  virtual void tick() {}
};

// Registry of all tools. Iterated at boot and in the main loop.
class ToolRegistry {
 public:
  void add(Tool *t) { tools_.push_back(t); }
  void beginAll(PacketBus &bus, Api &api) {
    for (auto *t : tools_) t->begin(bus, api);
  }
  void tickAll() {
    for (auto *t : tools_) t->tick();
  }
  const std::vector<Tool *> &all() const { return tools_; }

 private:
  std::vector<Tool *> tools_;
};

extern ToolRegistry tools;

}  // namespace hm
