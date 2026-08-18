#include "nodedb.h"

#include <string.h>

#include "meshcrypto.h"

namespace hm {

#define MAX_NODES 32

struct Node {
  uint32_t num;
  char lng[41];
  char sht[9];
  uint8_t chan;  // channel hash byte last heard on (for direction-finding TX)
};
static Node s_nodes[MAX_NODES];
static int s_count = 0;
static volatile bool s_dirty = false;

// The table is written on the loop task (onFrame -> upsert, which memmoves on
// eviction) and read on the UI task (nodeDbName/Count/At for the DF + Node DB
// pages). Guard both sides so a UI iteration can't observe a half-moved array or
// a torn s_count. Scoped RAII take/give so early returns can't leak the lock.
static SemaphoreHandle_t s_lock = nullptr;
struct NdbLock {
  NdbLock() { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
  ~NdbLock() { if (s_lock) xSemaphoreGive(s_lock); }
};

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint32_t rvarint(const uint8_t *b, size_t len, size_t &i) {
  uint32_t v = 0;
  int s = 0;
  while (i < len) {
    uint8_t x = b[i++];
    v |= (uint32_t)(x & 0x7f) << s;
    if (!(x & 0x80)) break;
    s += 7;
  }
  return v;
}

static void upsert(uint32_t num, const char *lng, const char *sht, uint8_t chan) {
  NdbLock g;
  int idx = -1;
  for (int i = 0; i < s_count; i++)
    if (s_nodes[i].num == num) { idx = i; break; }
  if (idx < 0) {
    if (s_count >= MAX_NODES) {  // bounded RAM: evict the oldest
      memmove(&s_nodes[0], &s_nodes[1], sizeof(Node) * (MAX_NODES - 1));
      s_count = MAX_NODES - 1;
    }
    idx = s_count++;
    s_nodes[idx] = {num, {0}, {0}, 0};
  }
  if (lng && lng[0]) strlcpy(s_nodes[idx].lng, lng, sizeof(s_nodes[idx].lng));
  if (sht && sht[0]) strlcpy(s_nodes[idx].sht, sht, sizeof(s_nodes[idx].sht));
  s_nodes[idx].chan = chan;
  s_dirty = true;
}

// Meshtastic User: field2=long_name (string), field3=short_name (string).
static void parseUser(const uint8_t *b, size_t len, uint32_t num, uint8_t chan) {
  char lng[41] = "", sht[9] = "";
  for (size_t i = 0; i < len;) {
    uint8_t tag = b[i++], field = tag >> 3, wire = tag & 7;
    if (wire == 2) {
      uint32_t n = rvarint(b, len, i);
      if (i + n > len) return;
      if (field == 2) { size_t c = n < 40 ? n : 40; memcpy(lng, b + i, c); lng[c] = 0; }
      else if (field == 3) { size_t c = n < 8 ? n : 8; memcpy(sht, b + i, c); sht[c] = 0; }
      i += n;
    } else if (wire == 0) {
      rvarint(b, len, i);
    } else if (wire == 5) i += 4;
    else if (wire == 1) i += 8;
    else return;
  }
  if (lng[0] || sht[0]) upsert(num, lng, sht, chan);
}

// Decode a NodeInfo (NODEINFO_APP) frame with the default key and record names.
static void onFrame(const Frame &f) {
  if (f.kind != Frame::RF || f.dir != Frame::RX || !f.payload || f.len <= 16 || f.len > 256) return;
  uint32_t from = rd32(f.payload + 4), id = rd32(f.payload + 8);
  uint8_t dec[256];
  size_t elen = f.len - 16;
  meshCrypt(meshDefaultKey(), 16, id, from, f.payload + 16, dec, elen);
  uint32_t port = 0;
  const uint8_t *pl = nullptr;
  size_t pll = 0;
  for (size_t i = 0; i < elen;) {  // Data: field1=portnum, field2=payload
    uint8_t tag = dec[i++], field = tag >> 3, wire = tag & 7;
    if (wire == 0) { uint32_t v = rvarint(dec, elen, i); if (field == 1) port = v; }
    else if (wire == 2) { uint32_t n = rvarint(dec, elen, i); if (i + n > elen) return; if (field == 2) { pl = dec + i; pll = n; } i += n; }
    else if (wire == 5) i += 4;
    else if (wire == 1) i += 8;
    else return;
  }
  if (port == 4 && pl && pll) parseUser(pl, pll, from, f.payload[13]);  // NODEINFO_APP
}

void nodeDbBegin(PacketBus &bus) {
  s_lock = xSemaphoreCreateMutex();
  bus.subscribe(onFrame);
}

void nodeDbFill(hackmesh_NodeDb *out) {
  NdbLock g;
  int n = s_count < MAX_NODES ? s_count : MAX_NODES;
  out->nodes_count = n;
  for (int i = 0; i < n; i++) {
    out->nodes[i].num = s_nodes[i].num;
    strlcpy(out->nodes[i].long_name, s_nodes[i].lng, sizeof(out->nodes[i].long_name));
    strlcpy(out->nodes[i].short_name, s_nodes[i].sht, sizeof(out->nodes[i].short_name));
  }
}

bool nodeDbTakeDirty() {
  if (!s_dirty) return false;
  s_dirty = false;
  return true;
}

bool nodeDbName(uint32_t num, char *out, size_t cap) {
  NdbLock g;
  for (int i = 0; i < s_count; i++)
    if (s_nodes[i].num == num) {
      const char *n = s_nodes[i].lng[0] ? s_nodes[i].lng : s_nodes[i].sht;
      if (n[0]) { strlcpy(out, n, cap); return true; }
    }
  return false;
}

int nodeDbCount() { return s_count; }
bool nodeDbAt(int i, uint32_t *num, char *name, size_t cap, uint8_t *chan) {
  NdbLock g;
  if (i < 0 || i >= s_count) return false;
  const Node &n = s_nodes[i];
  if (num) *num = n.num;
  if (chan) *chan = n.chan;
  if (name) {
    const char *s = n.lng[0] ? n.lng : (n.sht[0] ? n.sht : "");
    if (s[0]) strlcpy(name, s, cap);
    else snprintf(name, cap, "!%08x", (unsigned)n.num);
  }
  return true;
}

}  // namespace hm
