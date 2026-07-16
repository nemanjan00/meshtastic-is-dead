// hackmesh dashboard — Meshtastic multitool.
//
// Layout (VSCode/Binary Ninja flavour): topbar, a left sidebar of live
// streaming packets, and a main area of tool tabs. First tool: the packet
// analyzer — Kaitai-style RF-wrapper dissection + a JSON-tree protobuf viewer.

import { state, el, mount, when, list } from "@nemanjan00/qrp";
import { dissect } from "./src/rfwrapper.js";
import { jsonTree } from "./src/jsontree.js";
import { hexView } from "./src/hexview.js";
import { decrypt } from "./src/meshcrypto.js";
import { decodeData, Envelope } from "./src/meshschema.js";
import { decodeRaw } from "./src/protobuf.js";
import nodeBlastTool from "../tools/node_blast/ui.js";

const DIR = { 1: "RX", 2: "TX" };
let seq = 0;

const ui = state({
  status: "connecting",
  tab: "analyzer",
  packets: [], // oldest..newest; rendered newest-first
  selectedId: null,
  key: "AQ==", // channel key (base64); "AQ==" = default public channel
  region: null,
  modem: null,
  logs: [],
});

// Decrypt + decode cache, keyed by `${packetId}:${channelKey}`. Meshtastic Data
// is schema-decoded (named fields); on failure we fall back to the schema-less
// raw decoder, then to bytes. Encrypted frames we can't decode still keep their
// fully-dissected header — nothing is dropped.
const decodeCache = state({});

export function ensureDecode(p, d) {
  if (!d.ok) return { status: "nohdr" };
  const ck = `${p.id}:${ui.key}`;
  if (decodeCache[ck]) return decodeCache[ck];

  decodeCache[ck] = { status: "pending" };
  const hdr = Object.fromEntries(d.header.map((f) => [f.name, f.value]));
  (async () => {
    try {
      const plain = await decrypt(d.encrypted, { id: hdr.id, from: hdr.from }, ui.key);
      let data;
      let mode;
      try {
        data = decodeData(plain);
        mode = "schema";
      } catch {
        try {
          data = decodeRaw(plain);
          mode = "raw";
        } catch {
          data = null;
          mode = "bytes";
        }
      }
      decodeCache[ck] = { status: "done", mode, data, plain };
    } catch (e) {
      decodeCache[ck] = { status: "error", error: String(e) };
    }
  })();
  return decodeCache[ck];
}

export function addFrame(frame, meta) {
  const p = { id: ++seq, ...frame, ...(meta || {}) };
  ui.packets = [...ui.packets.slice(-499), p];
  if (ui.selectedId === null) ui.selectedId = p.id;
  return p;
}

const selected = () => ui.packets.find((p) => p.id === ui.selectedId) || null;

export { ui };
export { Envelope, NodeBlast } from "./src/meshschema.js"; // re-export for headless tests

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
    if (typeof e.data === "string") return; // no untyped text frames anymore
    // Every message is a typed protobuf hackmesh.Envelope.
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

// The exact frame from meshtastic-js/examples/decode.js, so the analyzer is
// usable before a radio is wired. Metadata is fabricated (flagged `sample`).
function loadSample() {
  const hex = "FFFFFFFF6DE3CE51EDCAC8AD631F006D24566D2A6F94A1D91DAD";
  const bytes = new Uint8Array(hex.match(/../g).map((h) => parseInt(h, 16)));
  addFrame(
    { direction: 1, timestampMs: 0, payload: bytes, rssi: -42, snr: 6.5, frequency: 869525000, preset: 0 },
    { sample: true }
  );
}

// --- sidebar: streaming packets ----------------------------------------------
function sidebar() {
  return el("div", { class: "sidebar" }, [
    el("div", { class: "pane-head" }, [
      el("span", {}, () => `packets · ${ui.packets.length}`),
      el("button", { class: "btn", onclick: loadSample }, "sample"),
    ]),
    el(
      "div",
      { class: "packet-list" },
      list(
        () => [...ui.packets].reverse(),
        (p) => p.id,
        (p) =>
          el(
            "div",
            {
              class: () =>
                "packet" +
                (p.id === ui.selectedId ? " sel" : "") +
                (p.sample ? " sample" : ""),
              onclick: () => (ui.selectedId = p.id),
            },
            [
              el("span", { class: "pk-dir dir-" + (DIR[p.direction] || "x") }, DIR[p.direction] || "?"),
              el("span", { class: "pk-len" }, p.payload.length + "B"),
              el("span", { class: "pk-rssi" }, p.rssi + "dBm"),
            ]
          )
      )
    ),
  ]);
}

// --- tool: packet analyzer ---------------------------------------------------
function analyzerTab() {
  return el("div", { class: "analyzer" }, () => {
    const p = selected();
    if (!p) return el("p", { class: "empty" }, "select a packet");
    const d = dissect(p.payload);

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
      dataView(p, d),
      el("p", { class: "todo" }, "// edit · craft · replay: next"),
    ]);
  });
}

// The decrypted + decoded Meshtastic Data (schema-named), with graceful
// fallback to the schema-less tree, then raw bytes.
function dataView(p, d) {
  const dec = ensureDecode(p, d);
  if (dec.status === "nohdr") return el("p", { class: "warn" }, "no header to decrypt");
  if (dec.status === "pending") return el("p", { class: "dim" }, "decrypting…");
  if (dec.status === "error") return el("p", { class: "warn" }, dec.error);
  if (dec.mode === "bytes" || !dec.data)
    return el("div", {}, [
      el("p", { class: "dim" }, "not decodable with this key — raw plaintext:"),
      jsonTree(dec.plain),
    ]);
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

// Tool panels live with their device code in tools/<name>/ui.js. Register them
// here (add a tool = drop its folder + one import line).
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
        el(
          "button",
          { class: () => "tab" + (ui.tab === k ? " active" : ""), onclick: () => (ui.tab = k) },
          t.label
        )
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
