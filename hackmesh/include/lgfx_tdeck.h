#pragma once
//
// LovyanGFX driver for the LilyGo T-Deck (Plus) ST7789 240x320 panel + GT911
// capacitive touch. Pins from the meshtastic t-deck variant. Like the T-Pager
// this is a SHARED SPI bus (LoRa/SD ride SCK40/MOSI41/MISO38) — every draw must
// hold hm::spiLock(), and DMA is off so LovyanGFX doesn't corrupt RadioLib's
// Arduino-SPI transactions on the same FSPI peripheral.
//
// BENCH-PENDING: rotation/offset and the GT911 touch calibration are best-guess
// (no panel on hand); tune offset_rotation + touch x/y range on first boot.

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class LGFX_TDeck : public lgfx::LGFX_Device {
  lgfx::Panel_ST7789 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;
  lgfx::Touch_GT911 _touch;

 public:
  LGFX_TDeck() {
    {
      auto c = _bus.config();
      c.spi_host = SPI2_HOST;
      c.spi_mode = 0;
      c.freq_write = 40000000;  // variant SPI_FREQUENCY
      c.freq_read = 16000000;
      c.spi_3wire = false;
      c.use_lock = false;
      c.dma_channel = 0;  // shared bus with LoRa/SD -> no DMA (see lgfx_pager.h)
      c.pin_sclk = 40;
      c.pin_mosi = 41;
      c.pin_miso = 38;
      c.pin_dc = 11;
      _bus.config(c);
      _panel.setBus(&_bus);
    }
    {
      auto c = _panel.config();
      c.pin_cs = 12;
      c.pin_rst = -1;
      c.pin_busy = -1;
      c.panel_width = 240;
      c.panel_height = 320;
      c.offset_x = 0;
      c.offset_y = 0;
      c.offset_rotation = 1;  // landscape 320x240 (bench-tune if mirrored/rotated)
      c.readable = true;
      c.invert = true;
      c.rgb_order = false;
      c.dlen_16bit = false;
      c.bus_shared = true;  // LoRa/SD share this FSPI bus (serialized by spiLock)
      _panel.config(c);
    }
    {
      auto c = _light.config();
      c.pin_bl = 42;
      c.invert = false;
      c.freq = 44100;
      c.pwm_channel = 7;
      _light.config(c);
      _panel.setLight(&_light);
    }
    {
      auto c = _touch.config();
      c.i2c_port = 0;       // GT911 on the same I2C as the keyboard (SDA18/SCL8)
      c.i2c_addr = 0x5D;    // TOUCH_SLAVE_ADDRESS
      c.pin_sda = 18;
      c.pin_scl = 8;
      c.pin_int = 16;       // SCREEN_TOUCH_INT
      c.pin_rst = -1;
      c.freq = 400000;
      c.x_min = 0;
      c.x_max = 319;
      c.y_min = 0;
      c.y_max = 239;
      // Touch mapped correctly at 0 on the bench (the "Send unhittable" bug was a
      // layout starvation, not rotation). Left at 0; this is the knob if a future
      // panel revision needs it (0/1/2/3).
      c.offset_rotation = 0;
      _touch.config(c);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};
