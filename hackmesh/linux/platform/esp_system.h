#pragma once
#include <cstdint>
inline void esp_restart(){ }
inline uint32_t esp_get_free_heap_size(){ return 4*1024*1024; }
inline uint32_t esp_get_minimum_free_heap_size(){ return 4*1024*1024; }
