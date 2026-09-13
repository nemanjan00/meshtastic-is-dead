#pragma once
//
// Central Meshtastic packet crafting/parsing. Every tool used to carry its own
// copy of the 16-byte header struct + Data encode + encrypt + header-prepend +
// publish (TX), and its own header-read + decrypt + Data field-walk (RX). All
// of that lives here now; tools supply only the parts they care about.
//
//   MeshSendOpts o;
//   o.from = spoofedId; o.channel = 0x08; o.key = k; o.keyLen = n;
//   o.portnum = 70; o.wantResponse = true; o.dest = victim;
//   uint32_t pid = meshSendPacket(bus, o);

#include <stddef.h>
#include <stdint.h>

#include "frame.h"
#include "hackmesh.pb.h"            // hackmesh_MeshData (TX crafting)
#include "meshtastic/mesh.pb.h"     // upstream meshtastic_Data (RX parsing)

namespace hm {

// Meshtastic PacketHeader — fixed 16-byte layout (little-endian on ESP32).
struct __attribute__((packed)) MeshHeader {
  uint32_t to, from, id;
  uint8_t flags, channel, next_hop, relay_node;
};
static_assert(sizeof(MeshHeader) == 16, "header must be 16 bytes");

struct MeshSendOpts {
  uint32_t to = 0xFFFFFFFFu;        // broadcast
  uint32_t from = 0;                // SENDER — required (0 is a reserved node id)
  uint32_t id = 0;                  // 0 => fresh esp_random()
  uint8_t channel = 0x08;           // header channel hash byte
  const uint8_t *key = nullptr;     // channel PSK (raw); null/len 0 => default key
  size_t keyLen = 0;
  uint8_t portnum = 1;              // Data portnum (1 = TEXT_MESSAGE_APP)
  const uint8_t *payload = nullptr; // inner app payload (encoded protobuf / raw text)
  size_t payloadLen = 0;
  bool wantResponse = false;        // Data.want_response (provoke replies)
  uint32_t dest = 0;                // Data.dest — traceroute target (0 = absent)
  uint32_t requestId = 0;           // Data.request_id — packet id being acked/replied (0 = absent)
  uint8_t bitfield = 0;             // Data.bitfield (0 = absent)
  uint8_t hop = 0xFF;               // hop_limit+hop_start; 0xFF => config.hop, else
                                    // literal (0/0 = direct-only, nobody relays)
  bool wantAck = false;             // header flag bit3
  uint8_t nextHop = 0, relayNode = 0;  // routing hints (0 = none)
  bool stampEpoch = false;          // stamp the TX frame with wall-clock time
  bool rawData = false;             // payload = verbatim Data plaintext (skip Data
                                    // encoding; for deliberately malformed protobuf)
  bool lowPower = false;            // key the PA at reduced power for this TX
                                    // (proximity beacon — only very-close nodes hear it)
};

// Build Data{portnum,payload,want_response,dest,bitfield}, encrypt with the
// channel key (nonce = id‖from), prepend the 16-byte header, publish as a TX
// frame. Returns the packet id used (0 = encode failure).
uint32_t meshSendPacket(PacketBus *bus, const MeshSendOpts &o);

// RX side: parse the 16-byte header and decrypt the payload with the channel
// key (default when none given). `dec` must hold len-16 bytes. Returns false on
// a runt frame.
bool meshUnpack(const uint8_t *pkt, size_t len, MeshHeader *hdrOut,
                uint8_t *dec, const uint8_t *key = nullptr, size_t keyLen = 0);

// Decode a decrypted Data message with nanopb into the UPSTREAM meshtastic_Data
// (bounds-checked; unknown fields skipped safely, so packets from NEWER firmware
// still parse). Replaces the hand-rolled field walkers, which had an unbounded
// varint shift (UB on malformed input). false = corrupt / wrong key.
bool meshDataDecode(const uint8_t *dec, size_t len, meshtastic_Data *out);

}  // namespace hm
