#include "meshpkt.h"

#include <Arduino.h>
#include <esp_random.h>
#include <string.h>
#include <time.h>

#include <pb_encode.h>

#include "config.h"
#include "hackmesh.pb.h"
#include "meshcrypto.h"
#include <pb_decode.h>

namespace hm {

uint32_t meshSendPacket(PacketBus *bus, const MeshSendOpts &o) {
  if (!bus || !o.from) return 0;

  // 1) Data{...} — tags match upstream meshtastic.Data, so crafted packets are
  //    byte-identical to real ones. rawData mode skips this entirely: payload
  //    is the verbatim Data plaintext (for deliberately malformed protobuf).
  uint8_t dataBuf[288];
  size_t dataLen = 0;
  if (o.rawData) {
    dataLen = o.payloadLen > sizeof(dataBuf) ? sizeof(dataBuf) : o.payloadLen;
    if (dataLen && o.payload) memcpy(dataBuf, o.payload, dataLen);
  } else {
    hackmesh_MeshData d = hackmesh_MeshData_init_zero;
    d.portnum = o.portnum;
    size_t pl = o.payloadLen > sizeof(d.payload.bytes) ? sizeof(d.payload.bytes) : o.payloadLen;
    if (pl && o.payload) {
      d.payload.size = pl;
      memcpy(d.payload.bytes, o.payload, pl);
    }
    d.want_response = o.wantResponse;
    d.dest = o.dest;
    d.request_id = o.requestId;
    d.bitfield = o.bitfield;
    pb_ostream_t dos = pb_ostream_from_buffer(dataBuf, sizeof(dataBuf));
    if (!pb_encode(&dos, hackmesh_MeshData_fields, &d)) return 0;
    dataLen = dos.bytes_written;
  }

  // 2) encrypt with the channel key (meshExpandKey already maps empty -> the
  //    default key). Nonce = id‖from.
  uint32_t pid = o.id ? o.id : esp_random();
  uint8_t key[32];
  size_t klen = meshExpandKey(o.key, o.keyLen, key);
  uint8_t enc[288];
  meshCrypt(key, klen, pid, o.from, dataBuf, enc, dataLen);

  // 3) prepend the 16-byte header -> raw radio frame.
  uint8_t hop = o.hop == 0xFF ? config.hop : o.hop;
  MeshHeader h;
  h.to = o.to;
  h.from = o.from;
  h.id = pid;
  h.flags = (hop & 0x07) | ((hop & 0x07) << 5) | (o.wantAck ? 0x08 : 0);
  h.channel = o.channel;
  h.next_hop = o.nextHop;
  h.relay_node = o.relayNode;
  uint8_t pkt[sizeof(MeshHeader) + 288];
  memcpy(pkt, &h, sizeof(h));
  memcpy(pkt + sizeof(h), enc, dataLen);

  Frame f;
  f.dir = Frame::TX;
  f.timestampMs = millis();
  if (o.stampEpoch) f.epoch = (uint32_t)time(nullptr);
  f.payload = pkt;
  f.len = sizeof(h) + dataLen;
  f.txLowPower = o.lowPower;
  bus->publish(f);
  return pid;
}

bool meshUnpack(const uint8_t *pkt, size_t len, MeshHeader *hdrOut,
                uint8_t *dec, const uint8_t *key, size_t keyLen) {
  if (!pkt || len <= sizeof(MeshHeader) || len > sizeof(MeshHeader) + 256) return false;
  MeshHeader h;
  memcpy(&h, pkt, sizeof(h));
  if (hdrOut) *hdrOut = h;
  uint8_t k[32];
  size_t klen = meshExpandKey(key, keyLen, k);  // empty -> default key
  meshCrypt(k, klen, h.id, h.from, pkt + sizeof(MeshHeader), dec, len - sizeof(MeshHeader));
  return true;
}

bool meshDataDecode(const uint8_t *dec, size_t len, meshtastic_Data *out) {
  *out = meshtastic_Data_init_zero;
  pb_istream_t is = pb_istream_from_buffer(dec, len);
  return pb_decode(&is, meshtastic_Data_fields, out);
}

}  // namespace hm
