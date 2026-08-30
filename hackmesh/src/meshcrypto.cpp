#include "meshcrypto.h"

#include <stdio.h>
#include <string.h>

#include <mbedtls/aes.h>

namespace hm {

// Default public-channel key: fixed prefix with the single key byte (0x01) in
// the last position — the expansion of base64 "AQ==".
static const uint8_t DEFAULT_KEY[16] = {
    0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
    0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01,
};

const uint8_t *meshDefaultKey() { return DEFAULT_KEY; }

size_t meshExpandKey(const uint8_t *raw, size_t rawLen, uint8_t out[32]) {
  if (rawLen == 0) {
    memcpy(out, DEFAULT_KEY, 16);
    return 16;
  }
  if (rawLen == 1) {
    memcpy(out, DEFAULT_KEY, 16);
    if (raw[0]) out[15] = raw[0];
    return 16;
  }
  if (rawLen == 16 || rawLen == 32) {
    memcpy(out, raw, rawLen);
    return rawLen;
  }
  // Illegal length (2-15, 17-31: a truncated/corrupt key). Never return 0 — that
  // used to reach mbedtls_aes_setkey_enc(..., 0), which fails silently and runs
  // CTR with an uninitialized context, spraying near-plaintext on-air. Fall back
  // to the default channel key so output is at least well-formed and decryptable.
  memcpy(out, DEFAULT_KEY, 16);
  return 16;
}

void meshNonce(uint8_t iv[16], uint32_t id, uint32_t from) {
  memset(iv, 0, 16);
  // packet.id as u64 LE (id occupies the low 4 bytes), then from as u32 LE.
  iv[0] = id & 0xff;
  iv[1] = (id >> 8) & 0xff;
  iv[2] = (id >> 16) & 0xff;
  iv[3] = (id >> 24) & 0xff;
  iv[8] = from & 0xff;
  iv[9] = (from >> 8) & 0xff;
  iv[10] = (from >> 16) & 0xff;
  iv[11] = (from >> 24) & 0xff;
}

uint8_t meshChannelHash(const char *name, const uint8_t *rawKey, size_t rawLen) {
  uint8_t h = 0;
  for (const char *p = name; p && *p; ++p) h ^= (uint8_t)*p;
  if (rawLen) {  // unencrypted (no key) => name only, like the browser's null key
    uint8_t exp[32];
    size_t klen = meshExpandKey(rawKey, rawLen, exp);
    for (size_t i = 0; i < klen; i++) h ^= exp[i];
  }
  return h;
}

void meshCrypt(const uint8_t *key, size_t keyBytes, uint32_t id, uint32_t from,
               const uint8_t *in, uint8_t *out, size_t len) {
  mbedtls_aes_context ctx;
  mbedtls_aes_init(&ctx);
  mbedtls_aes_setkey_enc(&ctx, key, keyBytes * 8);  // CTR: forward key both ways
  uint8_t iv[16];
  meshNonce(iv, id, from);
  uint8_t streamBlock[16];
  size_t ncOff = 0;
  mbedtls_aes_crypt_ctr(&ctx, len, &ncOff, iv, streamBlock, in, out);
  mbedtls_aes_free(&ctx);
}

const char *portName(uint32_t portnum) {
  switch (portnum) {
    case 0:   return "UNKNOWN";
    case 1:   return "TEXT_MESSAGE";
    case 2:   return "REMOTE_HARDWARE";
    case 3:   return "POSITION";
    case 4:   return "NODEINFO";
    case 5:   return "ROUTING";
    case 6:   return "ADMIN";
    case 7:   return "TEXT_COMPRESSED";
    case 8:   return "WAYPOINT";
    case 9:   return "AUDIO";
    case 10:  return "DETECTION_SENSOR";
    case 11:  return "ALERT";
    case 12:  return "KEY_VERIFICATION";
    case 13:  return "REMOTE_SHELL";
    case 32:  return "REPLY";
    case 33:  return "IP_TUNNEL";
    case 34:  return "PAXCOUNTER";
    case 35:  return "STORE_FWD++";
    case 36:  return "NODE_STATUS";
    case 37:  return "MESH_BEACON";
    case 64:  return "SERIAL";
    case 65:  return "STORE_FORWARD";
    case 66:  return "RANGE_TEST";
    case 67:  return "TELEMETRY";
    case 68:  return "ZPS";
    case 69:  return "SIMULATOR";
    case 70:  return "TRACEROUTE";
    case 71:  return "NEIGHBORINFO";
    case 72:  return "ATAK_PLUGIN";
    case 73:  return "MAP_REPORT";
    case 74:  return "POWERSTRESS";
    case 75:  return "LORAWAN_BRIDGE";
    case 76:  return "RETICULUM_TUNNEL";
    case 77:  return "CAYENNE";
    case 78:  return "ATAK_PLUGIN_V2";
    case 79:  return "LORA_OTA";
    case 112: return "GROUPALARM";
    case 256: return "PRIVATE";
    case 257: return "ATAK_FORWARDER";
    default: {
      // Unknown port: format "port N" into a small rotating static buffer (a few
      // slots so two calls in one log line don't clobber each other).
      static char buf[4][16];
      static uint8_t slot = 0;
      slot = (slot + 1) & 3;
      snprintf(buf[slot], sizeof(buf[slot]), "port %lu", (unsigned long)portnum);
      return buf[slot];
    }
  }
}

}  // namespace hm
