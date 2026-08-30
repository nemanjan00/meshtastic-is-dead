#include "sdcap.h"

#include <Arduino.h>
#include <FS.h>
#include <SD.h>
#include <SPI.h>

#include "board.h"  // SD_CS (absent on boards without a microSD slot)
#include "hm_log.h"
#include "hwlock.h"
#include "power.h"

namespace hm {

// microSD chip-select on the shared FSPI bus — per-board in board.h. A board
// without SD_CS (Heltec Paper) gets inert stubs: capture/replay/format are
// no-ops and sdcapPresent() stays false.
#ifdef SD_CS
#define REPLAY_GAP_MS 500     // pacing between replayed frames

static PacketBus *s_bus = nullptr;
static bool s_present = false;
static volatile bool s_capturing = false;  // toggled by UI task, read by loop task
static volatile bool s_replaying = false;
static uint8_t s_replayDir = 2;  // Frame::TX(2) = re-TX on-air; Frame::RX(1) = load into the bus as received
static File s_wfile, s_rfile;
static uint32_t s_count = 0;
static uint16_t s_seq = 0;
static char s_lastName[32] = "";
static uint32_t s_lastReplay = 0;

// Per-frame record on disk: fixed header then `len` payload bytes. File starts
// with a 4-byte "HMC1" magic.
struct __attribute__((packed)) CapRec {
  uint32_t ts;
  uint8_t dir;
  int16_t rssi;
  float snr;
  uint32_t freq;
  float lat;
  float lon;
  uint16_t len;
};

// Append every RF frame while capturing. Runs on the loop task (bus publisher);
// SD writes are buffered by the FS layer, flushed every 16 frames + on stop.
static void onFrame(const Frame &f) {
  if (!s_capturing || f.kind != Frame::RF || !f.payload || f.len == 0) return;
  CapRec r{f.timestampMs, (uint8_t)f.dir,  f.rssi,        f.snr,
           f.frequency,   f.lat,           f.lon,         (uint16_t)f.len};
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  // Re-check under the lock: sdcapStopCapture() (UI task) clears s_capturing
  // BEFORE taking spiLock to close s_wfile, so if we raced its stop we now see
  // false here and must NOT write to the just-closed file.
  if (s_capturing) {
    s_wfile.write((const uint8_t *)&r, sizeof(r));
    s_wfile.write(f.payload, f.len);
    if (((++s_count) & 0x0F) == 0) s_wfile.flush();
  }
  xSemaphoreGive(spiLock());
}

void sdcapBegin(PacketBus &bus) {
  s_bus = &bus;
  powerSdEnable(true);  // power the SD slot (XL9555 pin 12) BEFORE SD.begin, else
  delay(10);            // the card is unpowered and mount fails ("no SD")
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  // Deselect the other devices sharing the bus so none holds it low during SD
  // init (LilyGoLib does the same before SD.begin). Pins are per-board from
  // board.h — hardcoding the T-Pager's here drove the T-Deck's MISO (38) as a
  // GPIO output and every SD mount (and radio RX) died.
#ifdef LORA_CS
  pinMode(LORA_CS, OUTPUT); digitalWrite(LORA_CS, HIGH);  // LoRa CS
#endif
#ifdef SD_CO_CS_1
  pinMode(SD_CO_CS_1, OUTPUT); digitalWrite(SD_CO_CS_1, HIGH);  // display CS
#endif
#ifdef SD_CO_CS_2
  pinMode(SD_CO_CS_2, OUTPUT); digitalWrite(SD_CO_CS_2, HIGH);  // NFC CS
#endif
  pinMode(SD_CS, OUTPUT); digitalWrite(SD_CS, HIGH);
  for (int i = 0; i < 3 && !s_present; i++) {  // a couple of retries
    s_present = SD.begin(SD_CS, SPI, 4000000U, "/sd");  // shared FSPI bus @ 4 MHz
    if (!s_present) { SD.end(); delay(20); }
  }
  xSemaphoreGive(spiLock());
  if (s_present)
    logf("sd: mounted (%u MB)", (unsigned)(SD.cardSize() / (1024ULL * 1024ULL)));
  else
    logf("sd: no card");
  bus.subscribe(onFrame);
}

bool sdcapPresent() { return s_present; }
bool sdcapCapturing() { return s_capturing; }
bool sdcapReplaying() { return s_replaying; }
uint32_t sdcapCount() { return s_count; }
const char *sdcapLastFile() { return s_lastName; }

const char *sdcapStartCapture(const char *name) {
  if (!s_present || s_capturing || s_replaying) return nullptr;
  char fname[32];
  if (name && name[0]) {  // named flow: /cap-<name>.hmc (sanitized, deduped)
    char clean[17];
    size_t c = 0;
    for (const char *p = name; *p && c < sizeof(clean) - 1; p++) {
      char ch = *p;
      if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') clean[c++] = ch;
      else if (ch >= 'A' && ch <= 'Z') clean[c++] = ch + 32;
      else if (ch == ' ') clean[c++] = '-';
    }
    clean[c] = 0;
    if (!c) return nullptr;
    snprintf(fname, sizeof(fname), "/cap-%s.hmc", clean);
    if (SD.exists(fname)) return nullptr;  // name taken - pick another
  } else {
    for (;;) {
      snprintf(fname, sizeof(fname), "/cap-%04u.hmc", (unsigned)s_seq++);  // root-relative (SD prepends /sd)
      if (!SD.exists(fname)) break;
      if (s_seq > 9999) return nullptr;
    }
  }
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  s_wfile = SD.open(fname, FILE_WRITE);
  bool ok = (bool)s_wfile;
  if (ok) {
    const uint8_t magic[4] = {'H', 'M', 'C', '1'};
    s_wfile.write(magic, 4);
  }
  xSemaphoreGive(spiLock());
  if (!ok) {
    logf("sd: open %s failed", fname);
    return nullptr;
  }
  strlcpy(s_lastName, fname, sizeof(s_lastName));
  s_count = 0;
  s_capturing = true;
  logf("sd: capturing -> %s", fname);
  return s_lastName;
}

void sdcapStopCapture() {
  if (!s_capturing) return;
  s_capturing = false;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  s_wfile.flush();
  s_wfile.close();
  xSemaphoreGive(spiLock());
  logf("sd: captured %u frames -> %s", (unsigned)s_count, s_lastName);
}

// User-initiated, UNCONDITIONAL reformat to FAT32 — only ever called when the
// user explicitly confirms (never at boot; boot is mount-only). It ALWAYS makes
// a fresh filesystem regardless of what the card held.
//
// Arduino's SD has no format() call — the ONLY hook that invokes f_mkfs is
// SD.begin(format_if_empty=true), which formats when (and only when) the mount
// fails with "no FAT". So to format *unconditionally* we guarantee the mount
// fails first, then let that one hook do the mkfs:
//   - card already has a valid FAT  -> begin() mounts it; wipe sector 0 (its
//     MBR/VBR), unmount -> now it has no FAT.
//   - card is exFAT/blank/corrupt   -> begin(false) fails and uninits the card
//     (SDFS::begin does that), so it already has no FAT.
// Either way the final begin(true) hits a card with no valid FAT -> f_mkfs runs.
// f_mkfs is slow (~40 s on a big card at 4 MHz); the SD driver yields, so the
// watchdogs stay fed. Refused only mid capture/replay (would corrupt the file).
bool sdcapFormat() {
  if (s_capturing || s_replaying) return false;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  SD.end();
  if (SD.begin(SD_CS, SPI, 4000000U, "/sd", 5, false)) {  // a mountable FAT is present
    uint8_t zero[512];
    memset(zero, 0, sizeof(zero));
    SD.writeRAW(zero, 0);  // wipe it so the reformat below is forced (unconditional)
    SD.end();
  }
  bool ok = SD.begin(SD_CS, SPI, 4000000U, "/sd", 5, true);  // mount fails -> f_mkfs -> fresh FAT32
  s_present = ok;
  s_count = 0;
  s_lastName[0] = 0;
  xSemaphoreGive(spiLock());
  logf(ok ? "sd: formatted (FAT32)" : "sd: format failed (no card?)");
  return ok;
}

// Shared engine for both replay (dir=TX, re-transmit on-air) and load (dir=RX,
// inject the captured frames into the bus as if just received — feeds the
// analyzer/decode/history without touching the radio).
static bool startReplay(const char *name, uint8_t dir) {
  if (!s_present || s_replaying || s_capturing || !name[0]) return false;
  strlcpy(s_lastName, name, sizeof(s_lastName));
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  s_rfile = SD.open(s_lastName, FILE_READ);
  bool ok = (bool)s_rfile;
  if (ok) {
    uint8_t magic[4];
    s_rfile.read(magic, 4);  // skip the file header
  }
  xSemaphoreGive(spiLock());
  if (!ok) return false;
  s_replayDir = dir;
  s_replaying = true;
  s_lastReplay = 0;
  logf(dir == 1 ? "sd: loading %s (as RX)" : "sd: replaying %s (on-air)", s_lastName);
  return true;
}

bool sdcapReplay(const char *name) { return startReplay(name, 2 /*Frame::TX*/); }
bool sdcapReplayLast() { return sdcapReplay(s_lastName); }
bool sdcapLoad(const char *name) { return startReplay(name, 1 /*Frame::RX*/); }
bool sdcapLoadLast() { return sdcapLoad(s_lastName); }

// One-shot dump of memory-resident frames (the packet-history ring) into a
// fresh HMC1 file - same record format as a live capture, so the file is
// replayable. Auto-named like captures. (freq/lat/lon unknown for ring entries.)
bool sdcapSaveRecords(const SdCapRec *recs, int count) {
  if (!s_present || s_capturing || s_replaying || !recs || count <= 0) return false;
  char name[32];
  for (;;) {
    snprintf(name, sizeof(name), "/cap-%04u.hmc", (unsigned)s_seq++);
    if (!SD.exists(name)) break;
    if (s_seq > 9999) return false;
  }
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(name, FILE_WRITE);
  bool ok = (bool)f;
  if (ok) {
    const uint8_t magic[4] = {'H', 'M', 'C', '1'};
    f.write(magic, 4);
    for (int i = 0; i < count && ok; i++) {
      CapRec r{recs[i].ts, recs[i].dir, recs[i].rssi, recs[i].snr, 0, 0, 0, recs[i].len};
      ok = f.write((const uint8_t *)&r, sizeof(r)) == (int)sizeof(r) &&
           f.write(recs[i].payload, recs[i].len) == (int)recs[i].len;
    }
    f.close();
  }
  xSemaphoreGive(spiLock());
  if (ok) {
    strlcpy(s_lastName, name, sizeof(s_lastName));
    logf("sd: saved %d frames -> %s", count, name);
  }
  return ok;
}

// Enumerate previous captures (cap-*.hmc), newest first by name. Runs on the UI
// task; SD shares FSPI -> under spiLock.
int sdcapList(char (*out)[32], int max) {
  if (!s_present || !out || max <= 0) return 0;
  int n = 0;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File root = SD.open("/");
  if (root) {
    for (File f = root.openNextFile(); f && n < max; f = root.openNextFile()) {
      const char *nm = f.name();  // may be bare or /sd-prefixed depending on core
      const char *base = strrchr(nm, '/');
      base = base ? base + 1 : nm;
      size_t bl = strlen(base);
      if (bl > 4 && strncmp(base, "cap-", 4) == 0 && strcmp(base + bl - 4, ".hmc") == 0) {
        snprintf(out[n], 32, "/%s", base);
        n++;
      }
      f.close();
    }
    root.close();
  }
  xSemaphoreGive(spiLock());
  // newest-first: names are cap-NNNN (zero-padded) or cap-<name>, so a plain
  // descending strcmp orders the numbered ones correctly and names float on top.
  for (int i = 1; i < n; i++) {  // insertion sort, tiny n
    char tmp[32];
    strlcpy(tmp, out[i], sizeof(tmp));
    int j = i;
    while (j > 0 && strcmp(out[j - 1], tmp) < 0) {
      strlcpy(out[j], out[j - 1], 32);
      j--;
    }
    strlcpy(out[j], tmp, 32);
  }
  return n;
}

void sdcapTick() {
  if (!s_replaying) return;
  uint32_t now = millis();
  if (s_lastReplay && now - s_lastReplay < REPLAY_GAP_MS) return;
  s_lastReplay = now;

  static uint8_t buf[256];
  CapRec r;
  uint16_t len = 0;
  bool done;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  done = s_rfile.read((uint8_t *)&r, sizeof(r)) != (int)sizeof(r);
  if (!done) {
    len = r.len > sizeof(buf) ? sizeof(buf) : r.len;
    s_rfile.read(buf, len);
    if (r.len > len) s_rfile.seek(s_rfile.position() + (r.len - len));  // skip overflow
  } else {
    s_rfile.close();
  }
  xSemaphoreGive(spiLock());

  if (done) {
    s_replaying = false;
    logf(s_replayDir == 1 ? "sd: load done" : "sd: replay done");
    return;
  }
  if (len && s_bus) {
    Frame f;
    f.kind = Frame::RF;
    f.dir = (s_replayDir == 1) ? Frame::RX : Frame::TX;  // load=inject as received / replay=re-TX on-air
    f.timestampMs = millis();
    f.payload = buf;
    f.len = len;
    if (s_replayDir == 1) {  // restore the captured RX meta so the analyzer shows it verbatim
      f.rssi = r.rssi;
      f.snr = r.snr;
      f.frequency = r.freq;
      f.lat = r.lat;
      f.lon = r.lon;
    }
    s_bus->publish(f);
  }
}

// Append one line to an event log (e.g. /bingo.log). Cheap open-write-close;
// called on BINGO triggers (UI task), SD under spiLock as always.
void sdcapLogEvent(const char *path, const char *line) {
  if (!s_present || !path || !line) return;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(path, FILE_APPEND);
  if (f) {
    f.println(line);
    f.close();
  }
  xSemaphoreGive(spiLock());
}

// Last `max` lines of an event log, oldest-first. Reads only the last 4 KB.
int sdcapTail(const char *path, char (*out)[64], int max) {
  if (!s_present || !path || !out || max <= 0) return 0;
  int n = 0;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(path, FILE_READ);
  if (f) {
    size_t sz = f.size();
    if (sz > 4096) f.seek(sz - 4096);
    String tail = f.readString();
    f.close();
    int start = 0;
    if (sz > 4096) start = tail.indexOf('\n') + 1;  // drop the partial first line
    while (start >= 0 && start < (int)tail.length()) {
      int nl = tail.indexOf('\n', start);
      String ln = nl < 0 ? tail.substring(start) : tail.substring(start, nl);
      start = nl < 0 ? (int)tail.length() : nl + 1;
      if (!ln.length()) continue;
      if (n == max) {  // ring: keep the LAST max lines
        for (int i = 1; i < max; i++) strlcpy(out[i - 1], out[i], 64);
        n = max - 1;
      }
      strlcpy(out[n++], ln.c_str(), 64);
    }
  }
  xSemaphoreGive(spiLock());
  return n;
}

#else  // !SD_CS — board without a microSD slot: inert stubs
void sdcapBegin(PacketBus &) {}
bool sdcapPresent() { return false; }
bool sdcapCapturing() { return false; }
bool sdcapReplaying() { return false; }
uint32_t sdcapCount() { return 0; }
const char *sdcapLastFile() { return ""; }
const char *sdcapStartCapture(const char *) { return nullptr; }
void sdcapStopCapture() {}
bool sdcapReplayLast() { return false; }
bool sdcapReplay(const char *) { return false; }
bool sdcapLoadLast() { return false; }
bool sdcapLoad(const char *) { return false; }
int sdcapList(char (*)[32], int) { return 0; }
bool sdcapSaveRecords(const SdCapRec *, int) { return false; }
void sdcapLogEvent(const char *, const char *) {}
int sdcapTail(const char *, char (*)[64], int) { return 0; }
bool sdcapFormat() { return false; }
void sdcapTick() {}
#endif  // SD_CS

}  // namespace hm
