#include "control.h"

#include <stdlib.h>
#include <string.h>

namespace hm {

static QueueHandle_t q = nullptr;

void controlBegin() { q = xQueueCreate(8, sizeof(Command)); }

bool controlPost(const Command &c) { return q && xQueueSend(q, &c, 0) == pdTRUE; }

bool controlPostBody(CmdType type, const uint8_t *body, uint16_t len) {
  Command c;
  c.type = type;
  if (len) {
    c.data = (uint8_t *)malloc(len);
    if (!c.data) return false;
    memcpy(c.data, body, len);
    c.len = len;
  }
  if (!controlPost(c)) {
    if (c.data) free(c.data);
    return false;
  }
  return true;
}

bool controlReceive(Command *out, uint32_t toMs) {
  return q && xQueueReceive(q, out, pdMS_TO_TICKS(toMs)) == pdTRUE;
}

}  // namespace hm
