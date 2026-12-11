#pragma once
#include "FreeRTOS.h"
#include <mutex>
// SemaphoreHandle_t = a recursive mutex pointer. Take/Give map to lock/unlock.
typedef std::recursive_timed_mutex* SemaphoreHandle_t;
inline SemaphoreHandle_t xSemaphoreCreateMutex(){ return new std::recursive_timed_mutex(); }
inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(){ return new std::recursive_timed_mutex(); }
inline SemaphoreHandle_t xSemaphoreCreateBinary(){ return new std::recursive_timed_mutex(); }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t to){
  if(!m) return pdFALSE;
  if(to==portMAX_DELAY){ m->lock(); return pdTRUE; }
  return m->try_lock_for(std::chrono::milliseconds(to)) ? pdTRUE : pdFALSE;
}
inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t m, TickType_t to){ return xSemaphoreTake(m,to); }
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t m){ if(m) m->unlock(); return pdTRUE; }
inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t m){ return xSemaphoreGive(m); }
inline void vSemaphoreDelete(SemaphoreHandle_t m){ delete m; }
