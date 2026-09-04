// Node Blast — web UI, co-located with its device code (node_blast.h/.cpp).
// A tool exports a panel descriptor { id, label, view }; app.js registers it as
// a tab. Uses the shared client lib to talk to the device (same commands as
// serial/display).

import { state, el, when } from "@nemanjan00/qrp";
import { api, parseKeyB64, parseNodeId } from "../../web/src/client.js";  // shared transport (HTTP or USB serial) + input parsers
import { nodePicker } from "../../web/src/nodepicker.js";  // searchable node-db typeahead
import { pref, hx, numFromHex } from "../../web/app.js";  // Simplified/Advanced mode + channel-hash 0xNN formatting (import cycle safe — render-time)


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
  sel: -1, // channel-picker selection, so a re-render can't snap back to "(custom)"
});

// Channel/key registry for the picker — fetched from the device (same store the
// Channels/Keys editors use), so picking a channel prefills its hash + key.
// Re-run on every tab activation (view) so Settings edits propagate.
const picker = state({ channels: [], keys: [], err: "" });
function loadPicker() {
  Promise.all([api.getChannels(), api.getKeys()])
    .then(([c, k]) => {
      picker.channels = c.channels || [];
      picker.keys = k.keys || [];
      picker.err = "";
    })
    .catch(() => { picker.err = "channel/key fetch failed"; });
}
loadPicker();
function pickChannel(idx) {
  nb.sel = idx;
  const c = picker.channels[idx];
  if (!c) { nb.status = ""; return; } // "(custom)"
  nb.channel = c.hash || 0;
  const key = picker.keys.find((k) => k.id === c.key_id);
  if (key && key.psk && key.psk.length) {
    nb.key = btoa(String.fromCharCode(...key.psk));
    nb.status = "";
  } else {
    nb.key = "AQ==";
    nb.status = "channel key missing — using default key"; // don't silently substitute
  }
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
  if (!window.confirm("Blast spoofed nodes on-air?\nEvery hearing node's list fills with the fake names. Only on a mesh you are authorized to test.")) return;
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
  try {
    await api.nodeBlast({ stop: true });
    nb.running = false; // only on success — a failed stop keeps the honest "running" state
  } catch (e) { nb.status = "stop failed: " + (e && e.message ? e.message : e); }
}

function view() {
  loadPicker(); // tab activation — pick up channel/key edits made in Settings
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
      el("select", { class: "blast-in", value: () => String(nb.sel), onchange: (e) => pickChannel(+e.target.value) }, [
        el("option", { value: "-1" }, "(custom)"),
        ...picker.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
      ]),
      el("button", { class: "btn", onclick: loadPicker, title: "reload channels" }, "↻"),
      el("span", { class: "warn" }, () => picker.err),
    ])),
    // Advanced only: the channel dropdown above already prefills hash + key.
    when(() => pref.advanced, () => el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel hash"),
      el("input", { class: "blast-in sm", spellcheck: "false", value: () => "0x" + hx(nb.channel & 0xff, 2),
        onchange: (e) => { const v = numFromHex(e.target.value); if (v !== null) nb.channel = v & 0xff; } }),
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
