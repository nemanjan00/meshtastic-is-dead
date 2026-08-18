#include "meshcrypto.h"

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
  return 0;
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

}  // namespace hm
