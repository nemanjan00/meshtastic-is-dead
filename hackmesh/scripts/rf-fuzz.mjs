// rf-fuzz.mjs — PC-side RF fuzzer for the conducted bench setup (see
// docs/rf-fuzzing.md). hackmesh is a dumb TX modem (POST /api/tx takes a
// complete raw frame); this script is the fuzzer brain: seeds -> mutations ->
// encrypt + frame -> TX -> liveness probe -> crash log.
//
// Why PC-side: free iteration, and the victim's USB serial lands on the same
// box for stack-trace capture. The classes this targets (newlib %f stdio
// wedges, render-path overflows, WDT starvation, ISR bugs) are exactly the
// ones the native libFuzzer harness CANNOT see.
//
// Usage:
//   node scripts/rf-fuzz.mjs --host http://192.168.4.1 --victim 0x1234abcd
//     [--rate 5] [--probe-every 25] [--probe-timeout 3000] [--max 0]
//     [--keep-going] [--log rf-fuzz.jsonl] [--channel 0x08] [--key AQ==]
//
// Every TX'd case is logged as JSONL with its seed, mutations and full
// plaintext hex, so a crash is replayable/minimizable by hand.

import { createRequire } from "node:module";
import { createCipheriv, randomBytes } from "node:crypto";
import { appendFileSync, writeFileSync, readFileSync, existsSync } from "node:fs";
import { dirname, join as pjoin, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const web = resolve(here, "../web");
const require = createRequire(pjoin(web, "package.json"));
const protobuf = require("protobufjs/light.js");
const descriptor = JSON.parse(readFileSync(pjoin(web, "src/generated/meshtastic.json"), "utf8"));
const root = protobuf.Root.fromJSON(descriptor);
const Data = root.lookupType("meshtastic.Data");
const User = root.lookupType("meshtastic.User");
const Position = root.lookupType("meshtastic.Position");
const Routing = root.lookupType("meshtastic.Routing");
const Telemetry = root.lookupType("meshtastic.Telemetry");
const Waypoint = root.lookupType("meshtastic.Waypoint");
const { http, stream } = await import(pjoin(web, "src/client.js"));

// --- args --------------------------------------------------------------------
const args = Object.fromEntries(process.argv.slice(2).map((a, i, arr) =>
  a.startsWith("--") ? [a.slice(2), arr[i + 1] && !arr[i + 1].startsWith("--") ? arr[i + 1] : true] : null).filter(Boolean));
const HOST = args.host || "http://192.168.4.1";
const VICTIM = parseInt(args.victim, 16) >>> 0;
const RATE = +(args.rate || 5);              // cases per second
const PROBE_EVERY = +(args["probe-every"] || 25);
const PROBE_TIMEOUT = +(args["probe-timeout"] || 3000);
const MAX = +(args.max || 0);                // 0 = forever
const KEEP_GOING = !!args["keep-going"];
const LOG = args.log || "rf-fuzz.jsonl";
const CHAN = parseInt(args.channel || "8", 16) & 0xff;
const FUZZER_ID = 0x600df00d;                // our fixed node id (probes need it)
if (!VICTIM) { console.error("need --victim <hex>"); process.exit(1); }

// --- crypto (must match meshtastic CTR: nonce = id(u64 LE)‖from(u32 LE), ----
// counter = last 4 bytes big-endian, so keystream block i = AES_ECB(key,
// nonce[0:12]‖BE32(i)). Node's aes-*-ctr increments the whole 128-bit IV —
// wrong past the first block. Known-answer checked below.)
function expandKey(keyB64) {
  let k = Buffer.from(keyB64 || "AQ==", "base64");
  const DEF = Buffer.from("d4f1bb3a20290759f0bcffabcf4e6901", "hex");
  if (k.length === 0) return DEF;                       // empty => default
  if (k.length === 1) {                                 // short PSK index
    const d = Buffer.from(DEF); d[15] += k[0] - 1; return d;
  }
  if (k.length < 16) k = Buffer.concat([k, Buffer.alloc(16 - k.length)]);
  else if (k.length > 16 && k.length < 32) k = Buffer.concat([k, Buffer.alloc(32 - k.length)]);
  return k;
}
const KEY = expandKey(args.key);
function crypt(id, from, buf) {
  const nonce = Buffer.alloc(16);
  nonce.writeBigUInt64LE(BigInt(id >>> 0), 0);
  nonce.writeUInt32LE(from >>> 0, 8);
  const alg = KEY.length === 32 ? "aes-256-ecb" : "aes-128-ecb";
  const out = Buffer.alloc(buf.length);
  for (let off = 0, i = 0; off < buf.length; off += 16, i++) {
    const iv = Buffer.concat([nonce.subarray(0, 12), (() => { const b = Buffer.alloc(4); b.writeUInt32BE(i); return b; })()]);
    const c = createCipheriv(alg, KEY, null);
    c.setAutoPadding(false);
    const ks = c.update(iv);  // one raw keystream block
    buf.subarray(off, off + 16).forEach((v, j) => (out[off + j] = v ^ ks[j]));
  }
  return out;
}
// KAT: the harness-verified attack-union-overflow corpus case (from=0x80000001,
// id=0x1000, plaintext 08 90 51 ff) encrypts to dc d2 6d b5.
{
  const kat = crypt(0x1000, 0x80000001, Buffer.from([0x08, 0x90, 0x51, 0xff]));
  if (!kat.equals(Buffer.from([0xdc, 0xd2, 0x6d, 0xb5]))) {
    console.error("crypto KAT FAILED:", kat.toString("hex")); process.exit(1);
  }
  console.log("crypto KAT ok (union-overflow corpus bytes match)");
}

// --- frame crafting (16-byte MeshHeader, matches meshSendPacket) -------------
function frame({ to, from, id, hop = 3, wantAck = false, dataPlain }) {
  const h = Buffer.alloc(16);
  h.writeUInt32LE(to >>> 0, 0);
  h.writeUInt32LE(from >>> 0, 4);
  h.writeUInt32LE(id >>> 0, 8);
  h[12] = (hop & 7) | ((hop & 7) << 5) | (wantAck ? 0x08 : 0);
  h[13] = CHAN;
  return Buffer.concat([h, crypt(id, from, dataPlain)]);
}

// --- seeds: valid Data plaintexts across the dispatch surface ----------------
function enc(type, obj) { return Buffer.from(type.encode(type.create(obj)).finish()); }
const BIGF = 3.4e38;
const seeds = {};
const add = (name, portnum, payload = Buffer.alloc(0), extra = {}) =>
  (seeds[name] = enc(Data, { portnum, payload, ...extra }));
add("text", 1, Buffer.from("fuzz"));
add("position", 3, enc(Position, { latitude_i: 521234567, longitude_i: 211234567, time: 1 }));
add("nodeinfo", 4, enc(User, { id: "!600df00d", long_name: "rf-fuzz", short_name: "FUZZ", macaddr: new Uint8Array(6), hw_model: 43 }));
add("routing", 5, enc(Routing, { error_reason: 8 }));
add("admin-ish", 6, Buffer.from("x"));
add("telemetry-env", 67, enc(Telemetry, { time: 1, environment_metrics: { temperature: 21.5, relative_humidity: 40 } }));
add("telemetry-bigfloat", 67, enc(Telemetry, { time: 1, environment_metrics: { temperature: BIGF, relative_humidity: BIGF, barometric_pressure: BIGF } }));
add("telemetry-power", 67, enc(Telemetry, { time: 1, power_metrics: { ch1_voltage: BIGF, ch1_current: BIGF } }));
add("telemetry-health", 67, enc(Telemetry, { time: 1, health_metrics: { temperature: BIGF } }));
add("traceroute", 70, Buffer.alloc(0), { want_response: true });
add("waypoint", 8, enc(Waypoint, { id: 1, latitude_i: 1, longitude_i: 1, name: "wp" }));
add("detection", 10, Buffer.from("motion"));
add("rangetest", 66, Buffer.from("seq 1"));
add("storeforward", 65, Buffer.from("SF\x00"));
const seedNames = Object.keys(seeds);
console.log(`${seedNames.length} seeds: ${seedNames.join(", ")}`);

// --- mutation engine ----------------------------------------------------------
const INTERESTING = [0, 1, 0x7f, 0x80, 0xfe, 0xff];
function mutate(buf) {
  const b = Buffer.from(buf);
  const ops = [];
  const n = 1 + Math.floor(Math.random() * 3);
  for (let k = 0; k < n; k++) {
    const op = Math.floor(Math.random() * 7);
    const pos = b.length ? Math.floor(Math.random() * b.length) : 0;
    if (op === 0 && b.length) { b[pos] = INTERESTING[Math.floor(Math.random() * INTERESTING.length)]; ops.push(`set[${pos}]=0x${b[pos].toString(16)}`); }
    else if (op === 1 && b.length) { b[pos] = randomBytes(1)[0]; ops.push(`rand[${pos}]`); }
    else if (op === 2 && b.length > 1) { const nb = b.subarray(0, 1 + Math.floor(Math.random() * (b.length - 1))); ops.push(`trunc=${nb.length}`); return { buf: Buffer.from(nb), ops }; }
    else if (op === 3) { const nb = Buffer.concat([b, Buffer.from([0xff])]); ops.push("append=0xff"); return { buf: nb, ops }; }
    else if (op === 4 && b.length) { b[pos] ^= 1 << Math.floor(Math.random() * 8); ops.push(`flip[${pos}]`); }
    else if (op === 5 && b.length > 1) { const s = Math.floor(Math.random() * (b.length - 1)); const nb = Buffer.concat([b, b.subarray(s, s + 1 + Math.floor(Math.random() * 8))]); ops.push("dup-slice"); return { buf: nb.slice(0, 280), ops }; }
    else if (b.length) { b[pos] = 0x80; ops.push(`cont[${pos}]`); }  // varint continuation
  }
  return { buf: b, ops };
}

// --- liveness probe: DM text with want_ack; the victim's routing layer -----
// must ACK our FUZZER_ID. No ack within timeout = presumed wedged/rebooting.
const api = http(HOST);
let lastVictimRx = 0;
const ws = stream(HOST.replace(/^http/, "ws") + "/ws", (env) => {
  if (env.frame && env.frame.payload) {
    const p = Buffer.from(env.frame.payload);  // protobufjs bytes -> Buffer
    if (p.length >= 16 && p.readUInt32LE(4) === VICTIM) lastVictimRx = Date.now();
  }
});
await new Promise((r) => setTimeout(r, 1000));  // let the WS connect
async function probe() {
  const id = randomBytes(4).readUInt32LE(0);
  const data = enc(Data, { portnum: 1, payload: Buffer.from("ping") });
  await api.tx(frame({ to: VICTIM, from: FUZZER_ID, id, wantAck: true, dataPlain: data }));
  const t0 = Date.now();
  while (Date.now() - t0 < PROBE_TIMEOUT) {
    if (lastVictimRx >= t0) return true;
    await new Promise((r) => setTimeout(r, 100));
  }
  return false;
}

// --- main loop -----------------------------------------------------------------
const log = (o) => appendFileSync(LOG, JSON.stringify({ t: new Date().toISOString(), ...o }) + "\n");
writeFileSync(LOG, "");
log({ event: "start", host: HOST, victim: "0x" + VICTIM.toString(16), rate: RATE, seeds: seedNames });
console.log(`fuzzing 0x${VICTIM.toString(16)} via ${HOST} at ${RATE} cases/s, log ${LOG}`);
console.log("watch the victim's serial for stack traces; Ctrl-C to stop");

let alive = true;
process.on("SIGINT", () => { log({ event: "stop", cases }); console.log(`\nstopped after ${cases} cases`); process.exit(0); });

let cases = 0, crashes = 0;
const recent = [];  // last few cases, for the crash record
while (alive && (!MAX || cases < MAX)) {
  const seedName = seedNames[Math.floor(Math.random() * seedNames.length)];
  const { buf, ops } = mutate(seeds[seedName]);
  const from = randomBytes(4).readUInt32LE(0) | 0x80000000;
  const id = randomBytes(4).readUInt32LE(0);
  const rec = { case: cases, seed: seedName, mut: ops, from: "0x" + from.toString(16), id: "0x" + id.toString(16), plain: buf.toString("hex") };
  try {
    await api.tx(frame({ to: 0xffffffff, from, id, dataPlain: buf }));
  } catch (e) {
    log({ ...rec, event: "tx-error", error: String(e) });
    console.error("tx error (device down?):", e.message || e);
    await new Promise((r) => setTimeout(r, 2000));
    continue;
  }
  recent.push(rec); if (recent.length > 8) recent.shift();
  cases++;
  if (cases % PROBE_EVERY === 0) {
    const ok = await probe();
    if (!ok) {
      crashes++;
      log({ event: "SUSPECTED-CRASH", after: cases, recent });
      console.log(`\n!!! victim silent after case ${cases} — suspected crash #${crashes} (see ${LOG})`);
      if (!KEEP_GOING) { console.log("stopping; rerun with --keep-going to continue past crashes"); break; }
      await new Promise((r) => setTimeout(r, 10000));  // let it reboot
    }
  }
  if (cases % 100 === 0) console.log(`${cases} cases, ${crashes} suspected crashes`);
  await new Promise((r) => setTimeout(r, 1000 / RATE));
}
log({ event: "done", cases, crashes });
console.log(`done: ${cases} cases, ${crashes} suspected crashes`);
process.exit(0);
