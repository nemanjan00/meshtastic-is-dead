#pragma once
//
// Impersonate — send ONE spoofed packet as a chosen node id on a chosen
// channel: either a text message (TEXT_MESSAGE_APP) or, with nodeinfo_wipe,
// a NodeInfo from the victim's OWN id carrying a foreign macaddr — the
// forced-renumber identity wipe (fw <= 2.7.4; see docs/impersonate.md).
// Unlike Node Blast (which floods NodeInfo), this crafts a single packet,
// encrypts it with the channel key, and transmits it verbatim. Driven from
// the web tab and the on-screen UI.

#include "tool.h"

namespace hm {

class Impersonate : public Tool {
 public:
  const char *name() const override { return "impersonate"; }
  void begin(PacketBus &bus, Api &api) override;
  void tick() override {}
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task

 private:
  PacketBus *bus_ = nullptr;
  void sendText(uint32_t from, uint32_t to, uint8_t chan, const uint8_t *key, size_t keyLen,
                const char *text);
  void sendNodeInfoWipe(uint32_t from, uint32_t to, uint8_t chan, const uint8_t *key, size_t keyLen);
};

}  // namespace hm
