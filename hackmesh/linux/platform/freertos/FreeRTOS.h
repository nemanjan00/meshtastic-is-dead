#pragma once
#include <cstdint>
#include <mutex>
typedef uint32_t TickType_t;
typedef int BaseType_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portMAX_DELAY ((TickType_t)0xffffffff)
#define portTICK_PERIOD_MS 1
#define configTICK_RATE_HZ 1000

// portMUX critical sections -> no-ops (the guarded data is small-value, the
// firmware already tolerates benign races there). Added for the Linux board.
typedef struct { int _; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0}
inline void portENTER_CRITICAL(portMUX_TYPE*) {}
inline void portEXIT_CRITICAL(portMUX_TYPE*) {}
inline void portENTER_CRITICAL_ISR(portMUX_TYPE*) {}
inline void portEXIT_CRITICAL_ISR(portMUX_TYPE*) {}
#define IRAM_ATTR
#define DRAM_ATTR
