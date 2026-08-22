#pragma once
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
}  // namespace hm
