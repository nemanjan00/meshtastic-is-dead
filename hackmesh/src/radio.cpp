#include "radio.h"

#include <Arduino.h>
#include <RadioLib.h>
#include <SPI.h>
#include <time.h>

#include "config.h"
#include "frame.h"
#include "gps.h"
#include "hm_log.h"
#include "hwlock.h"
#include "presets.h"

namespace hm {

// --- board pins: placeholders, override per board via build flags ------------
// (Real values arrive with the concrete board, e.g. LilyGo T-Pager.)
#ifndef LORA_CS
#define LORA_CS 18
#endif
#ifndef LORA_DIO0
#define LORA_DIO0 26
#endif
#ifndef LORA_RST
#define LORA_RST 14
#endif
#ifndef LORA_DIO1
#define LORA_DIO1 33
#endif
#ifndef LORA_BUSY
#define LORA_BUSY 32
#endif

#define LORA_SYNCWORD 0x2b  // Meshtastic sync word
#define LORA_PREAMBLE 16
#define LORA_TX_POWER 17

// SPI bus for the radio. When a board pins the LoRa SPI explicitly (LORA_SCK…)
// we give the radio its OWN SPIClass (HSPI/SPI3 on the S3) begun on those pins —
// otherwise RadioLib falls back to the core's default S3 pins and begin() hangs.
// On the Heltec Paper this also keeps the radio bus separate from the e-ink,
// which owns the global SPI (FSPI/SPI2). Boards without LORA_SCK use global SPI.
#if defined(LORA_SCK) && !defined(LORA_SPI_SHARED)
// Dedicated LoRa bus on its own controller (HSPI/SPI3) — e.g. Heltec Paper,
// where the radio pins are separate from the display's.
static SPIClass radioSPI(HSPI);
#define HM_RADIO_SPI radioSPI
#else
// Shared bus (T-Pager): the radio rides the global SPI (FSPI/SPI2) that
// LovyanGFX drives for the display + SD. Two hosts can't share the same pins,
// so everything sits on ONE bus, disambiguated by CS and serialized by
// hm::spiLock(); LGFX is bus_shared so it re-applies its format per transaction.
#define HM_RADIO_SPI SPI
#endif

#if defined(HACKMESH_RADIO_LR1121)
// LilyGo T-Pager: LR1121, DIO1=IRQ, DIO2=BUSY, DIO2/DIO3 handled by the RF
// switch table + TCXO. Pins/table lifted from the Meshtastic tlora-pager variant.
static LR1121 radio = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY, HM_RADIO_SPI);
static const uint32_t rfswitch_dio_pins[] = {
    RADIOLIB_LR11X0_DIO5, RADIOLIB_LR11X0_DIO6, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC};
static const Module::RfSwitchMode_t rfswitch_table[] = {
    {LR11x0::MODE_STBY, {LOW, LOW}},   {LR11x0::MODE_RX, {LOW, HIGH}},
    {LR11x0::MODE_TX, {HIGH, LOW}},    {LR11x0::MODE_TX_HP, {HIGH, LOW}},
    {LR11x0::MODE_TX_HF, {LOW, LOW}},  {LR11x0::MODE_GNSS, {LOW, LOW}},
    {LR11x0::MODE_WIFI, {LOW, LOW}},   END_OF_MODE_TABLE};
#define LORA_TCXO_V 3.0f
#define RADIO_NAME "LR1121"
#elif defined(HACKMESH_RADIO_SX1262)
// Heltec Wireless Paper V2: SX1262, DIO1=IRQ, DIO2=BUSY, DIO2-as-RF-switch,
// TCXO 1.8 V. Pins from the meshtastic heltec_wireless_paper variant.
static SX1262 radio = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY, HM_RADIO_SPI);
#define LORA_TCXO_V 1.8f
#define RADIO_NAME "SX1262"
#else
static SX1276 radio = new Module(LORA_CS, LORA_DIO0, LORA_RST, LORA_DIO1, HM_RADIO_SPI);
#define RADIO_NAME "SX1276"
#endif

static volatile bool rxFlag = false;
static volatile bool txing = false;  // true across transmit()+re-arm
static bool ready = false;
static volatile uint32_t s_lastRxMs = 0, s_lastTxMs = 0;  // for the top-bar TX/RX indicator

// DIO1 is shared for RxDone and TxDone. While transmitting (and re-arming RX),
// ignore the edge so our own TxDone can't masquerade as a received packet.
static void IRAM_ATTR onRx() { if (!txing) rxFlag = true; }

bool radioReady() { return ready; }
uint32_t radioLastRxMs() { return s_lastRxMs; }
uint32_t radioLastTxMs() { return s_lastTxMs; }

void radioApplyConfig() {
  if (!ready) return;
  const Modem &m = MODEMS[config.modem < MODEM_COUNT ? config.modem : 0];
  const float freq = radioFreqMHz(config.region, config.modem);
  xSemaphoreTake(spiLock(), portMAX_DELAY);  // shared bus (display/SD on core 0)
  radio.standby();
  radio.setFrequency(freq);
  radio.setBandwidth(m.bwKHz);
  radio.setSpreadingFactor(m.sf);
  radio.setCodingRate(m.cr);
  radio.startReceive();
  xSemaphoreGive(spiLock());
  logf("radio: %s / %s @ %.4f MHz", REGIONS[config.region].name, m.name, freq);
}

void radioBegin() {
  const Modem &m = MODEMS[config.modem < MODEM_COUNT ? config.modem : 0];
  const float freq = radioFreqMHz(config.region, config.modem);
#if defined(LORA_SCK)
  HM_RADIO_SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);  // LoRa SPI pins
#endif
  // begin() runs before the UI/display task is spawned, but take the lock anyway
  // so the contract "all radio SPI is under spiLock" holds uniformly.
  xSemaphoreTake(spiLock(), portMAX_DELAY);
#if defined(HACKMESH_RADIO_LR1121)
  int st = radio.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER,
                       LORA_PREAMBLE, LORA_TCXO_V);
  if (st == RADIOLIB_ERR_NONE) radio.setRfSwitchTable(rfswitch_dio_pins, rfswitch_table);
#elif defined(HACKMESH_RADIO_SX1262)
  int st = radio.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER,
                       LORA_PREAMBLE, LORA_TCXO_V);
  if (st == RADIOLIB_ERR_NONE) radio.setDio2AsRfSwitch(true);
#else
  int st = radio.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER, LORA_PREAMBLE);
#endif
  if (st != RADIOLIB_ERR_NONE) {
    xSemaphoreGive(spiLock());
    logf("radio: begin failed (%d) — no chip? running radio-less", st);
    ready = false;
    return;
  }
  ready = true;
  radio.setPacketReceivedAction(onRx);
  radio.startReceive();
  xSemaphoreGive(spiLock());

  // Transmit any TX frame published on the bus, verbatim.
  bus.subscribe([](const Frame &f) {
    if (f.kind != Frame::RF || f.dir != Frame::TX || !ready) return;
    xSemaphoreTake(spiLock(), portMAX_DELAY);  // shared SPI bus (display/SD too)
    txing = true;  // gate onRx across TX + re-arm (shared DIO1 TxDone/RxDone)
    uint32_t t0 = millis();
    int tst = radio.transmit((uint8_t *)f.payload, f.len);
    uint32_t took = millis() - t0;
    s_lastTxMs = millis();  // top-bar TX indicator
    // Re-arm RX. The LR11x0 needs its PREAMBLE LENGTH re-applied after a transmit
    // or RX silently fails — this is the real cause of "deaf after TX". Meshtastic's
    // LR11x0Interface::startReceive() does exactly this ("Solve RX ack fail after
    // direct message sent. Not sure why this is needed."). A full begin() only
    // "fixed" it because begin() re-sets the preamble too; setFrequency/BW/SF/CR
    // alone did not. This is the minimal, correct re-arm — no reset, no calibration.
    radio.standby();
    radio.setPreambleLength(LORA_PREAMBLE);
    radio.setPacketReceivedAction(onRx);
    // Re-open the gate BEFORE arming RX. If we cleared txing *after* startReceive,
    // a real packet arriving in that window would fire onRx while txing was still
    // set — onRx would ignore it, but the LR1121 latches the IRQ and holds DIO
    // high, so no further edge ever comes and RX goes permanently deaf (until a
    // reset). Clearing first means any post-arm edge correctly sets rxFlag.
    rxFlag = false;  // drop the stale TxDone edge our guard swallowed
    txing = false;   // gate open; onRx will honour the next real RxDone
    int rst = radio.startReceive();
    if (rst != RADIOLIB_ERR_NONE) logf("radio: startReceive after TX err %d", rst);
    xSemaphoreGive(spiLock());
    // transmit() blocks until the SX1262 TX-done IRQ (DIO1) fires; ERR_NONE means
    // the PA actually keyed and completed — i.e. RF really went out on-air.
    if (tst != RADIOLIB_ERR_NONE) {
      logf("radio: TX err %d", tst);
    } else {
      uint32_t txto = f.len >= 4 ? (uint32_t)f.payload[0] | ((uint32_t)f.payload[1] << 8) |
                                       ((uint32_t)f.payload[2] << 16) | ((uint32_t)f.payload[3] << 24)
                                 : 0;
      uint32_t txfr = f.len >= 8 ? (uint32_t)f.payload[4] | ((uint32_t)f.payload[5] << 8) |
                                       ((uint32_t)f.payload[6] << 16) | ((uint32_t)f.payload[7] << 24)
                                 : 0;
      uint8_t txfl = f.len >= 13 ? f.payload[12] : 0;
      uint8_t txch = f.len >= 14 ? f.payload[13] : 0;
      uint8_t txnh = f.len >= 15 ? f.payload[14] : 0;
      uint8_t txrl = f.len >= 16 ? f.payload[15] : 0;
      logf("radio: TX %uB to=%08x from=%08x hop=%u ch=%02x nh=%02x rl=%02x (%u ms)",
           (unsigned)f.len, (unsigned)txto, (unsigned)txfr, txfl & 0x07, txch, txnh, txrl,
           (unsigned)took);
    }
  });

  logf("radio: " RADIO_NAME " up, %s / %s @ %.4f MHz", REGIONS[config.region].name, m.name, freq);
}

void radioLoop() {
  if (!ready || !rxFlag) return;  // interrupt-driven: only touch SPI on a real RX
  rxFlag = false;

  uint8_t buf[256];
  xSemaphoreTake(spiLock(), portMAX_DELAY);  // shared SPI bus
  size_t len = radio.getPacketLength();
  if (len == 0 || len > sizeof(buf)) {
    radio.startReceive();
    xSemaphoreGive(spiLock());
    return;
  }
  int st = radio.readData(buf, len);
  int16_t rssi = (int16_t)radio.getRSSI();
  float snr = radio.getSNR();
  radio.startReceive();
  xSemaphoreGive(spiLock());  // release SPI before publishing to subscribers

  if (st == RADIOLIB_ERR_NONE) {
    Frame f;
    f.dir = Frame::RX;
    f.timestampMs = millis();
    f.epoch = (uint32_t)time(nullptr);  // wall-clock capture (uptime-ish if RTC unset)
    f.rssi = rssi;
    f.snr = snr;
    f.frequency = (uint32_t)(radioFreqMHz(config.region, config.modem) * 1e6f);
    f.preset = config.modem;
    GpsFix fix = gpsFix();  // geotag for wardriving (0 if no fix)
    f.lat = fix.lat;
    f.lon = fix.lon;
    f.payload = buf;
    f.len = len;
    s_lastRxMs = millis();  // top-bar RX indicator
    bus.publish(f);
  }
}

}  // namespace hm
