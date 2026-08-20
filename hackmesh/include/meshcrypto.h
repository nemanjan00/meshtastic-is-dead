#pragma once
//
// Meshtastic channel crypto on-device (AES-128-CTR via mbedtls). CTR is
// symmetric — the same call encrypts and decrypts. Key sizes and PKI follow the
// browser module's plan; for now the tools that craft frames use the default
// channel key.

#include <Arduino.h>

namespace hm {

const uint8_t *meshDefaultKey();  // 16-byte default channel key
void meshNonce(uint8_t iv[16], uint32_t id, uint32_t from);

// Expand a raw channel PSK into an AES key: 0->default, 1->default-with-last-
// byte, 16/32->verbatim. Returns key length in bytes (16 or 32), 0 if invalid.
size_t meshExpandKey(const uint8_t *raw, size_t rawLen, uint8_t out[32]);

// AES-CTR (128 or 256 by keyBytes) over `len` bytes: out = crypt(in).
void meshCrypt(const uint8_t *key, size_t keyBytes, uint32_t id, uint32_t from,
               const uint8_t *in, uint8_t *out, size_t len);

// Meshtastic header channel-hash byte = XOR(name bytes) ^ XOR(EXPANDED PSK).
// rawLen==0 => unencrypted channel (name only, no key XOR). Matches the firmware
// and the browser's channelHash(); e.g. ("LongFast","AQ==") -> 0x08.
uint8_t meshChannelHash(const char *name, const uint8_t *rawKey, size_t rawLen);

// Meshtastic PortNum -> short human name (e.g. 3 -> "POSITION", 4 -> "NODEINFO").
// Never null: unknown ports return "port N" in a small rotating static buffer, so
// callers can print a name without special-casing gaps in the enum.
const char *portName(uint32_t portnum);

}  // namespace hm
