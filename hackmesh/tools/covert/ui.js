// Covert — web UI, co-located with its device code (covert.h/.cpp).
// Two hackmesh nodes talk OVER a foreign mesh they aren't part of. Mirrors the
// on-device method picker: "Covert DM" (PKI-shaped DMs between a borrowed pair,
// no mesh key) vs "Stego telemetry" (text in an unknown protobuf field of a
// normal channel-encrypted telemetry broadcast). The message ring lives
// ON-DEVICE (screen only) — the bus carries the tool's logf() lines, shown below.

import { state, el, when } from "@nemanjan00/qrp";
import { api, parseKeyB64, parseNodeId } from "../../web/src/client.js";  // shared transport (HTTP or USB serial) + input parsers
import { nodePicker } from "../../web/src/nodepicker.js";  // searchable node-db typeahead
import { pref, ui, hx, numFromHex } from "../../web/app.js";  // Simplified/Advanced mode + live log + channel-hash 0xNN formatting (import cycle safe — render-time)


const cv = state({
  stego: false,  // false = Covert DM (borrowed pair); true = stego telemetry (broadcast)
  from: "",      // DM: borrowed sender X · stego: optional sender (blank = random)
  to: "",        // DM only: borrowed "recipient" Y the mesh floods
  key: "",       // DM: A–B shared key (NOT the mesh PSK) · stego: mesh channel PSK
  channel: 8,    // stego: mesh channel hash
  text: "",
  listening: false,
  status: "",
  sel: -1, // channel-picker selection (stego), so a re-render can't snap back to "(custom)"
});

// Channel/key registry for the stego picker — fetched from the device (same
// store the Channels/Keys editors use); picking a channel prefills hash + key.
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
  cv.sel = idx;
  const c = picker.channels[idx];
  if (!c) { cv.status = ""; return; } // "(custom)"
  cv.channel = c.hash || 0;
  const key = picker.keys.find((k) => k.id === c.key_id);
  if (key && key.psk && key.psk.length) {
    cv.key = btoa(String.fromCharCode(...key.psk));
    cv.status = "";
  } else {
    cv.key = "AQ==";
    cv.status = "channel key missing — using default key"; // don't silently substitute
  }
}

async function post(action, text) {
  let key;
  try { key = parseKeyB64(cv.key); } catch (e) { cv.status = e.message; return false; }
  if (!cv.stego) {
    // The device rejects a half-set pair ("covert: need borrowed from/to + shared key").
    const from = parseNodeId(cv.from), to = parseNodeId(cv.to);
    if (from == null || to == null) { cv.status = "pick the borrowed pair (send-as + to nodes)"; return false; }
    if (from === to) { cv.status = "send-as and to must be two different nodes"; return false; }
    if (!key.length) { cv.status = "need the shared key (yours, NOT the mesh PSK)"; return false; }
    cv.status = "";
    try {
      await api.covert({ action, from, to, key, mode: 0, text: text || "" });
      return true;
    } catch (e) { cv.status = "send failed: " + (e && e.message ? e.message : e); return false; }
  }
  // Stego: broadcast on a mesh channel; sender optional (blank = random per msg).
  let from = 0;
  if (cv.from) { const f = parseNodeId(cv.from); if (f == null) { cv.status = "send-as: not hex (leave blank for random)"; return false; } from = f; }
  cv.status = "";
  try {
    await api.covert({ action, from, to: 0, key, mode: 1, channel: cv.channel | 0, text: text || "" });
    return true;
  } catch (e) { cv.status = "send failed: " + (e && e.message ? e.message : e); return false; }
}

async function applyListen() { if (await post(0)) cv.listening = true; }
async function send() {
  const text = cv.text.trim().slice(0, 199);  // nanopb text cap
  if (!text) { cv.status = "empty message"; return; }
  if (await post(1, text)) { cv.text = ""; cv.status = "sent ✓"; }
}

// Live tail of this tool's device log lines (the bus LOG stream). Incoming
// covert messages are NOT on it — they only render on the device screen.
function logTail(prefix) {
  return el("div", {}, () => {
    const lines = ui.logs.filter((l) => l.text.startsWith(prefix)).slice(-25);
    if (!lines.length) return el("p", { class: "dim" }, "no " + prefix + " log lines yet");
    return el("div", { class: "console", style: "max-height:11rem" },
      lines.map((l) => el("div", { class: "logline" }, [el("span", { class: "log-msg" }, l.text)])));
  });
}

function view() {
  loadPicker(); // tab activation — pick up channel/key edits made in Settings
  return el("div", { class: "blast" }, [
    el("div", { class: "section-title" }, "COVERT"),
    el("p", { class: "dim" }, "talk OVER a foreign mesh you aren't part of — two hackmesh peers share a key and hide in its traffic"),
    el("div", { class: "toolcfg" }, [
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "method"),
      el("select", { class: "blast-in", value: () => (cv.stego ? "1" : "0"), onchange: (e) => { cv.stego = e.target.value === "1"; cv.status = ""; } }, [
        el("option", { value: "0" }, "Covert DM - borrowed pair (no mesh key)"),
        el("option", { value: "1" }, "Stego telemetry - broadcast (mesh key)"),
      ]),
    ]),
    // Each method shows only its own fields (same split as the device page).
    when(() => cv.stego,
      () => el("div", {}, [
        el("p", { class: "dim" }, "text hides in an unknown protobuf field of normal-looking telemetry: every decoder skips it silently, every relay floods it. Steganographic, not encrypted - needs the key."),
        el("div", {}, () => el("div", { class: "blast-row" }, [
          el("span", { class: "keylbl" }, "channel"),
          el("select", { class: "blast-in", value: () => String(cv.sel), onchange: (e) => pickChannel(+e.target.value) }, [
            el("option", { value: "-1" }, "(custom)"),
            ...picker.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
          ]),
          el("button", { class: "btn", onclick: loadPicker, title: "reload channels" }, "↻"),
          el("span", { class: "warn" }, () => picker.err),
        ])),
        // Advanced only: the channel dropdown above already prefills the hash.
        when(() => pref.advanced, () => el("div", { class: "blast-row" }, [
          el("span", { class: "keylbl" }, "channel hash"),
          el("input", { class: "blast-in sm", spellcheck: "false", value: () => "0x" + hx(cv.channel & 0xff, 2),
            onchange: (e) => { const v = numFromHex(e.target.value); if (v !== null) cv.channel = v & 0xff; } }),
        ])),
        // Optional borrowed sender; picking a node also prefills the channel +
        // mesh key it was heard on (the stego packet must match them).
        nodePicker(cv, "from", { label: "send as (random if unset)", chanField: "channel", keyField: "key" }),
        el("div", { class: "blast-row" }, [
          el("span", { class: "keylbl" }, "mesh PSK (base64)"),
          el("input", { class: "blast-in", placeholder: "AQ==", spellcheck: "false", bind: [cv, "key"] }),
        ]),
      ]),
      () => el("div", {}, [
        el("p", { class: "dim" }, "DMs ride channel 0 between two nodes the mesh KNOWS - relays flood them unread; the real endpoints drop them as key-mismatch noise. No mesh key needed."),
        // No chanField/keyField here: the shared key is OURS, not the mesh PSK.
        nodePicker(cv, "from", { label: "send as (borrowed node, known to their mesh)" }),
        nodePicker(cv, "to", { label: "to (borrowed node they flood DMs to)" }),
        el("div", { class: "blast-row" }, [
          el("span", { class: "keylbl" }, "shared key (base64)"),
          el("input", { class: "blast-in", placeholder: "yours, NOT the mesh PSK", spellcheck: "false", bind: [cv, "key"] }),
        ]),
      ])),
    ]),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (cv.listening ? " on" : ""), onclick: applyListen }, "apply & listen"),
      el("span", { class: () => "blast-stat" + (cv.listening ? " on" : "") }, () => cv.status || (cv.listening ? "● listening" : "idle")),
    ]),
    el("div", { class: "msgbar" }, [
      el("input", { class: "msg-in", placeholder: "message — Enter to send", spellcheck: "false", bind: [cv, "text"],
        onkeydown: (e) => { if (e.key === "Enter" && !e.shiftKey) { e.preventDefault(); send(); } } }),
      el("button", { class: "btn go", onclick: send }, "send"),
    ]),
    el("div", { class: "section-title" }, "DEVICE LOG"),
    logTail("covert:"),
    el("p", { class: "dim" }, "incoming messages render on the device screen only — the bus carries the tool's log lines, not the chat history"),
  ]);
}

export default { id: "covert", label: "covert", view };
