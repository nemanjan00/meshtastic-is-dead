// hackmesh client library — one API over both transports (HTTP + USB serial),
// browser and Node. Every feature is a command; the same protobuf bodies go to
// the web REST endpoints or into a serial 0xCECA command frame. Reuses the
// schema, so the dashboard and any host script share one client.
//
//   import { http, serial, CMD } from "./client.js";
//   await http("http://192.168.4.1").setConfig({ region: 1, modem: 0 });
//   port.write(serial.command(CMD.REBOOT));            // over USB serial

import { Config, NodeBlast, TraceCrash, Keys, Channels, Frame, Envelope, WifiConfig, WifiStatus, SetTime } from "./meshschema.js";

// Must match the C CmdType enum order (control.h).
export const CMD = {
  SET_CONFIG: 0, TX_FRAME: 1, NODEBLAST: 2, SET_CHANNELS: 3, SET_KEYS: 4,
  REBOOT: 5, SHUTDOWN: 6, SET_WIFI: 7, SET_TIME: 8,
};

// --- protobuf command bodies -------------------------------------------------
export const build = {
  config: (o) => Config.encode(Config.create(o)).finish(),
  nodeBlast: (o) => NodeBlast.encode(NodeBlast.create(o)).finish(),
  traceCrash: (o) => TraceCrash.encode(TraceCrash.create(o)).finish(),
  keys: (o) => Keys.encode(Keys.create(o)).finish(),
  channels: (o) => Channels.encode(Channels.create(o)).finish(),
  wifi: (o) => WifiConfig.encode(WifiConfig.create(o)).finish(),
  setTime: (o) => SetTime.encode(SetTime.create(o)).finish(),
  txFrame: (payload) => Frame.encode(Frame.create({ direction: 2, payload })).finish(),
};

// --- serial wire (0xCECA) ----------------------------------------------------
export const serial = {
  // command: CE CA | 3 | cmdType | len(LE) | body
  command(cmdType, body = new Uint8Array(0)) {
    const out = new Uint8Array(6 + body.length);
    out.set([0xce, 0xca, 3, cmdType, body.length & 0xff, (body.length >> 8) & 0xff]);
    out.set(body, 6);
    return out;
  },
  // RF inject: CE CA | dir(1=RX,2=TX) | len(LE) | payload
  rf(dir, payload) {
    const out = new Uint8Array(5 + payload.length);
    out.set([0xce, 0xca, dir, payload.length & 0xff, (payload.length >> 8) & 0xff]);
    out.set(payload, 5);
    return out;
  },
  // Feed inbound serial bytes; calls onRF({dir,payload}) per framed RF packet.
  // Non-framed bytes (log text) are ignored by the framer.
  parser(onRF) {
    let st = 0, dir = 0, len = 0, got = 0, buf = null;
    return (bytes) => {
      for (const b of bytes) {
        if (st === 0) st = b === 0xce ? 1 : 0;
        else if (st === 1) st = b === 0xca ? 2 : b === 0xce ? 1 : 0;
        else if (st === 2) { dir = b; st = 3; }
        else if (st === 3) { len = b; st = 4; }
        else if (st === 4) { len |= b << 8; got = 0; buf = new Uint8Array(len); st = len && len <= 256 ? 5 : 0; }
        else if (st === 5) { buf[got++] = b; if (got >= len) { onRF({ dir, payload: buf }); st = 0; } }
      }
    };
  },
};

// --- HTTP (fetch) ------------------------------------------------------------
export function http(base = "") {
  const send = (m, p, body) => fetch(base + p, { method: m, body });
  return {
    setConfig: (o) => send("PUT", "/api/config", build.config(o)),
    setKeys: (o) => send("PUT", "/api/keys", build.keys(o)),
    setChannels: (o) => send("PUT", "/api/channels", build.channels(o)),
    setWifi: (o) => send("PUT", "/api/wifi", build.wifi(o)),
    setTime: (o) => send("PUT", "/api/time", build.setTime(o)),
    nodeBlast: (o) => send("POST", "/api/tools/node-blast", build.nodeBlast(o)),
    traceCrash: (o) => send("POST", "/api/tools/trkill", build.traceCrash(o)),
    tx: (payload) => send("POST", "/api/tx", build.txFrame(payload)),
    reboot: () => send("POST", "/api/reboot"),
    shutdown: () => send("POST", "/api/shutdown"),
    getConfig: () => send("GET", "/api/config").then((r) => r.arrayBuffer()).then((b) => Config.decode(new Uint8Array(b))),
    getKeys: () => send("GET", "/api/keys").then((r) => r.arrayBuffer()).then((b) => Keys.decode(new Uint8Array(b))),
    getChannels: () => send("GET", "/api/channels").then((r) => r.arrayBuffer()).then((b) => Channels.decode(new Uint8Array(b))),
    getWifi: () => send("GET", "/api/wifi").then((r) => r.arrayBuffer()).then((b) => WifiConfig.decode(new Uint8Array(b))),
    getWifiStatus: () => send("GET", "/api/wifi/status").then((r) => r.arrayBuffer()).then((b) => WifiStatus.decode(new Uint8Array(b))),
    scanWifi: () => send("GET", "/api/wifi/scan").then((r) => r.json()),
  };
}

// --- WS stream ---------------------------------------------------------------
// on(env) receives decoded hackmesh.Envelope (frame | config | log | channels | keys).
export function stream(url, on) {
  const ws = new WebSocket(url);
  ws.binaryType = "arraybuffer";
  ws.onmessage = (e) => {
    if (typeof e.data === "string") return;
    try { on(Envelope.decode(new Uint8Array(e.data))); } catch { /* ignore */ }
  };
  return ws;
}
