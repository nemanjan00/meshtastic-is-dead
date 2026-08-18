#pragma once
//
// LovyanGFX driver for the LilyGo T-Pager ST7796, lifted from the meshtastic
// device-ui LGFX_T_LORA_PAGER config. NOTE the shared SPI bus — every use must
// hold hm::spiLock() (LoRa/SD share SCK 35/MOSI 34/MISO 33).

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class LGFX_Pager : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;

 public:
  LGFX_Pager() {
    {
      auto c = _bus.config();
      c.spi_host = SPI2_HOST;
      c.spi_mode = 0;
      c.freq_write = 75000000;
      c.freq_read = 16000000;
      c.spi_3wire = false;
      c.use_lock = false;
      // No DMA: the factory (LilyGoLib) drives this panel with plain Arduino SPI
      // (no DMA) because the bus is SHARED with LoRa/SD. LovyanGFX's DMA path
      // coexisting with RadioLib's Arduino-SPI transactions on the same FSPI
      // peripheral corrupts the display (constant garble/ghosting/vignetting).
      c.dma_channel = 0;
      c.pin_sclk = 35;
      c.pin_mosi = 34;
      c.pin_miso = 33;
      c.pin_dc = 37;
      _bus.config(c);
      _panel.setBus(&_bus);
    }
    {
      auto c = _panel.config();
      c.pin_cs = 38;
      c.pin_rst = -1;
      c.pin_busy = -1;
      c.panel_width = 222;   // native portrait width (222x480 panel)
      c.panel_height = 480;  // native portrait height
      c.offset_x = 49;       // (320-222)/2: center the 222px panel in ST7796 memory
      c.offset_y = 0;
      c.offset_rotation = 3;
      c.readable = true;
      c.invert = true;
      c.rgb_order = false;
      c.dlen_16bit = false;
      c.bus_shared = true;  // LoRa/SD ride this same FSPI bus — re-apply format
                            // each transaction (serialized by hm::spiLock())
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
    setPanel(&_panel);
  }
};
