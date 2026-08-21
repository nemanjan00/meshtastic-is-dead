#include "impersonate.h"

#include <Arduino.h>
#include <esp_random.h>
#include <string.h>
#include <time.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "api.h"
#include "control.h"
#include "config.h"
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

void Impersonate::begin(PacketBus &bus, Api &api) {
  bus_ = &bus;
  api.post("/api/tools/impersonate", [](Req &req, Res &res) {
    controlPostBody(CMD_IMPERSONATE, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
}

void Impersonate::applyCmd(const uint8_t *data, size_t len) {
  hackmesh_Impersonate cmd = hackmesh_Impersonate_init_zero;
  pb_istream_t is = pb_istream_from_buffer(data, len);
  if (!pb_decode(&is, hackmesh_Impersonate_fields, &cmd)) {
    logf("impersonate: bad protobuf");
    return;
  }
  uint32_t from = cmd.from ? cmd.from : (esp_random() | 0x80000000u);  // valid non-zero id
  uint32_t to = cmd.to ? cmd.to : 0xFFFFFFFFu;                          // 0 => broadcast
  uint8_t chan = cmd.channel ? (uint8_t)cmd.channel : 0x08;
  sendText(from, to, chan, cmd.key.bytes, cmd.key.size, cmd.text);
  logf("impersonate: from=0x%08x to=0x%08x ch=0x%02x \"%s\"", from, to, chan, cmd.text);
}

void Impersonate::sendText(uint32_t from, uint32_t to, uint8_t chan, const uint8_t *key,
                           size_t keyLen, const char *text) {
  if (!bus_) return;
  // 1) Data{portnum=TEXT_MESSAGE_APP(1), payload=<raw UTF-8 text>}
  hackmesh_MeshData d = hackmesh_MeshData_init_zero;
  d.portnum = 1;
  size_t tl = strlen(text);
  if (tl > sizeof(d.payload.bytes)) tl = sizeof(d.payload.bytes);
  d.payload.size = tl;
  memcpy(d.payload.bytes, text, tl);
  uint8_t dataBuf[288];
  pb_ostream_t dos = pb_ostream_from_buffer(dataBuf, sizeof(dataBuf));
  if (!pb_encode(&dos, hackmesh_MeshData_fields, &d)) return;

  // 2) encrypt with the channel key (default if none supplied).
  uint32_t pid = esp_random();
  uint8_t k[32];
  size_t klen = meshExpandKey(key, keyLen, k);
  if (!klen) {
    memcpy(k, meshDefaultKey(), 16);
    klen = 16;
  }
  uint8_t enc[288];
  meshCrypt(k, klen, pid, from, dataBuf, enc, dos.bytes_written);

  // 3) prepend the 16-byte header -> raw radio frame.
  MeshHeader h;
  h.to = to;
  h.from = from;
  h.id = pid;
  h.flags = (config.hop & 0x07) | ((config.hop & 0x07) << 5);  // global hop limit
  h.channel = chan;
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
  bus_->publish(f);
}

}  // namespace hm
