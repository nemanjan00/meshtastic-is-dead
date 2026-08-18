#!/usr/bin/env node
// hackmesh host CLI over USB serial — built on the project's own JS client lib
// (web/src/client.js), NOT a reimplementation. No native serialport dep: the tty
// is put in raw mode via stty and driven through fs read/write streams; bytes go
// through client.js's serial.command()/serial.parser() and meshschema/meshcrypto.
//
// Usage (run from anywhere; deps resolve from web/node_modules):
//   node scripts/hmctl.mjs set-wifi "<sta_ssid>" "<sta_pass>" [apsta|sta|ap]
//   node scripts/hmctl.mjs set-config <region> <modem>      # e.g. 0 3 = EU_868/MediumFast
//   node scripts/hmctl.mjs sniff [secs] [modem]             # decode+decrypt live traffic
//   node scripts/hmctl.mjs mon [secs]                       # raw console + framed summary
// Env: HM_PORT (default /dev/ttyUSB1)
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import { serial, build, CMD } from "../web/src/client.js";
import { decodeData } from "../web/src/meshschema.js";
import { decrypt } from "../web/src/meshcrypto.js";

const PORT = process.env.HM_PORT || "/dev/ttyUSB1";
const MODES = { ap: 0, sta: 1, apsta: 2 };

function openTty() {
  execFileSync("stty", ["-F", PORT, "115200", "raw", "-echo", "-echoe", "-echok", "-crtscts"]);
  const rd = fs.createReadStream(PORT);
  const fd = fs.openSync(PORT, "r+");
  return {
    onData: (cb) => rd.on("data", cb),
    write: (u8) => fs.writeSync(fd, Buffer.from(u8)),
    close: () => { try { rd.close(); } catch {} try { fs.closeSync(fd); } catch {} },
  };
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// collect console text + framed frames for `secs`, printing text live
function collect(tty, secs, { echo = true } = {}) {
  const frames = [];
  const parse = serial.parser((f) => frames.push(f));
  let text = "";
  tty.onData((buf) => {
    parse(buf);
    // show only printable log text, strip the framed binary noise
    const s = buf.toString("latin1").replace(/[^\x09\x0a\x0d\x20-\x7e]/g, "");
    if (echo && s.trim()) process.stdout.write(s);
    text += s;
  });
  return sleep(secs * 1000).then(() => ({ frames, text }));
}

const texty = (p) => !p.length || [...p].filter((c) => c >= 0x20 && c <= 0x7e || c === 9 || c === 10 || c === 13).length / p.length > 0.85;
const le = (p, o) => (p[o] | (p[o+1]<<8) | (p[o+2]<<16) | (p[o+3]<<24)) >>> 0;

async function main() {
  const [cmd, ...args] = process.argv.slice(2);
  const tty = openTty();
  try {
    if (cmd === "set-wifi") {
      const [ssid, pass, modeName = "apsta"] = args;
      if (!ssid) throw new Error("usage: set-wifi <ssid> <pass> [apsta|sta|ap]");
      await sleep(2500); // settle after any reset-on-open
      const body = build.wifi({ mode: MODES[modeName] ?? 2, sta_ssid: ssid, sta_pass: pass || "" });
      tty.write(serial.command(CMD.SET_WIFI, body));
      console.log(`>> SET_WIFI mode=${modeName} ssid=${JSON.stringify(ssid)} — watching for join...`);
      await collect(tty, 14);
    } else if (cmd === "set-config") {
      const region = +(args[0] ?? 0), modem = +(args[1] ?? 3);
      await sleep(2500);
      tty.write(serial.command(CMD.SET_CONFIG, build.config({ region, modem })));
      console.log(`>> SET_CONFIG region=${region} modem=${modem}`);
      await collect(tty, 4);
    } else if (cmd === "sniff") {
      const secs = +(args[0] ?? 60), modem = +(args[1] ?? 3);
      await sleep(2500);
      tty.write(serial.command(CMD.SET_CONFIG, build.config({ region: 0, modem })));
      console.log(`>> sniffing ${secs}s (EU_868 modem=${modem})`);
      const { frames } = await collect(tty, secs, { echo: false });
      const rf = frames.map((f) => f.payload).filter((p) => !texty(p) && p.length >= 16);
      console.log(`\n=== ${frames.length} framed, ${rf.length} RF ===`);
      for (const p of rf) {
        const from = le(p, 4), id = le(p, 8), dest = le(p, 0);
        let line = `src=!${from.toString(16).padStart(8,"0")} dest=!${dest.toString(16).padStart(8,"0")} id=0x${id.toString(16)} len=${p.length}`;
        try {
          const plain = await decrypt(p.slice(16), { id, from }, "AQ==");
          const d = decodeData(plain);
          line += `  ${d.portnum} :: ${typeof d.payload === "string" ? d.payload : JSON.stringify(d.payload)}`;
        } catch (e) { line += `  (decode failed: ${e.message})`; }
        console.log(line);
      }
    } else if (cmd === "mon") {
      await collect(tty, +(args[0] ?? 8));
    } else {
      console.log("commands: set-wifi | set-config | sniff | mon  (see header)");
    }
  } finally { tty.close(); }
}
main().then(() => process.exit(0)).catch((e) => { console.error(e); process.exit(1); });
