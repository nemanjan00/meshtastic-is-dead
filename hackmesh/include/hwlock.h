#pragma once
//
// Shared-SPI arbitration. On the T-Pager the display, LoRa and SD sit on ONE
// SPI bus, driven from different tasks (LVGL flush = ui task, RadioLib = loop
// task). Every SPI transaction takes this lock. Create it once in setup()
// before the ui task starts.

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace hm {
SemaphoreHandle_t spiLock();
}
