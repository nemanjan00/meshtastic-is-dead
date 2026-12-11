// Linux-board link stubs for the hardware + tool subsystems that screen.cpp
// calls. The UI renders with these as no-ops; they get wired to the Linux radio
// / ALSA / gpsd incrementally (audio + GPS after the UI, per the plan). The
// portable data subsystems (nodedb/meshpkt/channels/config/control/log) are
// compiled for real, not stubbed.
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include "audio.h"
#include "gps.h"
#include "power.h"
#include "radio.h"
#include "sdcap.h"
#include "relay.h"
#include "df.h"

namespace hm {

// NOTE: audio (PipeWire -> ES8389) is in src/hm_audio.cpp; GPS (u-blox NMEA on
// /dev/ttyS0 @115200, EXT5V-powered) is in src/hm_gps.cpp — both real now.

// ---- power: battery via the bq27220 fuel gauge (sysfs power_supply) ----
static long sysfsLong(const char* path, long dflt) {
  FILE* f = fopen(path, "r");
  if (!f) return dflt;
  long v = dflt;
  if (fscanf(f, "%ld", &v) != 1) v = dflt;
  fclose(f);
  return v;
}
static Power g_pwLast;
void powerBegin() {}
Power powerRead() {
  const char* base = "/sys/class/power_supply/bq27220-0/";
  auto rd = [&](const char* leaf, long d) {
    char p[128]; snprintf(p, sizeof(p), "%s%s", base, leaf); return sysfsLong(p, d);
  };
  Power p;
  long cap = rd("capacity", -1);
  if (cap < 0) { g_pwLast = Power{}; return g_pwLast; }  // no gauge -> present=false
  p.present = true;
  p.soc = (uint8_t)(cap > 100 ? 100 : cap);
  p.mv = (uint16_t)(rd("voltage_now", 0) / 1000);  // uV -> mV
  long cur = rd("current_now", 0);                 // uA, + into / - out of battery
  p.currentMa = (int16_t)(cur / 1000);
  p.charging = cur > 0;                            // sign of current = charge direction
  p.tempC = (int16_t)(rd("temp", 0) / 10);        // deci-degC -> degC (0 if absent)
  p.tteMin = 0xFFFF;
  p.ttfMin = 0xFFFF;
  g_pwLast = p;
  return p;
}
Power powerLast() { return g_pwLast; }
ChargerStatus powerChargerStatus() { return ChargerStatus{}; }
void powerSetTime(time_t) {}
void powerServiceRtc() {}
bool powerRtcPresent() { return false; }
void powerRequestShutdown() {}
int32_t powerTzMin() {  // OS timezone offset (min east of UTC) — device clock is UTC
  time_t t = time(nullptr);
  struct tm lt;
  localtime_r(&t, &lt);
  return (int32_t)(lt.tm_gmtoff / 60);
}
void powerSetTzMin(int32_t) {}  // OS owns the timezone on Linux
void powerGpsEnable(bool) {}
bool powerGpsEnabled() { return false; }
void powerAmpEnable(bool) {}
void powerSdEnable(bool) {}
void powerHaptic() {}
void powerGaugeReset() {}


// ---- sdcap (RF capture still stubbed; but the file-backed SD shim IS always
// available, so report present -> nodedb persistence (nodeDbSaveSd/LoadSd) runs) ----
bool sdcapPresent() { return true; }
bool sdcapCapturing() { return false; }
bool sdcapReplaying() { return false; }
uint32_t sdcapCount() { return 0; }
const char* sdcapLastFile() { return ""; }
const char* sdcapStartCapture(const char*) { return ""; }
void sdcapStopCapture() {}
bool sdcapReplayLast() { return false; }
bool sdcapReplay(const char*) { return false; }
bool sdcapLoadLast() { return false; }
bool sdcapLoad(const char*) { return false; }
int sdcapList(char (*)[32], int) { return 0; }
bool sdcapSaveRecords(const SdCapRec*, int) { return false; }
void sdcapLogEvent(const char*, const char*) {}
int sdcapTail(const char*, char (*)[64], int) { return 0; }
bool sdcapFormat() { return false; }
void sdcapTick() {}

// ---- relay / df (RF features; wire to hm-radio later) ----
void relaySetActive(bool) {}
bool relayActive() { return false; }
uint32_t relayForwarded() { return 0; }
void relayTick() {}
void dfSetTarget(uint32_t, uint8_t) {}
void dfSetActive(bool) {}
bool dfActive() { return false; }
void dfTick() {}
int dfRssi() { return 0; }
uint32_t dfAgeMs() { return 0xffffffff; }
uint32_t dfTarget() { return 0; }
uint8_t dfTargetChan() { return 0; }
uint32_t dfSource() { return 0; }
void dfSetHop(uint8_t) {}
uint8_t dfHop() { return 3; }
void dfSetPeriod(uint32_t) {}
uint32_t dfPeriod() { return 1000; }
uint32_t dfMinPeriodMs() { return 1000; }
void dfSetProbe(bool) {}
bool dfProbe() { return false; }
void dfSetSource(uint32_t) {}

// NOTE: the tool run-state / message-log accessors (nodeBlastRunning, chatCount,
// chatMsg, covertCount, ...) are NOT stubbed here anymore — the real tool classes
// (tools/*/*.cpp, now compiled + driven by src/hm_tools.cpp) provide them.

}  // namespace hm
