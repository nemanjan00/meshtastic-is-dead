// Squat — web UI, co-located with its device code (squat.h/.cpp).
// Preemptive dedup poisoning (docs/routing-forgery.md): every heard packet is
// instantly re-sent with a GARBAGE payload but the IDENTICAL (from, id). Relays
// record (from,id) in PacketHistory pre-decrypt, so when the real packet
// arrives a moment later it's dropped as a dupe. No key needed at all.

import { state, el } from "@nemanjan00/qrp";
import { api, parseNodeId } from "../../web/src/client.js";  // shared transport (HTTP or USB serial) + input parsers
import { nodePicker } from "../../web/src/nodepicker.js";  // searchable node-db typeahead
import { ui } from "../../web/app.js";  // live log (import cycle safe — render-time)


const sq = state({
  victim: "",    // only squat packets FROM this node (blank = all)
  dmsOnly: false, // leave broadcasts alone
  running: false,
  status: "",
});

async function start() {
  // Blank victim = all nodes (intended); a non-empty typo must not silently filter to id 0.
  let victim = 0;
  if (sq.victim) { const v = parseNodeId(sq.victim); if (v == null) { sq.status = "victim: not hex (leave blank for all)"; return; } victim = v; }
  if (!window.confirm("Start squatting?\nSuppresses message propagation for matched packets network-wide. Only on a mesh you are authorized to test.")) return;
  sq.status = "";
  try {
    await api.squat({ victim, dms_only: !!sq.dmsOnly });
    sq.running = true;
  } catch (e) { sq.status = "send failed: " + (e && e.message ? e.message : e); }
}

async function stop() {
  try {
    await api.squat({ stop: true });
    sq.running = false; // only on success — a failed stop keeps the honest "running" state
  } catch (e) { sq.status = "stop failed: " + (e && e.message ? e.message : e); }
}

// Live tail of this tool's device log lines (the bus LOG stream) — squat
// logf()s a running packet count, so this doubles as the activity feed.
function logTail(prefix) {
  return el("div", {}, () => {
    const lines = ui.logs.filter((l) => l.text.startsWith(prefix)).slice(-25);
    if (!lines.length) return el("p", { class: "dim" }, "no " + prefix + " log lines yet");
    return el("div", { class: "console", style: "max-height:11rem" },
      lines.map((l) => el("div", { class: "logline" }, [el("span", { class: "log-msg" }, l.text)])));
  });
}

function view() {
  return el("div", { class: "blast" }, [
    el("div", { class: "section-title" }, "SQUAT"),
    el("p", { class: "dim" }, "relays dedup by (from,id) before decrypting; we re-send the header first, the real packet dies as a dupe — message suppression with no key at all"),
    nodePicker(sq, "victim", { label: "victim from node db" }),
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "victim hex"),
      el("input", { class: "blast-in", placeholder: "(all — packets FROM them)", spellcheck: "false", bind: [sq, "victim"] }),
    ]),
    el("label", { class: "blast-row", title: "only squat DMs; broadcasts propagate normally" }, [
      el("input", { type: "checkbox", bind: [sq, "dmsOnly"] }),
      el("span", { class: "keylbl" }, "DMs only (leave broadcasts alone)"),
    ]),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (sq.running ? " on" : ""), onclick: start }, "start squat"),
      el("button", { class: "btn", onclick: stop }, "stop"),
      el("span", { class: () => "blast-stat" + (sq.running ? " on" : "") }, () => sq.status || (sq.running ? "● squatting" : "idle")),
    ]),
    el("div", { class: "section-title" }, "ACTIVITY (device log)"),
    logTail("squat:"),
  ]);
}

export default { id: "squat", label: "squat", view };
