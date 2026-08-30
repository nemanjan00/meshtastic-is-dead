#pragma once
//
// Control plane — commands from the web (AsyncTCP task) and the on-screen UI
// (ui task) funnel here and execute on the loop task. Kept OFF the bus so
// commands are never captured/replayed. Optional per-call reply (semaphore +
// caller buffer) gives synchronous RPC where needed; setters are
// fire-and-forget.

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

namespace hm {

// The one command set. Every front-end (serial / web / display) can issue any
// of these — serial carries them generically (type-3 frame + CmdType), web via
// an endpoint each, display via a menu. Add a feature = add a CmdType + a
// dispatch case; all three transports then reach it.
enum CmdType : uint8_t {
  CMD_SET_CONFIG, CMD_TX_FRAME, CMD_NODEBLAST, CMD_SET_CHANNELS, CMD_SET_KEYS,
  CMD_REBOOT, CMD_SHUTDOWN, CMD_SET_WIFI, CMD_SET_TIME, CMD_SD_FORMAT, CMD_IMPERSONATE,
  CMD_NODEDB_CLEAR, CMD_SET_IDENTITY, CMD_CHAT, CMD_NVS_BACKUP, CMD_NVS_RESTORE,
  CMD_WIFI_ENABLE,  // body: 1 byte, 0 = radio off, 1 = re-apply WiFi config
  CMD_TRACECRASH,   // body: hackmesh_TraceCrash — the traceroute crash attack
  CMD_COVERT,       // body: hackmesh_Covert — covert chat over foreign infra
  CMD_GHOSTACK,     // body: hackmesh_GhostAck — forged delivery confirmations
  CMD_ROUTEPOISON,  // body: hackmesh_RoutePoison — forged traceroute next_hops
  CMD_SQUAT,        // body: hackmesh_Squat — preemptive dedup poisoning
  CMD_HELLO,        // no body — serial dashboard handshake: enable the serial
                    // Envelope stream + dump full state (the WS-greeting equiv)
  CMD_SCREEN_REQ,   // body: 1 byte (half flag) — reply one screen frame on serial
                    // (0xCE 0xCA | 5 | len | [w:2LE][h:2LE][rle16]); HAS_SCREEN only
  CMD_SCREEN_TAP,   // body: [x:2LE][y:2LE] — inject a pointer tap (HAS_SCREEN)
  CMD_SCREEN_KEY,   // body: [raw:1][code:4LE] — inject a key (HAS_SCREEN)
  CMD_SD_CAPTURE,   // body: 1 byte (1 = start capture, 0 = stop) — microSD RF capture
  CMD_SD_REPLAY,    // body: filename (or empty = replay last) — re-TX a capture on-air
  CMD_SD_LOAD       // body: filename (or empty = load last) — inject a capture as RX (no on-air TX)
};

struct Command {
  CmdType type;
  uint8_t *data = nullptr;   // heap request body; the consumer frees it
  uint16_t len = 0;
  uint8_t *resp = nullptr;   // caller-owned reply buffer (not freed here)
  uint16_t respCap = 0;
  uint16_t *respLen = nullptr;
  SemaphoreHandle_t done = nullptr;  // null = fire-and-forget
};

void controlBegin();
bool controlPost(const Command &c);                                   // enqueue by value
bool controlPostBody(CmdType type, const uint8_t *body, uint16_t len);  // heap-copy, fire-and-forget
bool controlReceive(Command *out, uint32_t toMs);                     // loop drains

}  // namespace hm
