// hackmesh on the CardputerZero (Linux board): the real firmware fabric —
// CM0 SX1262 radio -> hm::bus -> { nodedb, on-screen UI } — so the shared
// firmware UI shows LIVE mesh on the panel and the tools TX for real.
//
// uiBegin() spawns the firmware's uiTask (screenBegin + screenService loop) as a
// thread (our FreeRTOS shim), so main must NOT touch LVGL — it only inits the
// fabric and drives the radio (RX->bus, queued TX).
#include <unistd.h>
#include <csignal>
#include <cstdlib>
#include <sys/resource.h>  // setrlimit (enable core dumps even under the launcher)
#include <sys/prctl.h>     // PR_SET_DUMPABLE (launcher may mark children non-dumpable)
#include "control.h"   // controlBegin
#include "channels.h"  // storeBegin (key/channel/config store)
#include "nodedb.h"    // nodeDbBegin
#include "uitask.h"    // uiBegin (spawns the screen task)
#include "radio.h"     // radioBegin/radioLoop (CM0 SX1262)
#include "audio.h"     // audioBegin (PipeWire tones)
#include "gps.h"       // gpsBegin (u-blox NMEA on /dev/ttyS0)
#include "frame.h"     // hm::bus

namespace hm {
void toolsBegin(PacketBus &);    // src/hm_tools.cpp: register the attack tools
void toolsService(PacketBus &);  // drain the UI/web command queue + tick tools
}

static volatile sig_atomic_t g_run = 1;
// The launcher kills us with SIGTERM. Exit IMMEDIATELY via _exit (async-signal-
// safe) instead of unwinding: our worker threads (radio IRQ, audio, GPS) are
// detached/leaked and still running, so letting C++ static destructors run would
// race them (use-after-free -> glibc abort + a core on every exit). All settings
// are persisted synchronously as they change, so there is nothing to flush.
static void onSig(int) { _exit(0); }

int main() {
  signal(SIGINT, onSig);
  signal(SIGTERM, onSig);
  { struct rlimit rl{RLIM_INFINITY, RLIM_INFINITY}; setrlimit(RLIMIT_CORE, &rl); }  // dump a core on crash
  prctl(PR_SET_DUMPABLE, 1, 0, 0, 0);  // the launcher marks children non-dumpable; undo it

  hm::bus.begin();          // event bus (RX + TX frames flow through it)
  hm::controlBegin();       // RPC/command queue
  hm::storeBegin();         // key + channel + config store (file-backed NVS)
  hm::nodeDbBegin(hm::bus); // RX NodeInfo -> id->name registry (node list)
  hm::nodeDbLoadSd();       // restore the persisted node table (~/.hackmesh/sd/nodedb.bin)
  hm::audioBegin();         // PipeWire tone stream (beeps/DF tone/melodies)
  hm::gpsBegin();           // u-blox NMEA reader thread (geotag + GPS page)
  hm::toolsBegin(hm::bus);  // register attack tools (subscribe to bus, set singletons)
  hm::uiBegin(hm::bus);     // spawns uiTask: screenBegin + screenService (LVGL thread)
  if (!getenv("HM_NORADIO"))
    hm::radioBegin();       // CM0 SX1262: RX -> bus, TX (tools/dashboard) from bus

  // HM_FUZZ: flood the bus with malformed RF frames (same thread as real RX) to
  // smoke out decode-path crashes fast. Diagnostic only; off by default.
  bool fuzz = getenv("HM_FUZZ") != nullptr;
  static uint8_t fbuf[256];
  uint32_t fseq = 0;
  srand(0xC0FFEE);

  while (g_run) {
    hm::radioLoop();         // drain RX -> bus (-> ui/nodedb/tools), transmit queued TX
    hm::toolsService(hm::bus);  // run UI/web commands (CMD_*) + tick tools (paced TX)
    hm::nodeDbTick();        // throttled persist of the node registry to ~/.hackmesh/sd
    if (fuzz) {
      size_t len = (size_t)(rand() % 257);  // 0..256
      for (size_t i = 0; i < len; i++) fbuf[i] = (uint8_t)rand();
      hm::Frame f;
      f.kind = hm::Frame::RF;
      f.dir = hm::Frame::RX;
      f.payload = fbuf;
      f.len = (uint16_t)len;
      f.timestampMs = fseq++;
      f.rssi = -60;
      f.snr = 5.0f;
      hm::bus.publish(f);
    }
    usleep(fuzz ? 150 : 2000);
  }
  _exit(0);  // same reason as onSig: don't run static dtors while workers live
}
