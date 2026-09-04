// hackmesh client library — one API over both transports (HTTP + USB serial),
// browser and Node. Every feature is a command; the same protobuf bodies go to
// the web REST endpoints or into a serial 0xCECA command frame. Reuses the
// schema, so the dashboard and any host script share one client.
//
//   import { http, serial, CMD } from "./client.js";
//   await http("http://192.168.4.1").setConfig({ region: 1, modem: 0 });
//   port.write(serial.command(CMD.REBOOT));            // over USB serial

import { Config, NodeBlast, TraceCrash, Keys, Channels, Frame, Envelope, WifiConfig, WifiStatus, SetTime, Chat, Covert, GhostAck, RoutePoison, Squat } from "./meshschema.js";

// Must match the C CmdType enum order (control.h).
export const CMD = {
  SET_CONFIG: 0, TX_FRAME: 1, NODEBLAST: 2, SET_CHANNELS: 3, SET_KEYS: 4,
  REBOOT: 5, SHUTDOWN: 6, SET_WIFI: 7, SET_TIME: 8, SD_FORMAT: 9, IMPERSONATE: 10,
  NODEDB_CLEAR: 11, SET_IDENTITY: 12, CHAT: 13, NVS_BACKUP: 14, NVS_RESTORE: 15,
  WIFI_ENABLE: 16, TRACECRASH: 17, COVERT: 18, GHOSTACK: 19, ROUTEPOISON: 20,
  SQUAT: 21, HELLO: 22, SCREEN_REQ: 23, SCREEN_TAP: 24, SCREEN_KEY: 25,
  SD_CAPTURE: 26, SD_REPLAY: 27, SD_LOAD: 28,
};

// Parse a base64 channel PSK into bytes, with validation. Empty = no key (the
// device uses the default channel key). Throws Error(msg) on bad base64 or an
// illegal length — Meshtastic keys are 1/16/32 bytes; anything else would make
// the device fall back to the default key (and, on older builds, spray
// near-plaintext on-air). Callers surface .message to the user and abort.
export function parseKeyB64(s) {
  s = (s || "").trim();
  if (!s) return new Uint8Array(0);
  let bytes;
  try { bytes = Uint8Array.from(atob(s), (c) => c.charCodeAt(0)); }
  catch { throw new Error("key: not valid base64"); }
  const n = bytes.length;
  if (n !== 1 && n !== 16 && n !== 32) throw new Error(`key: ${n} bytes, need 16 or 32 (e.g. AQ== or a 44-char base64)`);
  return bytes;
}

// Parse a node id: accepts "!deadbeef" or "deadbeef" (hex). Returns a uint32, or
// null if empty/invalid — callers decide whether null means "random"/"broadcast"
// or is an error to report (so a typo never silently becomes id 0).
export function parseNodeId(s) {
  s = String(s == null ? "" : s).trim().replace(/^!/, "");
  if (!s) return null;
  if (!/^[0-9a-fA-F]{1,8}$/.test(s)) return null;
  return parseInt(s, 16) >>> 0;
}

// --- protobuf command bodies -------------------------------------------------
export const build = {
  config: (o) => Config.encode(Config.create(o)).finish(),
  nodeBlast: (o) => NodeBlast.encode(NodeBlast.create(o)).finish(),
  traceCrash: (o) => TraceCrash.encode(TraceCrash.create(o)).finish(),
  chat: (o) => Chat.encode(Chat.create(o)).finish(),
  covert: (o) => Covert.encode(Covert.create(o)).finish(),
  ghostAck: (o) => GhostAck.encode(GhostAck.create(o)).finish(),
  routePoison: (o) => RoutePoison.encode(RoutePoison.create(o)).finish(),
  squat: (o) => Squat.encode(Squat.create(o)).finish(),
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
    chat: (o) => send("POST", "/api/tools/chat", build.chat(o)),
    covert: (o) => send("POST", "/api/tools/covert", build.covert(o)),
    ghostAck: (o) => send("POST", "/api/tools/ghostack", build.ghostAck(o)),
    routePoison: (o) => send("POST", "/api/tools/routepoison", build.routePoison(o)),
    squat: (o) => send("POST", "/api/tools/squat", build.squat(o)),
    tx: (payload) => send("POST", "/api/tx", build.txFrame(payload)),
    reboot: () => send("POST", "/api/reboot"),
    shutdown: () => send("POST", "/api/shutdown"),
    getConfig: () => send("GET", "/api/config").then((r) => r.arrayBuffer()).then((b) => Config.decode(new Uint8Array(b))),
    getKeys: () => send("GET", "/api/keys").then((r) => r.arrayBuffer()).then((b) => Keys.decode(new Uint8Array(b))),
    getChannels: () => send("GET", "/api/channels").then((r) => r.arrayBuffer()).then((b) => Channels.decode(new Uint8Array(b))),
    getWifi: () => send("GET", "/api/wifi").then((r) => r.arrayBuffer()).then((b) => WifiConfig.decode(new Uint8Array(b))),
    getWifiStatus: () => send("GET", "/api/wifi/status").then((r) => r.arrayBuffer()).then((b) => WifiStatus.decode(new Uint8Array(b))),
    getNodeDb: () => send("GET", "/api/nodedb").then((r) => r.arrayBuffer()).then((b) => Envelope.decode(new Uint8Array(b)).node_db || { nodes: [] }),
    nodedbClear: () => send("POST", "/api/nodedb/clear"),
    getSd: () => send("GET", "/api/sd").then((r) => r.arrayBuffer()).then((b) => Envelope.decode(new Uint8Array(b)).sd_status || {}),
    sdCapture: (on) => send("POST", `/api/sd/capture?on=${on ? 1 : 0}`),
    sdReplay: (name) => send("POST", `/api/sd/replay?name=${encodeURIComponent(name || "")}`),
    sdLoad: (name) => send("POST", `/api/sd/load?name=${encodeURIComponent(name || "")}`),
    sdFormat: () => send("POST", "/api/sd/format"),
    scanWifi: () => send("GET", "/api/wifi/scan").then((r) => r.json()),
    // Theme: bare ASCII "dark"/"light" (no JSON, no protobuf). Absent on the
    // serial client — there's no theme command over USB; callers guard with
    // conn.serial and fall back to browser-local behavior.
    getTheme: () => send("GET", "/api/theme").then((r) => r.text()),
    setTheme: (t) => send("POST", "/api/theme", t),
    // Screen mirror control. On HTTP the mirror image is a GET (kept in app.js);
    // these are the input pokes + (serial-only) frame request.
    screenTap: (x, y) => send("POST", `/api/screen/tap?x=${x}&y=${y}`),
    screenKey: (code, raw) => send("POST", `/api/screen/key?${raw ? "raw" : "c"}=${code}`),
    requestScreen: () => {}, // HTTP fetches the image directly (app.js); no-op here
  };
}

// x,y as [x:2LE][y:2LE]; key as [raw:1][code:4LE] — matches the C handlers.
const u16le = (x, y) => new Uint8Array([x & 0xff, (x >> 8) & 0xff, y & 0xff, (y >> 8) & 0xff]);
const keyBody = (code, raw) => new Uint8Array([raw ? 1 : 0, code & 0xff, (code >> 8) & 0xff, (code >> 16) & 0xff, (code >> 24) & 0xff]);

// --- Web Serial transport ----------------------------------------------------
// Same client interface as http(), but every command goes out as a 0xCECA frame
// and inbound state/frames arrive as typed Envelopes (dir 4) + screen frames
// (dir 5). GETs are answered from state cached off the CMD_HELLO dump, so the
// dashboard and tools work unchanged over USB with no WiFi. Chromium + recent
// Firefox; needs a secure origin (https / localhost).

// Parse device->host serial frames. dir 4 = Envelope, dir 5 = screen
// ([w:2LE][h:2LE][rle16]); RF (1/2) + command (3) are ignored here.
function serialFramer({ onEnvelope, onScreen }) {
  let st = 0, dir = 0, len = 0, got = 0, buf = null;
  return (bytes) => {
    for (const b of bytes) {
      if (st === 0) st = b === 0xce ? 1 : 0;
      else if (st === 1) st = b === 0xca ? 2 : b === 0xce ? 1 : 0;
      else if (st === 2) { dir = b; st = 3; }
      else if (st === 3) { len = b; st = 4; }
      else if (st === 4) { len |= b << 8; got = 0; buf = new Uint8Array(len); st = len ? 5 : 0; }
      else if (st === 5) {
        buf[got++] = b;
        if (got >= len) {
          if (dir === 4) { try { onEnvelope(Envelope.decode(buf)); } catch { /* resync */ } }
          else if (dir === 5 && buf.length >= 4 && onScreen) {
            try { onScreen(buf[0] | (buf[1] << 8), buf[2] | (buf[3] << 8), buf.subarray(4)); } catch { /* paint error: keep the pump alive */ }
          }
          st = 0;
        }
      }
    }
  };
}

// port: reuse an already-granted SerialPort (reconnect path — no user gesture
// needed). Omit it for the first connect, which must be triggered by a click.
export async function openSerial({ onEnvelope, onScreen, onClose, port } = {}) {
  if (!port) port = await navigator.serial.requestPort();
  // 1 MB read buffer: the device dumps full state (NodeDb envelope can be tens
  // of KB) in a burst right after HELLO. A small buffer overruns before the JS
  // reader drains it, which Chrome surfaces as "device has been lost".
  await port.open({ baudRate: 115200, bufferSize: 1 << 20 });
  // DTR only: HWCDC needs it asserted to emit. Do NOT touch RTS — with RTS the
  // ESP32 auto-reset line pulses and the device reboots the instant we open,
  // dropping the CDC (looked like "usb closed").
  try { await port.setSignals({ dataTerminalReady: true }); } catch { /* not supported */ }

  const writer = port.writable.getWriter();
  const send = (u8) => writer.write(u8);
  const cmd = (t, body) => send(serial.command(t, body));

  const cache = {}; // state cached from the HELLO Envelope dump, for the GETs
  const framer = serialFramer({
    onEnvelope: (env) => {
      if (env.config) cache.config = env.config;
      else if (env.keys) cache.keys = env.keys;
      else if (env.channels) cache.channels = env.channels;
      else if (env.wifi) cache.wifi = env.wifi;
      else if (env.wifi_status) cache.wifiStatus = env.wifi_status;
      else if (env.node_db) cache.nodeDb = env.node_db;
      else if (env.sd_status) cache.sd = env.sd_status;
      onEnvelope && onEnvelope(env);
    },
    onScreen,
  });

  (async () => { // reader pump
    const reader = port.readable.getReader();
    let reason = null;
    try { for (;;) { const { value, done } = await reader.read(); if (done) break; if (value) framer(value); } }
    catch (e) { reason = e; }
    finally {
      // Fully release the port so a reconnect can port.open() it again: drop both
      // locks and close. (A lost device makes close() reject — ignore it.)
      try { reader.releaseLock(); } catch {}
      try { writer.releaseLock(); } catch {}
      try { await port.close(); } catch {}
      onClose && onClose(reason);
    }
  })();

  const client = {
    setConfig: (o) => cmd(CMD.SET_CONFIG, build.config(o)),
    setKeys: (o) => cmd(CMD.SET_KEYS, build.keys(o)),
    setChannels: (o) => cmd(CMD.SET_CHANNELS, build.channels(o)),
    setWifi: (o) => cmd(CMD.SET_WIFI, build.wifi(o)),
    setTime: (o) => cmd(CMD.SET_TIME, build.setTime(o)),
    nodeBlast: (o) => cmd(CMD.NODEBLAST, build.nodeBlast(o)),
    traceCrash: (o) => cmd(CMD.TRACECRASH, build.traceCrash(o)),
    chat: (o) => cmd(CMD.CHAT, build.chat(o)),
    covert: (o) => cmd(CMD.COVERT, build.covert(o)),
    ghostAck: (o) => cmd(CMD.GHOSTACK, build.ghostAck(o)),
    routePoison: (o) => cmd(CMD.ROUTEPOISON, build.routePoison(o)),
    squat: (o) => cmd(CMD.SQUAT, build.squat(o)),
    // Raw payload, NOT Frame-wrapped: the serial command body goes straight to
    // the CMD_TX_FRAME handler, which TXes it verbatim. (The Frame protobuf is
    // only the HTTP /api/tx REST body — that endpoint decodes it first.) Wrapping
    // here would TX the "08 02 1a <len>" protobuf header on-air.
    tx: (payload) => cmd(CMD.TX_FRAME, payload),
    reboot: () => cmd(CMD.REBOOT),
    shutdown: () => cmd(CMD.SHUTDOWN),
    // GETs answered from the cached HELLO dump (no request/response on serial).
    getConfig: async () => cache.config || {},
    getKeys: async () => cache.keys || { keys: [] },
    getChannels: async () => cache.channels || { channels: [] },
    getWifi: async () => cache.wifi || {},
    getWifiStatus: async () => cache.wifiStatus || {},
    getNodeDb: async () => cache.nodeDb || { nodes: [] },
    nodedbClear: () => cmd(CMD.NODEDB_CLEAR),
    getSd: async () => cache.sd || {},
    sdCapture: (on) => cmd(CMD.SD_CAPTURE, new Uint8Array([on ? 1 : 0])),
    sdReplay: (name) => cmd(CMD.SD_REPLAY, new TextEncoder().encode(name || "")),
    sdLoad: (name) => cmd(CMD.SD_LOAD, new TextEncoder().encode(name || "")),
    sdFormat: () => cmd(CMD.SD_FORMAT),
    scanWifi: async () => ({ networks: [] }), // no WiFi scan over serial
    requestScreen: (half) => cmd(CMD.SCREEN_REQ, new Uint8Array([half ? 1 : 0])),
    screenTap: (x, y) => cmd(CMD.SCREEN_TAP, u16le(x, y)),
    screenKey: (code, raw) => cmd(CMD.SCREEN_KEY, keyBody(code, raw)),
    hello: () => cmd(CMD.HELLO),
    close: async () => { try { writer.releaseLock(); } catch {} try { await port.close(); } catch {} },
    isSerial: true,
    port, // exposed so the caller can reconnect to the same device after a drop
  };
  await client.hello(); // arm the stream + pull full state
  return client;
}

// --- swappable active transport ----------------------------------------------
// The dashboard + tools talk to `api`; it forwards to whichever client is live
// (HTTP same-origin by default, the serial client once USB is connected).
let _active = http("");
export function setActiveClient(c) { _active = c || http(""); }
export const api = new Proxy({}, { get: (_t, prop) => (...args) => _active[prop](...args) });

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
