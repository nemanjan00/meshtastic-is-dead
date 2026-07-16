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
//   * Key change bumps a keyGen token and re-derives every packet; stale-key
//     async decodes bail before writing, so the sweep workflow can't stripe the
//     sets with mixed-key results.

import { state, el, mount, when, list, effect } from "@nemanjan00/qrp";
import { dissect } from "./src/rfwrapper.js";
import { jsonTree } from "./src/jsontree.js";
import { hexView } from "./src/hexview.js";
import { decrypt } from "./src/meshcrypto.js";
import { decodeData, Envelope } from "./src/meshschema.js";
import { decodeRaw } from "./src/protobuf.js";
import nodeBlastTool from "../tools/node_blast/ui.js";

const DIR = { 1: "RX", 2: "TX" };
const ROW_H = 22; // fixed row height — the virtual list depends on it
const OVERSCAN = 4; // rows rendered above/below the viewport
let seq = 0;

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
  filterQ: "",
});

// Tracked decode results — reads subscribe, writes notify. No decodeVersion.
const dec = state({}); // id -> { mode, data?, plain? }  (full decode; stored, not cached)
const nodes = state({}); // fromId -> { long, short }  (name registry from NodeInfo)
const seen = state({ portnums: {}, nodes: {} }); // distinct value sets for dropdowns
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

// Decode a packet under `key`; write the full result into tracked `dec`, plus the
// distinct sets + name registry. `gen` guards against stale-key writes when the
// key is swept faster than decrypts resolve.
async function decodePacket(p, d, key, gen) {
  let result;
  try {
    const plain = await decrypt(d.encrypted, { id: hv(d, "id"), from: hv(d, "from") }, key);
    if (gen !== keyGen) return; // a newer key won — drop this result entirely
    try {
      result = { mode: "schema", data: decodeData(plain) };
    } catch {
      try {
        result = { mode: "raw", data: decodeRaw(plain) };
      } catch {
        result = { mode: "bytes", plain };
      }
    }
  } catch {
    if (gen !== keyGen) return;
    result = { mode: "enc" }; // no matching key
  }
  dec[p.id] = result;
  const pn = result.data && typeof result.data.portnum === "string" ? result.data.portnum : null;
  if (pn) {
    if (!seen.portnums[pn]) seen.portnums = { ...seen.portnums, [pn]: 1 };
    if (pn === "NODEINFO_APP" && result.data.payload && result.data.payload.long_name)
      nodes[hv(d, "from") >>> 0] = { long: result.data.payload.long_name, short: result.data.payload.short_name };
  }
  const nid = nodeIdStr(hv(d, "from"));
  if (!seen.nodes[nid]) seen.nodes = { ...seen.nodes, [nid]: 1 };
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

export function addFrame(frame, meta) {
  const p = { id: ++seq, ...frame, ...(meta || {}) };
  byId.set(p.id, p);
  const d = dissect(p.payload);
  p.hdr = d.ok
    ? { ok: true, from: hv(d, "from"), to: hv(d, "to"), channel: hv(d, "channel") }
    : { ok: false };
  inbox.push(p);
  if (ui.selectedId === null) ui.selectedId = p.id;
  scheduleFlush();
  if (d.ok) decodePacket(p, d, ui.key, keyGen);
  return p;
}

const selected = () => byId.get(ui.selectedId) || null;
const portnumOf = (p) => (dec[p.id] ? dec[p.id].data && dec[p.id].data.portnum : undefined);

export { ui };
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
  const out = [];
  for (let i = pkts.length - 1; i >= 0; i--) {
    const p = pkts[i];
    const h = p.hdr;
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
let curKey = ui.key;
effect(() => {
  const k = ui.key;
  if (k === curKey) return;
  curKey = k;
  keyGen++;
  seen.portnums = {};
  seen.nodes = {};
  for (const id of Object.keys(dec)) delete dec[id];
  for (const id of Object.keys(nodes)) delete nodes[id];
  // Snapshot before the loop: correct by design, not by rAF timing — a packet
  // arriving mid-loop (its own valid keyGen) won't perturb this iteration.
  for (const p of Array.from(byId.values())) {
    const d = dissect(p.payload);
    if (d.ok) decodePacket(p, d, k, keyGen);
  }
});

// --- transport ---------------------------------------------------------------
// Exponential backoff (1s → 10s cap): a rebooting ESP32-S3 shouldn't face a 1 Hz
// reconnect storm from a constrained device. Reset on a successful open.
let reconnectDelay = 1000;
function connect() {
  const ws = new WebSocket(`ws://${location.host}/ws`);
  ws.binaryType = "arraybuffer";
  ws.onopen = () => {
    ui.status = "connected";
    reconnectDelay = 1000;
  };
  ws.onclose = () => {
    ui.status = "disconnected";
    setTimeout(connect, reconnectDelay);
    reconnectDelay = Math.min(reconnectDelay * 2, 10000);
  };
  ws.onmessage = (e) => {
    if (typeof e.data === "string") return; // typed Envelopes only
    try {
      const env = Envelope.decode(new Uint8Array(e.data));
      if (env.frame) {
        const f = env.frame;
        addFrame({
          direction: f.direction,
          timestampMs: f.timestamp_ms,
          payload: f.payload,
          rssi: f.rssi,
          snr: f.snr,
          frequency: f.frequency,
          preset: f.preset,
        });
      } else if (env.config) {
        ui.region = env.config.region;
        ui.modem = env.config.modem;
      } else if (env.log) {
        ui.logs = [...ui.logs.slice(-299), env.log.text];
      }
    } catch {
      /* malformed envelope: ignore */
    }
  };
}
if (typeof location !== "undefined") connect(); // browser only; headless tests skip

function loadSample() {
  const hex = "FFFFFFFF6DE3CE51EDCAC8AD631F006D24566D2A6F94A1D91DAD";
  const bytes = new Uint8Array(hex.match(/../g).map((h) => parseInt(h, 16)));
  addFrame(
    { direction: 1, timestampMs: 0, payload: bytes, rssi: -42, snr: 6.5, frequency: 869525000, preset: 0 },
    { sample: true }
  );
}

// --- sidebar: filtered + scroll-virtualized packet list ----------------------
const vp = state({ top: 0, h: 400 });
const winFirst = () => Math.max(0, Math.floor(vp.top / ROW_H) - OVERSCAN);
const winCount = () => Math.ceil((vp.h || 400) / ROW_H) + OVERSCAN * 2;

function packetRow(p) {
  return el(
    "div",
    {
      class: () => "packet" + (p.id === ui.selectedId ? " sel" : "") + (p.sample ? " sample" : ""),
      onclick: () => (ui.selectedId = p.id),
    },
    [
      el("span", { class: "pk-dir dir-" + (DIR[p.direction] || "x") }, DIR[p.direction] || "?"),
      el("span", { class: "pk-node" }, () => (p.hdr.ok ? nodeLabel(p.hdr.from) : "?")),
      el("span", { class: "pk-type" }, () => {
        const pn = portnumOf(p);
        return pn ? pn.replace("_APP", "") : dec[p.id] ? "enc" : "…";
      }),
      el("span", { class: "pk-rssi" }, p.rssi + "dBm"),
    ]
  );
}

function sidebar() {
  return el("div", { class: "sidebar" }, [
    el("div", { class: "pane-head" }, [
      el("span", {}, () => `pkts ${view.list.length}/${ui.packets.length}`),
      el("button", { class: "btn", onclick: loadSample }, "sample"),
    ]),
    el("div", { class: "filterbar" }, [
      // SELECT DISTINCT: options are values seen decode, not counts.
      el("select", { class: "filt", value: () => ui.filterFrom, onchange: (e) => (ui.filterFrom = e.target.value) }, () => [
        el("option", { value: "" }, "node…"),
        ...Object.keys(seen.nodes).map((n) => el("option", { value: n }, nodeName(n))),
      ]),
      el("select", { class: "filt", value: () => ui.filterType, onchange: (e) => (ui.filterType = e.target.value) }, () => [
        el("option", { value: "" }, "type…"),
        ...Object.keys(seen.portnums).map((pn) => el("option", { value: pn }, pn.replace("_APP", ""))),
      ]),
      el("input", { class: "filt sm", placeholder: "ch", bind: [ui, "filterChannel"] }),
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
        el("div", { style: () => `height:${winFirst() * ROW_H}px` }),
        list(
          () => view.list.slice(winFirst(), winFirst() + winCount()),
          (p) => p.id,
          packetRow
        ),
        el("div", {
          style: () => {
            const shown = Math.min(winCount(), Math.max(0, view.list.length - winFirst()));
            return `height:${Math.max(0, view.list.length - winFirst() - shown) * ROW_H}px`;
          },
        }),
      ]
    ),
  ]);
}

// --- tool: packet analyzer ---------------------------------------------------
function analyzerTab() {
  return el("div", { class: "analyzer" }, () => {
    const p = selected();
    if (!p) return el("p", { class: "empty" }, "select a packet");
    const d = dissect(p.payload); // one dissect for the selected packet (hex view)

    return el("div", {}, [
      el("div", { class: "section-title" }, "RF WRAPPER"),
      d.ok
        ? el("div", {}, [
            hexView(d.bytes, d.header),
            el("table", { class: "fields" }, [
              el(
                "tbody",
                {},
                d.header.flatMap((f, i) => {
                  const rows = [
                    el("tr", { class: "f-f" + (i % 6) }, [
                      el("td", { class: "f-off" }, "@" + f.off),
                      el("td", { class: "f-name" }, f.name),
                      el("td", { class: "f-val" }, f.fmt ? f.fmt(f.value) : String(f.value)),
                    ]),
                  ];
                  if (f.bits)
                    f.bits.forEach((b) =>
                      rows.push(
                        el("tr", { class: "bitrow" }, [
                          el("td", { class: "f-off" }, "[" + b.range + "]"),
                          el("td", { class: "f-name" }, "· " + b.name),
                          el("td", { class: "f-val" }, String(b.value)),
                        ])
                      )
                    );
                  return rows;
                })
              ),
            ]),
            el("div", { class: "enc" }, `encrypted payload · ${d.encrypted.length}B`),
            el("div", { class: "enc-hex" }, d.encryptedHex || "∅"),
          ])
        : el("p", { class: "warn" }, d.reason),

      el("div", { class: "section-title" }, "MESHTASTIC DATA"),
      el("div", { class: "keyrow" }, [
        el("span", { class: "keylbl" }, "channel key"),
        el("input", { class: "keyin", spellcheck: "false", bind: [ui, "key"] }),
      ]),
      dataView(p),
      el("p", { class: "todo" }, "// edit · craft · replay: next"),
    ]);
  });
}

// Reads the tracked decode for this packet — subscribes, so it updates when the
// decode lands or the key changes. No version counter.
function dataView(p) {
  const r = dec[p.id];
  if (!r) return el("p", { class: "dim" }, "decrypting…");
  if (r.mode === "enc") return el("p", { class: "warn" }, "encrypted — no matching key");
  if (r.mode === "bytes")
    return el("div", {}, [el("p", { class: "dim" }, "raw plaintext:"), jsonTree(r.plain)]);
  return el("div", {}, [
    el("div", { class: "badge badge-" + r.mode }, r.mode === "schema" ? "schema" : "schema-less"),
    jsonTree(r.data),
  ]);
}

// --- tool: log ---------------------------------------------------------------
function logTab() {
  return el("div", { class: "logview" }, () =>
    ui.logs.length ? el("pre", {}, () => ui.logs.join("\n")) : el("p", { class: "empty" }, "no logs")
  );
}

const TOOLS = [nodeBlastTool];

const TABS = {
  analyzer: { label: "packet analyzer", view: analyzerTab },
  ...Object.fromEntries(TOOLS.map((t) => [t.id, { label: t.label, view: t.view }])),
  log: { label: "log", view: logTab },
};

function main() {
  return el("div", { class: "main" }, [
    el(
      "div",
      { class: "tabbar" },
      Object.entries(TABS).map(([k, t]) =>
        el("button", { class: () => "tab" + (ui.tab === k ? " active" : ""), onclick: () => (ui.tab = k) }, t.label)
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
      el("span", { class: () => "link link-" + ui.status }, () => "● " + ui.status),
    ]),
    el("div", { class: "layout" }, [sidebar(), main()]),
  ]);
