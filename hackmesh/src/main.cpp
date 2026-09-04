// hackmesh - a Swiss-army multitool for Meshtastic debugging/hacking.
//
//   * A typed event bus carries RF frames, logs, config-changes and control
//     signals - one fabric to every consumer. RF payloads stay opaque; `kind`
//     is a transport tag, not a semantic layer. Bus publish is mutex-guarded
//     (logs come from many tasks); handlers stay quick.
//   * Bus legs: WebSocket, serial (USB CDC), the on-screen UI (via an IN ring),
//     and the radio. Consumers filter by kind (SD/analyzer = RF; log views = LOG).
//   * Control plane is OFF the bus: web + UI post commands to the loop task via
//     an RPC queue (so commands are never captured/replayed).
//   * Protobuf all the way in C: WS = typed Envelope, REST = protobuf bodies.

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_sntp.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "api.h"
#include "channels.h"
#include "config.h"
#include "control.h"
#include "dashboard_html_gz.h"
#include "hwlock.h"
#include "frame.h"
#include "gps.h"
#include "hackmesh.pb.h"
#include "df.h"
#include "sdcap.h"
#include "screen.h"
#include "relay.h"
#include "hm_log.h"
#include "nodedb.h"
#include "power.h"
#include "presets.h"
#include "radio.h"
#include "serialbus.h"
#include "tool.h"
#include "node_blast/node_blast.h"
#include "impersonate/impersonate.h"
#include "chat/chat.h"
#include "covert/covert.h"
#include "ghostack/ghostack.h"
#include "routepoison/routepoison.h"
#include "squat/squat.h"
#include "trkill/trkill.h"
#include "uitask.h"

using namespace hm;

// WiFi is configured at runtime (WifiConfig in NVS), set from any front-end via
// CMD_SET_WIFI - no compile-time secrets. Defaults to the 'hackmesh' SoftAP;
// point it at your LAN (AP+STA) over serial/web to reach the dashboard on the
// network. See wifiApply().

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");  // every message is a typed protobuf Envelope
static Api api(server);
static NodeBlast nodeBlast;
static Impersonate impersonate;
static Chat chat;
static Covert covert;
static GhostAck ghostAck;
static RoutePoison routePoison;
static Squat squat;
static TraceCrash traceCrash;

// --- WebSocket + serial: forward each bus event as a typed Envelope ----------
static void streamFrame(const Frame &f) {
  // Build once, fan out to whoever's listening: WS clients and/or a serial
  // dashboard (armed by CMD_HELLO). Skip the encode entirely when nobody is.
  if (ws.count() == 0 && !serialBus.streamOn()) return;

  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  if (f.kind == Frame::RF) {
    env.which_msg = hackmesh_Envelope_frame_tag;
    hackmesh_Frame &m = env.msg.frame;
    m.direction = (f.dir == Frame::TX) ? hackmesh_Direction_DIRECTION_TX
                                       : hackmesh_Direction_DIRECTION_RX;
    m.timestamp_ms = f.timestampMs;
    m.rssi = f.rssi;
    m.snr = f.snr;
    m.frequency = f.frequency;
    m.preset = f.preset;
    m.lat = f.lat;
    m.lon = f.lon;
    m.epoch = f.epoch;
    size_t n = f.len < sizeof(m.payload.bytes) ? f.len : sizeof(m.payload.bytes);
    if (n && f.payload) memcpy(m.payload.bytes, f.payload, n);
    m.payload.size = n;
  } else if (f.kind == Frame::LOG) {
    env.which_msg = hackmesh_Envelope_log_tag;
    hackmesh_Log &l = env.msg.log;
    l.timestamp_ms = f.timestampMs;
    l.level = (hackmesh_LogLevel)f.level;
    l.epoch = (uint32_t)time(nullptr);  // real wall-clock from the RTC
    size_t n = f.len < sizeof(l.text) - 1 ? f.len : sizeof(l.text) - 1;
    if (n && f.payload) memcpy(l.text, f.payload, n);
    l.text[n] = 0;
  } else if (f.kind == Frame::CONFIG) {
    env.which_msg = hackmesh_Envelope_config_tag;
    configFill(&env.msg.config);
  } else {
    return;  // CONTROL is internal; not forwarded to clients
  }

  uint8_t buf[512];  // a max 256B payload encodes to ~305B; headroom so encode never fails
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (pb_encode(&os, hackmesh_Envelope_fields, &env)) {
    if (ws.count()) ws.binaryAll(buf, os.bytes_written);
    if (serialBus.streamOn()) serialBus.sendEnvelope(buf, os.bytes_written);
  }
}

// --- RF backfill ring: keep the last N RF frames in RAM so a web client that
// connects LATER gets recent history, not just frames from the moment it joined.
// Buffered unconditionally (even with no client), replayed on WS_EVT_CONNECT.
struct RfEntry {
  uint8_t payload[256];
  uint16_t len;
  uint8_t dir, preset;
  int16_t rssi;
  float snr;
  uint32_t freq, ts, epoch;
  float lat, lon;
};
static constexpr int RF_RING = 2048;  // ~600 KB in PSRAM (RfEntry ~292 B) - deep history
static RfEntry *s_rfRing = nullptr;
static int s_rfHead = 0, s_rfCount = 0;

static void rfRingStore(const Frame &f) {
  if (f.kind != Frame::RF || !f.payload || !f.len || !s_rfRing) return;
  RfEntry &e = s_rfRing[s_rfHead];
  size_t n = f.len < sizeof(e.payload) ? f.len : sizeof(e.payload);
  memcpy(e.payload, f.payload, n);
  e.len = n;
  e.dir = f.dir;
  e.preset = f.preset;
  e.rssi = f.rssi;
  e.snr = f.snr;
  e.freq = f.frequency;
  e.ts = f.timestampMs;
  e.epoch = f.epoch;
  e.lat = f.lat;
  e.lon = f.lon;
  s_rfHead = (s_rfHead + 1) % RF_RING;
  if (s_rfCount < RF_RING) s_rfCount++;
}

// Encode one buffered RF frame as an Envelope (mirror of streamFrame's RF path).
static size_t encodeRfEntry(const RfEntry &e, uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_frame_tag;
  hackmesh_Frame &m = env.msg.frame;
  m.direction = (e.dir == Frame::TX) ? hackmesh_Direction_DIRECTION_TX
                                     : hackmesh_Direction_DIRECTION_RX;
  m.timestamp_ms = e.ts;
  m.rssi = e.rssi;
  m.snr = e.snr;
  m.frequency = e.freq;
  m.preset = e.preset;
  m.lat = e.lat;
  m.lon = e.lon;
  m.epoch = e.epoch;
  memcpy(m.payload.bytes, e.payload, e.len);
  m.payload.size = e.len;
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeConfigEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_config_tag;
  configFill(&env.msg.config);
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeChannelsEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_channels_tag;
  channelsGet(&env.msg.channels);
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeKeysEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_keys_tag;
  keysGet(&env.msg.keys);
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeWifiEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_wifi_tag;
  wifiGetPublic(&env.msg.wifi);  // passwords stripped in the store (one place)
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static hackmesh_WifiState g_wifiState = hackmesh_WifiState_WIFI_STATE_AP_ONLY;

// Cached link status - written ONLY on the loop task and the WiFi-event task,
// read by the HTTP/WS handlers (async task) via fillWifiStatus. This keeps live
// esp_wifi calls off the async task, so a dashboard client connecting while
// wifiApply() reconfigures the radio can't race the esp_wifi API.
// The cache IS a WifiStatus (same fields as the proto) - fillWifiStatus just
// copies it and stamps mode/state, so it can't drift from the schema.
static hackmesh_WifiStatus g_st = hackmesh_WifiStatus_init_zero;
static bool g_wifiEvtHooked = false;

static void wifiCacheSta() {  // loop / event task only
  strlcpy(g_st.sta_ip, WiFi.localIP().toString().c_str(), sizeof(g_st.sta_ip));
  strlcpy(g_st.gateway, WiFi.gatewayIP().toString().c_str(), sizeof(g_st.gateway));
  strlcpy(g_st.dns, WiFi.dnsIP().toString().c_str(), sizeof(g_st.dns));
  strlcpy(g_st.sta_ssid, WiFi.SSID().c_str(), sizeof(g_st.sta_ssid));
  g_st.rssi = WiFi.RSSI();
}
static void wifiClearSta() { g_st.sta_ip[0] = g_st.gateway[0] = g_st.dns[0] = g_st.sta_ssid[0] = 0; g_st.rssi = 0; }

// Bring WiFi up from the stored config. NON-BLOCKING: the STA join runs in the
// background and a WiFi event finishes the story (old code busy-waited up to 10s
// on the loop task, starving RF/serial/GPS). The 'hackmesh' AP always stays up
// while joining, so a bad credential can never lock you out.
// WiFi radio on/off intent, persisted (separate from the AP/STA config) so a
// deliberate "WiFi off" survives reboot instead of coming back up every boot.
static bool wifiWanted() {
  Preferences p; bool on = true;
  if (p.begin("hm-net", true)) { on = p.getBool("on", true); p.end(); }
  return on;
}
static void wifiWantedSave(bool on) {
  Preferences p;
  if (p.begin("hm-net", false)) { p.putBool("on", on); p.end(); }
}
static void wifiApply() {
  hackmesh_WifiConfig w;
  wifiGet(&w);
  const char *apSsid = w.ap_ssid[0] ? w.ap_ssid : "hackmesh";
  const char *apPass = w.ap_pass[0] ? w.ap_pass : nullptr;  // null => open AP
  bool wantSta = (w.mode != hackmesh_WifiMode_WIFI_MODE_AP) && w.sta_ssid[0];

  if (!g_wifiEvtHooked) {  // register once - updates state/cache without blocking
    g_wifiEvtHooked = true;
    WiFi.onEvent([](WiFiEvent_t e) {
      if (e == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
        wifiCacheSta();
        g_wifiState = hackmesh_WifiState_WIFI_STATE_CONNECTED;
        logf("wifi: STA up ip=%s (reach the dashboard here)", g_st.sta_ip);
        // NTP: real UTC epoch for logs/captures on RTC-less boards (Heltec) and
        // drift correction on RTC ones. configTime starts SNTP (async); the sync
        // callback adopts the time via powerSetTime (system clock + RTC write).
        configTime(0, 0, "pool.ntp.org");  // device clock is UTC (TZ=UTC0)
        static bool s_ntpHooked = false;
        if (!s_ntpHooked) {
          s_ntpHooked = true;
          sntp_set_time_sync_notification_cb([](struct timeval *) {
            powerSetTime(time(nullptr));  // sntp task: powerSetTime is any-task-safe
            logf("ntp: time synced (%lu)", (unsigned long)time(nullptr));
          });
        }
      } else if (e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        bool wasUp = (g_wifiState == hackmesh_WifiState_WIFI_STATE_CONNECTED);
        wifiClearSta();
        if (g_wifiState != hackmesh_WifiState_WIFI_STATE_AP_ONLY) {
          g_wifiState = hackmesh_WifiState_WIFI_STATE_CONNECTING;  // core auto-reconnects
          // The core's reconnect loop fires this per attempt - 100 lines/toasts
          // per outage. Log the real drop, then at most one flap line per 10 s.
          static uint32_t lastDisc = 0;
          uint32_t now = millis();
          if (wasUp || now - lastDisc > 10000) {
            lastDisc = now;
            logfW(wasUp ? "wifi: STA disconnected - AP still up" : "wifi: STA still reconnecting...");
          }
        }
      }
    });
  }

  if (WiFi.getMode() & WIFI_MODE_STA) WiFi.disconnect(false, true);  // clear prior assoc
  wifiClearSta();
  if (wantSta) {
    WiFi.mode(WIFI_AP_STA);       // keep the AP up as a safety net while joining
    WiFi.softAP(apSsid, apPass);
    WiFi.begin(w.sta_ssid, w.sta_pass);  // async - GOT_IP event finishes it
    g_wifiState = hackmesh_WifiState_WIFI_STATE_CONNECTING;
    logf("wifi: joining '%s'... (AP '%s' stays up)", w.sta_ssid, apSsid);
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(apSsid, apPass);
    g_wifiState = hackmesh_WifiState_WIFI_STATE_AP_ONLY;
  }
  WiFi.setSleep(false);  // disable WiFi modem power-save - otherwise HTTP/WS lag
  strlcpy(g_st.ap_ip, WiFi.softAPIP().toString().c_str(), sizeof(g_st.ap_ip));
  logf("wifi: AP '%s' ip=%s", apSsid, g_st.ap_ip);
}

// Read-only: serves the async HTTP/WS handlers from the cache (no esp_wifi here).
static void fillWifiStatus(hackmesh_WifiStatus *s) {
  hackmesh_WifiConfig w;
  wifiGet(&w);
  *s = g_st;  // cached sta_ip/ap_ip/gateway/dns/sta_ssid/rssi
  s->mode = w.mode;
  s->state = g_wifiState;
  if (g_wifiState != hackmesh_WifiState_WIFI_STATE_CONNECTED && w.sta_ssid[0])
    strlcpy(s->sta_ssid, w.sta_ssid, sizeof(s->sta_ssid));  // show configured SSID when down
}

// Refresh RSSI periodically on the loop task (keeps the esp_wifi read off async).
static void wifiStatusTick() {
  static uint32_t last = 0;
  if (g_wifiState == hackmesh_WifiState_WIFI_STATE_CONNECTED && millis() - last > 3000) {
    last = millis();
    g_st.rssi = WiFi.RSSI();
  }
}

static size_t encodeWifiStatusEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_wifi_status_tag;
  fillWifiStatus(&env.msg.wifi_status);
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeGpsRtcEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_gps_rtc_tag;
  hackmesh_GpsRtc &g = env.msg.gps_rtc;
  GpsFix fx = gpsFix();
#ifdef HAS_GPS
  g.gps_present = true;
#endif
  g.gps_fix = fx.valid;
  g.lat = fx.lat;
  g.lon = fx.lon;
  g.sats = fx.sats;
  g.gps_time_valid = fx.timeValid;
  g.rtc_present = powerRtcPresent();
  g.epoch = (uint32_t)time(nullptr);
  g.tz_offset_min = powerTzMin();
  g.gps_enabled = gpsEnabled();
  Power p = powerLast();  // I2C-free cached read (safe off the UI task)
  g.batt_present = p.present;
  g.batt_soc = p.soc;
  g.batt_charging = p.charging;
  g.batt_current_ma = p.currentMa;
  g.batt_tte_min = p.tteMin;
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeNodeDbEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_node_db_tag;
  nodeDbFill(&env.msg.node_db);
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static size_t encodeSdStatusEnvelope(uint8_t *buf, size_t cap) {
  hackmesh_Envelope env = hackmesh_Envelope_init_zero;
  env.which_msg = hackmesh_Envelope_sd_status_tag;
  hackmesh_SdStatus &s = env.msg.sd_status;
  s.present = sdcapPresent();
  s.capturing = sdcapCapturing();
  s.replaying = sdcapReplaying();
  s.count = sdcapCount();
  strlcpy(s.last, sdcapLastFile(), sizeof(s.last));
  if (s.present) {  // newline-joined capture list (newest first)
    char caps[16][32];
    int nc = sdcapList(caps, 16);
    size_t o = 0;
    for (int i = 0; i < nc; i++) {
      size_t l = strlen(caps[i]);
      if (o + l + 1 >= sizeof(s.captures)) break;
      memcpy(s.captures + o, caps[i], l); o += l;
      s.captures[o++] = '\n';
    }
    s.captures[o] = 0;
  }
  pb_ostream_t os = pb_ostream_from_buffer(buf, cap);
  return pb_encode(&os, hackmesh_Envelope_fields, &env) ? os.bytes_written : 0;
}

static volatile int s_wsConn = 0, s_wsDisc = 0;  // WS connect/disconnect churn (debug)

using EnvEncoder = size_t (*)(uint8_t *, size_t);

// The device's mutable state, in the order a fresh client should receive it.
static EnvEncoder const kStateEncoders[] = {
    encodeConfigEnvelope, encodeChannelsEnvelope, encodeKeysEnvelope,
    encodeWifiEnvelope, encodeWifiStatusEnvelope, encodeGpsRtcEnvelope,
    encodeNodeDbEnvelope, encodeSdStatusEnvelope,
};

// NodeDb streams its nodes (callback), so a full 1000-node envelope can reach
// ~57 KB - too big for the stack. Encode into a scratch PSRAM buffer (freed
// immediately); other envelopes are tiny but share the path harmlessly.
static void broadcast(EnvEncoder enc) {
  const size_t cap = 80 * 1024;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
  if (!buf) return;
  size_t n = enc(buf, cap);
  if (n) {
    if (ws.count()) ws.binaryAll(buf, n);
    if (serialBus.streamOn()) serialBus.sendEnvelope(buf, (uint16_t)n);  // keep serial in sync
  }
  free(buf);
}

// Serial dashboard handshake (CMD_HELLO): the serial equivalent of the WS
// connect greeting — arm the serial Envelope stream, then dump full state
// (config/channels/keys/wifi/gps/nodedb) so a USB-only client comes up populated
// exactly like a WiFi one. Then the RF-history backfill (the WiFi client pulls it
// over HTTP /api/history, which serial can't reach), then live frames via streamFrame().
static void serialHello() {
  serialBus.enableStream();
  const size_t cap = 80 * 1024;  // nodedb envelope can be large (streamed nodes)
  uint8_t *buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
  if (!buf) return;
  for (EnvEncoder enc : kStateEncoders) {
    size_t n = enc(buf, cap);
    if (n) serialBus.sendEnvelope(buf, (uint16_t)n);
  }
  // RF history backfill: replay the ring oldest->newest as frame Envelopes (same
  // encoding as live frames + /api/history), so a serial dashboard prefills recent
  // packets instead of only seeing traffic from HELLO onward. Paced by writeChunked.
  if (s_rfRing) {
    int start = (s_rfHead - s_rfCount + RF_RING) % RF_RING;
    for (int i = 0; i < s_rfCount; i++) {
      size_t n = encodeRfEntry(s_rfRing[(start + i) % RF_RING], buf, cap);
      if (n) serialBus.sendEnvelope(buf, (uint16_t)n);
    }
  }
  free(buf);
}

static void onWsEvent(AsyncWebSocket *, AsyncWebSocketClient *client,
                      AwsEventType type, void *, uint8_t *, size_t) {
  if (type == WS_EVT_CONNECT) {
    logf("ws client %u connected", client->id());
    const size_t cap = 80 * 1024;  // NodeDb envelope can be large (streamed nodes)
    uint8_t *buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (buf) {
      for (EnvEncoder enc : kStateEncoders) {  // sync full state to the new client
        size_t n = enc(buf, cap);
        if (n) client->binary(buf, n);
      }
      free(buf);
    }
    // RF history is pulled by the client over HTTP (/api/history) - reliable and
    // immune to the reconnect churn during page load. WS carries only live state.
    s_wsConn++;
  } else if (type == WS_EVT_DISCONNECT) {
    s_wsDisc++;
  }
}

// --- control plane: drain the RPC queue on the loop task ---------------------
static void drainCommands() {
  Command c;
  while (controlReceive(&c, 0)) {
    switch (c.type) {
      case CMD_TX_FRAME: {
        if (!c.data || c.len == 0) { logfW("tx: empty frame ignored"); break; }  // no 0-length on-air transmit
        if (c.len > 256) logfW("tx: frame %u B > 256, radio will truncate", (unsigned)c.len);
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
          configSaveNVS();  // survive reboot/reflash (NVS persists across app flash)
          radioApplyConfig();
          Frame f;
          f.kind = Frame::CONFIG;  // broadcast the change to all consumers
          f.timestampMs = millis();
          bus.publish(f);
        }
        break;
      }
      case CMD_NODEBLAST:
        nodeBlast.applyCmd(c.data, c.len);
        break;
      case CMD_IMPERSONATE:
        impersonate.applyCmd(c.data, c.len);
        break;
      case CMD_CHAT:
        chat.applyCmd(c.data, c.len);
        break;
      case CMD_COVERT:
        covert.applyCmd(c.data, c.len);
        break;
      case CMD_GHOSTACK:
        ghostAck.applyCmd(c.data, c.len);
        break;
      case CMD_ROUTEPOISON:
        routePoison.applyCmd(c.data, c.len);
        break;
      case CMD_SQUAT:
        squat.applyCmd(c.data, c.len);
        break;
      case CMD_TRACECRASH:
        traceCrash.applyCmd(c.data, c.len);
        break;
      case CMD_SET_IDENTITY: {
        hackmesh_Identity id = hackmesh_Identity_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Identity_fields, &id)) identitySet(id);  // persist to NVS
        break;
      }
      case CMD_NODEDB_CLEAR:
        nodeDbClear();
        break;
      case CMD_NVS_BACKUP:
        storeBackupSd();
        break;
      case CMD_NVS_RESTORE:
        storeRestoreSd();
        break;
      case CMD_WIFI_ENABLE: {
        bool on = c.len >= 1 && c.data[0];
        wifiWantedSave(on);  // persist so it survives reboot
        if (on) { wifiApply(); logf("wifi: on"); }
        else { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); logf("wifi: off"); }
        break;
      }
      case CMD_REBOOT:
        logf("reboot requested");
        delay(100);
        ESP.restart();
        break;
      case CMD_SHUTDOWN:
        logf("shutdown requested (PMU power-off)");
#ifdef HAS_SCREEN
        powerRequestShutdown();  // UI task opens BATFET (ship mode) - real power-off
#else
        delay(100);
        esp_deep_sleep_start();  // Heltec: no BQ25896/menu, just halt the CPU
#endif
        break;
      case CMD_SD_FORMAT:
        sdcapFormat();  // unconditional FAT32 format (UI already confirmed); WDT-safe
        broadcast(encodeSdStatusEnvelope);
        break;
      case CMD_SD_CAPTURE:
        if (c.len >= 1 && c.data[0]) sdcapStartCapture();
        else sdcapStopCapture();
        broadcast(encodeSdStatusEnvelope);
        break;
      case CMD_SD_REPLAY: {  // filename in body, or empty = replay last
        char name[40] = "";
        if (c.len) { size_t n = c.len < sizeof(name) - 1 ? c.len : sizeof(name) - 1; memcpy(name, c.data, n); name[n] = 0; }
        if (name[0]) sdcapReplay(name); else sdcapReplayLast();
        broadcast(encodeSdStatusEnvelope);
        break;
      }
      case CMD_SD_LOAD: {  // filename in body, or empty = load last — inject as RX, no on-air TX
        char name[40] = "";
        if (c.len) { size_t n = c.len < sizeof(name) - 1 ? c.len : sizeof(name) - 1; memcpy(name, c.data, n); name[n] = 0; }
        if (name[0]) sdcapLoad(name); else sdcapLoadLast();
        broadcast(encodeSdStatusEnvelope);
        break;
      }
      case CMD_HELLO:
        serialHello();  // serial dashboard connected: stream + full-state dump
        break;
#ifdef HAS_SCREEN
      case CMD_SCREEN_REQ: {  // serial screen mirror: reply one RLE16 frame
        int w = 0, h = 0;
        size_t len = 0;
        const uint8_t *fr = hm::screenShadowFrame(&w, &h, c.len >= 1 && c.data[0], &len);
        if (fr && len + 4 <= 0xffff) serialBus.sendScreen((uint16_t)w, (uint16_t)h, fr, (uint16_t)len);
        break;
      }
      case CMD_SCREEN_TAP:
        if (c.len >= 4)
          hm::screenInjectTap(c.data[0] | (c.data[1] << 8), c.data[2] | (c.data[3] << 8));
        break;
      case CMD_SCREEN_KEY:
        if (c.len >= 5)
          hm::screenInjectKey((uint32_t)c.data[1] | ((uint32_t)c.data[2] << 8) |
                                  ((uint32_t)c.data[3] << 16) | ((uint32_t)c.data[4] << 24),
                              c.data[0] != 0);
        break;
#endif
      case CMD_SET_CHANNELS: {
        hackmesh_Channels ch = hackmesh_Channels_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Channels_fields, &ch)) {
          channelsSet(ch);       // persist to NVS
          broadcast(encodeChannelsEnvelope);  // keep clients in sync
        }
        break;
      }
      case CMD_SET_KEYS: {
        hackmesh_Keys ks = hackmesh_Keys_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Keys_fields, &ks)) {
          keysSet(ks);
          broadcast(encodeKeysEnvelope);
        }
        break;
      }
      case CMD_SET_WIFI: {
        hackmesh_WifiConfig w = hackmesh_WifiConfig_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_WifiConfig_fields, &w)) {
          wifiSet(w);            // persist to NVS (empty field = keep stored)
          wifiApply();           // reconfigure the radios now (STA join / AP)
          broadcast(encodeWifiEnvelope);        // keep clients in sync
          broadcast(encodeWifiStatusEnvelope);  // and the resulting link state / IPs
        }
        break;
      }
      case CMD_SET_TIME: {
        hackmesh_SetTime st = hackmesh_SetTime_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_SetTime_fields, &st)) {
          if (st.set_clock) powerSetTime((time_t)st.epoch);  // system clock + queued RTC write
          if (st.set_tz) powerSetTzMin(st.tz_offset_min);
          broadcast(encodeGpsRtcEnvelope);
        }
        break;
      }
    }
    if (c.data) free(c.data);
    if (c.done) xSemaphoreGive(c.done);
  }
}

// --- HTTP ---------------------------------------------------------------------
static void handleRoot(AsyncWebServerRequest *req) {
  req->client()->setNoDelay(true);  // disable Nagle - else the 55 KB gz page
                                    // trickles out one ack-clocked segment at a time
  auto *resp = req->beginResponse(200, "text/html", dashboard_html_gz, dashboard_html_gz_len);
  resp->addHeader("Content-Encoding", "gzip");
  req->send(resp);
}

// Boot-capture window: the native USB-CDC re-enumerates on every reboot/flash, so
// the early init log (radio begin retries, "NO RADIO", tx-cfg) scrolls past before
// you can attach `cat /dev/ttyACM0`. Hold here, printing a countdown, so you have
// time to connect. Set to 0 (or -D HACKMESH_BOOT_DELAY_MS=0) once done debugging.
#ifndef HACKMESH_BOOT_DELAY_MS
#define HACKMESH_BOOT_DELAY_MS 0  // set >0 (ms) to hold a countdown at boot for post-flash log capture
#endif

void setup() {
  Serial.begin(115200);
  delay(200);
  for (int ms = HACKMESH_BOOT_DELAY_MS; ms > 0; ms -= 500) {
    Serial.printf("boot in %d.%ds - attach serial now\r\n", ms / 1000, (ms % 1000) / 100);
    delay(500);
  }
  bus.begin();       // publish mutex (logs/frames from many tasks)
  spiLock();         // create the shared-SPI mutex before the ui task starts
  controlBegin();    // RPC queue
  storeBegin();      // key + channel store (NVS; survives app reflash)
  powerBegin();      // RTC -> system time (real log timestamps) + battery + tz
  gpsBegin();        // GPS for wardriving geotags
  logf("hackmesh booting - meshtastic multitool");

  wifiApply();  // AP / STA / AP+STA from the stored (NVS) WiFi config. ALWAYS bring
                // the stack up so AsyncTCP/server.begin() have a netif — going
                // straight to WIFI_OFF here crashed boot (no lwIP interface). If
                // WiFi is persisted-off we turn it off AFTER setup (queued below),
                // which is the same path the runtime toggle uses safely.

  // WS leg first, so early logs reach any client that connects.
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  bus.subscribe(streamFrame);
  // RF backfill ring in PSRAM (falls back to heap): buffers recent RF frames so a
  // web client that connects later sees history, not just live traffic.
  s_rfRing = (RfEntry *)heap_caps_malloc(RF_RING * sizeof(RfEntry), MALLOC_CAP_SPIRAM);
  if (!s_rfRing) s_rfRing = (RfEntry *)malloc(RF_RING * sizeof(RfEntry));
  if (s_rfRing) bus.subscribe(rfRingStore);

  // Other bus legs.
  serialBus.begin(bus);  // serial leg (frames RF only; logs go via Serial.println)
  radioBegin();          // radio: RX->bus, TX-from-bus verbatim
  radioApplyConfig();    // boot into the SAME state a web "Save Radio" produces (full
                         // standby->freq/BW/SF/CR->PA-arm->RX apply) — some cold boots
                         // otherwise needed a manual Save before TX went out decodable
  nodeDbBegin(bus);      // decode NodeInfo -> id->name registry (RAM, bounded)
  dfBegin(bus);          // direction finding: RSSI tracking + traceroute probes
  sdcapBegin(bus);       // microSD capture/replay leg (RF frames -> file)
  nodeDbLoadSd();        // restore the node registry from SD (after the mount above)
  relayBegin(bus);       // rogue relay: dedup + re-TX (background, toggled in UI)
  uiBegin(bus);          // on-screen UI leg (IN ring + task)

  // Dashboard.
  server.on("/", HTTP_GET, handleRoot);

#ifdef HAS_SCREEN
  // Live screen mirror: one RLE16-compressed frame (X-Width/X-Height = pixel
  // dims, X-Encoding: rle16), ?half=1 for a 2x-downscaled 4x-smaller frame.
  // The dashboard polls this ~5fps and paints it to a canvas. Snapshot +
  // compress happens up front, so the serve itself is tiny and can't tear.
  server.on("/api/screen", HTTP_GET, [](AsyncWebServerRequest *req) {
    int w = 0, h = 0;
    size_t len = 0;
    const uint8_t *fr = hm::screenShadowFrame(&w, &h, req->hasParam("half"), &len);
    if (!fr) { req->send(404, "text/plain", "no screen"); return; }
    req->client()->setNoDelay(true);  // same as the gz page: no ack-clocked trickle
    auto *resp = req->beginResponse(200, "application/octet-stream", fr, len);
    resp->addHeader("X-Width", String(w));
    resp->addHeader("X-Height", String(h));
    resp->addHeader("X-Encoding", "rle16");
    req->send(resp);
  });

  // Web "touchscreen": drive the on-screen LVGL UI from the mirror. Tap at
  // (x,y) in mirror-frame pixels; the device replays it as a synthetic pointer
  // click. Fire-and-forget (200, no body) — injection just parks intent for the
  // UI task, so these return instantly and never block on the display.
  server.on("/api/screen/tap", HTTP_POST, [](AsyncWebServerRequest *req) {
    if (!req->hasParam("x") || !req->hasParam("y")) { req->send(400, "text/plain", "need x,y"); return; }
    hm::screenInjectTap(req->getParam("x")->value().toInt(), req->getParam("y")->value().toInt());
    req->send(200);
  });

  // Key inject: ?raw=<lvKey> for a verbatim LVGL keycode (arrows/nav), or
  // ?c=<byte> for a keymap byte (printable / 8 BSP / 13 ENTER / 27 ESC) run
  // through the same translation as a physical keypress.
  server.on("/api/screen/key", HTTP_POST, [](AsyncWebServerRequest *req) {
    if (req->hasParam("raw")) {
      hm::screenInjectKey((uint32_t)req->getParam("raw")->value().toInt(), true);
    } else if (req->hasParam("c")) {
      hm::screenInjectKey((uint32_t)req->getParam("c")->value().toInt(), false);
    } else { req->send(400, "text/plain", "need raw or c"); return; }
    req->send(200);
  });

  // UI theme: bare ASCII "dark"|"light" (no JSON) — the same NVS-backed
  // setting as Settings > Display > Light theme. GET reads the flag directly;
  // POST parks the flip for the UI task (LVGL is UI-task-only), which applies
  // + persists it in screenService().
  api.get("/api/theme", [](Req &, Res &res) {
    res.text(hm::screenThemeLight() ? "light" : "dark");
  });
  api.post("/api/theme", [](Req &req, Res &res) {
    String b = req.body();
    b.trim();
    if (b != "light" && b != "dark") { res.status(400, "want 'light' or 'dark'"); return; }
    hm::screenThemeSet(b == "light");
    res.text(b);
  });
#endif

  // Control plane - protobuf bodies, executed on the loop task.
  api.get("/api/config", [](Req &, Res &res) {
    hackmesh_Config c = hackmesh_Config_init_zero;
    configFill(&c);
    uint8_t buf[16];
    pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
    pb_encode(&os, hackmesh_Config_fields, &c);
    res.proto(buf, os.bytes_written);
  });
  api.put("/api/config", [](Req &req, Res &res) {
    controlPostBody(CMD_SET_CONFIG, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
  api.get("/api/channels", [](Req &, Res &res) {
    hackmesh_Channels ch = hackmesh_Channels_init_zero;
    channelsGet(&ch);
    uint8_t buf[512];
    pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
    pb_encode(&os, hackmesh_Channels_fields, &ch);
    res.proto(buf, os.bytes_written);
  });
  api.put("/api/channels", [](Req &req, Res &res) {
    controlPostBody(CMD_SET_CHANNELS, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
  api.get("/api/keys", [](Req &, Res &res) {
    hackmesh_Keys ks = hackmesh_Keys_init_zero;
    keysGet(&ks);
    uint8_t buf[768];
    pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
    pb_encode(&os, hackmesh_Keys_fields, &ks);
    res.proto(buf, os.bytes_written);
  });
  api.put("/api/keys", [](Req &req, Res &res) {
    controlPostBody(CMD_SET_KEYS, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
  api.get("/api/wifi", [](Req &, Res &res) {
    hackmesh_WifiConfig w = hackmesh_WifiConfig_init_zero;
    wifiGetPublic(&w);  // passwords stripped in the store (one place)
    uint8_t buf[256];
    pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
    pb_encode(&os, hackmesh_WifiConfig_fields, &w);
    res.proto(buf, os.bytes_written);
  });
  api.put("/api/wifi", [](Req &req, Res &res) {
    controlPostBody(CMD_SET_WIFI, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
  api.put("/api/time", [](Req &req, Res &res) {
    controlPostBody(CMD_SET_TIME, (const uint8_t *)req.body().c_str(), req.body().length());
    res.status(202, "queued");
  });
  api.get("/api/wifi/status", [](Req &, Res &res) {
    hackmesh_WifiStatus s = hackmesh_WifiStatus_init_zero;
    fillWifiStatus(&s);
    uint8_t buf[256];
    pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
    pb_encode(&os, hackmesh_WifiStatus_fields, &s);
    res.proto(buf, os.bytes_written);
  });
  // Live status for the web dashboard (radio TX/RX activity, GPS, battery, SD).
  // JSON (polled by the UI). Battery comes from powerLast() - the UI task's last
  // cached BQ27220 read - so this handler never touches I2C off-task.
  api.get("/api/status", [](Req &, Res &res) {
    Power p = powerLast();
    GpsFix g = gpsFix();
    uint32_t now = millis();
    long txAgo = radioLastTxMs() ? (long)(now - radioLastTxMs()) : -1;
    long rxAgo = radioLastRxMs() ? (long)(now - radioLastRxMs()) : -1;
    long gAgo = gpsLastRxMs() ? (long)(now - gpsLastRxMs()) : -1;  // GPS UART link liveness
    char b[640];
    snprintf(b, sizeof(b),
             "{\"radio\":{\"ready\":%s,\"tx_ago_ms\":%ld,\"rx_ago_ms\":%ld},"
             "\"gps\":{\"enabled\":%s,\"fix\":%s,\"lat\":%.6f,\"lon\":%.6f,\"sats\":%u,\"rx_ago_ms\":%ld},"
             "\"batt\":{\"present\":%s,\"mv\":%u,\"soc\":%u,\"charging\":%s,\"current_ma\":%d,\"temp_c\":%d,\"tte_min\":%u},"
             "\"sd\":{\"present\":%s,\"capturing\":%s,\"count\":%u},"
             "\"nodes\":%d,\"psram_free\":%u,\"heap_free\":%u,"
             "\"ws\":{\"count\":%u,\"conn\":%d,\"disc\":%d}}",
             radioReady() ? "true" : "false", txAgo, rxAgo,
             gpsEnabled() ? "true" : "false", g.valid ? "true" : "false", g.lat, g.lon, g.sats, gAgo,
             p.present ? "true" : "false", p.mv, p.soc, p.charging ? "true" : "false", p.currentMa, p.tempC, (unsigned)p.tteMin,
             sdcapPresent() ? "true" : "false", sdcapCapturing() ? "true" : "false", (unsigned)sdcapCount(),
             nodeDbCount(), (unsigned)ESP.getFreePsram(), (unsigned)ESP.getFreeHeap(),
             (unsigned)ws.count(), s_wsConn, s_wsDisc);
    res.json(b);
  });
  // RF history (the backfill ring) over reliable HTTP, paged - the web pulls this
  // on load instead of relying on the timing-fragile WS backfill. Each page is a
  // concatenation of [uint16 LE len][Envelope bytes] records. Deterministic while
  // the ring isn't wrapped (count < RF_RING). off = frame offset from oldest.
  api.get("/api/history", [](Req &req, Res &res) {
    const int PAGE = 64;
    int off = req.query("off").toInt();
    int count = s_rfCount;
    int start = (s_rfHead - s_rfCount + RF_RING) % RF_RING;
    const size_t cap = PAGE * 340;  // ~22 KB; one Envelope <= ~320 B
    uint8_t *page = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!page) { res.proto(nullptr, 0); return; }
    uint8_t env[512];
    size_t total = 0;
    for (int i = 0; i < PAGE && off + i < count; i++) {
      int idx = (start + off + i) % RF_RING;
      size_t n = encodeRfEntry(s_rfRing[idx], env, sizeof(env));
      if (!n || total + 2 + n > cap) break;
      page[total++] = (uint8_t)(n & 0xff);
      page[total++] = (uint8_t)((n >> 8) & 0xff);
      memcpy(page + total, env, n);
      total += n;
    }
    res.proto(page, total);  // empty body => end of history
    free(page);
  });
  // NodeDB over reliable HTTP (the WS node_db push was timing-fragile on connect).
  // Returns one Envelope{node_db}; the web pulls this on load + on refresh. (The
  // serial dashboard gets the same via the CMD_HELLO dump instead.)
  api.get("/api/nodedb", [](Req &, Res &res) {
    const size_t cap = 80 * 1024;  // up to ~57 KB at 1000 nodes
    uint8_t *buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) { res.proto(nullptr, 0); return; }
    size_t n = encodeNodeDbEnvelope(buf, cap);
    res.proto(buf, n);
    free(buf);
  });
  // WiFi scan: async + poll. First call kicks off a background scan and returns
  // {"scanning":true}; poll until it returns {"networks":[{ssid,rssi},...]}.
  api.get("/api/wifi/scan", [](Req &, Res &res) {
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) { res.json("{\"scanning\":true}"); return; }
    if (n < 0) {  // idle/failed -> start a fresh async scan
      WiFi.scanNetworks(true, false);
      res.json("{\"scanning\":true}");
      return;
    }
    String out = "{\"networks\":[";
    bool first = true;
    for (int i = 0; i < n; i++) {
      String s = WiFi.SSID(i);
      if (!s.length()) continue;  // skip hidden
      String esc;
      for (size_t j = 0; j < s.length(); j++) {  // JSON-escape (UTF-8 passes through)
        char c = s[j];
        if (c == '"' || c == '\\') { esc += '\\'; esc += c; }
        else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); esc += b; }
        else esc += c;
      }
      if (!first) out += ",";
      first = false;
      out += "{\"ssid\":\"" + esc + "\",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
    }
    out += "]}";
    WiFi.scanDelete();
    res.json(out);
  });
  api.post("/api/nodedb/clear", [](Req &, Res &res) {
    controlPostBody(CMD_NODEDB_CLEAR, nullptr, 0);
    res.status(202, "cleared");
  });
  api.post("/api/sd/format", [](Req &, Res &res) {
    controlPostBody(CMD_SD_FORMAT, nullptr, 0);  // UNCONDITIONAL wipe+FAT32; web must confirm first
    res.status(202, "formatting");
  });
  // microSD status + capture list — one Envelope{sd_status} so the web (this GET)
  // and the serial dashboard (HELLO/stream) decode it the same way.
  api.get("/api/sd", [](Req &, Res &res) {
    uint8_t buf[768];  // last(40) + captures(544) + flags/count + overhead
    size_t n = encodeSdStatusEnvelope(buf, sizeof(buf));
    res.proto(buf, n);
  });
  api.post("/api/sd/capture", [](Req &req, Res &res) {
    uint8_t on = req.query("on").toInt() ? 1 : 0;
    controlPostBody(CMD_SD_CAPTURE, &on, 1);
    res.status(202, on ? "capturing" : "stopped");
  });
  api.post("/api/sd/replay", [](Req &req, Res &res) {
    String n = req.query("name");  // empty = replay last
    controlPostBody(CMD_SD_REPLAY, (const uint8_t *)n.c_str(), n.length());
    res.status(202, "replaying");
  });
  api.post("/api/sd/load", [](Req &req, Res &res) {
    String n = req.query("name");  // empty = load last — inject as RX, no on-air TX
    controlPostBody(CMD_SD_LOAD, (const uint8_t *)n.c_str(), n.length());
    res.status(202, "loading");
  });
  api.post("/api/reboot", [](Req &, Res &res) {
    controlPostBody(CMD_REBOOT, nullptr, 0);
    res.status(202, "rebooting");
  });
  api.post("/api/shutdown", [](Req &, Res &res) {
    controlPostBody(CMD_SHUTDOWN, nullptr, 0);
    res.status(202, "shutting down");
  });
  api.post("/api/tx", [](Req &req, Res &res) {
    hackmesh_Frame fr = hackmesh_Frame_init_zero;
    pb_istream_t is = pb_istream_from_buffer((const uint8_t *)req.body().c_str(), req.body().length());
    if (!pb_decode(&is, hackmesh_Frame_fields, &fr)) {
      res.status(400, "bad protobuf");
      return;
    }
    controlPostBody(CMD_TX_FRAME, fr.payload.bytes, fr.payload.size);
    res.status(202, "queued");
  });

  server.begin();
  logf("http+ws server on :80");

  // Tools register their own routes + bus subscriptions at boot.
  tools.add(&nodeBlast);
  tools.add(&impersonate);
  tools.add(&chat);
  tools.add(&covert);
  tools.add(&ghostAck);
  tools.add(&routePoison);
  tools.add(&squat);
  tools.add(&traceCrash);
  tools.beginAll(bus, api);
  logf("%u tool(s) registered", (unsigned)tools.all().size());

  // WiFi persisted-off: turn it off now that the stack + server are fully up,
  // via the same command the runtime toggle uses (queued -> loop task). Doing
  // this at boot before server.begin() crashed (no netif); here it's safe.
  if (!wifiWanted()) { uint8_t off = 0; controlPostBody(CMD_WIFI_ENABLE, &off, 1); }

  logf("hackmesh ready");
}

// Push GPS/RTC status to connected clients so the tab stays live.
static void gpsRtcTick() {
  static uint32_t last = 0;
  // Broadcast for serial dashboards too, not just WS — over serial there is no
  // /api/status poll, so this envelope is the ONLY live battery/GPS/top-bar feed.
  if ((ws.count() || serialBus.streamOn()) && millis() - last > 2000) {
    last = millis();
    broadcast(encodeGpsRtcEnvelope);
  }
}

void loop() {
  radioLoop();
  gpsLoop();
  serialBus.poll();
  drainCommands();
  ws.cleanupClients();
  tools.tickAll();
  wifiStatusTick();  // periodic RSSI refresh (esp_wifi read on the loop task)
  gpsRtcTick();      // periodic GPS/RTC status push
  dfTick();          // direction-finding traceroute probes (every ~5s while active)
  sdcapTick();       // paces SD replay (re-TX) when active
  relayTick();       // forwards relayed frames after their random backoff
  nodeDbTick();      // throttled persist of the node registry to SD
  // Push the node registry to web clients on change, throttled: at 1000 nodes the
  // envelope is ~57 KB, so coalesce (short-circuit keeps the dirty flag until we
  // actually push).
  static uint32_t lastNodeDbPush = 0;
  if (millis() - lastNodeDbPush > 3000 && nodeDbTakeDirty()) {
    lastNodeDbPush = millis();
    broadcast(encodeNodeDbEnvelope);
  }
}
