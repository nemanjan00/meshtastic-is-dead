#include "chat.h"

#include <Arduino.h>
#include <esp_random.h>
#include <string.h>
#include <time.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "api.h"
#include "channels.h"
#include "config.h"
#include "control.h"
#include "frame.h"
#include "hackmesh.pb.h"
#include "hm_log.h"
#include "meshcrypto.h"

namespace hm {

// Meshtastic 16-byte PacketHeader (little-endian on ESP32).
struct __attribute__((packed)) MeshHeader {
  uint32_t to, from, id;
  uint8_t flags, channel, next_hop, relay_node;
};
static_assert(sizeof(MeshHeader) == 16, "header must be 16 bytes");

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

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
  portnum_ = cmd.portnum ? cmd.portnum : 1;  // 0 => TEXT_MESSAGE_APP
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

// Build the AES key from the raw PSK (default channel key if none configured).
static size_t chatKey(const uint8_t *raw, size_t rawLen, uint8_t out[32]) {
  size_t klen = meshExpandKey(raw, rawLen, out);
  if (!klen) {
    memcpy(out, meshDefaultKey(), 16);
    klen = 16;
  }
  return klen;
}

void Chat::sendText(const char *text, uint32_t to) {
  if (!bus_ || !text[0]) return;
  hackmesh_Identity me;
  identityGet(&me);

  // Data{portnum=portnum_, payload=<raw UTF-8 text>}
  hackmesh_MeshData d = hackmesh_MeshData_init_zero;
  d.portnum = portnum_;
  size_t tl = strlen(text);
  if (tl > sizeof(d.payload.bytes)) tl = sizeof(d.payload.bytes);
  d.payload.size = tl;
  memcpy(d.payload.bytes, text, tl);
  uint8_t dataBuf[288];
  pb_ostream_t dos = pb_ostream_from_buffer(dataBuf, sizeof(dataBuf));
  if (!pb_encode(&dos, hackmesh_MeshData_fields, &d)) return;

  uint32_t pid = esp_random();
  uint8_t k[32];
  size_t klen = chatKey(key_, keyLen_, k);
  uint8_t enc[288];
  meshCrypt(k, klen, pid, me.id, dataBuf, enc, dos.bytes_written);

  MeshHeader h;
  h.to = to;
  h.from = me.id;
  h.id = pid;
  h.flags = (config.hop & 0x07) | ((config.hop & 0x07) << 5);  // global hop limit
  h.channel = chan_;
  h.next_hop = 0;
  h.relay_node = 0;
  uint8_t pkt[sizeof(MeshHeader) + 288];
  memcpy(pkt, &h, sizeof(h));
  memcpy(pkt + sizeof(h), enc, dos.bytes_written);

  Frame f;
  f.dir = Frame::TX;
  f.timestampMs = millis();
  f.epoch = (uint32_t)time(nullptr);
  f.payload = pkt;
  f.len = sizeof(h) + dos.bytes_written;
  bus_->publish(f);  // publish first (releases bus lock) ...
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

  hackmesh_MeshData d = hackmesh_MeshData_init_zero;
  d.portnum = 4;  // NODEINFO_APP
  d.payload.size = uos.bytes_written;
  memcpy(d.payload.bytes, userBuf, uos.bytes_written);
  uint8_t dataBuf[160];
  pb_ostream_t dos = pb_ostream_from_buffer(dataBuf, sizeof(dataBuf));
  if (!pb_encode(&dos, hackmesh_MeshData_fields, &d)) return;

  uint32_t pid = esp_random();
  uint8_t k[32];
  size_t klen = chatKey(key_, keyLen_, k);
  uint8_t enc[160];
  meshCrypt(k, klen, pid, me.id, dataBuf, enc, dos.bytes_written);

  MeshHeader h;
  h.to = 0xFFFFFFFFu;  // broadcast
  h.from = me.id;
  h.id = pid;
  h.flags = (config.hop & 0x07) | ((config.hop & 0x07) << 5);  // global hop limit
  h.channel = chan_;
  h.next_hop = 0;
  h.relay_node = 0;
  uint8_t pkt[sizeof(MeshHeader) + 160];
  memcpy(pkt, &h, sizeof(h));
  memcpy(pkt + sizeof(h), enc, dos.bytes_written);

  Frame f;
  f.dir = Frame::TX;
  f.timestampMs = millis();
  f.epoch = (uint32_t)time(nullptr);
  f.payload = pkt;
  f.len = sizeof(h) + dos.bytes_written;
  bus_->publish(f);
  logf("chat: announced NodeInfo id=0x%08x \"%s\"", (unsigned)me.id, me.long_name);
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
  uint32_t from = rd32(f.payload + 4), id = rd32(f.payload + 8);
  if (dupe(from, id)) return;  // flooded copy (or a relay of our own TX) — seen already
  size_t elen = f.len - 16;
  if (elen == 0 || elen > 256) return;
  uint8_t k[32];
  size_t klen = chatKey(key_, keyLen_, k);
  uint8_t dec[256];
  meshCrypt(k, klen, id, from, f.payload + 16, dec, elen);

  // Parse Data protobuf: field1 = portnum (varint), field2 = payload (bytes).
  uint32_t port = 0;
  const uint8_t *text = nullptr;
  size_t textlen = 0;
  for (size_t i = 0; i < elen;) {
    uint8_t tag = dec[i++], field = tag >> 3, wire = tag & 7;
    if (wire == 0) {
      uint32_t v = 0; int s = 0;
      while (i < elen) { uint8_t b = dec[i++]; v |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (field == 1) port = v;
    } else if (wire == 2) {
      uint32_t n = 0; int s = 0;
      while (i < elen) { uint8_t b = dec[i++]; n |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (i + n > elen) return;  // corrupt / wrong key
      if (field == 2) { text = dec + i; textlen = n; }
      i += n;
    } else if (wire == 5) { if (i + 4 > elen) return; i += 4; }
    else if (wire == 1) { if (i + 8 > elen) return; i += 8; }
    else return;  // unknown wire type -> wrong key, bail
  }
  if (port != portnum_ || !text || !textlen) return;  // not our chat port
  char buf[200];
  size_t nn = textlen < sizeof(buf) - 1 ? textlen : sizeof(buf) - 1;
  memcpy(buf, text, nn);
  buf[nn] = 0;
  push(from, false, buf);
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
