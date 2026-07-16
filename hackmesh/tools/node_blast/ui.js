// Node Blast — web UI, co-located with its device code (node_blast.h/.cpp).
// A tool exports a panel descriptor { id, label, view }; app.js registers it as
// a tab. Uses the shared client lib to talk to the device (same commands as
// serial/display).

import { state, el } from "@nemanjan00/qrp";
import { http } from "../../web/src/client.js";

const api = http(""); // same-origin

const nb = state({
  names:
    "Never gonna give you up\nNever gonna let you down\nNever gonna run around and desert you\n" +
    "Never gonna make you cry\nNever gonna say goodbye\nNever gonna tell a lie and hurt you",
  short: "RICK",
  interval: 500,
  from: "",
  channel: 8,
  key: "AQ==",
  running: false,
});

async function start() {
  // Firmware nanopb caps names at 40 chars / 64 entries.
  const names = nb.names.split("\n").map((s) => s.trim().slice(0, 40)).filter(Boolean).slice(0, 64);
  const key = nb.key ? Uint8Array.from(atob(nb.key), (c) => c.charCodeAt(0)) : new Uint8Array(0);
  await api.nodeBlast({
    names,
    short_name: nb.short,
    from: (parseInt(nb.from, 16) || 0) >>> 0,
    interval_ms: nb.interval | 0,
    count: 0,
    channel: nb.channel | 0,
    key,
  });
  nb.running = true;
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
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel hash"),
      el("input", { class: "blast-in sm", bind: [nb, "channel"] }),
      el("span", { class: "keylbl" }, "key (base64)"),
      el("input", { class: "blast-in", bind: [nb, "key"] }),
    ]),
    el("div", { class: "blast-row" }, [
      el("button", { class: () => "btn go" + (nb.running ? " on" : ""), onclick: start }, "start"),
      el("button", { class: "btn", onclick: stop }, "stop"),
      el("span", { class: () => "blast-stat" + (nb.running ? " on" : "") }, () => (nb.running ? "● blasting" : "idle")),
    ]),
  ]);
}

export default { id: "blast", label: "node blast", view };
