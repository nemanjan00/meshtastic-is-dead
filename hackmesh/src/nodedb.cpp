#include "nodedb.h"

#include <SD.h>
#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "hm_log.h"
#include "hwlock.h"
#include "meshcrypto.h"
#include "sdcap.h"

// Paths are relative to the SD mount root — the SD object prepends its "/sd"
// mountpoint, so a leading "/sd" here would open "/sd/sd/...".
#define NODEDB_FILE "/nodedb.pb"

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
static volatile bool s_dirty = false;    // changed since the last WS push
static volatile bool s_sdDirty = false;  // changed since the last SD save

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
  s_sdDirty = true;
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

// --- SD persistence: survive reboots ----------------------------------------
// Save the table as a hackmesh_NodeDb protobuf to /sd/nodedb.pb. Loop task only
// (nodeDbTick / boot). The channel-hash byte isn't in the proto, so it resets to
// 0 on reload (repopulated the next time each node is heard) — names/ids persist.
void nodeDbSaveSd() {
  if (!sdcapPresent()) return;
  static hackmesh_NodeDb db;  // ~1.8 KB — off the stack
  nodeDbFill(&db);            // snapshot (takes NdbLock internally)
  static uint8_t buf[hackmesh_NodeDb_size];
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (!pb_encode(&os, hackmesh_NodeDb_fields, &db)) { logf("nodedb: encode failed"); return; }
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(NODEDB_FILE, FILE_WRITE);  // truncates/rewrites
  bool ok = false;
  if (f) {
    ok = f.write(buf, os.bytes_written) == os.bytes_written;
    f.close();
  }
  xSemaphoreGive(spiLock());
  logf(ok ? "nodedb: saved %d nodes (%u B) to SD" : "nodedb: SAVE FAILED (open=%d)",
       (int)db.nodes_count, (unsigned)os.bytes_written);
}

void nodeDbLoadSd() {
  if (!sdcapPresent()) return;
  static uint8_t buf[hackmesh_NodeDb_size];
  size_t n = 0;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(NODEDB_FILE, FILE_READ);
  if (f) {
    n = f.read(buf, sizeof(buf));
    f.close();
  }
  xSemaphoreGive(spiLock());
  if (!n) { logf("nodedb: no SD file to restore"); return; }
  static hackmesh_NodeDb db = hackmesh_NodeDb_init_zero;
  pb_istream_t is = pb_istream_from_buffer(buf, n);
  if (!pb_decode(&is, hackmesh_NodeDb_fields, &db)) { logf("nodedb: SD decode failed (%u B)", (unsigned)n); return; }
  {
    NdbLock g;
    s_count = 0;
    for (int i = 0; i < (int)db.nodes_count && s_count < MAX_NODES; i++) {
      Node &nd = s_nodes[s_count++];
      nd.num = db.nodes[i].num;
      strlcpy(nd.lng, db.nodes[i].long_name, sizeof(nd.lng));
      strlcpy(nd.sht, db.nodes[i].short_name, sizeof(nd.sht));
      nd.chan = 0;
    }
  }
  s_dirty = true;  // push the restored set to web clients on connect
  logf("nodedb: restored %d nodes from SD", s_count);
}

// Throttled save on change — SD writes are slow and wear the card, so coalesce.
void nodeDbTick() {
  if (!s_sdDirty) return;
  static uint32_t last = 0;
  uint32_t now = millis();
  if (last && now - last < 15000) return;  // at most every 15 s
  last = now;
  s_sdDirty = false;
  nodeDbSaveSd();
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
