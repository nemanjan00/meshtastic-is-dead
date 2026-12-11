// Linux-board radio: implements the firmware's radio.h contract on the
// CardputerZero SX1262 (via CM0Hal/RadioLib). RX frames -> hm::bus; TX frames
// from hm::bus -> transmit. So nodedb/screen/tools/web all run on the real mesh
// through the firmware's normal radio->bus->consumers fabric.
#include "radio.h"
#include "frame.h"
#include <RadioLib.h>
#include "cm0_hal.h"
#include <atomic>
#include <mutex>
#include <vector>
#include <string>
#include <cstdio>
#include <fstream>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/i2c-dev.h>
#include <ctime>

namespace hm {

namespace {
// SX1262 pins on the cap (gpiochip0 offsets); NSS=CE1 via spidev.
constexpr uint32_t PIN_DIO1 = 23, PIN_RST = 26, PIN_BUSY = 22;
constexpr float FREQ_MHZ = 869.525f, BW_KHZ = 250.0f, TCXO_V = 3.0f;
constexpr uint8_t SF = 9, CR = 5, SYNCWORD = 0x2b;   // EU868 MediumFast, Meshtastic
constexpr int8_t TX_DBM = 14;
constexpr uint16_t PREAMBLE = 16;
constexpr uint32_t FREQ_HZ = 869525000u;
constexpr uint8_t PRESET = 3;  // MediumFast index

CM0Hal* hal = nullptr;
SX1262* radio = nullptr;
std::atomic<bool> g_ready{false};
std::atomic<uint32_t> g_lastRx{0}, g_lastTx{0};
std::mutex g_txMu;
std::vector<std::string> g_txQueue;
volatile bool g_rxFlag = false;

void onRxIsr() { g_rxFlag = true; }

void capPower(bool on) {
  std::ofstream f("/sys/class/leds/ext_5v_out/brightness");
  if (f) f << (on ? "1" : "0") << std::endl;
}
// Enable the cap antenna via the PI4IOE5V6408 (0x43 on /dev/i2c-1): OUT|=1, DIR|=1, HIZ&=~1.
bool enableAntenna() {
  int fd = open("/dev/i2c-1", O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;
  if (ioctl(fd, I2C_SLAVE, 0x43) < 0) { close(fd); return false; }
  auto rd = [&](uint8_t r) -> int { if (write(fd, &r, 1) != 1) return -1; uint8_t v; return read(fd, &v, 1) == 1 ? v : -1; };
  auto wr = [&](uint8_t r, uint8_t v) { uint8_t b[2] = {r, v}; return write(fd, b, 2) == 2; };
  struct { uint8_t reg; uint8_t set; } steps[] = {{0x05, 1}, {0x03, 1}, {0x07, 0}};
  for (auto& s : steps) {
    int c = rd(s.reg); if (c < 0) { close(fd); return false; }
    uint8_t nv = s.set ? (uint8_t)(c | 1) : (uint8_t)(c & ~1);
    if (nv != (uint8_t)c) wr(s.reg, nv);
  }
  close(fd);
  return true;
}
uint32_t nowMs() {
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
}  // namespace

void radioBegin() {
  capPower(true);
  usleep(200000);
  enableAntenna();
  hal = new CM0Hal();
  radio = new SX1262(new Module(hal, CM0Hal::NC, PIN_DIO1, PIN_RST, PIN_BUSY));
  int st = radio->begin(FREQ_MHZ, BW_KHZ, SF, CR, SYNCWORD, TX_DBM, PREAMBLE, TCXO_V, false);
  printf("radio_cm0: begin -> %d (EU868 MediumFast %.3f)\n", st, FREQ_MHZ);
  if (st != RADIOLIB_ERR_NONE) return;
  radio->setDio2AsRfSwitch(true);
  radio->setCurrentLimit(140.0);
  radio->setRxBoostedGainMode(true);
  radio->setPacketReceivedAction(onRxIsr);
  radio->startReceive();
  g_ready = true;
  // TX: queue frames published to the bus as TX; radioLoop drains them (one thread).
  bus.subscribe([](const Frame& f) {
    if (f.kind != Frame::RF || f.dir != Frame::TX || !f.payload || !f.len) return;
    std::lock_guard<std::mutex> lk(g_txMu);
    g_txQueue.emplace_back((const char*)f.payload, f.len);
  });
}

void radioLoop() {
  if (!g_ready) return;
  static uint8_t buf[256];
  uint32_t irq = radio->getIrqFlags();
  if (g_rxFlag || (irq & RADIOLIB_SX126X_IRQ_RX_DONE)) {
    g_rxFlag = false;
    size_t len = radio->getPacketLength();
    if (len > sizeof(buf)) len = sizeof(buf);  // never overrun the stack buffer
    int rc = radio->readData(buf, len);
    if (rc == RADIOLIB_ERR_NONE && len) {
      Frame f;
      f.kind = Frame::RF; f.dir = Frame::RX;
      f.timestampMs = nowMs();
      f.epoch = (uint32_t)time(nullptr);
      f.rssi = (int16_t)radio->getRSSI();
      f.snr = radio->getSNR();
      f.frequency = FREQ_HZ; f.preset = PRESET;
      f.payload = buf; f.len = len;
      g_lastRx = f.timestampMs;
      bus.publish(f);
    }
    radio->startReceive();
  }
  // drain queued TX
  std::string tx;
  { std::lock_guard<std::mutex> lk(g_txMu);
    if (!g_txQueue.empty()) { tx = std::move(g_txQueue.front()); g_txQueue.erase(g_txQueue.begin()); } }
  if (!tx.empty()) {
    radio->standby();
    radio->transmit((uint8_t*)tx.data(), tx.size());
    g_lastTx = nowMs();
    radio->startReceive();
  }
}

void radioApplyConfig() {}  // region/preset are fixed (MediumFast) for now
bool radioReady() { return g_ready.load(); }
uint32_t radioLastRxMs() { return g_lastRx.load(); }
uint32_t radioLastTxMs() { return g_lastTx.load(); }
void radioCwTest(uint32_t) {}

}  // namespace hm
