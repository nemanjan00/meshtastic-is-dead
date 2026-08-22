#include "uitask.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/ringbuf.h>
#include <freertos/task.h>
#include <string.h>

#include "config.h"
#include "eink_log.h"
#include "hm_log.h"
#include "meshcrypto.h"
#include "presets.h"
#include "radio.h"
#include "screen.h"

namespace hm {

// Compact wire header for the IN ring (one item per bus event, copied).
struct __attribute__((packed)) WireHdr {
  uint8_t kind;
  uint8_t dir;
  int16_t rssi;
  float snr;
  uint32_t freq;
  uint8_t preset;
  uint8_t level;
  uint32_t ts;
  uint16_t len;
};

static RingbufHandle_t inRing;

// Bus subscriber (runs under the bus lock, on the publisher's task): copy the
// event into the UI's ring. Non-blocking — drop if the UI is behind.
static void onBusEvent(const Frame &f) {
  if (!(f.kind == Frame::RF || f.kind == Frame::LOG)) return;  // UI shows these
  uint8_t tmp[sizeof(WireHdr) + 256];
  WireHdr *h = (WireHdr *)tmp;
  h->kind = f.kind;
  h->dir = f.dir;
  h->rssi = f.rssi;
  h->snr = f.snr;
  h->freq = f.frequency;
  h->preset = f.preset;
  h->level = f.level;
  h->ts = f.timestampMs;
  size_t n = f.len < 256 ? f.len : 256;
  h->len = n;
  if (n && f.payload) memcpy(tmp + sizeof(WireHdr), f.payload, n);
  xRingbufferSend(inRing, tmp, sizeof(WireHdr) + n, 0);
}

// Read a little-endian uint32 from a byte pointer.
static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Try to decode a Meshtastic TEXT_MESSAGE_APP from a raw LoRa packet using the
// default channel key (AQ==). Header is 16 bytes: to,from,id (LE u32 each),
// flags, channel, next_hop, relay_node; the rest is AES-CTR(id,from) over a Data
// protobuf { portnum=1 varint, payload=2 bytes }. Returns text length, 0 if not
// a decodable text message. Best-effort: a wrong key just yields non-text bytes.
// `portOut` (optional) always gets the decoded portnum (0 if none), so a caller
// can label a non-text frame by its app even when there's no text to show.
static size_t decodeText(const uint8_t *pkt, size_t len, char *out, size_t cap,
                         uint32_t *portOut = nullptr) {
  if (portOut) *portOut = 0;
  if (len <= 16 || len > 256) return 0;
  uint32_t from = rd32(pkt + 4), id = rd32(pkt + 8);
  uint8_t dec[256];
  size_t elen = len - 16;
  meshCrypt(meshDefaultKey(), 16, id, from, pkt + 16, dec, elen);

  uint32_t portnum = 0;
  const uint8_t *text = nullptr;
  size_t textlen = 0;
  for (size_t i = 0; i < elen;) {
    uint8_t tag = dec[i++], field = tag >> 3, wire = tag & 7;
    if (wire == 0) {  // varint
      uint32_t v = 0; int s = 0;
      while (i < elen) { uint8_t b = dec[i++]; v |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (field == 1) portnum = v;
    } else if (wire == 2) {  // length-delimited
      uint32_t n = 0; int s = 0;
      while (i < elen) { uint8_t b = dec[i++]; n |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (i + n > elen) return 0;  // corrupt / wrong key
      if (field == 2) { text = dec + i; textlen = n; }
      i += n;
    } else if (wire == 5) { if (i + 4 > elen) return 0; i += 4; }
    else if (wire == 1) { if (i + 8 > elen) return 0; i += 8; }
    else return 0;
  }
  if (portOut) *portOut = portnum;  // report the app even for non-text frames
  if (portnum != 1 /*TEXT_MESSAGE_APP*/ || !text || !textlen) return 0;
  size_t n = textlen < cap - 1 ? textlen : cap - 1;
  memcpy(out, text, n);
  out[n] = 0;
  return n;
}

static void uiTask(void *) {
#ifdef HAS_SCREEN
  screenBegin();
#endif
#ifdef HAS_EINK
  einkBegin();  // core-0 workload: visible dual-core proof on the Heltec e-ink
#endif
  // No blocking RPC: the UI never *asks* for state. Config/keys/channels arrive
  // as bus events on the ring (snapshot-on-change) and are cached here; the UI
  // only ever POSTs commands. Same contract as the web front-end.

  uint32_t frames = 0, logs = 0, last = 0;
  for (;;) {
    size_t len = 0;
    // Short wait so the display stays responsive.
    void *item = xRingbufferReceive(inRing, &len, pdMS_TO_TICKS(5));
    if (item) {
      if (len >= sizeof(WireHdr)) {
        WireHdr *h = (WireHdr *)item;
        const uint8_t *payload = (const uint8_t *)item + sizeof(WireHdr);
        bool isLog = h->kind == Frame::LOG;
        if (isLog) logs++; else frames++;
        // Build one text line, feed whichever display is compiled.
        char line[81];
        if (isLog) {
          size_t n = h->len < sizeof(line) - 1 ? h->len : sizeof(line) - 1;
          memcpy(line, payload, n);
          line[n] = 0;
        } else {
          char msg[64];
          const char *dir = h->dir == Frame::TX ? "TX" : "RX";
          uint32_t port = 0;
          if (decodeText(payload, h->len, msg, sizeof(msg), &port))  // decoded text -> show it
            snprintf(line, sizeof(line), "%s \"%s\" %ddBm", dir, msg, (int)h->rssi);
          else if (port)  // not text, but we know the app (e.g. POSITION, TELEMETRY)
            snprintf(line, sizeof(line), "%s %s %uB %ddBm", dir, portName(port), (unsigned)h->len, (int)h->rssi);
          else            // encrypted / non-default key -> just size
            snprintf(line, sizeof(line), "%s %uB %ddBm", dir, (unsigned)h->len, (int)h->rssi);
        }
        (void)line;
#ifdef HAS_SCREEN
        screenPush(isLog ? 1 : 0, line, isLog ? nullptr : payload, isLog ? 0 : h->len,
                   (int)h->rssi, h->snr, h->dir);  // RF rows carry raw bytes; dir gates BINGO (TX excluded)
        // Toast noteworthy LOG events (warnings + WiFi link events) — these used
        // to be visible only by opening the log page.
        if (isLog && (h->level >= 1 /*LOG_WARN*/ || strncmp(line, "wifi:", 5) == 0))
          screenNotify(line, h->level >= 1);
#endif
#ifdef HAS_EINK
        einkPush(line);
#endif
      }
      vRingbufferReturnItem(inRing, item);
    }
#ifdef HAS_SCREEN
    screenService();
#endif
#ifdef HAS_EINK
    einkService();
#endif
    uint32_t now = millis();
    (void)frames; (void)logs;  // used only by the on-screen status (below)
    if (now - last > 3000) {  // rotate the top bar: settings <-> counters
      last = now;
#ifdef HAS_SCREEN
      static int phase = 0;
      char st[64];
      if (!radioReady()) {
        screenSetStatus("NO RADIO", true);  // warning overrides the rotation
      } else if (phase == 0) {  // settings: region / modem / frequency
        const Region &rg = REGIONS[config.region < REGION_COUNT ? config.region : 0];
        const Modem &md = MODEMS[config.modem < MODEM_COUNT ? config.modem : 0];
        snprintf(st, sizeof(st), "%s / %s  %.3f MHz", rg.name, md.name,
                 radioFreqMHz(config.region, config.modem));
        screenSetStatus(st, false);
      } else {  // activity counters
        snprintf(st, sizeof(st), "rx %u   log %u", (unsigned)frames, (unsigned)logs);
        screenSetStatus(st, false);
      }
      phase ^= 1;
#endif
    }
  }
}

void uiBegin(PacketBus &bus) {
  inRing = xRingbufferCreate(8192, RINGBUF_TYPE_NOSPLIT);
  bus.subscribe(onBusEvent);
  // Pin to core 0 (Arduino loop() runs on core 1): LVGL rendering runs in
  // parallel with radio/protocol work. Bigger stack for LVGL.
  xTaskCreatePinnedToCore(uiTask, "ui", 8192, nullptr, 1, nullptr, 0);
}

}  // namespace hm
