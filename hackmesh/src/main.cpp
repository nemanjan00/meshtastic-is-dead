// hackmesh — a Swiss-army multitool for Meshtastic debugging/hacking.
//
//   * A typed event bus carries RF frames, logs, config-changes and control
//     signals — one fabric to every consumer. RF payloads stay opaque; `kind`
//     is a transport tag, not a semantic layer. Bus publish is mutex-guarded
//     (logs come from many tasks); handlers stay quick.
//   * Bus legs: WebSocket, serial (USB CDC), the on-screen UI (via an IN ring),
//     and the radio. Consumers filter by kind (SD/analyzer = RF; log views = LOG).
//   * Control plane is OFF the bus: web + UI post commands to the loop task via
//     an RPC queue (so commands are never captured/replayed).
//   * Protobuf all the way in C: WS = typed Envelope, REST = protobuf bodies.

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <WiFi.h>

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
#include "hm_log.h"
#include "power.h"
#include "presets.h"
#include "radio.h"
#include "serialbus.h"
#include "tool.h"
#include "node_blast/node_blast.h"
#include "uitask.h"

using namespace hm;

// Optional STA credentials so hackmesh ALSO joins your existing WiFi (AP+STA) —
// reach it on the LAN while the dev machine stays on the router/internet.
// Copy include/wifi_secrets.h.example -> include/wifi_secrets.h (gitignored).
#if __has_include("wifi_secrets.h")
#include "wifi_secrets.h"
#endif

static const char *AP_SSID = "hackmesh";
static const char *AP_PASSWORD = "hackmesh";  // "" for an open AP

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");  // every message is a typed protobuf Envelope
static Api api(server);
static NodeBlast nodeBlast;

// --- WebSocket: forward each bus event as a typed Envelope -------------------
static void streamFrame(const Frame &f) {
  if (ws.count() == 0) return;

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

  uint8_t buf[320];
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (pb_encode(&os, hackmesh_Envelope_fields, &env)) ws.binaryAll(buf, os.bytes_written);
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

static void broadcastChannels() {
  uint8_t buf[512];
  size_t n = encodeChannelsEnvelope(buf, sizeof(buf));
  if (n) ws.binaryAll(buf, n);
}

static void broadcastKeys() {
  uint8_t buf[768];
  size_t n = encodeKeysEnvelope(buf, sizeof(buf));
  if (n) ws.binaryAll(buf, n);
}

static void onWsEvent(AsyncWebSocket *, AsyncWebSocketClient *client,
                      AwsEventType type, void *, uint8_t *, size_t) {
  if (type == WS_EVT_CONNECT) {
    logf("ws client %u connected", client->id());
    uint8_t cbuf[32];
    size_t cn = encodeConfigEnvelope(cbuf, sizeof(cbuf));  // sync new client
    if (cn) client->binary(cbuf, cn);
    uint8_t chbuf[512];
    size_t chn = encodeChannelsEnvelope(chbuf, sizeof(chbuf));
    if (chn) client->binary(chbuf, chn);
    uint8_t kbuf[768];
    size_t kn = encodeKeysEnvelope(kbuf, sizeof(kbuf));
    if (kn) client->binary(kbuf, kn);
  } else if (type == WS_EVT_DISCONNECT) {
    logf("ws client disconnected");
  }
}

// --- control plane: drain the RPC queue on the loop task ---------------------
static void drainCommands() {
  Command c;
  while (controlReceive(&c, 0)) {
    switch (c.type) {
      case CMD_TX_FRAME: {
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
      case CMD_REBOOT:
        logf("reboot requested");
        delay(100);
        ESP.restart();
        break;
      case CMD_SHUTDOWN:
        logf("shutdown requested (deep sleep)");
        delay(100);
        esp_deep_sleep_start();  // T-Pager true power-off needs the PMU; TODO
        break;
      case CMD_SET_CHANNELS: {
        hackmesh_Channels ch = hackmesh_Channels_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Channels_fields, &ch)) {
          channelsSet(ch);       // persist to NVS
          broadcastChannels();   // keep clients in sync
        }
        break;
      }
      case CMD_SET_KEYS: {
        hackmesh_Keys ks = hackmesh_Keys_init_zero;
        pb_istream_t is = pb_istream_from_buffer(c.data, c.len);
        if (pb_decode(&is, hackmesh_Keys_fields, &ks)) {
          keysSet(ks);
          broadcastKeys();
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
  auto *resp = req->beginResponse(200, "text/html", dashboard_html_gz, dashboard_html_gz_len);
  resp->addHeader("Content-Encoding", "gzip");
  req->send(resp);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  bus.begin();       // publish mutex (logs/frames from many tasks)
  spiLock();         // create the shared-SPI mutex before the ui task starts
  controlBegin();    // RPC queue
  storeBegin();      // key + channel store (NVS; survives app reflash)
  powerBegin();      // RTC -> system time (real log timestamps) + battery
  gpsBegin();        // GPS for wardriving geotags
  logf("hackmesh booting — meshtastic multitool");

#ifdef WIFI_STA_SSID
  WiFi.mode(WIFI_AP_STA);  // AP always up (fallback) + join your network
  WiFi.softAP(AP_SSID, AP_PASSWORD);
  WiFi.begin(WIFI_STA_SSID, WIFI_STA_PASS);
  logf("wifi: joining '%s'...", WIFI_STA_SSID);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  if (WiFi.status() == WL_CONNECTED) {
    logf("wifi: STA up ip=%s (reach the dashboard here)", WiFi.localIP().toString().c_str());
  } else {
    WiFi.mode(WIFI_AP);  // client join failed -> fall back to AP-only
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    logf("wifi: STA join failed — AP-only fallback");
  }
#else
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);
#endif
  logf("SoftAP '%s' ip=%s", AP_SSID, WiFi.softAPIP().toString().c_str());

  // WS leg first, so early logs reach any client that connects.
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  bus.subscribe(streamFrame);

  // Other bus legs.
  serialBus.begin(bus);  // serial leg (frames RF only; logs go via Serial.println)
  radioBegin();          // radio: RX->bus, TX-from-bus verbatim
  uiBegin(bus);          // on-screen UI leg (IN ring + task)

  // Dashboard.
  server.on("/", HTTP_GET, handleRoot);

  // Control plane — protobuf bodies, executed on the loop task.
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
  tools.beginAll(bus, api);
  logf("%u tool(s) registered", (unsigned)tools.all().size());

  logf("hackmesh ready");
}

void loop() {
  radioLoop();
  gpsLoop();
  serialBus.poll();
  drainCommands();
  ws.cleanupClients();
  tools.tickAll();
}
