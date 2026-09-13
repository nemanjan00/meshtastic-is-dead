#include "chat.h"

#include <Arduino.h>
#include <esp_random.h>
#include <string.h>
#include <time.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "api.h"
#include "channels.h"
#include "control.h"
#include "frame.h"
#include "hackmesh.pb.h"
#include "hm_log.h"
#include "meshpkt.h"

namespace hm {

static Chat *s_chat = nullptr;  // singleton for the on-screen UI accessors

void Chat::begin(PacketBus &bus, Api &api) {
  bus_ = &bus;
  s_chat = this;
  lock_ = xSemaphoreCreateMutex();
  bus.subscribe([this](const Frame &f) { onFrame(f); });
  // Web/serial parity: same command body as the on-screen chat page.
  api.post("/api/tools/chat", [](Req &req, Res &res) {
    controlPostBody(CMD_CHAT, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
}

void Chat::applyCmd(const uint8_t *data, size_t len) {
  hackmesh_Chat cmd = hackmesh_Chat_init_zero;
  pb_istream_t is = pb_istream_from_buffer(data, len);
  if (!pb_decode(&is, hackmesh_Chat_fields, &cmd)) {
    logf("chat: bad protobuf");
    return;
  }
  // Every command carries the session (channel/key/portnum) so it is self-
  // contained; applying it (re)tunes our RX decode as a side effect.
  chan_ = cmd.channel ? (uint8_t)cmd.channel : 0x08;
  keyLen_ = cmd.key.size > sizeof(key_) ? sizeof(key_) : cmd.key.size;
  memcpy(key_, cmd.key.bytes, keyLen_);
  if (cmd.portnum) portnum_ = cmd.portnum;  // 0 = "keep" — partial commands (the
                                            // BINGO beacon, Identity's announce)
                                            // must not reset a custom port to 1
  directOnly_ = cmd.direct_only;
  lowPower_ = cmd.low_power;
  listening_ = true;

  switch (cmd.action) {
    case 1:  // SEND text
      sendText(cmd.text, cmd.to ? cmd.to : 0xFFFFFFFFu);
      break;
    case 2:  // announce our NodeInfo on this channel
      sendNodeInfo();
      break;
    default:  // 0 = LISTEN only (session now tuned)
      logf("chat: listening ch=0x%02x port=%u", chan_, (unsigned)portnum_);
      break;
  }
}

void Chat::sendText(const char *text, uint32_t to) {
  if (!bus_ || !text[0]) return;
  hackmesh_Identity me;
  identityGet(&me);

  // Data{portnum=portnum_, payload=<raw UTF-8 text>}
  MeshSendOpts o;
  o.to = to;
  o.from = me.id;
  o.channel = chan_;
  o.key = key_;
  o.keyLen = keyLen_;
  o.portnum = portnum_;
  o.payload = (const uint8_t *)text;
  o.payloadLen = strlen(text);
  o.stampEpoch = true;
  uint32_t pid = meshSendPacket(bus_, o);
  if (!pid) return;
  dupe(me.id, pid);  // ... remember our own packet id so a relayed copy of it
                     // doesn't land in the log as an incoming message ...
  push(me.id, true, text);  // ... then echo into our own chat log
  logf("chat: sent \"%s\" port=%u", text, (unsigned)portnum_);
}

void Chat::sendNodeInfo() {
  if (!bus_) return;
  hackmesh_Identity me;
  identityGet(&me);

  // User{id,long,short,mac(stable from id),hw_model} -> Data{portnum=NODEINFO_APP}
  hackmesh_MeshUser user = hackmesh_MeshUser_init_zero;
  snprintf(user.id, sizeof(user.id), "!%08x", (unsigned)me.id);
  strlcpy(user.long_name, me.long_name, sizeof(user.long_name));
  strlcpy(user.short_name, me.short_name, sizeof(user.short_name));
  user.macaddr.size = 6;  // locally-administered MAC, deterministic from our id
  user.macaddr.bytes[0] = 0x02;
  user.macaddr.bytes[1] = 0x42;
  memcpy(user.macaddr.bytes + 2, &me.id, 4);
  user.hw_model = 43;  // HELTEC_V3 (a real model; UNSET is hidden from node lists)

  uint8_t userBuf[96];
  pb_ostream_t uos = pb_ostream_from_buffer(userBuf, sizeof(userBuf));
  if (!pb_encode(&uos, hackmesh_MeshUser_fields, &user)) return;

  MeshSendOpts o;
  o.to = 0xFFFFFFFFu;  // broadcast
  o.from = me.id;
  o.channel = chan_;
  o.key = key_;
  o.keyLen = keyLen_;
  o.portnum = 4;  // NODEINFO_APP
  o.payload = userBuf;
  o.payloadLen = uos.bytes_written;
  o.stampEpoch = true;
  if (directOnly_) {   // beacon: only direct nodes hear it, and they reply
    o.hop = 0;         // hop_limit/start 0/0 -> nobody relays it
    o.wantResponse = true;
  }
  o.lowPower = lowPower_;  // proximity beacon: key the PA low so only very-close nodes hear it
  meshSendPacket(bus_, o);
  logf("chat: announced NodeInfo id=0x%08x \"%s\"%s", (unsigned)me.id, me.long_name,
       lowPower_ ? " (low power)" : "");
}

// True if this (from,id) was seen recently; otherwise records it and returns
// false. Lock-free on purpose: slot writes are atomic uint32s, and the worst
// case under a race is a rare duplicate line — fine for a 16-entry heuristic.
bool Chat::dupe(uint32_t from, uint32_t id) {
  if (!from) return false;  // never dedupe a zero sender
  for (int i = 0; i < SEEN; i++)
    if (seenFrom_[i] == from && seenId_[i] == id) return true;
  seenFrom_[seenNext_] = from;
  seenId_[seenNext_] = id;
  seenNext_ = (seenNext_ + 1) % SEEN;
  return false;
}

void Chat::onFrame(const Frame &f) {
  if (!listening_ || f.kind != Frame::RF || f.dir != Frame::RX || !f.payload || f.len < 16) return;
  if (chan_ && f.payload[13] != chan_) return;  // different channel hash -> not ours
  MeshHeader h;
  uint8_t dec[256];
  if (!meshUnpack(f.payload, f.len, &h, dec, key_, keyLen_)) return;
  if (dupe(h.from, h.id)) return;  // flooded copy (or a relay of our own TX) — seen already

  meshtastic_Data d;
  if (!meshDataDecode(dec, f.len - 16, &d)) return;  // corrupt / wrong key
  if (d.portnum != portnum_ || !d.payload.size) return;  // not our chat port
  char buf[200];
  size_t nn = d.payload.size < sizeof(buf) - 1 ? d.payload.size : sizeof(buf) - 1;
  memcpy(buf, d.payload.bytes, nn);
  buf[nn] = 0;
  push(h.from, false, buf);
}

void Chat::push(uint32_t from, bool mine, const char *text) {
  if (!lock_) return;
  xSemaphoreTake(lock_, portMAX_DELAY);
  int idx;
  if (n_ == RING) {           // full: overwrite the oldest, advance head
    idx = head_;
    head_ = (head_ + 1) % RING;
  } else {
    idx = (head_ + n_) % RING;
    n_++;
  }
  ring_[idx].from = from;
  ring_[idx].mine = mine;
  strlcpy(ring_[idx].text, text, sizeof(ring_[idx].text));
  seq_++;
  xSemaphoreGive(lock_);
}

int Chat::count() {
  if (!lock_) return 0;
  xSemaphoreTake(lock_, portMAX_DELAY);
  int c = n_;
  xSemaphoreGive(lock_);
  return c;
}

bool Chat::at(int i, Msg *out) {
  if (!lock_ || i < 0) return false;
  xSemaphoreTake(lock_, portMAX_DELAY);
  bool ok = i < n_;
  if (ok) *out = ring_[(head_ + i) % RING];
  xSemaphoreGive(lock_);
  return ok;
}

uint32_t chatSeq() { return s_chat ? s_chat->seq() : 0; }
int chatCount() { return s_chat ? s_chat->count() : 0; }
bool chatMsg(int i, uint32_t *from, bool *mine, char *text, size_t cap) {
  if (!s_chat) return false;
  Chat::Msg m;
  if (!s_chat->at(i, &m)) return false;
  if (from) *from = m.from;
  if (mine) *mine = m.mine;
  if (text && cap) strlcpy(text, m.text, cap);
  return true;
}

}  // namespace hm
