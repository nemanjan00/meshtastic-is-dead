#include "df.h"

#include <Arduino.h>
#include <string.h>

#include "meshcrypto.h"

namespace hm {

// Fixed source id for our probes — the reply is addressed here, but DF measures
// any frame heard FROM the target, so the value only needs to be plausible.
#define DF_FROM 0x48414348u  // "HACH" (fallback)
static uint32_t s_from = DF_FROM;  // spoofed source — pick a REAL node so the
                                   // target can route its reply back (no crash)

struct __attribute__((packed)) MeshHeader {
  uint32_t to, from, id;
  uint8_t flags, channel, next_hop, relay_node;
};
static_assert(sizeof(MeshHeader) == 16, "header must be 16 bytes");

static PacketBus *s_bus = nullptr;
static uint32_t s_target = 0;
static uint8_t s_chan = 0;
static bool s_active = false;
static volatile int s_rssi = -999;
static volatile uint32_t s_seen = 0;
static uint32_t s_last = 0;
static uint8_t s_hop = 1;   // 1 = direct only; bump if the target won't reply
static bool s_probe = false;  // OFF by default: active traceroute can crash buggy
                              // nodes (2.7.x watchdogs replying to an unknown id)

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void onFrame(const Frame &f) {
  if (f.kind != Frame::RF || f.dir != Frame::RX || !f.payload || f.len < 16) return;
  if (s_active && rd32(f.payload + 4) == s_target) {  // heard from the target
    s_rssi = f.rssi;
    s_seen = millis();
  }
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
void dfSetHop(uint8_t h) { s_hop = h ? h : 1; }
uint8_t dfHop() { return s_hop; }

// A 1-hop traceroute request to the target — Data{portnum=TRACEROUTE_APP=70,
// want_response=true}, encrypted with the default channel key. hop_limit==
// hop_start==1 (fresh, direct) + want_ack, matching real traceroutes.
static void txTraceroute() {
  if (!s_bus || !s_target) return;
  const uint8_t data[] = {0x08, 0x46, 0x18, 0x01};  // portnum=70, want_response=true
  uint32_t id = esp_random();
  uint8_t enc[8];
  meshCrypt(meshDefaultKey(), 16, id, DF_FROM, data, enc, sizeof(data));
  MeshHeader h;
  h.to = s_target;
  h.from = DF_FROM;
  h.id = id;
  h.flags = (s_hop & 0x07) | ((s_hop & 0x07) << 5);  // hop_limit, hop_start (no want_ack)
  h.channel = s_chan;
  h.next_hop = 0;
  h.relay_node = 0;
  uint8_t pkt[16 + sizeof(data)];
  memcpy(pkt, &h, 16);
  memcpy(pkt + 16, enc, sizeof(data));
  Frame f;
  f.dir = Frame::TX;
  f.timestampMs = millis();
  f.payload = pkt;
  f.len = 16 + sizeof(data);
  s_bus->publish(f);
}

void dfSetProbe(bool on) { s_probe = on; }
bool dfProbe() { return s_probe; }
void dfSetSource(uint32_t n) { s_from = n ? n : DF_FROM; }

void dfTick() {
  if (!s_active || !s_probe) return;  // passive unless the probe is explicitly on
  uint32_t now = millis();
  if (now - s_last >= 5000) {
    s_last = now;
    txTraceroute();
  }
}

}  // namespace hm
