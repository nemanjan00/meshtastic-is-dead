// Node Blast — web UI, co-located with its device code (node_blast.h/.cpp).
// A tool exports a panel descriptor { id, label, view }; app.js registers it as
// a tab. Uses the shared client lib to talk to the device (same commands as
// serial/display).

import { state, el, when } from "@nemanjan00/qrp";
import { api, parseKeyB64, parseNodeId } from "../../web/src/client.js";  // shared transport (HTTP or USB serial) + input parsers
import { nodePicker } from "../../web/src/nodepicker.js";  // searchable node-db typeahead
import { pref } from "../../web/app.js";  // Simplified/Advanced mode (import cycle safe — render-time)


const nb = state({
  names:
    "Never gonna give you up\nNever gonna let you down\nNever gonna run around and desert you\n" +
    "Never gonna make you cry\nNever gonna say goodbye\nNever gonna tell a lie and hurt you",
  short: "RICK",
  interval: 500,
  from: "",
  channel: 8,
  key: "AQ==",
  wantResp: false,
  running: false,
  status: "",
});

// Channel/key registry for the picker — fetched from the device (same store the
// Channels/Keys editors use), so picking a channel prefills its hash + key.
const picker = state({ channels: [], keys: [] });
function loadPicker() {
  api.getChannels().then((c) => (picker.channels = c.channels || [])).catch(() => {});
  api.getKeys().then((k) => (picker.keys = k.keys || [])).catch(() => {});
}
loadPicker();
function pickChannel(idx) {
  const c = picker.channels[idx];
  if (!c) return; // "(custom)"
  nb.channel = c.hash || 0;
  const key = picker.keys.find((k) => k.id === c.key_id);
  nb.key = key && key.psk && key.psk.length ? btoa(String.fromCharCode(...key.psk)) : "AQ==";
}

async function start() {
  // Firmware nanopb caps names at 40 chars / 64 entries.
  const names = nb.names.split("\n").map((s) => s.trim().slice(0, 40)).filter(Boolean).slice(0, 64);
  if (!names.length) { nb.status = "need at least one name"; return; }
  let key;
  try { key = parseKeyB64(nb.key); } catch (e) { nb.status = e.message; return; }
  // Empty base id = random (intended); a NON-empty typo must not silently blast from 0.
  const from = parseNodeId(nb.from);
  if (nb.from && from == null) { nb.status = "base id: not hex (leave blank for random)"; return; }
  const interval = Math.max(20, nb.interval | 0);  // floor so a 0/typo can't hot-loop TX
  nb.status = "";
  try {
    await api.nodeBlast({
      names,
      short_name: nb.short,
      from: from || 0,  // 0 => device picks a random high-bit id
      interval_ms: interval,
      count: 0,
      channel: nb.channel | 0,
      key,
      want_response: nb.wantResp,
    });
    nb.running = true;
  } catch (e) { nb.status = "send failed: " + (e && e.message ? e.message : e); }
}

async function stop() {
  await api.nodeBlast({ stop: true });
  nb.running = false;
}

function view() {
  return el("div", { class: "blast" }, [
    el("div", { class: "section-title" }, "NODE BLAST"),
    el("p", { class: "dim" }, "one node name per line — each is a distinct spoofed NodeInfo"),
    el("textarea", { class: "blast-names", rows: "8", spellcheck: "false", bind: [nb, "names"] }),
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "short"),
      el("input", { class: "blast-in sm", bind: [nb, "short"] }),
      el("span", { class: "keylbl" }, "interval ms"),
      el("input", { class: "blast-in sm", bind: [nb, "interval"] }),
      el("span", { class: "keylbl" }, "base id hex"),
      el("input", { class: "blast-in sm", placeholder: "random", bind: [nb, "from"] }),
    ]),
    // Spoof an EXISTING node's id: pick it from the mesh instead of typing hex.
    nodePicker(nb, "from", { label: "spoof id from node db", chanField: "channel", keyField: "key" }),
    el("div", {}, () => el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel"),
      el("select", { class: "blast-in", onchange: (e) => pickChannel(+e.target.value) }, [
        el("option", { value: "-1" }, "(custom)"),
        ...picker.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
      ]),
      el("button", { class: "btn", onclick: loadPicker, title: "reload channels" }, "↻"),
    ])),
    // Advanced only: the channel dropdown above already prefills hash + key.
    when(() => pref.advanced, () => el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel hash"),
      el("input", { class: "blast-in sm", bind: [nb, "channel"] }),
      el("span", { class: "keylbl" }, "key (base64)"),
      el("input", { class: "blast-in", bind: [nb, "key"] }),
    ])),
    el("label", { class: "blast-row", title: "set Data.want_response so hearing nodes reply with their own NodeInfo — harvest the mesh" }, [
      el("input", { type: "checkbox", bind: [nb, "wantResp"] }),
      el("span", { class: "keylbl" }, "want response (make nodes reply)"),
    ]),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (nb.running ? " on" : ""), onclick: start }, "start"),
      el("button", { class: "btn", onclick: stop }, "stop"),
      el("span", { class: () => "blast-stat" + (nb.running ? " on" : "") }, () => nb.status || (nb.running ? "● blasting" : "idle")),
    ]),
  ]);
}

export default { id: "blast", label: "node blast", view };
