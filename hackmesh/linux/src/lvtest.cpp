// Stage A: prove LVGL 8.4 + lv_drivers paint this 320x170 panel over /dev/fb0.
// This is the Linux "board" display backend that the shared screen.cpp will use
// (replacing the ESP32 LovyanGFX flushCb). Keyboard via evdev on event3.
#include "lvgl/lvgl.h"
#include "lv_drivers/display/fbdev.h"
#include "lv_drivers/indev/evdev.h"
#include <unistd.h>
#include <cstdio>

int main() {
  lv_init();
  fbdev_init();

  static lv_disp_draw_buf_t db;
  static lv_color_t bufA[320 * 60];
  lv_disp_draw_buf_init(&db, bufA, nullptr, 320 * 60);
  static lv_disp_drv_t ddrv;
  lv_disp_drv_init(&ddrv);
  ddrv.draw_buf = &db;
  ddrv.flush_cb = fbdev_flush;
  ddrv.hor_res = 320;
  ddrv.ver_res = 170;
  lv_disp_drv_register(&ddrv);

  // Keyboard (evdev on the tca8418 node) -> an LVGL KEYPAD indev.
  evdev_set_file("/dev/input/event3");
  static lv_indev_drv_t idrv;
  lv_indev_drv_init(&idrv);
  idrv.type = LV_INDEV_TYPE_KEYPAD;
  idrv.read_cb = evdev_read;
  lv_indev_drv_register(&idrv);

  // UI: hackmesh brand + a status line, in the firmware's dark palette.
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x14161c), 0);

  lv_obj_t *brand = lv_label_create(scr);
  lv_label_set_text(brand, "hackmesh");
  lv_obj_set_style_text_color(brand, lv_color_hex(0x5ad1ff), 0);
  lv_obj_set_style_text_font(brand, &lv_font_montserrat_16, 0);
  lv_obj_align(brand, LV_ALIGN_TOP_LEFT, 6, 4);

  lv_obj_t *bar = lv_obj_create(scr);
  lv_obj_set_size(bar, 300, 1);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 26);
  lv_obj_set_style_bg_color(bar, lv_color_hex(0x262a36), 0);
  lv_obj_set_style_border_width(bar, 0, 0);

  lv_obj_t *msg = lv_label_create(scr);
  lv_label_set_text(msg, "LVGL 8.4 on /dev/fb0\nLinux board display up");
  lv_obj_set_style_text_color(msg, lv_color_hex(0x5bf0a0), 0);
  lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(msg, LV_ALIGN_CENTER, 0, 10);

  printf("lvtest: drawing for ~12s\n");
  for (int i = 0; i < 2400; i++) {
    lv_timer_handler();
    lv_tick_inc(5);
    usleep(5000);
  }
  return 0;
}
