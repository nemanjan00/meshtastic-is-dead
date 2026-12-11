// Decode a received Meshtastic frame: split the 16-byte header, decrypt the
// payload with the channel key (AES-CTR, reusing hackmesh meshcrypto), and
// parse the inner Data protobuf (portnum + payload; NodeInfo User names, text).
// Hand-rolled protobuf walk — enough for the live dashboard; swap to nanopb +
// the upstream protos later for Position/Telemetry fidelity.
#pragma once
#include <cstdint>
#include <cstddef>
#include <string>

namespace hmx {

struct Decoded {
  // header (unencrypted)
  uint32_t to = 0, from = 0, id = 0;
  uint8_t flags = 0, channel = 0, next_hop = 0, relay_node = 0;
  int hop_limit = 0, hop_start = 0;
  // radio
  float rssi = 0, snr = 0;
  // decoded Data
  bool decoded = false;          // Data protobuf parsed cleanly (key matched)
  uint32_t portnum = 0;
  std::string portname;          // human name
  std::string text;              // TEXT_MESSAGE_APP payload
  // NodeInfo (User)
  bool has_user = false;
  std::string user_id, long_name, short_name;
  int hw_model = -1;
};

// Decode pkt[0..len). `rawKey`/`rawLen` = channel PSK (null/0 => default AQ==).
// Always fills the header + radio fields; `decoded` indicates the payload parsed.
Decoded decodeFrame(const uint8_t* pkt, size_t len, float rssi, float snr,
                    const uint8_t* rawKey = nullptr, size_t rawLen = 0);

}  // namespace hmx
