#include "hwlock.h"

namespace hm {

SemaphoreHandle_t spiLock() {
  static SemaphoreHandle_t s = nullptr;
  if (!s) s = xSemaphoreCreateMutex();  // first call must be single-threaded (setup)
  return s;
}

}  // namespace hm
