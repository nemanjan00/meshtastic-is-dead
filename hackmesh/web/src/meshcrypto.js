// Meshtastic channel decryption in the browser via WebCrypto — a port of
// meshtastic-js src/crypto/index.js (AES-128-CTR).
//
//   key  = default prefix d4f1bb3a…6901 with its last byte replaced by the
//          single channel-key byte (default "AQ==" -> 0x01)
//   iv   = packet.id (u64 LE) ‖ packet.from (u32 LE) ‖ 0000_0000
//
// CTR never gates on validity, so this returns bytes for any input; whether
// they're meaningful protobuf is the decoder's problem, not ours.

const DEFAULT_PREFIX = Uint8Array.from([
  0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
  0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01,
]);

// Expand a base64 channel key into a raw AES key. Unlike meshtastic-js (which
// only handles the single-byte case), we cover the PSK variations a sniffer
// meets in the wild:
//   len 0  -> null  (channel not encrypted)
//   len 1  -> default prefix with its last byte replaced (0x01 = "AQ==")
//   len 16 -> AES-128 key verbatim
//   len 32 -> AES-256 key verbatim
// PKI (curve25519 + AES-CCM) DMs need recipient key material — a later module.
export function channelKey(b64 = "AQ==") {
  const raw = Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));
  if (raw.length === 0) return null;
  if (raw.length === 1) {
    if (raw[0] === 0) throw new Error("zero key byte");
    const key = DEFAULT_PREFIX.slice();
    key[key.length - 1] = raw[0];
    return key;
  }
  if (raw.length === 16 || raw.length === 32) return raw;
  throw new Error(`unsupported key length ${raw.length}`);
}

export function nonce(id, from) {
  const iv = new Uint8Array(16);
  const dv = new DataView(iv.buffer);
  dv.setBigUint64(0, BigInt(id >>> 0), true);
  dv.setUint32(8, from >>> 0, true);
  return iv;
}

export async function decrypt(ciphertext, { id, from }, keyB64 = "AQ==") {
  const raw = channelKey(keyB64); // null, 16 (AES-128) or 32 (AES-256) bytes
  if (raw === null) return new Uint8Array(ciphertext); // unencrypted channel
  const key = await crypto.subtle.importKey("raw", raw, { name: "AES-CTR" }, false, ["decrypt"]);
  const pt = await crypto.subtle.decrypt(
    { name: "AES-CTR", counter: nonce(id, from), length: 128 },
    key,
    ciphertext
  );
  return new Uint8Array(pt);
}
