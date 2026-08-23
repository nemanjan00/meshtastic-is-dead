#include "covert.h"

#include <Arduino.h>
#include <string.h>
#include <time.h>

#include <pb_decode.h>

#include "api.h"
#include "control.h"
#include "frame.h"
#include "hackmesh.pb.h"
#include "hm_log.h"
#include "meshpkt.h"

namespace hm {

static Covert *s_cov = nullptr;  // singleton for the on-screen UI accessors

void Covert::begin(PacketBus &bus, Api &api) {
  bus_ = &bus;
  s_cov = this;
  lock_ = xSemaphoreCreateMutex();
  bus.subscribe([this](const Frame &f) { onFrame(f); });
  api.post("/api/tools/covert", [](Req &req, Res &res) {
    controlPostBody(CMD_COVERT, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
}

void Covert::applyCmd(const uint8_t *data, size_t len) {
  hackmesh_Covert cmd = hackmesh_Covert_init_zero;
  pb_istream_t is = pb_istream_from_buffer(data, len);
  if (!pb_decode(&is, hackmesh_Covert_fields, &cmd)) {
    logf("covert: bad protobuf");
    return;
  }
  // Every command carries the session (borrowed pair + shared key) so it is
  // self-contained; applying it (re)tunes our RX decode as a side effect.
  x_ = cmd.from;
  y_ = cmd.to;
  keyLen_ = cmd.key.size > sizeof(key_) ? sizeof(key_) : cmd.key.size;
  memcpy(key_, cmd.key.bytes, keyLen_);
  if (!x_ || !y_ || !keyLen_) {
    logf("covert: need borrowed from/to + shared key");
    return;
  }
  listening_ = true;

  if (cmd.action == 1) {  // SEND text
    sendText(cmd.text);
  } else {
    logf("covert: listening as 0x%08x <-> 0x%08x", x_, y_);
  }
}

void Covert::sendText(const char *text) {
  if (!bus_ || !text[0]) return;
  // Data{portnum=PRIVATE_APP(256), payload="CV"+text} as X -> Y, channel hash
  // 0 (PKI shape: relays flood it without decrypting, the real Y drops it).
  char buf[204];
  buf[0] = 'C';
  buf[1] = 'V';
  size_t tl = strlen(text);
  if (tl > sizeof(buf) - 3) tl = sizeof(buf) - 3;
  memcpy(buf + 2, text, tl);

  MeshSendOpts o;
  o.to = y_;
  o.from = x_;
  o.channel = 0;  // PKI shape — the whole point (see header comment)
  o.key = key_;
  o.keyLen = keyLen_;
  o.portnum = 256;  // PRIVATE_APP
  o.payload = (const uint8_t *)buf;
  o.payloadLen = tl + 2;
  o.stampEpoch = true;
  uint32_t pid = meshSendPacket(bus_, o);
  if (!pid) return;
  dupe(x_, pid);        // a relayed copy of our own packet isn't an incoming message
  push(x_, true, text); // echo into our own log
  logf("covert: sent \"%s\" as 0x%08x -> 0x%08x", text, x_, y_);
}

bool Covert::dupe(uint32_t from, uint32_t id) {
  if (!from) return false;
  for (int i = 0; i < SEEN; i++)
    if (seenFrom_[i] == from && seenId_[i] == id) return true;
  seenFrom_[seenNext_] = from;
  seenId_[seenNext_] = id;
  seenNext_ = (seenNext_ + 1) % SEEN;
  return false;
}

void Covert::onFrame(const Frame &f) {
  if (!listening_ || f.kind != Frame::RF || f.dir != Frame::RX || !f.payload || f.len < 16) return;
  if (f.payload[13] != 0) return;  // covert traffic rides channel hash 0 (PKI shape)
  MeshHeader h;
  memcpy(&h, f.payload, sizeof(h));
  // Only the borrowed pair, either direction.
  if (!((h.from == x_ && h.to == y_) || (h.from == y_ && h.to == x_))) return;
  if (dupe(h.from, h.id)) return;  // flooded copy (or a relay of our own TX)

  uint8_t dec[256];
  if (!meshUnpack(f.payload, f.len, &h, dec, key_, keyLen_)) return;
  meshtastic_Data d;
  if (!meshDataDecode(dec, f.len - 16, &d)) return;  // not our key / corrupt
  if (d.portnum != 256 || d.payload.size < 3) return;          // not PRIVATE_APP + magic
  if (d.payload.bytes[0] != 'C' || d.payload.bytes[1] != 'V') return;
  char buf[200];
  size_t nn = d.payload.size - 2 < sizeof(buf) - 1 ? d.payload.size - 2 : sizeof(buf) - 1;
  memcpy(buf, d.payload.bytes + 2, nn);
  buf[nn] = 0;
  push(h.from, false, buf);
}

void Covert::push(uint32_t from, bool mine, const char *text) {
  if (!lock_) return;
  xSemaphoreTake(lock_, portMAX_DELAY);
  int idx;
  if (n_ == RING) {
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

int Covert::count() {
  if (!lock_) return 0;
  xSemaphoreTake(lock_, portMAX_DELAY);
  int c = n_;
  xSemaphoreGive(lock_);
  return c;
}

bool Covert::at(int i, Msg *out) {
  if (!lock_ || i < 0) return false;
  xSemaphoreTake(lock_, portMAX_DELAY);
  bool ok = i < n_;
  if (ok) *out = ring_[(head_ + i) % RING];
  xSemaphoreGive(lock_);
  return ok;
}

uint32_t covertSeq() { return s_cov ? s_cov->seq() : 0; }
int covertCount() { return s_cov ? s_cov->count() : 0; }
bool covertMsg(int i, uint32_t *from, bool *mine, char *text, size_t cap) {
  if (!s_cov) return false;
  Covert::Msg m;
  if (!s_cov->at(i, &m)) return false;
  if (from) *from = m.from;
  if (mine) *mine = m.mine;
  if (text && cap) strlcpy(text, m.text, cap);
  return true;
}

}  // namespace hm
