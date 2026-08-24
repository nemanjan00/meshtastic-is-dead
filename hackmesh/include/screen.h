#pragma once
//
#include <stdint.h>  // uint16_t (screenShadow)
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
// Live screen mirror for the web dashboard (/api/screen): the last flushed
// frame as native uint16 RGB565 (little-endian), w*h pixels. nullptr on
// headless builds or alloc failure. Written by the UI task during flush, read
// by the AsyncTCP task — a frame may tear mid-update; harmless at 2fps.
const uint16_t *screenShadow(int *w, int *h);
}  // namespace hm
