// Schema-aware Meshtastic decode, browser side. Uses protobufjs reflection over
// a JSON descriptor compiled from the `protobufs` submodule at build time
// (web/build.js runs pbjs). Named fields — the whole point.
//
// Mirrors meshtastic-js src/models: decode Data, then dispatch the inner
// `payload` by portnum to the concrete message type. Unknown ports fall back to
// raw bytes, which the caller can still run through the schema-less decoder.

import protobuf from "protobufjs/light.js";  // explicit .js so raw Node ESM resolves it too
// Import attribute required by Node ESM (and accepted by esbuild) so this module
// runs both bundled in the dashboard AND directly under Node for host scripts.
import descriptor from "./generated/meshtastic.json" with { type: "json" };

const root = protobuf.Root.fromJSON(descriptor);

export const Data = root.lookupType("meshtastic.Data");
export const ServiceEnvelope = root.lookupType("meshtastic.ServiceEnvelope");
const PortNum = root.lookupEnum("meshtastic.PortNum");

// hackmesh transport + control messages (our own simple protos).
export const Envelope = root.lookupType("hackmesh.Envelope");
export const NodeBlast = root.lookupType("hackmesh.NodeBlast");
export const TraceCrash = root.lookupType("hackmesh.TraceCrash");
export const Config = root.lookupType("hackmesh.Config");
export const Channels = root.lookupType("hackmesh.Channels");
export const Keys = root.lookupType("hackmesh.Keys");
export const Frame = root.lookupType("hackmesh.Frame");
export const WifiConfig = root.lookupType("hackmesh.WifiConfig");
export const WifiStatus = root.lookupType("hackmesh.WifiStatus");
export const GpsRtc = root.lookupType("hackmesh.GpsRtc");
export const SetTime = root.lookupType("hackmesh.SetTime");

// portnum enum name -> concrete payload message type
const PAYLOAD_TYPES = {
  POSITION_APP: "meshtastic.Position",
  NODEINFO_APP: "meshtastic.User",
  TELEMETRY_APP: "meshtastic.Telemetry",
  ROUTING_APP: "meshtastic.Routing",
  ADMIN_APP: "meshtastic.AdminMessage",
  WAYPOINT_APP: "meshtastic.Waypoint",
  NEIGHBORINFO_APP: "meshtastic.NeighborInfo",
  TRACEROUTE_APP: "meshtastic.RouteDiscovery",
  MAP_REPORT_APP: "meshtastic.MapReport",
};

export function portName(n) {
  return PortNum.valuesById[n] || `PORT_${n}`;
}

const opts = (editable) => ({ enums: String, longs: String, defaults: false, ...(editable ? { bytes: String } : {}) });
const b64ToBytes = (s) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));
const bytesToB64 = (u8) => btoa(String.fromCharCode(...u8));
const TEXT_PORTS = new Set(["TEXT_MESSAGE_APP", "TEXT_MESSAGE_COMPRESSED_APP", "RANGE_TEST_APP", "DETECTION_SENSOR_APP"]);

// Decode a decrypted Data message with names; resolve its payload by portnum.
// editable=true renders bytes as base64 strings (so JSON round-trips through
// encodeData — Uint8Array wouldn't survive JSON.stringify/parse).
export function decodeData(bytes, editable = false) {
  const o = opts(editable);
  const data = Data.decode(bytes);
  const out = Data.toObject(data, o);
  const port = out.portnum || "UNKNOWN_APP";

  if (data.payload && data.payload.length) {
    if (TEXT_PORTS.has(port)) {
      out.payload = new TextDecoder().decode(data.payload);
    } else if (PAYLOAD_TYPES[port]) {
      try {
        const T = root.lookupType(PAYLOAD_TYPES[port]);
        out.payload = T.toObject(T.decode(data.payload), o);
      } catch {
        out.payload = editable ? bytesToB64(data.payload) : new Uint8Array(data.payload);
      }
    } else {
      out.payload = editable ? bytesToB64(data.payload) : new Uint8Array(data.payload);
    }
  }
  return out;
}

// Inverse of decodeData(editable): object (from edited JSON) -> Data bytes.
// Uses fromObject so base64 byte-strings and enum names convert back correctly.
export function encodeData(obj) {
  const port = obj.portnum;
  const pl = obj.payload;
  let payloadBytes;
  if (pl == null || pl === "") payloadBytes = new Uint8Array(0);
  else if (typeof pl === "string") payloadBytes = TEXT_PORTS.has(port) ? new TextEncoder().encode(pl) : b64ToBytes(pl);
  else if (pl instanceof Uint8Array) payloadBytes = pl;
  else if (typeof pl === "object" && PAYLOAD_TYPES[port]) {
    const T = root.lookupType(PAYLOAD_TYPES[port]);
    payloadBytes = T.encode(T.fromObject(pl)).finish();
  } else payloadBytes = new Uint8Array(0);
  return Data.encode(Data.fromObject({ ...obj, payload: payloadBytes })).finish();
}
