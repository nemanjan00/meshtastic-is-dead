// Linux tool fabric: instantiate hackmesh's attack Tools, register them on the
// shared ToolRegistry, and drive them from the control queue. The on-device UI
// (screen.cpp) and the web dashboard post CMD_* via postCmd; here we drain that
// queue and route each command to the owning Tool::applyCmd. Each tool crafts
// Meshtastic frames and injects them onto hm::bus, which radio_cm0 transmits —
// so the attacks (Node Blast, Ghost Ack, Route Poison, Squat, Trace Crash, Chat,
// Covert, Impersonate) actually go out on the real mesh. Mirrors the command
// dispatch + tick of the firmware's main.cpp, minus the ESP web/radio/SD plumbing
// (the tools' REST routes bind to the inert Linux api.h shim and are never served;
// the dashboard reaches the same effects through the control queue).
#include <cstdint>
#include <cstring>
#include <pb_decode.h>

#include "frame.h"
#include "control.h"
#include "tool.h"
#include "api.h"
#include "hackmesh.pb.h"
#include "config.h"
#include "channels.h"
#include "nodedb.h"
#include "radio.h"

#include "node_blast/node_blast.h"
#include "impersonate/impersonate.h"
#include "chat/chat.h"
#include "covert/covert.h"
#include "ghostack/ghostack.h"
#include "routepoison/routepoison.h"
#include "squat/squat.h"
#include "trkill/trkill.h"

namespace hm {

ToolRegistry tools;  // the global registry (defined in bus.cpp on the firmware)

namespace {
NodeBlast   g_nodeBlast;
Impersonate g_impersonate;
Chat        g_chat;
Covert      g_covert;
GhostAck    g_ghostAck;
RoutePoison g_routePoison;
Squat       g_squat;
TraceCrash  g_traceCrash;
Api         g_api;  // inert Linux shim: routes dropped, UI drives via control queue
}  // namespace

void toolsBegin(PacketBus &bus) {
  tools.add(&g_nodeBlast);
  tools.add(&g_impersonate);
  tools.add(&g_chat);
  tools.add(&g_covert);
  tools.add(&g_ghostAck);
  tools.add(&g_routePoison);
  tools.add(&g_squat);
  tools.add(&g_traceCrash);
  tools.beginAll(bus, g_api);  // each tool: set its singleton + subscribe to the bus
}

// Drain the control queue (UI/web CMD_*) and tick the tools. Called every loop.
void toolsService(PacketBus &bus) {
  Command c;
  while (controlReceive(&c, 0)) {
    switch (c.type) {
      case CMD_TX_FRAME: {  // raw frame straight to air (web /api/tx, replay, etc.)
        if (!c.data || c.len == 0) break;
        Frame f;
        f.kind = Frame::RF;
        f.dir = Frame::TX;
        f.timestampMs = millis();
        f.payload = c.data;
        f.len = c.len;
        bus.publish(f);
        break;
      }
      case CMD_SET_CONFIG: {
        hackmesh_Config cfg = hackmesh_Config_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Config_fields, &cfg)) {
          configApply(cfg);
          configSaveNVS();   // persist (preset/region/hop) — survives restart
          radioApplyConfig();
        }
        break;
      }
      case CMD_SET_CHANNELS: {
        hackmesh_Channels ch = hackmesh_Channels_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Channels_fields, &ch)) channelsSet(ch);
        break;
      }
      case CMD_SET_KEYS: {
        hackmesh_Keys ks = hackmesh_Keys_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Keys_fields, &ks)) keysSet(ks);
        break;
      }
      case CMD_SET_IDENTITY: {
        hackmesh_Identity id = hackmesh_Identity_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Identity_fields, &id)) identitySet(id);
        break;
      }
      case CMD_NODEDB_CLEAR: nodeDbClear(); break;

      case CMD_NODEBLAST:   g_nodeBlast.applyCmd(c.data, c.len); break;
      case CMD_IMPERSONATE: g_impersonate.applyCmd(c.data, c.len); break;
      case CMD_CHAT:        g_chat.applyCmd(c.data, c.len); break;
      case CMD_COVERT:      g_covert.applyCmd(c.data, c.len); break;
      case CMD_GHOSTACK:    g_ghostAck.applyCmd(c.data, c.len); break;
      case CMD_ROUTEPOISON: g_routePoison.applyCmd(c.data, c.len); break;
      case CMD_SQUAT:       g_squat.applyCmd(c.data, c.len); break;
      case CMD_TRACECRASH:  g_traceCrash.applyCmd(c.data, c.len); break;

      default: break;  // ESP-only (reboot/wifi/sd/serial-screen) — N/A on Linux
    }
  }
  tools.tickAll();
}

}  // namespace hm
