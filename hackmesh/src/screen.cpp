#include "screen.h"

#ifdef HAS_SCREEN

#include <Arduino.h>
#include <Wire.h>
#include <lvgl.h>

#include <pb_encode.h>

#include "channels.h"
#include "config.h"
#include "control.h"
#include "hackmesh.pb.h"
#include "hwlock.h"
#include "lgfx_pager.h"
#include "presets.h"

namespace hm {

#ifndef ROTARY_A
#define ROTARY_A 40
#endif
#ifndef ROTARY_B
#define ROTARY_B 41
#endif
#ifndef ROTARY_PRESS
#define ROTARY_PRESS 7
#endif
#define TCA8418_ADDR 0x34

static LGFX_Pager gfx;
static lv_disp_draw_buf_t drawBuf;
static lv_disp_drv_t dispDrv;
static lv_color_t *buf1 = nullptr;
static lv_group_t *group = nullptr;
static lv_obj_t *statusLbl = nullptr;
static lv_obj_t *menuList = nullptr;  // root menu (always present)
static lv_obj_t *logPage = nullptr;   // persistent log view (Back + logList)
static lv_obj_t *logBack = nullptr;
static lv_obj_t *logList = nullptr;   // RF/LOG scroll view
static lv_obj_t *page = nullptr;      // current dynamic sub-page, or null

// ---- display flush (shared SPI bus — must hold spiLock) ----------------------
static void flushCb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *px) {
  int w = area->x2 - area->x1 + 1, h = area->y2 - area->y1 + 1;
  if (xSemaphoreTake(spiLock(), pdMS_TO_TICKS(100)) == pdTRUE) {
    gfx.startWrite();
    gfx.setAddrWindow(area->x1, area->y1, w, h);
    gfx.writePixels((uint16_t *)px, w * h, true);  // swap 565 for LVGL
    gfx.endWrite();
    xSemaphoreGive(spiLock());
  }
  lv_disp_flush_ready(drv);
}

// ---- rotary encoder (LVGL ENCODER) ------------------------------------------
static volatile int32_t encDiff = 0;
static int lastAB = 0;
static void encPoll() {
  int ab = (digitalRead(ROTARY_A) << 1) | digitalRead(ROTARY_B);
  if (ab != lastAB) {
    if ((lastAB == 0 && ab == 1) || (lastAB == 3 && ab == 2)) encDiff++;
    else if ((lastAB == 0 && ab == 2) || (lastAB == 3 && ab == 1)) encDiff--;
    lastAB = ab;
  }
}
static void encReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  encPoll();
  data->enc_diff = (int16_t)encDiff;
  encDiff = 0;
  data->state = digitalRead(ROTARY_PRESS) == LOW ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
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
  // TCA8418 keypad matrix. (XL9555 expander gates KB power on the T-Pager —
  // enable it here once the exact expander pins are confirmed on hardware.)
  i2cWrite(TCA8418_ADDR, 0x1D, 0xFF);  // KP_GPIO1: rows
  i2cWrite(TCA8418_ADDR, 0x1E, 0xFF);  // KP_GPIO2: cols
  i2cWrite(TCA8418_ADDR, 0x1F, 0x00);  // KP_GPIO3
  i2cWrite(TCA8418_ADDR, 0x01, 0x01);  // CFG: key-event interrupt enable
}
static uint32_t kbKey = 0;
static bool kbPressed = false;
static void kbReadCb(lv_indev_drv_t *, lv_indev_data_t *data) {
  if (i2cRead(TCA8418_ADDR, 0x03) & 0x0F) {  // pending key events
    uint8_t ev = i2cRead(TCA8418_ADDR, 0x04);
    kbPressed = ev & 0x80;
    // NOTE: TCA8418 key-number -> char map is T-Pager-specific; needs the board
    // layout. Raw code passed through for now.
    kbKey = ev & 0x7F;
  }
  data->key = kbKey;
  data->state = kbPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// ---- commands: the SAME CmdTypes the web/serial front-ends post -------------
// The C-side analog of client.js build.*: encode a message and post its CmdType.
template <typename T>
static void postCmd(CmdType type, const pb_msgdesc_t *fields, const T &msg) {
  uint8_t b[160];
  pb_ostream_t os = pb_ostream_from_buffer(b, sizeof(b));
  if (pb_encode(&os, fields, &msg)) controlPostBody(type, b, os.bytes_written);
}
static void cmdConfig(uint8_t region, uint8_t modem) {
  hackmesh_Config c = hackmesh_Config_init_zero;
  c.region = region;
  c.modem = modem;
  postCmd(CMD_SET_CONFIG, hackmesh_Config_fields, c);
}
static void cmdWifi(uint8_t mode, const char *ssid, const char *pass) {
  hackmesh_WifiConfig w = hackmesh_WifiConfig_init_zero;
  w.mode = (hackmesh_WifiMode)mode;
  if (ssid) strlcpy(w.sta_ssid, ssid, sizeof(w.sta_ssid));
  if (pass) strlcpy(w.sta_pass, pass, sizeof(w.sta_pass));  // empty => device keeps stored
  postCmd(CMD_SET_WIFI, hackmesh_WifiConfig_fields, w);
}
static void cmdNodeBlast(bool stop) {
  hackmesh_NodeBlast nb = hackmesh_NodeBlast_init_zero;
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
static void showMenu() {
  if (page) { lv_obj_del(page); page = nullptr; }
  lv_obj_add_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  lv_group_remove_all_objs(group);
  uint32_t n = lv_obj_get_child_cnt(menuList);
  for (uint32_t i = 0; i < n; i++) lv_group_add_obj(group, lv_obj_get_child(menuList, i));
  if (n) lv_group_focus_obj(lv_obj_get_child(menuList, 0));
}
static void onBack(lv_event_t *) { showMenu(); }
static lv_obj_t *newPage() {
  lv_obj_add_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  lv_obj_t *p = lv_obj_create(lv_scr_act());
  lv_obj_set_size(p, lv_obj_get_width(menuList), lv_obj_get_height(menuList));
  lv_obj_align(p, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
  lv_group_remove_all_objs(group);
  return p;
}
static lv_obj_t *addBtn(lv_obj_t *parent, const char *txt, lv_event_cb_t cb) {
  lv_obj_t *b = lv_btn_create(parent);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, txt);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
  lv_group_add_obj(group, b);
  return b;
}

// ---- pages (mirror the web tabs) --------------------------------------------
static lv_obj_t *ddRegion, *ddModem, *ddMode, *taSsid, *taPass;

static void openLog(lv_event_t *) {
  if (page) { lv_obj_del(page); page = nullptr; }
  lv_obj_add_flag(menuList, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(logPage, LV_OBJ_FLAG_HIDDEN);
  lv_group_remove_all_objs(group);
  lv_group_add_obj(group, logBack);
  lv_group_focus_obj(logBack);
}
static void applyRadioCb(lv_event_t *) {
  cmdConfig(lv_dropdown_get_selected(ddRegion), lv_dropdown_get_selected(ddModem));
  showMenu();
}
static void openRadio(lv_event_t *) {
  page = newPage();
  ddRegion = lv_dropdown_create(page);
  { String o; for (uint8_t i = 0; i < REGION_COUNT; i++) { if (i) o += "\n"; o += REGIONS[i].name; } lv_dropdown_set_options(ddRegion, o.c_str()); }
  lv_dropdown_set_selected(ddRegion, config.region);
  lv_group_add_obj(group, ddRegion);
  ddModem = lv_dropdown_create(page);
  { String o; for (uint8_t i = 0; i < MODEM_COUNT; i++) { if (i) o += "\n"; o += MODEMS[i].name; } lv_dropdown_set_options(ddModem, o.c_str()); }
  lv_dropdown_set_selected(ddModem, config.modem);
  lv_group_add_obj(group, ddModem);
  addBtn(page, "Apply", applyRadioCb);
  addBtn(page, "Back", onBack);
  lv_group_focus_obj(ddRegion);
}
static void applyWifiCb(lv_event_t *) {
  cmdWifi(lv_dropdown_get_selected(ddMode), lv_textarea_get_text(taSsid), lv_textarea_get_text(taPass));
  showMenu();
}
static void openWifi(lv_event_t *) {
  page = newPage();
  hackmesh_WifiConfig w;
  wifiGet(&w);
  ddMode = lv_dropdown_create(page);
  lv_dropdown_set_options(ddMode, "AP only\nSTA\nAP+STA");
  lv_dropdown_set_selected(ddMode, w.mode);
  lv_group_add_obj(group, ddMode);
  taSsid = lv_textarea_create(page);
  lv_textarea_set_one_line(taSsid, true);
  lv_textarea_set_placeholder_text(taSsid, "join SSID");
  lv_textarea_set_text(taSsid, w.sta_ssid);
  lv_group_add_obj(group, taSsid);
  taPass = lv_textarea_create(page);
  lv_textarea_set_one_line(taPass, true);
  lv_textarea_set_password_mode(taPass, true);
  lv_textarea_set_placeholder_text(taPass, "join pass (blank = keep)");
  lv_group_add_obj(group, taPass);
  addBtn(page, "Apply", applyWifiCb);
  addBtn(page, "Back", onBack);
  lv_group_focus_obj(ddMode);
}
static void blastStartCb(lv_event_t *) { cmdNodeBlast(false); }
static void blastStopCb(lv_event_t *) { cmdNodeBlast(true); }
static void openBlast(lv_event_t *) {
  page = newPage();
  addBtn(page, "Start blast", blastStartCb);
  addBtn(page, "Stop", blastStopCb);
  addBtn(page, "Back", onBack);
}
static void rebootCb(lv_event_t *) { controlPostBody(CMD_REBOOT, nullptr, 0); }
static void shutdownCb(lv_event_t *) { controlPostBody(CMD_SHUTDOWN, nullptr, 0); }
static void openSystem(lv_event_t *) {
  page = newPage();
  addBtn(page, "Reboot", rebootCb);
  addBtn(page, "Shutdown", shutdownCb);
  addBtn(page, "Back", onBack);
}

void screenBegin() {
  pinMode(ROTARY_A, INPUT_PULLUP);
  pinMode(ROTARY_B, INPUT_PULLUP);
  pinMode(ROTARY_PRESS, INPUT_PULLUP);
  Wire.begin(3, 2);  // SDA 3, SCL 2
  kbBegin();

  gfx.init();
  gfx.setBrightness(200);
  int W = gfx.width(), H = gfx.height();
  const int lines = 40;
  buf1 = (lv_color_t *)heap_caps_malloc(W * lines * sizeof(lv_color_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf1) buf1 = (lv_color_t *)malloc(W * lines * sizeof(lv_color_t));

  lv_init();
  lv_disp_draw_buf_init(&drawBuf, buf1, nullptr, W * lines);
  lv_disp_drv_init(&dispDrv);
  dispDrv.hor_res = W;
  dispDrv.ver_res = H;
  dispDrv.flush_cb = flushCb;
  dispDrv.draw_buf = &drawBuf;
  lv_disp_drv_register(&dispDrv);

  group = lv_group_create();
  static lv_indev_drv_t encDrv;
  lv_indev_drv_init(&encDrv);
  encDrv.type = LV_INDEV_TYPE_ENCODER;
  encDrv.read_cb = encReadCb;
  lv_indev_set_group(lv_indev_drv_register(&encDrv), group);
  static lv_indev_drv_t kbDrv;
  lv_indev_drv_init(&kbDrv);
  kbDrv.type = LV_INDEV_TYPE_KEYPAD;
  kbDrv.read_cb = kbReadCb;
  lv_indev_set_group(lv_indev_drv_register(&kbDrv), group);

  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x282a36), 0);
  statusLbl = lv_label_create(scr);
  lv_obj_set_style_text_color(statusLbl, lv_color_hex(0xbd93f9), 0);
  lv_label_set_text(statusLbl, "hackmesh");
  lv_obj_align(statusLbl, LV_ALIGN_TOP_LEFT, 4, 2);

  // root menu — mirrors the web tabs; each item opens a sub-page that posts the
  // same CmdType the web/serial front-ends use.
  menuList = lv_list_create(scr);
  lv_obj_set_size(menuList, W - 8, H - 24);
  lv_obj_align(menuList, LV_ALIGN_BOTTOM_MID, 0, -2);
  struct { const char *t; lv_event_cb_t cb; } items[] = {
      {"Log", openLog}, {"Radio", openRadio}, {"WiFi", openWifi},
      {"Node Blast", openBlast}, {"System", openSystem},
  };
  for (auto &it : items)
    lv_obj_add_event_cb(lv_list_add_btn(menuList, NULL, it.t), it.cb, LV_EVENT_CLICKED, NULL);

  // persistent log view: Back button + the scrolling RF/LOG list (screenPush).
  logPage = lv_obj_create(scr);
  lv_obj_set_size(logPage, W - 8, H - 24);
  lv_obj_align(logPage, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_obj_set_flex_flow(logPage, LV_FLEX_FLOW_COLUMN);
  logBack = lv_btn_create(logPage);
  lv_label_set_text(lv_label_create(logBack), "\xE2\x97\x80 menu");
  lv_obj_add_event_cb(logBack, onBack, LV_EVENT_CLICKED, NULL);
  logList = lv_list_create(logPage);
  lv_obj_set_width(logList, LV_PCT(100));
  lv_obj_set_flex_grow(logList, 1);

  showMenu();  // start on the menu (hides the log view)
}

void screenPush(unsigned char kind, const char *text) {
  if (!logList) return;
  String s = (kind == 1 ? "L " : "R ");
  s += text;
  lv_list_add_btn(logList, NULL, s.c_str());  // not added to the group — log
                                              // lines aren't nav targets
  while (lv_obj_get_child_cnt(logList) > 60) lv_obj_del(lv_obj_get_child(logList, 0));
  lv_obj_scroll_to_view(lv_obj_get_child(logList, lv_obj_get_child_cnt(logList) - 1), LV_ANIM_OFF);
}

void screenSetStatus(const char *text) {
  if (statusLbl) lv_label_set_text(statusLbl, text);
}

void screenService() {
  static uint32_t last = 0;
  uint32_t now = millis();
  lv_tick_inc(last ? now - last : 0);  // LV_TICK_CUSTOM=0 -> feed ticks manually
  last = now;
  lv_timer_handler();
}

}  // namespace hm

#endif  // HAS_SCREEN
