#include "df.h"

#include <Arduino.h>
#include <string.h>

#include "channels.h"
#include "meshpkt.h"

namespace hm {

// Fixed source id for our probes — the reply is addressed here, but DF measures
// any frame heard FROM the target, so the value only needs to be plausible.
#define DF_FROM 0x48414348u  // "HACH" (fallback)
// DF state is written by the UI task (set target/source/active/hop/period/probe)
// and read by the loop task (txTraceroute/dfTick). Each is a byte/aligned-32b
// scalar (atomic on ESP32, no torn reads) but must be volatile so the loop task
// isn't handed a compiler-cached stale value (e.g. a missed active/probe toggle).
static volatile uint32_t s_from = DF_FROM;  // spoofed source — pick a REAL node so the
                                            // target can route its reply back (no crash)

static PacketBus *s_bus = nullptr;
static volatile uint32_t s_target = 0;
static volatile uint8_t s_chan = 0;
static volatile bool s_active = false;
static volatile int s_rssi = -999;
static volatile uint32_t s_seen = 0;
static volatile uint32_t s_last = 0;
static volatile uint8_t s_hop = 0;   // 0 = direct only (hop_limit 0 => not rebroadcast); bump if the target won't reply direct
static volatile bool s_probe = true;   // ON by default (can crash buggy 2.7.x nodes that
                                       // watchdog when replying to an unknown source id)
static volatile uint32_t s_period = 1000;  // probe interval (ms), adjustable in the DF view

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void onFrame(const Frame &f) {
  if (f.kind != Frame::RF || f.dir != Frame::RX || !f.payload || f.len < 16) return;
  if (!s_active || rd32(f.payload + 4) != s_target) return;  // not the target
  // Only DIRECT frames (hop_limit == hop_start, 0 hops taken): a relayed copy
  // measures the RELAY's signal, not the target's - it would poison the RSSI.
  uint8_t fl = f.payload[12];
  if ((fl & 0x07) != ((fl >> 5) & 0x07)) return;
  s_rssi = f.rssi;
  s_seen = millis();
}

void dfBegin(PacketBus &bus) {
  s_bus = &bus;
  bus.subscribe(onFrame);
}
void dfSetTarget(uint32_t num, uint8_t channel) {
  s_target = num;
  s_chan = channel;
  s_rssi = -999;
  s_seen = 0;
}
void dfSetActive(bool on) {
  s_active = on;
  s_last = 0;  // TX immediately on next tick
}
bool dfActive() { return s_active; }
int dfRssi() { return s_rssi; }
uint32_t dfAgeMs() { return s_seen ? millis() - s_seen : 0xFFFFFFFFu; }
uint32_t dfTarget() { return s_target; }
uint8_t dfTargetChan() { return s_chan; }
uint32_t dfSource() { return s_from; }
void dfSetHop(uint8_t h) { s_hop = h; }  // 0 allowed = direct only
uint8_t dfHop() { return s_hop; }
void dfSetPeriod(uint32_t ms) { s_period = ms < 200 ? 200 : ms; }
uint32_t dfPeriod() { return s_period; }

// A 1-hop traceroute request to the target, byte-for-byte like a real one:
// Data{ portnum=TRACEROUTE_APP=70, want_response=true, dest=target(fixed32),
// bitfield=3 }, encrypted with the default channel key. Header carries want_ack
// too (bit3) — safe now that `from` is a real spoofed node the target can route
// its reply/ack back to.
static void txTraceroute() {
  // Snapshot the volatile DF state once so the whole packet is built from a
  // single consistent set of values, even if the UI task changes them mid-build
  // (else the nonce `from`, header `from`/`to` and encrypted `dest` could diverge
  // -> a malformed probe).
  const uint32_t target = s_target, from = s_from;
  const uint8_t hop = s_hop, chan = s_chan;
  if (!s_bus || !target) return;
  MeshSendOpts o;
  o.to = target;
  o.from = from;
  o.channel = chan;
  // Probe with the channel's OWN PSK (store lookup by hash) — a non-default
  // channel's nodes can't read a default-key probe, so DF went deaf there.
  { hackmesh_Channels chans;
    channelsGet(&chans);
    hackmesh_Keys keys;
    keysGet(&keys);
    static uint8_t kbuf[32];
    for (int i = 0; i < (int)chans.channels_count; i++)
      if (chans.channels[i].hash == chan)
        for (int j = 0; j < (int)keys.keys_count; j++)
          if (keys.keys[j].id == chans.channels[i].key_id && keys.keys[j].psk.size) {
            size_t kl = keys.keys[j].psk.size > sizeof(kbuf) ? sizeof(kbuf) : keys.keys[j].psk.size;
            memcpy(kbuf, keys.keys[j].psk.bytes, kl);
            o.key = kbuf;
            o.keyLen = kl;
            break;
          }
  }
  o.portnum = 70;         // TRACEROUTE_APP
  o.wantResponse = true;
  o.dest = target;
  o.bitfield = 3;
  o.hop = hop;
  o.wantAck = true;
  // Next-hop routing hints, like a real traceroute: next_hop = target's last
  // byte (deliver directly to it), relay_node = origin's last byte. A node using
  // next-hop routing can ignore a request with these zeroed.
  o.nextHop = (uint8_t)(target & 0xff);
  o.relayNode = (uint8_t)(from & 0xff);
  meshSendPacket(s_bus, o);
}

void dfSetProbe(bool on) { s_probe = on; }
bool dfProbe() { return s_probe; }
void dfSetSource(uint32_t n) { s_from = n ? n : DF_FROM; }

void dfTick() {
  if (!s_active || !s_probe) return;  // passive unless the probe is explicitly on
  uint32_t now = millis();
  if (now - s_last >= s_period) {
    s_last = now;
    txTraceroute();
  }
}

}  // namespace hm
