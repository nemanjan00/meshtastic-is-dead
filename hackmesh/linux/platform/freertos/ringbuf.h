#pragma once
#include "FreeRTOS.h"
#include <deque>
#include <vector>
#include <mutex>
#include <cstdint>
#include <cstring>
// ESP RingbufHandle (NOSPLIT) -> a mutex-guarded deque of whole items. Single
// consumer: Receive returns the front item's data pointer (valid until the
// matching ReturnItem pops it; deque never invalidates existing elements).
#define RINGBUF_TYPE_NOSPLIT 0
#define RINGBUF_TYPE_ALLOWSPLIT 1
#define RINGBUF_TYPE_BYTEBUF 2
struct RingbufImpl { std::deque<std::vector<uint8_t>> items; std::mutex m; };
typedef RingbufImpl* RingbufHandle_t;
inline RingbufHandle_t xRingbufferCreate(size_t, int) { return new RingbufImpl(); }
inline BaseType_t xRingbufferSend(RingbufHandle_t rb, const void* data, size_t sz, TickType_t) {
  if (!rb) return pdFALSE;
  std::lock_guard<std::mutex> l(rb->m);
  rb->items.emplace_back((const uint8_t*)data, (const uint8_t*)data + sz);
  return pdTRUE;
}
inline void* xRingbufferReceive(RingbufHandle_t rb, size_t* szOut, TickType_t) {
  if (!rb) { if (szOut) *szOut = 0; return nullptr; }
  std::lock_guard<std::mutex> l(rb->m);
  if (rb->items.empty()) { if (szOut) *szOut = 0; return nullptr; }
  if (szOut) *szOut = rb->items.front().size();
  return rb->items.front().data();
}
inline void vRingbufferReturnItem(RingbufHandle_t rb, void*) {
  if (!rb) return;
  std::lock_guard<std::mutex> l(rb->m);
  if (!rb->items.empty()) rb->items.pop_front();
}
inline void vRingbufferDelete(RingbufHandle_t rb) { delete rb; }
