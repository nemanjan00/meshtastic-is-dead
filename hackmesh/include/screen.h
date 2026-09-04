#pragma once
//
#include <stdint.h>  // uint8_t/uint16_t (screenShadowFrame)
#include <stddef.h>  // size_t
//
// On-screen UI (LilyGo T-Pager: ST7796 + rotary encoder + TCA8418 keyboard).
// A thin consumer of the same IN-ring seam as the web UI. Compiled only when
// HAS_SCREEN is defined (the tlora-pager env).

namespace hm {
void screenBegin();
void screenPush(unsigned char kind, const char *text,  // 0 = RF, 1 = LOG
                const unsigned char *raw = nullptr, unsigned rawLen = 0,
                int rssi = 0, float snr = 0,
                unsigned char dir = 1);  // 1 = RX, 2 = TX (TX never triggers BINGO)
void screenSetStatus(const char *text, bool warn = false);  // top status line (warn=red)
void screenNotify(const char *text, bool warn = false);     // transient toast (auto-dismiss)
void screenService();                                    // pump LVGL + inputs
// UI theme (dark Dracula / light), NVS-persisted (hm-scr/"light").
// screenThemeLight reads the live flag directly (benign small-data race, like
// the other web GETs). screenThemeSet is callable from any task: it parks the
// flip; screenService applies + persists it on the UI task (LVGL is not
// thread-safe).
bool screenThemeLight();
void screenThemeSet(bool light);
// Live screen mirror for the web dashboard (/api/screen). Produces one wire
// frame: snapshot of the last flushed frame (stable, mutex-guarded — serving
// can't tear), optionally 2x box-downscaled, RLE16-compressed (PackBits over
// uint16 pixels, LE; see app.js for the decoder). *w/*h get the output dims,
// *len the compressed size. nullptr on headless builds / busy / alloc failure.
const uint8_t *screenShadowFrame(int *w, int *h, bool half, size_t *len);
// Web remote control ("touchscreen" for the mirror). Called from the AsyncTCP
// task; both just park intent for the LVGL indev read_cbs to drain on the UI
// task. Tap x/y are in mirror-frame pixels (== the X-Width/X-Height headers).
// screenInjectKey: raw=true -> code is an LVGL keycode used verbatim (arrows/
// nav); raw=false -> code is a keymap byte (printable / 0x08 BSP / 0x0d ENTER /
// 0x1b ESC) run through the same translation as a physical keypress.
void screenInjectTap(int x, int y);
void screenInjectKey(uint32_t code, bool raw);
}  // namespace hm
