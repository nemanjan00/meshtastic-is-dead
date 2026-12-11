#include "meshdecode.h"
#include "meshcrypto.h"
#include <cstring>

namespace hmx {
namespace {

#pragma pack(push, 1)
struct Hdr { uint32_t to, from, id; uint8_t flags, channel, next_hop, relay_node; };
#pragma pack(pop)

// Minimal protobuf reader over a byte range.
struct PbReader {
  const uint8_t* p;
  const uint8_t* end;
  bool readVarint(uint64_t& out) {
    out = 0; int shift = 0;
    while (p < end && shift < 64) {
      uint8_t b = *p++;
      out |= (uint64_t)(b & 0x7f) << shift;
      if (!(b & 0x80)) return true;
      shift += 7;
    }
    return false;
  }
  // Returns false at clean end or on malformed input.
  bool nextField(uint32_t& field, uint32_t& wtype, const uint8_t*& data, size_t& dlen) {
    if (p >= end) return false;
    uint64_t tag;
    if (!readVarint(tag)) return false;
    field = (uint32_t)(tag >> 3);
    wtype = (uint32_t)(tag & 7);
    if (wtype == 0) {  // varint
      uint64_t v; const uint8_t* s = p;
      if (!readVarint(v)) return false;
      data = s; dlen = (size_t)(p - s);
    } else if (wtype == 2) {  // length-delimited
      uint64_t len;
      if (!readVarint(len) || p + len > end) return false;
      data = p; dlen = (size_t)len; p += len;
    } else if (wtype == 5) {  // 32-bit
      if (p + 4 > end) return false;
      data = p; dlen = 4; p += 4;
    } else if (wtype == 1) {  // 64-bit
      if (p + 8 > end) return false;
      data = p; dlen = 8; p += 8;
    } else return false;
    return true;
  }
};

uint64_t asVarint(const uint8_t* d, size_t n) {
  uint64_t out = 0; int shift = 0;
  for (size_t i = 0; i < n && shift < 64; i++) { out |= (uint64_t)(d[i] & 0x7f) << shift; shift += 7; }
  return out;
}

void parseUser(const uint8_t* d, size_t n, Decoded& out) {
  PbReader r{d, d + n};
  uint32_t f, wt; const uint8_t* v; size_t vl;
  while (r.nextField(f, wt, v, vl)) {
    if (f == 1 && wt == 2) out.user_id.assign((const char*)v, vl);
    else if (f == 2 && wt == 2) out.long_name.assign((const char*)v, vl);
    else if (f == 3 && wt == 2) out.short_name.assign((const char*)v, vl);
    else if (f == 5 && wt == 0) out.hw_model = (int)asVarint(v, vl);
  }
  out.has_user = !out.user_id.empty() || !out.long_name.empty();
}

}  // namespace

Decoded decodeFrame(const uint8_t* pkt, size_t len, float rssi, float snr,
                    const uint8_t* rawKey, size_t rawLen) {
  Decoded out;
  out.rssi = rssi; out.snr = snr;
  if (len < sizeof(Hdr)) return out;
  Hdr h; memcpy(&h, pkt, sizeof(h));
  out.to = h.to; out.from = h.from; out.id = h.id;
  out.flags = h.flags; out.channel = h.channel;
  out.next_hop = h.next_hop; out.relay_node = h.relay_node;
  out.hop_limit = h.flags & 0x07;
  out.hop_start = (h.flags >> 5) & 0x07;

  size_t clen = len - sizeof(Hdr);
  if (clen == 0 || clen > 256) return out;
  uint8_t key[32];
  size_t klen = hm::meshExpandKey(rawKey, rawLen, key);
  uint8_t plain[256];
  hm::meshCrypt(key, klen, h.id, h.from, pkt + sizeof(Hdr), plain, clen);

  // Parse Data{portnum(1), payload(2)}. A clean parse where field 1 is a sane
  // portnum is our "key matched" signal (AES-CTR always yields *some* bytes).
  PbReader r{plain, plain + clen};
  uint32_t f, wt; const uint8_t* v; size_t vl;
  const uint8_t* payload = nullptr; size_t payload_len = 0;
  bool saw_port = false;
  while (r.nextField(f, wt, v, vl)) {
    if (f == 1 && wt == 0) { out.portnum = (uint32_t)asVarint(v, vl); saw_port = true; }
    else if (f == 2 && wt == 2) { payload = v; payload_len = vl; }
  }
  // Accept only if the whole buffer parsed to a plausible Data.
  if (saw_port && out.portnum < 512 && r.p == r.end) {
    out.decoded = true;
    out.portname = hm::portName(out.portnum);
    if (out.portnum == 1 && payload)  // TEXT_MESSAGE_APP
      out.text.assign((const char*)payload, payload_len);
    else if (out.portnum == 4 && payload)  // NODEINFO_APP
      parseUser(payload, payload_len, out);
  }
  return out;
}

}  // namespace hmx
