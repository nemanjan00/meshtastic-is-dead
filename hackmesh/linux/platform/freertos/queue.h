#pragma once
#include "FreeRTOS.h"
#include <deque>
#include <mutex>
#include <cstring>
struct QueueImpl { std::deque<std::string> q; std::mutex m; size_t isz; };
typedef QueueImpl* QueueHandle_t;
inline QueueHandle_t xQueueCreate(uint32_t,uint32_t isz){ auto q=new QueueImpl(); q->isz=isz; return q; }
inline BaseType_t xQueueSend(QueueHandle_t h,const void*item,TickType_t){ std::lock_guard<std::mutex> l(h->m);
  h->q.emplace_back((const char*)item,h->isz); return pdTRUE; }
inline BaseType_t xQueueReceive(QueueHandle_t h,void*out,TickType_t){ std::lock_guard<std::mutex> l(h->m);
  if(h->q.empty()) return pdFALSE; memcpy(out,h->q.front().data(),h->isz); h->q.pop_front(); return pdTRUE; }
inline uint32_t uxQueueMessagesWaiting(QueueHandle_t h){ std::lock_guard<std::mutex> l(h->m); return h->q.size(); }
inline void vQueueDelete(QueueHandle_t h){ delete h; }
