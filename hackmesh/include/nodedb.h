#pragma once
//
// Node registry: id -> {long,short} names, decoded from NodeInfo (NODEINFO_APP)
// frames off the bus using the default channel key. RAM-only and bounded
// (MAX_NODES, oldest evicted). Synced to web clients on connect + on change.

#include "frame.h"
#include "hackmesh.pb.h"

namespace hm {

void nodeDbBegin(PacketBus &bus);      // subscribe to RF RX, decode NodeInfo
void nodeDbFill(hackmesh_NodeDb *out); // snapshot into the proto (for the WS)
bool nodeDbTakeDirty();                // true once after a change (clears flag)
bool nodeDbName(uint32_t num, char *out, size_t cap);  // known name? (long|short)
int nodeDbCount();
bool nodeDbAt(int i, uint32_t *num, char *name, size_t cap, uint8_t *chan);  // iterate (DF picker)
bool nodeDbAtFull(int i, uint32_t *num, char *lng, size_t lngCap, char *sht, size_t shtCap);  // both names (clone)
void nodeDbClear();   // wipe the table (RAM + SD) and broadcast the empty set
void nodeDbLoadSd();  // restore the table from /sd/nodedb.pb (call after SD mount)
void nodeDbSaveSd();  // persist the table to SD now (loop task)
void nodeDbTick();    // call from loop(): throttled save-on-change

}  // namespace hm
