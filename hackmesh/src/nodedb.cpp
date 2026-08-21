#include "nodedb.h"

#include <SD.h>
#include <esp_heap_caps.h>
#include <string.h>

#include <pb_encode.h>

#include "hm_log.h"
#include "hwlock.h"
#include "meshcrypto.h"
#include "sdcap.h"

// Paths are relative to the SD mount root — the SD object prepends its "/sd"
// mountpoint, so a leading "/sd" here would open "/sd/sd/...".
#define NODEDB_FILE "/nodedb.bin"
#define NODEDB_MAGIC 0x314e4d48u  // "HMN1"

namespace hm {

#define MAX_NODES 1000  // ~56 KB in PSRAM; the mesh can be large

struct Node {
  uint32_t num;
  char lng[41];
  char sht[9];
  uint8_t chan;  // channel hash byte last heard on (for direction-finding TX)
};
// In PSRAM (8 MB, mostly free): 1000*sizeof(Node) ~ 56 KB, too big for internal
// DRAM static. Allocated in nodeDbBegin(); everything guards a null s_nodes.
static Node *s_nodes = nullptr;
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
  if (!s_nodes) return;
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
    } else if (wire == 5) { if (i + 4 > len) return; i += 4; }
    else if (wire == 1) { if (i + 8 > len) return; i += 8; }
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
  s_nodes = (Node *)heap_caps_malloc(sizeof(Node) * MAX_NODES, MALLOC_CAP_SPIRAM);
  if (!s_nodes) s_nodes = (Node *)malloc(sizeof(Node) * MAX_NODES);  // unlikely fallback
  bus.subscribe(onFrame);
}

// nanopb encode callback for the repeated NodeDb.nodes field. Streaming the nodes
// (FT_CALLBACK) keeps them OUT of the Envelope union, so the union stays ~1 KB —
// a fixed nodes[1000] array would balloon every Envelope (incl. per-frame LOG/RF
// ones on the stack) to ~56 KB. Streamed one submessage at a time under the lock.
static bool encodeNodesCb(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
  (void)arg;
  if (!s_nodes) return true;
  NdbLock g;
  for (int i = 0; i < s_count; i++) {
    hackmesh_NodeInfo ni = hackmesh_NodeInfo_init_zero;
    ni.num = s_nodes[i].num;
    strlcpy(ni.long_name, s_nodes[i].lng, sizeof(ni.long_name));
    strlcpy(ni.short_name, s_nodes[i].sht, sizeof(ni.short_name));
    if (!pb_encode_tag_for_field(stream, field)) return false;
    if (!pb_encode_submessage(stream, hackmesh_NodeInfo_fields, &ni)) return false;
  }
  return true;
}

void nodeDbFill(hackmesh_NodeDb *out) {
  out->nodes.funcs.encode = encodeNodesCb;  // streamed at pb_encode time (see cb)
  out->nodes.arg = nullptr;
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
// Raw binary (magic + count + Node records) to /nodedb.bin — NOT protobuf, since
// NodeDb.nodes is now a callback field with no fixed max. Node is POD; we dump/
// slurp the array directly. Both run on the loop task (save via tick, load at
// boot before other tasks touch the table), so no lock is needed for the array.
void nodeDbSaveSd() {
  if (!sdcapPresent() || !s_nodes) return;
  int count = s_count;  // loop-task snapshot
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(NODEDB_FILE, FILE_WRITE);  // truncates/rewrites
  bool ok = false;
  if (f) {
    uint32_t hdr[2] = {NODEDB_MAGIC, (uint32_t)count};
    ok = f.write((const uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr);
    if (ok && count) {
      size_t bytes = sizeof(Node) * (size_t)count;
      ok = f.write((const uint8_t *)s_nodes, bytes) == bytes;
    }
    f.close();
  }
  xSemaphoreGive(spiLock());
  logf(ok ? "nodedb: saved %d nodes to SD" : "nodedb: save failed", count);
}

void nodeDbLoadSd() {
  if (!sdcapPresent() || !s_nodes) return;
  int count = 0;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(NODEDB_FILE, FILE_READ);
  if (f) {
    uint32_t hdr[2] = {0, 0};
    if (f.read((uint8_t *)hdr, sizeof(hdr)) == sizeof(hdr) && hdr[0] == NODEDB_MAGIC) {
      count = (int)hdr[1];
      if (count > MAX_NODES) count = MAX_NODES;
      if (count > 0) {
        size_t bytes = sizeof(Node) * (size_t)count;
        if ((size_t)f.read((uint8_t *)s_nodes, bytes) != bytes) count = 0;  // short read -> discard
      }
    }
    f.close();
  }
  xSemaphoreGive(spiLock());
  s_count = count;
  s_dirty = true;  // push the restored set to web clients on connect
  logf("nodedb: restored %d nodes from SD", s_count);
}

// Wipe the whole registry (RAM + the SD file). Loop task. Pushes the now-empty
// set to web clients (s_dirty) and drops the persisted copy so it stays empty
// across reboot.
void nodeDbClear() {
  { NdbLock g; s_count = 0; }
  s_dirty = true;      // broadcast the empty table
  s_sdDirty = false;   // nothing to persist
  if (sdcapPresent()) {
    xSemaphoreTake(spiLock(), portMAX_DELAY);
    SD.remove(NODEDB_FILE);
    xSemaphoreGive(spiLock());
  }
  logf("nodedb: cleared");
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

bool nodeDbAtFull(int i, uint32_t *num, char *lng, size_t lngCap, char *sht, size_t shtCap) {
  NdbLock g;
  if (i < 0 || i >= s_count) return false;
  const Node &n = s_nodes[i];
  if (num) *num = n.num;
  if (lng) strlcpy(lng, n.lng, lngCap);
  if (sht) strlcpy(sht, n.sht, shtCap);
  return true;
}

}  // namespace hm
