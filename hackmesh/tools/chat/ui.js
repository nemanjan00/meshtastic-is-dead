// Chat — web UI, co-located with its device code (chat.h/.cpp).
// Participate on a channel as the device's own identity: LISTEN tunes RX decode,
// SEND transmits text, NODEINFO announces us. The message ring lives ON-DEVICE
// (screen only) — the bus carries the tool's logf() lines, shown below.

import { state, el, when } from "@nemanjan00/qrp";
import { api, parseKeyB64, parseNodeId } from "../../web/src/client.js";  // shared transport (HTTP or USB serial) + input parsers
import { nodePicker } from "../../web/src/nodepicker.js";  // searchable node-db typeahead
import { pref, ui, chatTextMessages, hx, numFromHex } from "../../web/app.js";  // Simplified/Advanced mode + live log + decoded messages + channel-hash 0xNN formatting (import cycle safe — render-time)


const ch = state({
  to: "",        // dest node id (hex); blank = broadcast
  portnum: 1,    // Data portnum (1 = TEXT_MESSAGE_APP; any value allowed)
  text: "",
  channel: 8,
  key: "AQ==",
  directOnly: false, // NODEINFO beacon: hop 0/0 + want_response (direct nodes reply)
  listening: false,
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
  ch.sel = idx;
  const c = picker.channels[idx];
  if (!c) { ch.status = ""; return; } // "(custom)"
  ch.channel = c.hash || 0;
  const key = picker.keys.find((k) => k.id === c.key_id);
  if (key && key.psk && key.psk.length) {
    ch.key = btoa(String.fromCharCode(...key.psk));
    ch.status = "";
  } else {
    ch.key = "AQ==";
    ch.status = "channel key missing — using default key"; // don't silently substitute
  }
}

// Every command carries the full session (channel/key/portnum), so applying it
// (re)tunes the device RX as a side effect — same as the on-device page.
async function post(action, text) {
  let key;
  try { key = parseKeyB64(ch.key); } catch (e) { ch.status = e.message; return false; }
  // Empty "to" = broadcast; a non-empty typo must not silently DM node id 0.
  let to = 0;
  if (ch.to) { const t = parseNodeId(ch.to); if (t == null) { ch.status = "to: not hex (leave blank for broadcast)"; return false; } to = t; }
  ch.status = "";
  try {
    await api.chat({
      action,
      channel: ch.channel | 0,
      key,
      portnum: Math.max(0, ch.portnum | 0),
      to,
      text: text || "",
      direct_only: !!ch.directOnly,
    });
    return true;
  } catch (e) { ch.status = "send failed: " + (e && e.message ? e.message : e); return false; }
}

async function applyListen() { if (await post(0)) ch.listening = true; }
async function announce() { if (await post(2)) ch.status = "nodeinfo announced ✓"; }
async function send() {
  const text = ch.text.trim().slice(0, 199);  // nanopb text[200]
  if (!text) { ch.status = "empty message"; return; }
  if (await post(1, text)) { ch.text = ""; ch.status = "sent ✓"; }
}

// Live tail of this tool's device log lines (the bus LOG stream). Incoming
// chat messages are NOT on it — they only render on the device screen.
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
    el("div", { class: "section-title" }, "CHAT"),
    el("p", { class: "dim" }, "join a channel as the device's own identity — listen, send text, announce NodeInfo (any portnum, not just text)"),
    el("div", { class: "toolcfg" }, [
      el("div", {}, () => el("div", { class: "blast-row" }, [
        el("span", { class: "keylbl" }, "channel"),
        el("select", { class: "blast-in", value: () => String(ch.sel), onchange: (e) => pickChannel(+e.target.value) }, [
          el("option", { value: "-1" }, "(custom)"),
          ...picker.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
        ]),
        el("button", { class: "btn", onclick: loadPicker, title: "reload channels" }, "↻"),
        el("span", { class: "warn" }, () => picker.err),
      ])),
      // Advanced only: the channel dropdown above already prefills hash + key.
      when(() => pref.advanced, () => el("div", { class: "blast-row" }, [
        el("span", { class: "keylbl" }, "channel hash"),
        el("input", { class: "blast-in sm", spellcheck: "false", value: () => "0x" + hx(ch.channel & 0xff, 2),
          onchange: (e) => { const v = numFromHex(e.target.value); if (v !== null) ch.channel = v & 0xff; } }),
        el("span", { class: "keylbl" }, "key (base64)"),
        el("input", { class: "blast-in", bind: [ch, "key"] }),
      ])),
      el("div", { class: "blast-row" }, [
        el("span", { class: "keylbl" }, "portnum (1 = text)"),
        el("input", { class: "blast-in sm", bind: [ch, "portnum"] }),
        el("span", { class: "keylbl" }, "to hex"),
        el("input", { class: "blast-in sm", placeholder: "broadcast", spellcheck: "false", bind: [ch, "to"] }),
      ]),
      // DM a specific node: pick it from the mesh instead of typing hex.
      nodePicker(ch, "to", { label: "dm a node from db", chanField: "channel", keyField: "key" }),
      el("label", { class: "blast-row", title: "NODEINFO beacon: hop 0/0 (only direct nodes hear it) + want_response (they reply with their own NodeInfo)" }, [
        el("input", { type: "checkbox", bind: [ch, "directOnly"] }),
        el("span", { class: "keylbl" }, "direct-only announce beacon (nodes reply)"),
      ]),
    ]),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (ch.listening ? " on" : ""), onclick: applyListen }, "apply & listen"),
      el("button", { class: "btn", onclick: announce, title: "announce our NodeInfo on this channel" }, "announce nodeinfo"),
      el("span", { class: () => "blast-stat" + (ch.listening ? " on" : "") }, () => ch.status || (ch.listening ? "● listening" : "idle")),
    ]),
    el("div", { class: "msgbar" }, [
      el("input", { class: "msg-in", placeholder: "message — Enter to send", spellcheck: "false", bind: [ch, "text"],
        onkeydown: (e) => { if (e.key === "Enter" && !e.shiftKey) { e.preventDefault(); send(); } } }),
      el("button", { class: "btn go", onclick: send }, "send"),
    ]),
    el("div", { class: "section-title" }, "MESSAGES"),
    // Rendered from the analyzer's decoded packet stream (TEXT_MESSAGE_APP on this
    // channel) — needs the channel key in the keyring to decrypt. Reactive: re-runs
    // as packets arrive / decode. Direct arg of el() so qrp doesn't stringify it.
    el("div", { class: "chatlog" }, () => {
      const msgs = chatTextMessages(ch.channel).slice(-80);
      if (!msgs.length) return el("p", { class: "dim" }, "no text messages decoded on this channel yet (needs its key in the keyring)");
      return el("div", {}, msgs.map((m) => el("div", { class: "chatmsg" + (m.mine ? " mine" : "") }, [
        el("span", { class: "chatwho" }, m.mine ? "me" : m.name),
        el("span", { class: "chattxt" }, m.text),
      ])));
    }),
    el("div", { class: "section-title" }, "DEVICE LOG"),
    logTail("chat:"),
  ]);
}

export default { id: "chat", label: "chat", view };
