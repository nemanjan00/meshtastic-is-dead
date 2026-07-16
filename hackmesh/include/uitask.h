#pragma once
//
// On-screen UI leg — a sealed task connected only by an IN ring (bus events it
// consumes) and the control queue (commands it posts, with replies). Stub for
// now: drains the ring and counts, and demos the RPC reply path by fetching
// config. LVGL + keyboard drop in behind this seam when the T-Pager arrives.

#include "frame.h"

namespace hm {
void uiBegin(PacketBus &bus);
}
