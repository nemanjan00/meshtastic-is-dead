// Full proto field sweep for the meshtastic router fuzzer: every field that
// exists in the schema and can go over RF. For each portnum's payload message
// type: empty / all-fields / all-minus-one-field / only-one-field, crossed
// with the Data-level routing fields (want_response, dest, source, request_id,
// reply_id — presence bitmap) x to/from shapes. Field VALUES are reflection-
// driven (so new fields/types added by upstream are swept automatically).
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import { dirname, join as pjoin, resolve } from "node:path";
import { readFileSync, writeFileSync, mkdirSync } from "node:fs";

const here = dirname(fileURLToPath(import.meta.url));
const web = resolve(here, "../web");
const require = createRequire(pjoin(web, "package.json"));
const protobuf = require("protobufjs/light.js");
const descriptor = JSON.parse(readFileSync(pjoin(web, "src/generated/meshtastic.json"), "utf8"));

const root = protobuf.Root.fromJSON(descriptor);
const MeshPacket = root.lookupType("meshtastic.MeshPacket");

// portnum -> payload message type (only wire-relevant apps we can craft)
const APPS = {
  1: null,                          // TEXT_MESSAGE (raw bytes)
  3: "meshtastic.Position",
  4: "meshtastic.User",             // NODEINFO
  5: "meshtastic.Routing",
  8: "meshtastic.Waypoint",
  67: "meshtastic.Telemetry",
  70: "meshtastic.RouteDiscovery",
  71: "meshtastic.NeighborInfo",
  73: "meshtastic.MapReport",
};

// populate one field with a plausible non-default value, reflection-driven
function fieldValue(T, f, depth) {
  if (f.map) {  // map<key, val>: one entry
    const inner = f.resolvedType && f.resolvedType.fieldsArray
      ? Object.fromEntries(f.resolvedType.fieldsArray.map((sf) => [sf.name, fieldValue(f.resolvedType, sf, depth + 1)]))
      : scalarValue(f);
    return { key: inner };
  }
  if (f.repeated) return [fieldValueNonRepeated(T, f, depth)];
  return fieldValueNonRepeated(T, f, depth);
}
function fieldValueNonRepeated(T, f, depth) {
  if (f.type === "bytes") return new Uint8Array([1, 2, 3]);
  if (f.resolvedType && f.resolvedType.fieldsArray && depth < 2) {
    const sub = {};
    for (const sf of f.resolvedType.fieldsArray) sub[sf.name] = fieldValue(f.resolvedType, sf, depth + 1);
    return sub;
  }
  return scalarValue(f, depth);
}
const scalarTypes = new Set(["double", "float", "int32", "int64", "uint32", "uint64", "sint32", "sint64",
  "fixed32", "fixed64", "sfixed32", "sfixed64", "bool", "string"]);
function scalarValue(f) {
  if (f.resolvedType && f.resolvedType.values) {  // enum: first non-zero value, else zero
    const vals = Object.values(f.resolvedType.values);
    return vals.find((v) => v !== 0) ?? vals[0];
  }
  switch (f.type) {
    case "bool": return true;
    case "string": return "x";
    case "bytes": return new Uint8Array([1, 2, 3]);
    default: return 1;
  }
}

function allFields(T, depth = 0) {
  const o = {};
  for (const f of T.fieldsArray) o[f.name] = fieldValue(T, f, depth);
  return o;
}

// Data-level routing fields: presence bitmap over these 4 (want_response always set separately)
const D_FIELDS = ["dest", "source", "request_id", "reply_id"];
const TOS = { bc: 0xffffffff, vic: 0xdeadbeef };
const FROMS = { unk: 0x80000001, self: 0x12345678 };

const out = process.argv[2] || "/tmp/sweep";
mkdirSync(out, { recursive: true });
let n = 0;

function emit(name, port, dataObj, to, from) {
  const pkt = MeshPacket.encode(MeshPacket.create({ to, from, id: 0x2000 + n, decoded: dataObj })).finish();
  writeFileSync(pjoin(out, name + ".bin"), pkt);
  n++;
}

for (const [portStr, typeName] of Object.entries(APPS)) {
  const port = Number(portStr);
  let variants;
  if (!typeName) {
    variants = { empty: new Uint8Array(0), text: new TextEncoder().encode("x") };
  } else {
    const T = root.lookupType(typeName);
    const full = allFields(T);
    variants = { empty: {}, full };
    for (const f of T.fieldsArray) {
      const minus = { ...full };
      delete minus[f.name];
      variants["no-" + f.name] = minus;
      variants["only-" + f.name] = { [f.name]: full[f.name] };
    }
  }
  for (const [vName, vObj] of Object.entries(variants)) {
    for (let mask = 0; mask < 16; mask++) {
      const d = { portnum: port, payload: typeName ? vObj : vObj };
      d.want_response = true;  // the interesting bit; the mask covers the rest
      if (mask & 1) d.dest = 0xdeadbeef;
      if (mask & 2) d.source = 0x80000002;
      if (mask & 4) d.request_id = 0x41414141;
      if (mask & 8) d.reply_id = 0x42424242;
      // encode payload: message types via fromObject, text/empty as bytes
      if (typeName) {
        const T = root.lookupType(typeName);
        d.payload = T.encode(T.fromObject(vObj)).finish();
      }
      for (const [toName, to] of Object.entries(TOS))
        for (const [fromName, from] of Object.entries(FROMS))
          emit(`p${port}-${vName}-m${mask}-${toName}-${fromName}`, port, d, to, from);
    }
  }
  // also: no want_response at all, one pass per variant (control for each shape)
  for (const [vName, vObj] of Object.entries(variants)) {
    const d = { portnum: port };
    if (typeName) d.payload = root.lookupType(typeName).encode(root.lookupType(typeName).fromObject(vObj)).finish();
    else d.payload = vObj;
    emit(`p${port}-${vName}-nowr-bc-unk`, port, d, 0xffffffff, 0x80000001);
  }
}
console.log(n, "sweep cases ->", out);
