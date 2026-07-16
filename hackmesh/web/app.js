// hackmesh dashboard — Meshtastic multitool.
//
// Layout: topbar, a left sidebar of live streaming packets (filterable +
// scroll-virtualized), and a main area of tool tabs. Packet analyzer first.
//
// Data flow: decode-at-ingest. Each arriving frame is dissected (header) and
// decoded (decrypt+protobuf) once; the result (hdr, portnum, decoded) is stored
// ON the packet, and NodeInfo populates a node-name registry. Filtering is a
// SINGLE derived pass (one effect → filteredView), never per-row. The sidebar
// windows filteredView by scrollTop (true virtualization): render ~viewport
// rows, scroll to all of history.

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
  // filters (single derived pass, not per-row)
  filterFrom: "",
  filterChannel: "",
  filterType: "", // portnum substring (needs decode)
  filterQ: "", // free text over from/to hex + node name
  viewCount: 0, // size of filteredView (reactive signal it changed)
  decodeVersion: 0, // bumped when decodes land / new packets flush
});

const byId = new Map(); // id -> packet (O(1) selection, no array scan)
const nodes = new Map(); // fromId -> { long, short } from NodeInfo (name registry)

// Distinct value sets seen decode under the current key — SELECT DISTINCT, not
// GROUP BY COUNT. Presence maps; the filter dropdowns render from their keys.
// Reassigned only on first sighting of a value (bounded number of reassigns).
const seen = state({ portnums: {}, nodes: {} });

const hv = (d, name) => {
  const f = d.header.find((x) => x.name === name);
  return f ? f.value : 0;
};

const nodeIdStr = (id) => "!" + (id >>> 0).toString(16).padStart(8, "0");

// Decode a packet and store EVERYTHING on it — full decode included (p.dec).
// No cache, no eviction, no key-staleness: the decode is just a field. Worst
// case ~120 MB of packets, fine on target. Also populate the distinct value
// sets + name registry. Undecodable-under-key contributes nothing to the sets.
async function decodePacket(p, d, key) {
  try {
    const plain = await decrypt(d.encrypted, { id: hv(d, "id"), from: hv(d, "from") }, key);
    try {
      p.dec = { mode: "schema", data: decodeData(plain) };
    } catch {
      try {
        p.dec = { mode: "raw", data: decodeRaw(plain) };
      } catch {
        p.dec = { mode: "bytes", plain };
      }
    }
    const pn = p.dec.data && typeof p.dec.data.portnum === "string" ? p.dec.data.portnum : null;
    p.portnum = pn;
    if (pn) {
      if (!seen.portnums[pn]) seen.portnums = { ...seen.portnums, [pn]: 1 };
      if (pn === "NODEINFO_APP" && p.dec.data.payload && p.dec.data.payload.long_name)
        nodes.set(hv(d, "from") >>> 0, { long: p.dec.data.payload.long_name, short: p.dec.data.payload.short_name });
    }
    const nid = nodeIdStr(hv(d, "from"));
    if (!seen.nodes[nid]) seen.nodes = { ...seen.nodes, [nid]: 1 };
  } catch {
    p.dec = { mode: "enc" }; // no matching key
    p.portnum = null;
  }
  scheduleFlush();
}

// Batch ingest: a burst becomes one reassign + one bump, not one per packet.
let inbox = [];
let flushScheduled = false;
function scheduleFlush() {
  if (flushScheduled) return;
  flushScheduled = true;
  const run = () => {
    flushScheduled = false;
    if (inbox.length) {
      ui.packets = ui.packets.concat(inbox);
      inbox = [];
    }
    ui.decodeVersion++;
  };
  if (typeof requestAnimationFrame === "function") requestAnimationFrame(run);
  else queueMicrotask(run);
}

export function addFrame(frame, meta) {
  const p = { id: ++seq, ...frame, ...(meta || {}), portnum: null };
  byId.set(p.id, p);
  const d = dissect(p.payload);
  p.hdr = d.ok
    ? { ok: true, from: hv(d, "from"), to: hv(d, "to"), channel: hv(d, "channel") }
    : { ok: false };
  inbox.push(p);
  if (ui.selectedId === null) ui.selectedId = p.id;
  scheduleFlush();
  if (d.ok) decodePacket(p, d, ui.key); // full decode stored on p; d not stored
  return p;
}

const selected = () => byId.get(ui.selectedId) || null;
const nodeLabel = (id) => {
  const n = nodes.get(id >>> 0);
  return n ? n.short || n.long : nodeIdStr(id);
};
const nodeName = (nid) => {
  const n = nodes.get(parseInt(nid.slice(1), 16) >>> 0);
  return n ? `${n.short || n.long} ${nid}` : nid;
};

export { ui };
export { Envelope, NodeBlast } from "./src/meshschema.js"; // re-export for headless tests

// --- filtering: ONE derived pass -> filteredView (newest-first) ---------------
let filteredView = [];
effect(() => {
  const pkts = ui.packets;
  const from = ui.filterFrom.trim();
  const ch = ui.filterChannel.trim();
  const type = ui.filterType.trim().toLowerCase();
  const q = ui.filterQ.trim().toLowerCase();
  const dv = ui.decodeVersion; // dep: re-filter as decodes land
  void dv;
  const wf = from ? parseInt(from.replace(/^!/, ""), 16) >>> 0 : null;
  const wc = ch !== "" ? parseInt(ch) : null;
  const out = [];
  for (let i = pkts.length - 1; i >= 0; i--) {
    const p = pkts[i];
    const h = p.hdr;
    if (wf !== null && (!h.ok || (h.from >>> 0) !== wf)) continue;
    if (wc !== null && !Number.isNaN(wc) && (!h.ok || (h.channel | 0) !== wc)) continue;
    if (type && !(p.portnum || "").toLowerCase().includes(type)) continue;
    if (q) {
      const s = h.ok ? (h.from >>> 0).toString(16) + " " + (h.to >>> 0).toString(16) : "";
      const nn = h.ok ? (nodes.get(h.from >>> 0)?.long || "").toLowerCase() : "";
      if (!s.includes(q) && !nn.includes(q)) continue;
    }
    out.push(p);
  }
  filteredView = out;
  ui.viewCount = out.length;
});

// Key change ⇒ re-derive every packet's fields under the new key (sub-second at
// mesh scale). Clear the distinct sets; decodePacket refills them + p.dec.
let curKey = ui.key;
effect(() => {
  const k = ui.key;
  if (k === curKey) return;
  curKey = k;
  seen.portnums = {};
  seen.nodes = {};
  nodes.clear();
  for (const p of byId.values()) {
    const d = dissect(p.payload);
    if (d.ok) decodePacket(p, d, k);
  }
});

// --- transport ---------------------------------------------------------------
function connect() {
  const ws = new WebSocket(`ws://${location.host}/ws`);
  ws.binaryType = "arraybuffer";
  ws.onopen = () => (ui.status = "connected");
  ws.onclose = () => {
    ui.status = "disconnected";
    setTimeout(connect, 1000);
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

// decode.js sample so the analyzer is usable before a radio is wired.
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
const winFirst = () => Math.max(0, Math.floor(vp.top / ROW_H) - 4);
const winCount = () => Math.ceil((vp.h || 400) / ROW_H) + 8;

function packetRow(p) {
  return el(
    "div",
    {
      class: () => "packet" + (p.id === ui.selectedId ? " sel" : "") + (p.sample ? " sample" : ""),
      onclick: () => (ui.selectedId = p.id),
    },
    [
      el("span", { class: "pk-dir dir-" + (DIR[p.direction] || "x") }, DIR[p.direction] || "?"),
      el("span", { class: "pk-node" }, () => (ui.decodeVersion, p.hdr.ok ? nodeLabel(p.hdr.from) : "?")),
      el("span", { class: "pk-type" }, () =>
        (ui.decodeVersion, p.portnum ? p.portnum.replace("_APP", "") : p.hdr.ok ? "enc" : "—")
      ),
      el("span", { class: "pk-rssi" }, p.rssi + "dBm"),
    ]
  );
}

function sidebar() {
  return el("div", { class: "sidebar" }, [
    el("div", { class: "pane-head" }, [
      el("span", {}, () => `pkts ${ui.viewCount}/${ui.packets.length}`),
      el("button", { class: "btn", onclick: loadSample }, "sample"),
    ]),
    el("div", { class: "filterbar" }, [
      // SELECT DISTINCT: options are the values actually seen decode, not counts.
      el("select", { class: "filt", value: () => ui.filterFrom, onchange: (e) => (ui.filterFrom = e.target.value) }, () => [
        (ui.decodeVersion, el("option", { value: "" }, "node…")),
        ...Object.keys(seen.nodes).map((n) => el("option", { value: n }, nodeName(n))),
      ]),
      el("select", { class: "filt", value: () => ui.filterType, onchange: (e) => (ui.filterType = e.target.value) }, () => [
        (ui.decodeVersion, el("option", { value: "" }, "type…")),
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
        el("div", { style: () => `height:${(ui.viewCount, winFirst()) * ROW_H}px` }),
        list(
          () => {
            const f = winFirst();
            const _ = ui.viewCount; // dep: view changed
            return filteredView.slice(f, f + winCount());
          },
          (p) => p.id,
          packetRow
        ),
        el("div", {
          style: () => {
            const f = winFirst();
            const rendered = Math.min(winCount(), Math.max(0, ui.viewCount - f));
            return `height:${Math.max(0, (ui.viewCount - f - rendered)) * ROW_H}px`;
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

// Reads the decode stored on the packet (produced at ingest / on key change).
function dataView(p) {
  void ui.decodeVersion; // re-render when the decode lands
  const dec = p.dec;
  if (!dec) return el("p", { class: "dim" }, "decrypting…");
  if (dec.mode === "enc") return el("p", { class: "warn" }, "encrypted — no matching key");
  if (dec.mode === "bytes")
    return el("div", {}, [el("p", { class: "dim" }, "raw plaintext:"), jsonTree(dec.plain)]);
  return el("div", {}, [
    el("div", { class: "badge badge-" + dec.mode }, dec.mode === "schema" ? "schema" : "schema-less"),
    jsonTree(dec.data),
  ]);
}

// --- tool: log ---------------------------------------------------------------
function logTab() {
  return el("div", { class: "logview" }, () =>
    ui.logs.length ? el("pre", {}, () => ui.logs.join("\n")) : el("p", { class: "empty" }, "no logs")
  );
}

// Tool panels live with their device code in tools/<name>/ui.js.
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
