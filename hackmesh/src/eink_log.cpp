#include "eink_log.h"

#ifdef HAS_EINK

#include <Arduino.h>
#include <SPI.h>

#include "board.h"  // PIN_EINK_* + VEXT_ENABLE (Heltec Paper section)

#define ENABLE_GxEPD2_GFX 0
#include <GxEPD2_BW.h>

namespace hm {

// Heltec Wireless Paper V2 e-ink pins (own soft-SPI; not shared with LoRa) —
// defined in board.h.

// NOTE: panel class is a best guess (SSD1680 2.13"); swap on the bench if the
// display is blank/garbled — that's the one thing that needs the board.
static GxEPD2_BW<GxEPD2_213_GDEY0213B74, GxEPD2_213_GDEY0213B74::HEIGHT>
    display(GxEPD2_213_GDEY0213B74(PIN_EINK_CS, PIN_EINK_DC, PIN_EINK_RES, PIN_EINK_BUSY));

static const int ROWS = 8;
static String lines[ROWS];
static int head = 0;
static bool dirty = false;
static uint32_t lastFlush = 0;

void einkBegin() {
  pinMode(VEXT_ENABLE, OUTPUT);
  digitalWrite(VEXT_ENABLE, LOW);  // power the panel
  delay(50);
  SPI.begin(PIN_EINK_SCLK, -1, PIN_EINK_MOSI, PIN_EINK_CS);  // write-only, no MISO
  display.init(115200);
  display.setRotation(1);
  display.setTextColor(GxEPD_BLACK);
  display.setTextSize(1);
}

void einkPush(const char *line) {
  lines[head] = line;
  head = (head + 1) % ROWS;
  dirty = true;
}

void einkService() {
  uint32_t now = millis();
  if (!dirty || now - lastFlush < 1500) return;  // e-ink is slow; batch lines
  dirty = false;
  lastFlush = now;
  display.setPartialWindow(0, 0, display.width(), display.height());
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    for (int i = 0; i < ROWS; i++) {
      int idx = (head + i) % ROWS;
      display.setCursor(2, 10 + i * 12);
      display.print(lines[idx].substring(0, 40));
    }
  } while (display.nextPage());
}

}  // namespace hm

#endif  // HAS_EINK
