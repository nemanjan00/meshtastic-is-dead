#include "relay.h"

#include <Arduino.h>
#include <string.h>

namespace hm {

#define FIFO_N 100     // recent packet ids remembered for dedup
#define PEND_N 16      // frames awaiting their random-backoff forward
#define BACKOFF_MIN 50   // ms
#define BACKOFF_SPAN 450 // ms (so 50..500 ms)

static PacketBus *s_bus = nullptr;
static bool s_active = false;
static uint32_t s_fwd = 0;

static uint32_t s_fifo[FIFO_N];
static int s_fifoHead = 0, s_fifoCount = 0;

static struct {
  uint8_t buf[256];
  uint16_t len;
  uint32_t due;
  bool used;
} s_pend[PEND_N];

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool seen(uint32_t id) {
  for (int i = 0; i < s_fifoCount; i++)
    if (s_fifo[i] == id) return true;
  return false;
}
static void remember(uint32_t id) {
  s_fifo[s_fifoHead] = id;
  s_fifoHead = (s_fifoHead + 1) % FIFO_N;
  if (s_fifoCount < FIFO_N) s_fifoCount++;
}

// RX'd frame -> dedup by packet id -> decrement hop_limit (like a real relay;
// a packet arriving at hop_limit 0 goes no further) -> stash for a delayed re-TX.
static void onFrame(const Frame &f) {
  if (!s_active || f.kind != Frame::RF || f.dir != Frame::RX || !f.payload || f.len < 16) return;
  uint32_t id = rd32(f.payload + 8);  // packet id (header bytes 8..11)
  if (id == 0 || seen(id)) return;    // no id / already relayed -> drop
  remember(id);
  for (int i = 0; i < PEND_N; i++) {
    if (s_pend[i].used) continue;
    size_t n = f.len < sizeof(s_pend[i].buf) ? f.len : sizeof(s_pend[i].buf);
    memcpy(s_pend[i].buf, f.payload, n);
    uint8_t hop = s_pend[i].buf[12] & 0x07;  // flags byte @12: hop_limit = low 3 bits
    if (hop == 0) return;                    // hops exhausted -> legit relays drop it
    s_pend[i].buf[12] = (s_pend[i].buf[12] & ~0x07) | (hop - 1);
    s_pend[i].len = n;
    s_pend[i].due = millis() + BACKOFF_MIN + (esp_random() % BACKOFF_SPAN);
    s_pend[i].used = true;
    return;
  }
  // queue full -> drop (the mesh is faster than we can forward)
}

void relayBegin(PacketBus &bus) {
  s_bus = &bus;
  bus.subscribe(onFrame);
}
void relaySetActive(bool on) { s_active = on; }
bool relayActive() { return s_active; }
uint32_t relayForwarded() { return s_fwd; }

void relayTick() {
  if (!s_bus) return;
  uint32_t now = millis();
  for (int i = 0; i < PEND_N; i++) {
    if (!s_pend[i].used || (int32_t)(now - s_pend[i].due) < 0) continue;
    Frame f;
    f.kind = Frame::RF;
    f.dir = Frame::TX;  // re-transmit with hop_limit already decremented (own TX won't re-enter onFrame)
    f.timestampMs = now;
    f.payload = s_pend[i].buf;
    f.len = s_pend[i].len;
    s_bus->publish(f);
    s_pend[i].used = false;
    s_fwd++;
  }
}

}  // namespace hm
