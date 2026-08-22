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
  // Deselect the other devices sharing FSPI so none holds the bus low during SD
  // init (LilyGoLib does the same before SD.begin).
#ifdef LORA_CS
  pinMode(LORA_CS, OUTPUT); digitalWrite(LORA_CS, HIGH);  // LoRa CS
#endif
#ifdef HAS_SCREEN
  pinMode(38, OUTPUT); digitalWrite(38, HIGH);  // ST7796 CS
  pinMode(39, OUTPUT); digitalWrite(39, HIGH);  // NFC CS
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

const char *sdcapStartCapture() {
  if (!s_present || s_capturing || s_replaying) return nullptr;
  char name[32];
  for (;;) {
    snprintf(name, sizeof(name), "/cap-%04u.hmc", (unsigned)s_seq++);  // root-relative (SD prepends /sd)
    if (!SD.exists(name)) break;
    if (s_seq > 9999) return nullptr;
  }
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  s_wfile = SD.open(name, FILE_WRITE);
  bool ok = (bool)s_wfile;
  if (ok) {
    const uint8_t magic[4] = {'H', 'M', 'C', '1'};
    s_wfile.write(magic, 4);
  }
  xSemaphoreGive(spiLock());
  if (!ok) {
    logf("sd: open %s failed", name);
    return nullptr;
  }
  strlcpy(s_lastName, name, sizeof(s_lastName));
  s_count = 0;
  s_capturing = true;
  logf("sd: capturing -> %s", name);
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

bool sdcapReplayLast() {
  if (!s_present || s_replaying || s_capturing || !s_lastName[0]) return false;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  s_rfile = SD.open(s_lastName, FILE_READ);
  bool ok = (bool)s_rfile;
  if (ok) {
    uint8_t magic[4];
    s_rfile.read(magic, 4);  // skip the file header
  }
  xSemaphoreGive(spiLock());
  if (!ok) return false;
  s_replaying = true;
  s_lastReplay = 0;
  logf("sd: replaying %s", s_lastName);
  return true;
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
    logf("sd: replay done");
    return;
  }
  if (len && s_bus) {
    Frame f;
    f.kind = Frame::RF;
    f.dir = Frame::TX;  // re-transmit the captured frame on-air
    f.timestampMs = millis();
    f.payload = buf;
    f.len = len;
    s_bus->publish(f);
  }
}

#else  // !SD_CS — board without a microSD slot: inert stubs
void sdcapBegin(PacketBus &) {}
bool sdcapPresent() { return false; }
bool sdcapCapturing() { return false; }
bool sdcapReplaying() { return false; }
uint32_t sdcapCount() { return 0; }
const char *sdcapLastFile() { return ""; }
const char *sdcapStartCapture() { return nullptr; }
void sdcapStopCapture() {}
bool sdcapReplayLast() { return false; }
bool sdcapFormat() { return false; }
void sdcapTick() {}
#endif  // SD_CS

}  // namespace hm
