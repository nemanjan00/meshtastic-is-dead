// hackmesh-linux: bring up the SX1262 on the CardputerZero LoRa cap, and either
// listen (rx) or transmit a valid Meshtastic frame then listen for the mesh to
// relay it back (tx). Proves TX + RX + wire-compatibility in one shot: a nearby
// Meshtastic node rebroadcasts our packet (flood routing, hop_limit), and we
// hear the echo — matched by the unencrypted header `id`.
//
//   hm-radio            # listen only
//   hm-radio tx         # send "hackmesh ping" then listen for the echo
//   hm-radio tx "text"  # send custom text
#include <RadioLib.h>
#include "cm0_hal.h"
#include "meshcrypto.h"            // hackmesh crypto core (portable, mbedTLS)
#include "meshdecode.h"            // decrypt + parse RX frames
#include "httpd.h"                 // dashboard HTTP + SSE server
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <csignal>
#include <ctime>
#include <fstream>
#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/i2c-dev.h>
#include <cstdlib>
#include <iterator>
#include <cmath>
#include <mutex>
#include <vector>

// SX1262 pins = gpiochip0 line offsets (BCM). NSS is CE1 -> spidev.
static constexpr uint32_t PIN_DIO1 = 23, PIN_RST = 26, PIN_BUSY = 22;
// Meshtastic EU_868 MediumFast PHY.
static constexpr float   FREQ_MHZ = 869.525f, BW_KHZ = 250.0f, TCXO_V = 3.0f;
static constexpr uint8_t SF = 9, CR = 5, SYNCWORD = 0x2b;
static constexpr int8_t  TX_DBM = 14;          // EU868 max EIRP
static constexpr uint16_t PREAMBLE = 16;
// The cap's TCXO is 3.0 V (from the vendor Cap-LoRa-1262 source), NOT 1.8.

static volatile sig_atomic_t g_run = 1;
static volatile bool g_rx = false;
static void onRx() { g_rx = true; }
static void onSig(int) { g_run = 0; }

static void capPower(bool on) {
  // The cap 5V rail is the ext_5v_out LED (vendor writes "1" to enable).
  std::ofstream f("/sys/class/leds/ext_5v_out/brightness");
  if (f) f << (on ? "1" : "0") << std::endl;
}

// Enable the cap's antenna/RF path, which is gated by a PI4IOE5V6408 I2C GPIO
// expander (0x43 on /dev/i2c-1) — NOT the SX1262's DIO2. Antenna pin = bit0:
// reg 0x05 (OUT)=1, 0x03 (DIR)=1, 0x07 (HIZ)=0 (read-modify-write, vendor order).
static bool enableCapAntenna() {
  int fd = open("/dev/i2c-1", O_RDWR | O_CLOEXEC);
  if (fd < 0) { perror("open /dev/i2c-1"); return false; }
  if (ioctl(fd, I2C_SLAVE, 0x43) < 0) { perror("i2c 0x43"); close(fd); return false; }
  auto rd = [&](uint8_t reg) -> int {
    if (write(fd, &reg, 1) != 1) return -1;
    uint8_t v; return (read(fd, &v, 1) == 1) ? v : -1;
  };
  auto wr = [&](uint8_t reg, uint8_t val) -> bool {
    uint8_t b[2] = {reg, val}; return write(fd, b, 2) == 2;
  };
  int id = rd(0x01);
  printf("PI4IO @0x43 id/ctrl reg=0x%02x\n", id);
  if (id < 0) { close(fd); return false; }
  struct { uint8_t reg; uint8_t set; } steps[] = {{0x05, 1}, {0x03, 1}, {0x07, 0}};
  for (auto& s : steps) {
    int cur = rd(s.reg);
    if (cur < 0) { fprintf(stderr, "pi4io read 0x%02x failed\n", s.reg); close(fd); return false; }
    uint8_t nv = s.set ? (uint8_t)(cur | 0x01) : (uint8_t)(cur & ~0x01);
    if (nv != cur && !wr(s.reg, nv)) { fprintf(stderr, "pi4io write 0x%02x failed\n", s.reg); close(fd); return false; }
  }
  close(fd);
  printf("PI4IO: antenna enabled (OUT|=1, DIR|=1, HIZ&=~1 on pin0)\n");
  return true;
}

// Meshtastic 16-byte PacketHeader, little-endian (see hackmesh meshpkt.h).
#pragma pack(push, 1)
struct MeshHeader { uint32_t to, from, id; uint8_t flags, channel, next_hop, relay_node; };
#pragma pack(pop)
static_assert(sizeof(MeshHeader) == 16, "header must be 16 bytes");

// Build a broadcast TEXT_MESSAGE frame on the default channel. Returns total len.
static size_t buildTextFrame(uint8_t* out, uint32_t from, uint32_t id,
                             uint8_t hop, const std::string& text) {
  // inner meshtastic.Data: field1 portnum=1 (varint), field2 payload (bytes)
  uint8_t data[256]; size_t dl = 0;
  data[dl++] = 0x08; data[dl++] = 0x01;                 // portnum = 1 (TEXT)
  data[dl++] = 0x12; data[dl++] = (uint8_t)text.size(); // payload (len-delim)
  memcpy(data + dl, text.data(), text.size()); dl += text.size();

  // encrypt with the default channel key (nonce = id||from)
  uint8_t enc[256];
  hm::meshCrypt(hm::meshDefaultKey(), 16, id, from, data, enc, dl);

  MeshHeader h;
  h.to = 0xFFFFFFFFu;                                   // broadcast
  h.from = from;
  h.id = id;
  h.flags = (hop & 7) | ((hop & 7) << 5);               // hop_limit | hop_start
  const uint8_t key01 = 0x01;                           // "AQ==" raw key
  h.channel = hm::meshChannelHash("MediumFast", &key01, 1); // default-channel hash for this preset name
  h.next_hop = 0; h.relay_node = 0;

  memcpy(out, &h, sizeof(h));
  memcpy(out + sizeof(h), enc, dl);
  return sizeof(h) + dl;
}

static void printDecoded(const hmx::Decoded& d, size_t len, uint32_t ourId, uint32_t ourFrom) {
  printf("RX %5.0fdBm snr%4.1f  from=%08x id=%08x hop=%d/%d ch=%02x  ",
         d.rssi, d.snr, d.from, d.id, d.hop_limit, d.hop_start, d.channel);
  if (!d.decoded) {
    printf("[undecoded, %zuB]", len > 16 ? len - 16 : 0);
  } else {
    printf("%s", d.portname.c_str());
    if (d.portnum == 1)       printf(": \"%s\"", d.text.c_str());
    else if (d.has_user)      printf(": %s (%s) id=%s",
                                     d.long_name.c_str(), d.short_name.c_str(), d.user_id.c_str());
  }
  if (ourId && d.id == ourId && d.from == ourFrom)
    printf("  <<< ECHO (relayed back)");
  printf("\n"); fflush(stdout);
}

// --- minimal protobuf writer: encode hackmesh.Envelope{frame:...} so the real
// hackmesh/web dashboard (which decodes Envelope + decrypts payload itself) can
// consume our RX over the binary WebSocket. ---
static void pbVarint(std::string& o, uint64_t v) {
  while (v >= 0x80) { o.push_back((char)(v | 0x80)); v >>= 7; }
  o.push_back((char)v);
}
static void pbU(std::string& o, int f, uint64_t v) { pbVarint(o, (uint64_t)(f << 3)); pbVarint(o, v); }
static void pbSint32(std::string& o, int f, int32_t v) {
  pbVarint(o, (uint64_t)(f << 3));
  pbVarint(o, (uint32_t)((v << 1) ^ (v >> 31)));
}
static void pbBytes(std::string& o, int f, const uint8_t* d, size_t n) {
  pbVarint(o, (uint64_t)((f << 3) | 2)); pbVarint(o, n); o.append((const char*)d, n);
}
static void pbFloat(std::string& o, int f, float x) {
  pbVarint(o, (uint64_t)((f << 3) | 5));
  uint32_t u; memcpy(&u, &x, 4);
  for (int i = 0; i < 4; i++) o.push_back((char)((u >> (8 * i)) & 0xff));
}
static void pbMsg(std::string& o, int f, const std::string& m) {
  pbVarint(o, (uint64_t)((f << 3) | 2)); pbVarint(o, m.size()); o.append(m);
}

static constexpr uint32_t FREQ_HZ = 869525000u;
static constexpr uint32_t PRESET_MEDIUMFAST = 3u;  // MODEMS[] index in hackmesh presets

// hackmesh.Envelope{ frame = Frame{direction=RX(1), timestamp_ms, payload(raw),
// rssi(sint32), snr(float), frequency, preset, epoch} }.
static std::string envelopeFrame(const uint8_t* pkt, size_t len, float rssi, float snr) {
  std::string fr;
  pbU(fr, 1, 1);                               // direction = RX
  pbU(fr, 2, (uint32_t)(time(nullptr) * 1000));// timestamp_ms (coarse)
  pbBytes(fr, 3, pkt, len);                    // payload (raw frame)
  pbSint32(fr, 4, (int32_t)lround(rssi));      // rssi
  pbFloat(fr, 5, snr);                         // snr
  pbU(fr, 6, FREQ_HZ);                         // frequency
  pbU(fr, 7, PRESET_MEDIUMFAST);               // preset
  pbU(fr, 10, (uint32_t)time(nullptr));        // epoch
  std::string env;
  pbMsg(env, 1, fr);                           // Envelope.frame
  return env;
}

// TX requests from the dashboard (/api/tx) are queued here and sent from the RX
// loop thread — RadioLib isn't thread-safe, so ALL radio access stays on one thread.
static std::mutex g_txMu;
static std::vector<std::string> g_txQueue;

// Extract one length-delimited (wiretype-2) field from a protobuf message.
static std::string pbField2(const std::string& b, int field) {
  size_t i = 0;
  auto varint = [&](uint64_t& v) -> bool {
    v = 0; int s = 0;
    while (i < b.size() && s < 64) {
      uint8_t c = (uint8_t)b[i++]; v |= (uint64_t)(c & 0x7f) << s;
      if (!(c & 0x80)) return true; s += 7;
    }
    return false;
  };
  while (i < b.size()) {
    uint64_t tag; if (!varint(tag)) break;
    int f = (int)(tag >> 3), wt = (int)(tag & 7);
    if (wt == 2) {
      uint64_t len; if (!varint(len) || i + len > b.size()) break;
      if (f == field) return b.substr(i, (size_t)len);
      i += (size_t)len;
    } else if (wt == 0) { uint64_t v; if (!varint(v)) break; }
    else if (wt == 5) { i += 4; }
    else if (wt == 1) { i += 8; }
    else break;
  }
  return "";
}

// The dashboard HTML: from $HACKMESH_DASHBOARD (the built hackmesh/web bundle)
// if set/readable, else a static placeholder.
static std::string loadDashboardHtml() {
  const char* p = getenv("HACKMESH_DASHBOARD");
  if (p && *p) {
    std::ifstream f(p, std::ios::binary);
    if (f) { std::string s((std::istreambuf_iterator<char>(f)), {}); if (!s.empty()) return s; }
  }
  return "<!doctype html><meta charset=utf-8><title>hackmesh</title>"
         "<body style='font:14px monospace;background:#111;color:#ccc;padding:2em'>"
         "<h2>hackmesh-linux</h2><p>Live decoded mesh is streaming at "
         "<a style=color:#6cf href='/events'>/events</a> (SSE). "
         "Set $HACKMESH_DASHBOARD to serve the qrp dashboard here.</body>";
}

int main(int argc, char** argv) {
  signal(SIGINT, onSig); signal(SIGTERM, onSig);
  bool doTx = (argc >= 2 && std::string(argv[1]) == "tx");
  std::string text = (argc >= 3) ? argv[2] : "hackmesh ping";

  capPower(true);
  usleep(200000);
  if (!enableCapAntenna())
    printf("WARNING: antenna enable failed — RF will be deaf/silent\n");
  CM0Hal hal;
  SX1262 radio = new Module(&hal, CM0Hal::NC, PIN_DIO1, PIN_RST, PIN_BUSY);

  int st = radio.begin(FREQ_MHZ, BW_KHZ, SF, CR, SYNCWORD, TX_DBM, PREAMBLE, TCXO_V, false);
  printf("begin -> %d  (EU868 MediumFast %.3f MHz)\n", st, FREQ_MHZ);
  if (st != RADIOLIB_ERR_NONE) { capPower(false); return 1; }
  radio.setDio2AsRfSwitch(true);
  radio.setCurrentLimit(140.0);
  radio.setRxBoostedGainMode(true);

  uint32_t ourId = 0, ourFrom = 0;
  if (doTx) {
    srand((unsigned)time(nullptr) ^ getpid());
    ourFrom = 0x48414d00u | (rand() & 0xff);   // "HAM." fake node id
    ourId   = ((uint32_t)rand() << 16) ^ (uint32_t)rand() | 1;
    uint8_t frame[256];
    size_t flen = buildTextFrame(frame, ourFrom, ourId, 3, text);
    printf("TX \"%s\" from=%08x id=%08x hop=3 len=%zu\n", text.c_str(), ourFrom, ourId, flen);
    int ts = radio.transmit(frame, flen);
    printf("transmit -> %d  (now listening for the relayed echo)\n", ts);
  }

  // Dashboard web server: serves the real hackmesh/web dashboard at /, streams
  // Envelope{frame} over the binary WebSocket at /ws. Port: $HACKMESH_PORT or 8080.
  Httpd http;
  int port = 8080;
  if (const char* pp = getenv("HACKMESH_PORT")) { int v = atoi(pp); if (v > 0) port = v; }
  // GET /api/* return empty (valid) protobufs — the dashboard decodes to defaults
  // and catches failures, so the settings tabs degrade gracefully (v1: read-only).
  for (const char* p : {"/api/config", "/api/keys", "/api/channels", "/api/wifi",
                        "/api/wifi/status", "/api/nodedb", "/api/sd"})
    http.setApi(p, "");
  http.setApi("/api/theme", "", "text/plain");
  // POST/PUT: /api/tx carries a Frame{direction=2, payload=raw crafted bytes};
  // queue the payload for the RX thread to transmit. Tools (/api/tools/*) still
  // acked-empty (TODO). Everything returns empty 200.
  http.onPost([](const std::string& path, const std::string&, const std::string& body) -> std::string {
    if (path == "/api/tx") {
      std::string payload = pbField2(body, 3);   // Frame.payload
      if (!payload.empty() && payload.size() <= 256) {
        std::lock_guard<std::mutex> lk(g_txMu);
        g_txQueue.push_back(payload);
      }
    }
    return std::string();
  });
  if (http.start(port, loadDashboardHtml()))
    printf("dashboard: http://<device>:%d  (WS: /ws)\n", port);

  radio.setPacketReceivedAction(onRx);
  st = radio.startReceive();
  printf("startReceive -> %d  ... ctrl-C to stop\n", st);

  // Poll the IRQ register (DIO1-independent) as well as the DIO1 interrupt, so
  // RX works even if the DIO1 line mapping is off.
  uint8_t buf[256];
  while (g_run) {
    uint32_t irq = radio.getIrqFlags();
    if (g_rx || (irq & RADIOLIB_SX126X_IRQ_RX_DONE)) {
      g_rx = false;
      size_t len = radio.getPacketLength();
      int rc = radio.readData(buf, len);
      float rssi = radio.getRSSI(), snr = radio.getSNR();
      if (rc == RADIOLIB_ERR_NONE) {
        hmx::Decoded d = hmx::decodeFrame(buf, len, rssi, snr);
        printDecoded(d, len, ourId, ourFrom);
        http.broadcastWs(envelopeFrame(buf, len, rssi, snr));  // real dashboard feed
      } else if (rc != RADIOLIB_ERR_CRC_MISMATCH) {   // suppress -7 noise on garbage
        printf("readData -> %d\n", rc);
      }
      radio.startReceive();
    }
    // Drain queued dashboard TX (same thread as RX -> no RadioLib race).
    std::string tx;
    {
      std::lock_guard<std::mutex> lk(g_txMu);
      if (!g_txQueue.empty()) { tx = std::move(g_txQueue.front()); g_txQueue.erase(g_txQueue.begin()); }
    }
    if (!tx.empty()) {
      radio.standby();
      int tr = radio.transmit((uint8_t*)tx.data(), tx.size());
      printf("dashboard TX %zuB -> %d\n", tx.size(), tr);
      radio.startReceive();
    }
    usleep(5000);
  }
  // Cut cap 5V (powers down the SX1262), flush, then hard-exit. Avoids a
  // graceful-shutdown hang on a signal-interrupted SPI/BUSY wait; the kernel
  // releases the gpio/spi fds on exit so the lines don't stay busy.
  printf("\nshutting down\n");
  capPower(false);
  fflush(stdout);
  _exit(0);
}
