#pragma once
#include "FreeRTOS.h"
#include <thread>
typedef void* TaskHandle_t;
inline void vTaskDelay(TickType_t t){ std::this_thread::sleep_for(std::chrono::milliseconds(t)); }
inline void vTaskDelayUntil(TickType_t*, TickType_t t){ std::this_thread::sleep_for(std::chrono::milliseconds(t)); }
inline TickType_t xTaskGetTickCount(){ return 0; }
inline BaseType_t xTaskCreate(void(*fn)(void*),const char*,uint32_t,void*arg,uint32_t,TaskHandle_t*){
  std::thread(fn,arg).detach(); return pdPASS;
}
inline BaseType_t xTaskCreatePinnedToCore(void(*fn)(void*),const char*,uint32_t,void*arg,uint32_t,TaskHandle_t*,int){
  std::thread(fn,arg).detach(); return pdPASS;
}
inline void vTaskDelete(TaskHandle_t){}
inline uint32_t uxTaskGetStackHighWaterMark(TaskHandle_t){ return 4096; }
