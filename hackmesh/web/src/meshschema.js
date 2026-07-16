// Schema-aware Meshtastic decode, browser side. Uses protobufjs reflection over
// a JSON descriptor compiled from the `protobufs` submodule at build time
// (web/build.js runs pbjs). Named fields — the whole point.
//
// Mirrors meshtastic-js src/models: decode Data, then dispatch the inner
// `payload` by portnum to the concrete message type. Unknown ports fall back to
// raw bytes, which the caller can still run through the schema-less decoder.

import protobuf from "protobufjs/light";
import descriptor from "./generated/meshtastic.json";

const root = protobuf.Root.fromJSON(descriptor);

export const Data = root.lookupType("meshtastic.Data");
export const ServiceEnvelope = root.lookupType("meshtastic.ServiceEnvelope");
const PortNum = root.lookupEnum("meshtastic.PortNum");

// hackmesh transport + control messages (our own simple protos).
export const Envelope = root.lookupType("hackmesh.Envelope");
export const NodeBlast = root.lookupType("hackmesh.NodeBlast");
export const Config = root.lookupType("hackmesh.Config");
export const Channels = root.lookupType("hackmesh.Channels");
export const Keys = root.lookupType("hackmesh.Keys");
export const Frame = root.lookupType("hackmesh.Frame");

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

const toObj = (T, msg) => T.toObject(msg, { enums: String, longs: String, defaults: false });

// Decode a decrypted Data message with names; resolve its payload by portnum.
export function decodeData(bytes) {
  const data = Data.decode(bytes);
  const out = toObj(Data, data);
  const port = out.portnum || "UNKNOWN_APP";

  if (data.payload && data.payload.length) {
    if (port === "TEXT_MESSAGE_APP") {
      out.payload = new TextDecoder().decode(data.payload);
    } else if (PAYLOAD_TYPES[port]) {
      try {
        const T = root.lookupType(PAYLOAD_TYPES[port]);
        out.payload = toObj(T, T.decode(data.payload));
      } catch {
        out.payload = new Uint8Array(data.payload);
      }
    } else {
      out.payload = new Uint8Array(data.payload);
    }
  }
  return out;
}
