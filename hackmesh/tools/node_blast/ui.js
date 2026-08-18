// Node Blast — web UI, co-located with its device code (node_blast.h/.cpp).
// A tool exports a panel descriptor { id, label, view }; app.js registers it as
// a tab. Uses the shared client lib to talk to the device (same commands as
// serial/display).

import { state, el } from "@nemanjan00/qrp";
import { http } from "../../web/src/client.js";

const api = http(""); // same-origin

// Name-list presets — pick one to fill the names box. { names, short }.
const PRESETS = {
  Rickroll: {
    short: "RICK",
    names:
      "Never gonna give you up\nNever gonna let you down\nNever gonna run around and desert you\n" +
      "Never gonna make you cry\nNever gonna say goodbye\nNever gonna tell a lie and hurt you",
  },
  "NATO alphabet": {
    short: "NATO",
    names: "Alpha\nBravo\nCharlie\nDelta\nEcho\nFoxtrot\nGolf\nHotel\nIndia\nJuliett\nKilo\nLima\nMike\nNovember\nOscar\nPapa\nQuebec\nRomeo\nSierra\nTango",
  },
  "Numbered nodes": {
    short: "NODE",
    names: Array.from({ length: 24 }, (_, i) => "node-" + (i + 1)).join("\n"),
  },
};

const nb = state({
  names: PRESETS.Rickroll.names,
  short: "RICK",
  interval: 500,
  from: "",
  channel: 8,
  key: "AQ==",
  running: false,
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
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "preset"),
      el("select", { class: "blast-in", onchange: (e) => { const p = PRESETS[e.target.value]; if (p) { nb.names = p.names; nb.short = p.short; } } },
        Object.keys(PRESETS).map((k) => el("option", { value: k }, k))),
    ]),
    el("textarea", { class: "blast-names", rows: "8", spellcheck: "false", bind: [nb, "names"] }),
    el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "short"),
      el("input", { class: "blast-in sm", bind: [nb, "short"] }),
      el("span", { class: "keylbl" }, "interval ms"),
      el("input", { class: "blast-in sm", bind: [nb, "interval"] }),
      el("span", { class: "keylbl" }, "base id hex"),
      el("input", { class: "blast-in sm", placeholder: "random", bind: [nb, "from"] }),
    ]),
    el("div", {}, () => el("div", { class: "blast-row" }, [
      el("span", { class: "keylbl" }, "channel"),
      el("select", { class: "blast-in", onchange: (e) => pickChannel(+e.target.value) }, [
        el("option", { value: "-1" }, "(custom)"),
        ...picker.channels.map((c, i) => el("option", { value: String(i) }, c.name || "(unnamed)")),
      ]),
      el("button", { class: "btn", onclick: loadPicker, title: "reload channels" }, "↻"),
    ])),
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
