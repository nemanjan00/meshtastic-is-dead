// Meshtastic RF wrapper (PacketHeader) dissector — Kaitai-style, bit level.
//
// Layout per meshtastic-js/examples/decode.js: a fixed 16-byte little-endian
// header followed by the (usually encrypted) payload. We never gate on
// decryptability — a runt or undecryptable frame still yields every header bit
// we can read, which is the whole reason this tool exists.

const u32le = (u8, o) =>
  (u8[o] | (u8[o + 1] << 8) | (u8[o + 2] << 16) | (u8[o + 3] << 24)) >>> 0;

const hex = (n, w) => n.toString(16).toUpperCase().padStart(w, "0");
const bytesHex = (u8) => Array.from(u8, (b) => hex(b, 2)).join(" ");

const HEADER_LEN = 16;

export function dissect(payload) {
  const u8 = payload instanceof Uint8Array ? payload : new Uint8Array(payload);
  if (u8.length < HEADER_LEN) {
    return { ok: false, reason: `runt: ${u8.length} B (< ${HEADER_LEN} B header)`, bytes: u8 };
  }

  const flags = u8[12];
  const header = [
    { name: "to", off: 0, len: 4, value: u32le(u8, 0), fmt: (v) => "0x" + hex(v, 8) },
    { name: "from", off: 4, len: 4, value: u32le(u8, 4), fmt: (v) => "0x" + hex(v, 8) },
    { name: "id", off: 8, len: 4, value: u32le(u8, 8), fmt: (v) => "0x" + hex(v, 8) },
    {
      name: "flags",
      off: 12,
      len: 1,
      value: flags,
      fmt: (v) => "0x" + hex(v, 2) + "  0b" + v.toString(2).padStart(8, "0"),
      bits: [
        { name: "hopLimit", range: "0..2", value: flags & 0x07 },
        { name: "wantAck", range: "3", value: (flags & 0x08) >> 3 },
        { name: "viaMqtt", range: "4", value: (flags & 0x10) >> 4 },
        { name: "hopStart", range: "5..7", value: (flags & 0xe0) >> 5 },
      ],
    },
    { name: "channel", off: 13, len: 1, value: u8[13], fmt: (v) => "0x" + hex(v, 2) },
    { name: "nextHop", off: 14, len: 1, value: u8[14], fmt: (v) => "0x" + hex(v, 2) },
    { name: "relayNode", off: 15, len: 1, value: u8[15], fmt: (v) => "0x" + hex(v, 2) },
  ];

  const encrypted = u8.slice(HEADER_LEN);
  return {
    ok: true,
    header,
    payloadOffset: HEADER_LEN,
    encrypted,
    bytes: u8,
    encryptedHex: bytesHex(encrypted),
  };
}
