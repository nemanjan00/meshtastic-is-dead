#include "impersonate.h"

#include <Arduino.h>
#include <esp_random.h>
#include <string.h>

#include <pb_decode.h>

#include "api.h"
#include "control.h"
#include "frame.h"
#include "hackmesh.pb.h"
#include "hm_log.h"
#include "meshpkt.h"

namespace hm {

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
  // Data{portnum=TEXT_MESSAGE_APP(1), payload=<raw UTF-8 text>}
  MeshSendOpts o;
  o.to = to;
  o.from = from;
  o.channel = chan;
  o.key = key;
  o.keyLen = keyLen;
  o.portnum = 1;  // TEXT_MESSAGE_APP
  o.payload = (const uint8_t *)text;
  o.payloadLen = strlen(text);
  o.stampEpoch = true;
  meshSendPacket(bus_, o);
}

}  // namespace hm
