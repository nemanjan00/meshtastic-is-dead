// Schema-less protobuf wire decoder — à la `protoc --decode_raw` /
// protobuf-inspector. Turns ANY protobuf message into a field-numbered tree
// with no .proto required: ideal for a hacker tool where the schema may be
// unknown, partial, or the bytes may be hostile. Length-delimited fields are
// shown as a nested message when they parse cleanly, else UTF-8 text, else raw
// bytes. Repeated field numbers collapse into arrays.
//
// Schema-aware naming (Meshtastic Data/Position/User/…) can layer on top later;
// this is the universal floor that always produces something.

const WIRE = { 0: "varint", 1: "i64", 2: "len", 5: "i32" };

export function decodeRaw(buf) {
  const u8 = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
  const out = {};
  let p = 0;

  const varint = () => {
    let shift = 0n;
    let result = 0n;
    for (;;) {
      const b = u8[p++];
      if (b === undefined) throw new Error("truncated varint");
      result |= BigInt(b & 0x7f) << shift;
      if (!(b & 0x80)) break;
      shift += 7n;
    }
    return result;
  };

  const put = (key, val) => {
    if (key in out) {
      if (!Array.isArray(out[key])) out[key] = [out[key]];
      out[key].push(val);
    } else {
      out[key] = val;
    }
  };

  while (p < u8.length) {
    const tag = Number(varint());
    const field = tag >> 3;
    const wire = tag & 7;
    if (field === 0 || !(wire in WIRE)) throw new Error("bad tag");

    let val;
    if (wire === 0) {
      const v = varint();
      val = v <= 0x1fffffffffffffn ? Number(v) : v.toString();
    } else if (wire === 5) {
      val = new DataView(u8.buffer, u8.byteOffset + p, 4).getUint32(0, true);
      p += 4;
    } else if (wire === 1) {
      val = new DataView(u8.buffer, u8.byteOffset + p, 8).getBigUint64(0, true).toString();
      p += 8;
    } else {
      const len = Number(varint());
      if (p + len > u8.length) throw new Error("len overflow");
      val = interpret(u8.slice(p, p + len));
      p += len;
    }
    put(`#${field} (${WIRE[wire]})`, val);
  }
  return out;
}

// Decide how to present a length-delimited value: nested message > text > bytes.
function interpret(sub) {
  if (sub.length === 0) return "";
  try {
    const msg = decodeRaw(sub);
    if (Object.keys(msg).length > 0) return msg;
  } catch {
    /* not a message */
  }
  if (isPrintable(sub)) return new TextDecoder().decode(sub);
  return sub; // Uint8Array -> hex in the tree viewer
}

function isPrintable(u8) {
  for (const b of u8) if (b < 0x09 || (b > 0x0d && b < 0x20) || b === 0x7f) return false;
  return u8.length > 0;
}
