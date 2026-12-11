// Linux-board definitions of the firmware's core globals (normally in main.cpp):
// the packet bus + the shared-bus locks (no-op-ish on Linux, real std::mutex-backed).
#include "frame.h"       // PacketBus bus
#include "hwlock.h"      // spiLock()
#include "serialbus.h"   // serialTxMux()
#include <freertos/semphr.h>
namespace hm {
PacketBus bus;
SemaphoreHandle_t spiLock() { static SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutex(); return m; }
SemaphoreHandle_t serialTxMux() { static SemaphoreHandle_t m = xSemaphoreCreateMutex(); return m; }
}  // namespace hm
