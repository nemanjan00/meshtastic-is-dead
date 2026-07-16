#include "screen.h"

#ifdef HAS_SCREEN

#include <Arduino.h>
#include <Wire.h>
#include <lvgl.h>

#include "hwlock.h"
#include "lgfx_pager.h"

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
static lv_obj_t *list = nullptr;
static lv_obj_t *statusLbl = nullptr;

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

  list = lv_list_create(scr);
  lv_obj_set_size(list, W - 8, H - 24);
  lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, -2);
  lv_group_add_obj(group, list);
}

void screenPush(unsigned char kind, const char *text) {
  if (!list) return;
  String s = (kind == 1 ? "L " : "R ");
  s += text;
  lv_obj_t *btn = lv_list_add_btn(list, NULL, s.c_str());
  lv_group_add_obj(group, btn);
  while (lv_obj_get_child_cnt(list) > 60) lv_obj_del(lv_obj_get_child(list, 0));
  lv_obj_scroll_to_view(lv_obj_get_child(list, lv_obj_get_child_cnt(list) - 1), LV_ANIM_OFF);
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
