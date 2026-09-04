// GhostAck — web UI, co-located with its device code (ghostack.h/.cpp).
// Watches for DMs with want_ack and instantly answers with a forged ACK (false
// delivered ✓) or NAK (false failure) "from the recipient" — the sender stops
// retransmitting and believes the state shown. Forged acks ride the bus TX and
// every forgery is logf()'d, so the log tail below IS the live activity view.

import { state, el, when } from "@nemanjan00/qrp";
import { api, parseKeyB64, parseNodeId } from "../../web/src/client.js";  // shared transport (HTTP or USB serial) + input parsers
import { nodePicker } from "../../web/src/nodepicker.js";  // searchable node-db typeahead
import { pref, ui, hx, numFromHex } from "../../web/app.js";  // Simplified/Advanced mode + live log + channel-hash 0xNN formatting (import cycle safe — render-time)


const ga = state({
  victim: "",    // only ghost DMs addressed TO this node (blank = all)
  nak: false,    // false = ACK (false delivered ✓), true = NAK (false failure)
  channel: 8,
  key: "AQ==",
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
  ga.sel = idx;
  const c = picker.channels[idx];
  if (!c) { ga.status = ""; return; } // "(custom)"
  ga.channel = c.hash || 0;
  const key = picker.keys.find((k) => k.id === c.key_id);
  if (key && key.psk && key.psk.length) {
    ga.key = btoa(String.fromCharCode(...key.psk));
    ga.status = "";
  } else {
    ga.key = "AQ==";
    ga.status = "channel key missing — using default key"; // don't silently substitute
  }
}

async function start() {
  // Blank victim = all DMs (intended); a non-empty typo must not silently filter to id 0.
  let victim = 0;
  if (ga.victim) { const v = parseNodeId(ga.victim); if (v == null) { ga.status = "victim: not hex (leave blank for all)"; return; } victim = v; }
  let key;
  try { key = parseKeyB64(ga.key); } catch (e) { ga.status = e.message; return; }
  if (!window.confirm("Start forging acks?\nEvery want_ack DM gets a forged delivery state from the \"recipient\". Only on a mesh you are authorized to test.")) return;
  ga.status = "";
  try {
    await api.ghostAck({ mode: ga.nak ? 1 : 0, victim, channel: ga.channel | 0, key });
    ga.running = true;
  } catch (e) { ga.status = "send failed: " + (e && e.message ? e.message : e); }
}

async function stop() {
  try {
    await api.ghostAck({ stop: true });
    ga.running = false; // only on success — a failed stop keeps the honest "running" state
  } catch (e) { ga.status = "stop failed: " + (e && e.message ? e.message : e); }
}

// Live tail of this tool's device log lines (the bus LOG stream) — ghostack
// logf()s every forged ack, so this doubles as the activity feed.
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
    el("div", { class: "section-title" }, "GHOST ACK"),
    el("p", { class: "dim" }, "forge delivery confirmations: want_ack DMs get an instant forged ACK/NAK \"from the recipient\" — the sender stops retransmitting whether or not it was heard"),
    nodePicker(ga, "victim", { label: "victim from node db", chanField: "channel", keyField: "key" }),
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "victim hex"),
      el("input", { class: "blast-in", placeholder: "(all — only DMs TO them)", spellcheck: "false", bind: [ga, "victim"] }),
    ]),
    el("label", { class: "blast-row", title: "ACK = false delivered ✓ (sender believes it arrived); NAK = false failure (Routing NO_RESPONSE)" }, [
      el("input", { type: "checkbox", bind: [ga, "nak"] }),
      el("span", { class: "keylbl" }, "NAK mode (false failure; off = false ✓)"),
    ]),
    el("div", {}, () => el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel"),
      el("select", { class: "blast-in", value: () => String(ga.sel), onchange: (e) => pickChannel(+e.target.value) }, [
        el("option", { value: "-1" }, "(custom)"),
        ...picker.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
      ]),
      el("button", { class: "btn", onclick: loadPicker, title: "reload channels" }, "↻"),
      el("span", { class: "warn" }, () => picker.err),
    ])),
    // Advanced only: the channel dropdown above already prefills hash + key.
    when(() => pref.advanced, () => el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel hash"),
      el("input", { class: "blast-in sm", spellcheck: "false", value: () => "0x" + hx(ga.channel & 0xff, 2),
        onchange: (e) => { const v = numFromHex(e.target.value); if (v !== null) ga.channel = v & 0xff; } }),
      el("span", { class: "keylbl" }, "key (base64)"),
      el("input", { class: "blast-in", bind: [ga, "key"] }),
    ])),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (ga.running ? " on" : ""), onclick: start }, "start ghost"),
      el("button", { class: "btn", onclick: stop }, "stop"),
      el("span", { class: () => "blast-stat" + (ga.running ? " on" : "") }, () => ga.status || (ga.running ? (ga.nak ? "● NAK-ing" : "● ACK-ing (false ✓)") : "idle")),
    ]),
    el("div", { class: "section-title" }, "ACTIVITY (device log)"),
    logTail("ghostack:"),
  ]);
}

export default { id: "ghostack", label: "ghost ack", view };
