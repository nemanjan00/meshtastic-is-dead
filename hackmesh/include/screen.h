#pragma once
//
// On-screen UI (LilyGo T-Pager: ST7796 + rotary encoder + TCA8418 keyboard).
// A thin consumer of the same IN-ring seam as the web UI. Compiled only when
// HAS_SCREEN is defined (the tlora-pager env).

namespace hm {
void screenBegin();
void screenPush(unsigned char kind, const char *text);  // 0 = RF, 1 = LOG
void screenSetStatus(const char *text, bool warn = false);  // top status line (warn=red)
void screenService();                                    // pump LVGL + inputs
}  // namespace hm
