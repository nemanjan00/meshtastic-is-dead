#pragma once
//
// Node Blast — hackmesh's first tool. Crafts Meshtastic NodeInfo (User) frames
// with an arbitrary long_name and blasts them onto the bus (radio transmits
// them verbatim). The "rickroll lyrics as NodeInfo" demo. Non-blocking: paced
// from tick(). Controlled over the REST API it registers in begin().

#include "tool.h"

namespace hm {

class NodeBlast : public Tool {
 public:
  const char *name() const override { return "node-blast"; }
  void begin(PacketBus &bus, Api &api) override;
  void tick() override;
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task
  bool running() const { return active_; }

 private:
  static const int MAX_NAMES = 64;

  void blastOne(const char *longName, uint32_t from);

  PacketBus *bus_ = nullptr;
  bool active_ = false;
  uint32_t baseFrom_ = 0;  // pinned base spoofed id (baseFrom_ + index per name)
  bool randomFrom_ = true; // no pinned 'from' -> fresh random node id per frame
  uint32_t last_ = 0;      // millis of last blast
  int count_ = 0;          // remaining frames (0 = continuous)
  int interval_ = 500;     // ms between frames
  int nameCount_ = 0;
  int nameIdx_ = 0;
  char names_[MAX_NAMES][41] = {{0}};
  char shortName_[8] = "HAX";
  uint8_t key_[32] = {0};   // channel PSK (raw)
  size_t keyLen_ = 0;
  uint8_t channel_ = 0x08;  // channel hash byte
};

// Is a Node Blast currently active? (UI status indicator; reads the singleton.)
bool nodeBlastRunning();

}  // namespace hm
