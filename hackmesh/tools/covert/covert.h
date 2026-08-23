#pragma once
//
// Covert chat — two hackmesh nodes talk OVER a foreign mesh they aren't part
// of (docs/impersonate.md, "covert channel"). Every packet is a PKI-shaped
// DM: from=X / to=Y are identities borrowed from two nodes the foreign mesh
// knows (harvested from plaintext headers), channel hash 0, payload encrypted
// with the pair's own shared key — never the mesh's PSK. KNOWN_ONLY and
// LOCAL_ONLY relays flood anything maybePKI with a known endpoint
// (RoutingModule.cpp:12-20), the real Y drops the undecryptable DM as routine
// key-mismatch noise, and the peer decodes promiscuously.
//
// Wire shape: Data{portnum=PRIVATE_APP(256), payload="CV"+text}. PRIVATE_APP
// makes real nodes drop it quietly; the "CV" magic distinguishes our traffic
// from unrelated junk that happens to share the borrowed pair (AES-CTR has no
// auth, so wrong-key decrypts are garbage — portnum+magic is the validity
// check).
//
// Same shape as Chat: applyCmd() tunes the session, onFrame() decodes RX into
// a ring the on-screen UI renders as a conversation.

#include "tool.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace hm {

class Covert : public Tool {
 public:
  const char *name() const override { return "covert"; }
  void begin(PacketBus &bus, Api &api) override;
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task

  struct Msg {
    uint32_t from;   // sender (borrowed id: X for peer lines, also X for ours)
    bool mine;       // true = we sent it
    char text[200];
  };
  uint32_t seq() const { return seq_; }
  int count();
  bool at(int i, Msg *out);
  bool configured() const { return listening_; }

 private:
  static const int RING = 32;

  void onFrame(const Frame &f);           // RX decode (bus/publish ctx)
  void sendText(const char *text);
  void sendStego(const char *text);
  void push(uint32_t from, bool mine, const char *text);
  bool dupe(uint32_t from, uint32_t id);  // recency cache check + record

  PacketBus *bus_ = nullptr;
  bool listening_ = false;
  bool stego_ = false;      // false = PKI-DM shape; true = stego telemetry broadcast
  uint8_t chan_ = 0x08;     // stego mode: mesh channel hash
  uint32_t x_ = 0, y_ = 0;    // borrowed identities (both directions accepted)
  uint8_t key_[32] = {0};     // A–B covert key (DM mode) / mesh channel key (stego)
  size_t keyLen_ = 0;

  static const int SEEN = 16;
  uint32_t seenFrom_[SEEN] = {0}, seenId_[SEEN] = {0};
  int seenNext_ = 0;

  Msg ring_[RING];
  int head_ = 0, n_ = 0;
  volatile uint32_t seq_ = 0;
  SemaphoreHandle_t lock_ = nullptr;
};

// On-screen accessors (backed by the Covert singleton, set in begin()).
uint32_t covertSeq();
int covertCount();
bool covertMsg(int i, uint32_t *from, bool *mine, char *text, size_t cap);

}  // namespace hm
