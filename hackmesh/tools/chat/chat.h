#pragma once
//
// Chat — participate on a channel as the device's OWN identity, using the normal
// Meshtastic text protocol. Unlike node_blast/impersonate (which forge foreign
// nodes), chat sends as us: from = our identity id, and it can announce our
// NodeInfo so real nodes list us. The twist: the portnum is configurable, so you
// can chat over TEXT_MESSAGE_APP (1) or any arbitrary port.
//
// Two-way: while a session is active, incoming frames on the selected channel are
// decrypted with the channel key and matching-portnum text is buffered into a
// small ring the on-screen UI renders as a chat log.

#include "tool.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace hm {

class Chat : public Tool {
 public:
  const char *name() const override { return "chat"; }
  void begin(PacketBus &bus, Api &api) override;
  void applyCmd(const uint8_t *data, size_t len);  // runs on the loop task

  // Chat log — RX messages plus our own sent lines (echoed), read by the UI.
  struct Msg {
    uint32_t from;   // sender node id (our identity id for our own lines)
    bool mine;       // true = we sent it
    char text[200];
  };
  uint32_t seq() const { return seq_; }  // bumps on every new message (UI poll)
  int count();                           // messages currently buffered
  bool at(int i, Msg *out);              // copy message i (0 = oldest kept)

 private:
  static const int RING = 32;

  void onFrame(const Frame &f);              // RX decode (runs in bus/publish ctx)
  void sendText(const char *text, uint32_t to);
  void sendNodeInfo();
  void push(uint32_t from, bool mine, const char *text);
  bool dupe(uint32_t from, uint32_t id);     // recency cache check + record

  PacketBus *bus_ = nullptr;
  bool listening_ = false;    // a session is configured -> decode RX
  uint8_t chan_ = 0x08;       // channel hash byte we chat on (0x08 default)
  uint8_t key_[32] = {0};     // channel PSK (raw)
  size_t keyLen_ = 0;
  uint32_t portnum_ = 1;      // Data portnum (1 = TEXT_MESSAGE_APP; any allowed)
  bool directOnly_ = false;   // announce NodeInfo hop 0/0 + want_response (beacon)
  bool lowPower_ = false;     // announce NodeInfo at reduced PA power (proximity beacon)

  // Recent (from,id) pairs — the mesh floods, so the same message arrives once
  // per relay path; dedup like upstream PacketHistory does. Also holds our own
  // TX ids so a relayed copy of our message isn't shown as an incoming one.
  static const int SEEN = 16;
  uint32_t seenFrom_[SEEN] = {0}, seenId_[SEEN] = {0};  // from==0 = empty slot
  int seenNext_ = 0;

  Msg ring_[RING];
  int head_ = 0, n_ = 0;      // ring: head_ = index of oldest, n_ = count
  volatile uint32_t seq_ = 0;
  SemaphoreHandle_t lock_ = nullptr;
};

// On-screen chat log accessors (backed by the Chat singleton, set in begin()).
// The UI task polls chatSeq() and re-reads when it changes. Safe to call before
// begin() (return empty).
uint32_t chatSeq();
int chatCount();
bool chatMsg(int i, uint32_t *from, bool *mine, char *text, size_t cap);

}  // namespace hm
