#include "radio.h"

#include <Arduino.h>
#include <RadioLib.h>
#include <SPI.h>
#include <time.h>

#include "board.h"  // board pins (radio chip select + LORA_*/EXT_LORA_* pins)
#include "config.h"
#include "frame.h"
#include "gps.h"
#include "hm_log.h"
#include "hwlock.h"
#include "presets.h"

namespace hm {

// --- devkit fallback pins: the generic ESP32-S3 env has no board.h section, so
// these stand in (it boots radio-less anyway). Real boards define theirs in
// board.h — never here. -------------------------------------------------------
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
// Reduced PA power for the proximity NodeInfo beacon (BINGO "low power" toggle).
// -9 dBm is the PA minimum on both the LR1121 HP PA and the SX1262, ~26 dB below
// the normal 17 dBm — the beacon reaches only nodes essentially on top of you,
// tightening the proximity ring. Per-TX only; every other TX re-arms full power.
#define LORA_TX_POWER_LOW -9
// SX1262 PA over-current limit. RadioLib's begin() leaves the OCP at ~60 mA, but
// the SX1262 PA draws ~120 mA at 17 dBm — the OCP then strangles the PA, so the
// packet transmits for its full airtime yet at crippled power no node can decode
// (RX is unaffected: it never keys the PA). Meshtastic raises it to 140 mA. This
// is THE fix for "T-Deck TX logged/full-airtime but nothing receives it".
#define SX126X_OCP_MA 140.0f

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

// External-radio pins — the LilyGo T-Pager's nRF24 expansion header, which rides
// the SAME LoRa SPI bus (SCK/MISO/MOSI). From LilyGoLib LilyGo_LoRa_Pager.cpp:
// nRF24(CS=44, IRQ=9, CE=43). For a LoRa chip that maps to CS/DIO1(IRQ)/BUSY;
// RST is not broken out (NC). Lets you hang an external module + directional
// (Yagi) antenna for direction finding. T-Pager values live in board.h; these
// fallbacks exist only for the pin-less devkit env.
#ifndef EXT_LORA_CS
#define EXT_LORA_CS 44
#endif
#ifndef EXT_LORA_DIO1
#define EXT_LORA_DIO1 9
#endif
#ifndef EXT_LORA_BUSY
#define EXT_LORA_BUSY 43
#endif
#ifndef EXT_LORA_RST
#define EXT_LORA_RST RADIOLIB_NC
#endif
#ifndef EXT_TCXO_V
#define EXT_TCXO_V 1.8f  // many SX1262 breakouts have a 1.8 V TCXO; 0 if yours is XTAL
#endif

#if defined(HACKMESH_RADIO_LR1121)
// LilyGo T-Pager: built-in LR1121 (DIO1=IRQ, DIO2=BUSY, RF-switch table + TCXO;
// pins/table from the Meshtastic tlora-pager variant). PLUS an optional external
// module on the header — LR1121 or SX1262 — for a Yagi/DF antenna. The active
// radio is chosen at boot from config.radio (reboot to switch), so the built-in
// path stays exactly as validated when external isn't selected.
static LR1121 radio = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY, HM_RADIO_SPI);
static LR1121 extLr = new Module(EXT_LORA_CS, EXT_LORA_DIO1, EXT_LORA_RST, EXT_LORA_BUSY, HM_RADIO_SPI);
static SX1262 extSx = new Module(EXT_LORA_CS, EXT_LORA_DIO1, EXT_LORA_RST, EXT_LORA_BUSY, HM_RADIO_SPI);
enum ActiveRadio : uint8_t { RADIO_BUILTIN = 0, RADIO_EXT_LR = 1, RADIO_EXT_SX = 2 };
static ActiveRadio s_active = RADIO_BUILTIN;  // set in radioBegin() from config.radio
#define HM_DUAL_RADIO 1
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

// --- radio op dispatch: one built-in chip normally; the T-Pager can switch to an
// external module. LR1121 and SX1262 share these RadioLib method signatures, so
// the RX/TX hot paths call these thin wrappers and stay chip-agnostic. Only
// begin() + the RF-switch/TCXO setup (beginSelected) need per-chip branching.
#ifdef HM_DUAL_RADIO
static int    rStandby()                  { switch (s_active) { case RADIO_EXT_LR: return extLr.standby();           case RADIO_EXT_SX: return extSx.standby();           default: return radio.standby(); } }
static int    rStartReceive()             { switch (s_active) { case RADIO_EXT_LR: return extLr.startReceive();      case RADIO_EXT_SX: return extSx.startReceive();      default: return radio.startReceive(); } }
static int    rTransmit(uint8_t *b, size_t n) { switch (s_active) { case RADIO_EXT_LR: return extLr.transmit(b, n);  case RADIO_EXT_SX: return extSx.transmit(b, n);      default: return radio.transmit(b, n); } }
static int    rStartTransmit(uint8_t *b, size_t n) { switch (s_active) { case RADIO_EXT_LR: return extLr.startTransmit(b, n);  case RADIO_EXT_SX: return extSx.startTransmit(b, n);      default: return radio.startTransmit(b, n); } }
static size_t rGetPacketLength()          { switch (s_active) { case RADIO_EXT_LR: return extLr.getPacketLength();   case RADIO_EXT_SX: return extSx.getPacketLength();   default: return radio.getPacketLength(); } }
static int    rReadData(uint8_t *b, size_t n) { switch (s_active) { case RADIO_EXT_LR: return extLr.readData(b, n);  case RADIO_EXT_SX: return extSx.readData(b, n);      default: return radio.readData(b, n); } }
static float  rGetRSSI()                  { switch (s_active) { case RADIO_EXT_LR: return extLr.getRSSI();           case RADIO_EXT_SX: return extSx.getRSSI();           default: return radio.getRSSI(); } }
static float  rGetSNR()                   { switch (s_active) { case RADIO_EXT_LR: return extLr.getSNR();            case RADIO_EXT_SX: return extSx.getSNR();            default: return radio.getSNR(); } }
static void   rSetPRA(void (*fn)())       { switch (s_active) { case RADIO_EXT_LR: extLr.setPacketReceivedAction(fn); break; case RADIO_EXT_SX: extSx.setPacketReceivedAction(fn); break; default: radio.setPacketReceivedAction(fn); } }
static void   rSetFrequency(float f)      { switch (s_active) { case RADIO_EXT_LR: extLr.setFrequency(f); break;     case RADIO_EXT_SX: extSx.setFrequency(f); break;     default: radio.setFrequency(f); } }
static void   rSetBandwidth(float b)      { switch (s_active) { case RADIO_EXT_LR: extLr.setBandwidth(b); break;     case RADIO_EXT_SX: extSx.setBandwidth(b); break;     default: radio.setBandwidth(b); } }
static void   rSetSpreadingFactor(uint8_t s) { switch (s_active) { case RADIO_EXT_LR: extLr.setSpreadingFactor(s); break; case RADIO_EXT_SX: extSx.setSpreadingFactor(s); break; default: radio.setSpreadingFactor(s); } }
static void   rSetCodingRate(uint8_t c)   { switch (s_active) { case RADIO_EXT_LR: extLr.setCodingRate(c); break;    case RADIO_EXT_SX: extSx.setCodingRate(c); break;    default: radio.setCodingRate(c); } }
static void   rSetPreambleLength(size_t p){ switch (s_active) { case RADIO_EXT_LR: extLr.setPreambleLength(p); break; case RADIO_EXT_SX: extSx.setPreambleLength(p); break; default: radio.setPreambleLength(p); } }
// Re-apply the PA output power right before each transmit. begin() sets it, but
// cold-boot config writes on this chip are flaky (same class of latch bug as the
// SX bandwidth saga), so re-arming the PA when the chip is warm makes TX power
// deterministic. The ext SX also wants its OCP re-armed so the PA isn't strangled.
// Caller holds spiLock and has the radio in standby.
static void armLrTx(bool low = false) {
  int pwr = low ? LORA_TX_POWER_LOW : LORA_TX_POWER;
  switch (s_active) {
    case RADIO_EXT_SX: extSx.setOutputPower(pwr); extSx.setCurrentLimit(SX126X_OCP_MA); break;
    case RADIO_EXT_LR: extLr.setOutputPower(pwr); break;
    default:           radio.setOutputPower(pwr); break;  // built-in LR1121 HP PA
  }
}
#else  // single built-in radio: thin pass-throughs so the shared code has one form
static int    rStandby()                  { return radio.standby(); }
static int    rStartReceive()             { return radio.startReceive(); }
static int    rTransmit(uint8_t *b, size_t n) { return radio.transmit(b, n); }
static int    rStartTransmit(uint8_t *b, size_t n) { return radio.startTransmit(b, n); }
static size_t rGetPacketLength()          { return radio.getPacketLength(); }
static int    rReadData(uint8_t *b, size_t n) { return radio.readData(b, n); }
static float  rGetRSSI()                  { return radio.getRSSI(); }
static float  rGetSNR()                   { return radio.getSNR(); }
static void   rSetPRA(void (*fn)())       { radio.setPacketReceivedAction(fn); }
static void   rSetFrequency(float f)      { radio.setFrequency(f); }
static void   rSetBandwidth(float b)      { radio.setBandwidth(b); }
static void   rSetSpreadingFactor(uint8_t s) { radio.setSpreadingFactor(s); }
static void   rSetCodingRate(uint8_t c)   { radio.setCodingRate(c); }
static void   rSetPreambleLength(size_t p){ radio.setPreambleLength(p); }
#endif

#if defined(HACKMESH_RADIO_SX1262)
// (Re-)apply the SX1262 TX-critical config and LOG the result codes. The antenna
// TX/RX switch is the chip's DIO2; if setDio2AsRfSwitch doesn't take, the antenna
// never routes to the PA on transmit -> RX works but TX radiates nothing. This was
// seen to fail intermittently at boot (TX worked on some boots, dead on others).
// Apply error-checked with one retry, both here AND on every radioApplyConfig, so
// a preset change re-arms TX without needing a lucky reboot. A non-zero code in
// the log pinpoints which call failed on a bad boot.
static void applySxTxConfig() {
  int e1 = radio.setDio2AsRfSwitch(true);
  if (e1 != RADIOLIB_ERR_NONE) { radio.standby(); e1 = radio.setDio2AsRfSwitch(true); }
  int e3 = radio.setOutputPower(LORA_TX_POWER);   // explicit, like Meshtastic (not just begin's arg)
  int e2 = radio.setCurrentLimit(SX126X_OCP_MA);  // OCP LAST: setOutputPower's SetPaConfig resets it
  logf("radio: SX1262 tx-cfg dio2rf=%d pwr=%d ocp=%d", e1, e3, e2);
}
// Silent version, re-run right before each transmit. Boot-time config writes are
// flaky (TCXO/chip not settled -> RadioLib returns OK but the setting doesn't
// latch). Confirmed on-air: a cold first-after-flash boot transmits with the WRONG
// (wider) BANDWIDTH so a 250kHz receiver can't demodulate it, and the PA/switch can
// come up unarmed too. By TX time the chip is warm, so re-applying the modem params
// (BW/SF/CR) AND the PA/switch here makes TX deterministic regardless of how boot
// went. Frequency is left alone (the carrier is on-freq even on a bad boot, and
// setFrequency would re-run image calibration every TX). Caller holds spiLock and
// has put the radio in standby.
static void armSxTx(bool low = false) {
  const Modem &m = MODEMS[config.modem < MODEM_COUNT ? config.modem : 0];
  radio.setBandwidth(m.bwKHz);        // THE fix: cold-boot BW didn't latch -> undecodable TX
  radio.setSpreadingFactor(m.sf);
  radio.setCodingRate(m.cr);
  radio.setDio2AsRfSwitch(true);
  radio.setOutputPower(low ? LORA_TX_POWER_LOW : LORA_TX_POWER);
  radio.setCurrentLimit(SX126X_OCP_MA);  // after setOutputPower (see above)
}
#endif

// begin() the SELECTED radio + its per-chip RF-switch/TCXO setup. Returns the
// RadioLib status. The built-in branch is byte-for-byte the original init.
static int beginSelected(float freq, const Modem &m) {
#if defined(HACKMESH_RADIO_LR1121)
  int st;
  if (s_active == RADIO_EXT_SX) {
    st = extSx.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER, LORA_PREAMBLE, EXT_TCXO_V);
    if (st == RADIOLIB_ERR_NONE) { extSx.setDio2AsRfSwitch(true); extSx.setCurrentLimit(SX126X_OCP_MA); extSx.setRxBoostedGainMode(true); }  // standard on SX1262 breakouts
  } else if (s_active == RADIO_EXT_LR) {
    // External LR1121 breakout: RF-switch wiring is board-specific and unknown, so
    // no switch table (RX/DF still works; TX may need a table for this module).
    st = extLr.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER, LORA_PREAMBLE, EXT_TCXO_V);
    if (st == RADIOLIB_ERR_NONE) extLr.setRxBoostedGainMode(true);
  } else {
    st = radio.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER, LORA_PREAMBLE, LORA_TCXO_V);
    if (st == RADIOLIB_ERR_NONE) {
      radio.setRfSwitchTable(rfswitch_dio_pins, rfswitch_table);
      radio.setRxBoostedGainMode(true);          // boosted LNA gain, like Meshtastic's default sx126x_rx_boosted_gain
      radio.setOutputPower(LORA_TX_POWER);        // explicit PA config, not just begin's arg (re-armed per-TX below)
    }
  }
  return st;
#elif defined(HACKMESH_RADIO_SX1262)
  int st = radio.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER, LORA_PREAMBLE, LORA_TCXO_V);
  if (st == RADIOLIB_ERR_NONE) { applySxTxConfig(); radio.setRxBoostedGainMode(true); }  // boosted LNA gain (Meshtastic default)
  return st;
#else
  return radio.begin(freq, m.bwKHz, m.sf, m.cr, LORA_SYNCWORD, LORA_TX_POWER, LORA_PREAMBLE);
#endif
}

// TxDone as a REGISTER poll (not just the DIO1 edge): the LR1121 can hold DIO1
// latched-high from a previous IRQ, in which case no new rising edge ever comes
// and an edge-only wait would time out every TX. RadioLib's blocking transmit()
// polled the register for the same reason.
// RadioLib 7 unified the IRQ read as getIrqFlags() on all three families; the
// TX_DONE bit position differs per chip.
#ifdef HM_DUAL_RADIO
static bool rTxDone() {
  switch (s_active) {
    case RADIO_EXT_SX: return extSx.getIrqFlags() & RADIOLIB_SX126X_IRQ_TX_DONE;
    case RADIO_EXT_LR: return extLr.getIrqFlags() & RADIOLIB_LR11X0_IRQ_TX_DONE;
    default:           return radio.getIrqFlags() & RADIOLIB_LR11X0_IRQ_TX_DONE;
  }
}
#elif defined(HACKMESH_RADIO_LR1121)
static bool rTxDone() { return radio.getIrqFlags() & RADIOLIB_LR11X0_IRQ_TX_DONE; }
#elif defined(HACKMESH_RADIO_SX1262)
static bool rTxDone() { return radio.getIrqFlags() & RADIOLIB_SX126X_IRQ_TX_DONE; }
#else
static bool rTxDone() { return radio.getIrqFlags() & RADIOLIB_SX127X_CLEAR_IRQ_FLAG_TX_DONE; }
#endif

static volatile bool rxFlag = false;
static volatile bool txing = false;  // true across transmit()+re-arm
static bool ready = false;
static volatile uint32_t s_lastRxMs = 0, s_lastTxMs = 0;  // for the top-bar TX/RX indicator

static volatile bool txDone = false;  // DIO1 edge while txing = TxDone
// DIO1 is shared for RxDone and TxDone. While transmitting, the edge IS our
// TxDone signal (the TX task waits on it); otherwise it's a received packet.
static void IRAM_ATTR onRx() { if (txing) txDone = true; else rxFlag = true; }

bool radioReady() { return ready; }
uint32_t radioLastRxMs() { return s_lastRxMs; }
uint32_t radioLastTxMs() { return s_lastTxMs; }

void radioApplyConfig() {
  if (!ready) return;
  const Modem &m = MODEMS[config.modem < MODEM_COUNT ? config.modem : 0];
  const float freq = radioFreqMHz(config.region, config.modem);
  xSemaphoreTake(spiLock(), portMAX_DELAY);  // shared bus (display/SD on core 0)
  rStandby();
  rSetFrequency(freq);
  rSetBandwidth(m.bwKHz);
  rSetSpreadingFactor(m.sf);
  rSetCodingRate(m.cr);
#if defined(HACKMESH_RADIO_SX1262)
  applySxTxConfig();  // re-arm the DIO2 RF switch + PA on a preset change (recovers a bad boot)
#endif
  rStartReceive();
  xSemaphoreGive(spiLock());
  logf("radio: %s / %s @ %.4f MHz", REGIONS[config.region].name, m.name, freq);
}

struct TxJob { uint16_t len; bool lowPower; uint8_t buf[256]; };
static QueueHandle_t s_txq = nullptr;

static void txTask(void *) {
  TxJob job;
  for (;;) {
    if (xQueueReceive(s_txq, &job, portMAX_DELAY) != pdTRUE) continue;
    xSemaphoreTake(spiLock(), portMAX_DELAY);  // shared SPI bus (display/SD too)
    txing = true;   // gate onRx across TX + re-arm (shared DIO1 TxDone/RxDone)
    txDone = false;
    s_lastTxMs = millis();  // top-bar TX indicator: lit FROM TX START (airtime visible)
    uint32_t t0 = millis();
#if defined(HACKMESH_RADIO_SX1262)
    rStandby();
    armSxTx(job.lowPower);  // re-arm the DIO2 antenna switch + PA power/OCP now (chip is warm);
                // boot-time config is flaky and leaves TX dead-but-RX-fine otherwise
#elif defined(HACKMESH_RADIO_LR1121)
    rStandby();
    armLrTx(job.lowPower);  // re-arm the PA power now the chip is warm (begin's write can miss at cold boot)
#endif
    int tst = rStartTransmit(job.buf, job.len);
    xSemaphoreGive(spiLock());  // SPI is FREE during the airtime
    if (tst != RADIOLIB_ERR_NONE) {
      txing = false;
      logf("radio: startTransmit err %d", tst);
      continue;
    }
    bool ok = false;
    while (millis() - t0 < 3000) {
      if (txDone) { ok = true; break; }  // DIO1 edge fast-path
      xSemaphoreTake(spiLock(), portMAX_DELAY);
      bool d = rTxDone();  // register poll: catches a latched/already-high DIO1
      xSemaphoreGive(spiLock());
      if (d) { ok = true; break; }
      vTaskDelay(pdMS_TO_TICKS(2));
    }
    uint32_t took = millis() - t0;
    // Re-arm RX. The LR11x0 needs its PREAMBLE LENGTH re-applied after a transmit
    // or RX silently fails — this is the real cause of "deaf after TX". Meshtastic's
    // LR11x0Interface::startReceive() does exactly this ("Solve RX ack fail after
    // direct message sent. Not sure why this is needed."). A full begin() only
    // "fixed" it because begin() re-sets the preamble too; setFrequency/BW/SF/CR
    // alone did not. This is the minimal, correct re-arm — no reset, no calibration.
    xSemaphoreTake(spiLock(), portMAX_DELAY);
    rStandby();
    rSetPreambleLength(LORA_PREAMBLE);
    rSetPRA(onRx);
    // Re-open the gate BEFORE arming RX. If we cleared txing *after* startReceive,
    // a real packet arriving in that window would fire onRx while txing was still
    // set — onRx would ignore it, but the LR1121 latches the IRQ and holds DIO
    // high, so no further edge ever comes and RX goes permanently deaf (until a
    // reset). Clearing first means any post-arm edge correctly sets rxFlag.
    rxFlag = false;  // drop the stale TxDone edge our guard swallowed
    txDone = false;
    txing = false;   // gate open; onRx will honour the next real RxDone
    int rst = rStartReceive();
    xSemaphoreGive(spiLock());
    if (rst != RADIOLIB_ERR_NONE) logf("radio: startReceive after TX err %d", rst);
    if (!ok) {
      logf("radio: TX timeout (no TxDone edge)");
    } else {
      uint32_t txto = job.len >= 4 ? (uint32_t)job.buf[0] | ((uint32_t)job.buf[1] << 8) |
                                       ((uint32_t)job.buf[2] << 16) | ((uint32_t)job.buf[3] << 24)
                                 : 0;
      uint32_t txfr = job.len >= 8 ? (uint32_t)job.buf[4] | ((uint32_t)job.buf[5] << 8) |
                                       ((uint32_t)job.buf[6] << 16) | ((uint32_t)job.buf[7] << 24)
                                 : 0;
      uint8_t txfl = job.len >= 13 ? job.buf[12] : 0;
      uint8_t txch = job.len >= 14 ? job.buf[13] : 0;
      uint8_t txnh = job.len >= 15 ? job.buf[14] : 0;
      uint8_t txrl = job.len >= 16 ? job.buf[15] : 0;
      logf("radio: TX %uB to=%08x from=%08x hop=%u ch=%02x nh=%02x rl=%02x (%u ms)",
           (unsigned)job.len, (unsigned)txto, (unsigned)txfr, txfl & 0x07, txch, txnh, txrl,
           (unsigned)took);
    }
  }
}

void radioBegin() {
  const Modem &m = MODEMS[config.modem < MODEM_COUNT ? config.modem : 0];
  const float freq = radioFreqMHz(config.region, config.modem);
#if defined(LORA_SCK)
  HM_RADIO_SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);  // LoRa SPI pins
#endif
#ifdef HM_DUAL_RADIO
  s_active = (config.radio == 1) ? RADIO_EXT_LR
             : (config.radio == 2) ? RADIO_EXT_SX
                                    : RADIO_BUILTIN;
#endif
  // begin() runs before the UI/display task is spawned, but take the lock anyway
  // so the contract "all radio SPI is under spiLock" holds uniformly.
  xSemaphoreTake(spiLock(), portMAX_DELAY);
#if defined(HACKMESH_RADIO_SX1262) && defined(LORA_RST)
  // Explicit hardware reset before init. A USB/flash-triggered ESP reset does NOT
  // power-cycle the SX1262, so the first boot after a flash inherits a stale chip
  // state (begin ok but TX dead, or "NO RADIO") that only a reboot clears. A single
  // short RST pulse wasn't enough for that first-after-flash case, so do a longer,
  // double reset with generous settle to force a clean POR-equivalent every boot.
  pinMode(LORA_RST, OUTPUT);
  for (int i = 0; i < 2; i++) {
    digitalWrite(LORA_RST, LOW);
    delay(10);              // hold reset well past the datasheet minimum
    digitalWrite(LORA_RST, HIGH);
    delay(20);              // POR + XOSC/BUSY settle before any SPI command
  }
#endif
  // The SX1262 is flaky right after power-up: begin() intermittently fails
  // outright ("NO RADIO") or half-initializes (RX works, TX dead). Give the chip
  // a moment to settle, then retry begin() a few times — a clean init on a warmer
  // chip cures both failure modes at the source.
  delay(50);  // let the XOSC/TCXO settle before the first init
  int st = RADIOLIB_ERR_NONE;
  for (int attempt = 1; attempt <= 5; attempt++) {
    st = beginSelected(freq, m);
    if (st == RADIOLIB_ERR_NONE) { if (attempt > 1) logf("radio: begin ok on attempt %d", attempt); break; }
    logf("radio: begin attempt %d failed (%d), retrying", attempt, st);
    delay(30);  // settle, then retry (beginSelected resets the chip each time)
  }
  if (st != RADIOLIB_ERR_NONE) {
    xSemaphoreGive(spiLock());
    logf("radio: begin failed (%d) after retries — no chip? running radio-less", st);
    ready = false;
    return;
  }
  ready = true;
  // Re-apply the modem params after a settle. On a cold first-after-flash boot the
  // bandwidth latched at ~2x (500kHz vs the 250kHz MediumFast setting) — confirmed
  // on a spectrum analyzer. RX tolerated the wide window so it looked fine, but TX
  // went out at 2x BW and no 250kHz node could demodulate it. Re-setting once the
  // chip is warm makes it stick; the per-TX armSxTx() re-applies it again as backup.
  delay(20);
  rSetBandwidth(m.bwKHz);
  rSetSpreadingFactor(m.sf);
  rSetCodingRate(m.cr);
  rSetPRA(onRx);
  rStartReceive();
  xSemaphoreGive(spiLock());

  // TX path: a bus TX frame is COPIED to a queue and the publisher returns
  // immediately (publishers must be quick; a blocking transmit() here stalled
  // the loop task for the whole airtime and starved audio). The TX task does
  // the radio work, holding spiLock only around setup + re-arm — the display
  // and SD keep the bus during the airtime.
  if (!s_txq) s_txq = xQueueCreate(8, sizeof(TxJob));
  bus.subscribe([](const Frame &f) {
    if (f.kind != Frame::RF || f.dir != Frame::TX || !ready) return;
    TxJob j;
    j.len = f.len < sizeof(j.buf) ? f.len : sizeof(j.buf);
    j.lowPower = f.txLowPower;
    memcpy(j.buf, f.payload, j.len);
    if (xQueueSend(s_txq, &j, 0) != pdTRUE) logf("radio: TX queue full, frame dropped");
  });
  // 8 KB stack (like the ui task): the TX-done logf() re-enters the bus, and its
  // subscribers run on THIS task's stack — streamFrame's nanopb Envelope + 512 B
  // encode buffer + AsyncWebSocket binaryAll (only when a ws client is attached)
  // plus the UI ring copy overflowed the original 4 KB ("Stack canary watchpoint
  // triggered (radio_tx)" right after "ws client connected").
  xTaskCreatePinnedToCore(txTask, "radio_tx", 8192, nullptr, 1, nullptr, 1);  // core 1 (radio's); the airtime wait sleeps

#ifdef HM_DUAL_RADIO
  const char *rn = s_active == RADIO_EXT_LR ? "ext LR1121" : s_active == RADIO_EXT_SX ? "ext SX1262" : "LR1121";
#else
  const char *rn = RADIO_NAME;
#endif
  logf("radio: %s up, %s / %s @ %.4f MHz", rn, REGIONS[config.region].name, m.name, freq);
}

// CW carrier self-test: transmit an unmodulated tone at the operating frequency
// for N ms so an SDR (or a nearby node's noise floor) confirms the PA/antenna
// actually radiates — the definitive check when TX "sends" (TxDone, full airtime)
// but nothing receives it. Requested from the UI/menu, run on the loop task here
// so it doesn't freeze the UI. Blocks the loop for the duration (fine for a test).
static volatile uint32_t s_cwReq = 0;
void radioCwTest(uint32_t ms) { s_cwReq = ms; }
static void doCwCarrier(uint32_t ms) {
  if (!ready) return;
  const float freq = radioFreqMHz(config.region, config.modem);
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  rStandby();
#if defined(HACKMESH_RADIO_SX1262)
  armSxTx();  // make sure the PA + DIO2 antenna switch are armed for this carrier
#endif
  rSetFrequency(freq);
  int st = radio.transmitDirect();  // unmodulated carrier until standby()
  xSemaphoreGive(spiLock());
  logf("radio: CW carrier %.4f MHz for %ums (st=%d) — look on SDR / RSSI", freq, (unsigned)ms, st);
  for (uint32_t t0 = millis(); millis() - t0 < ms;) delay(50);  // hold carrier (feeds WDT)
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  rStandby();
  rSetPreambleLength(LORA_PREAMBLE);
  rStartReceive();
  xSemaphoreGive(spiLock());
  logf("radio: CW carrier done");
}

void radioLoop() {
  if (s_cwReq) { uint32_t ms = s_cwReq; s_cwReq = 0; doCwCarrier(ms); }
  if (!ready || !rxFlag) return;  // interrupt-driven: only touch SPI on a real RX
  rxFlag = false;

  uint8_t buf[256];
  xSemaphoreTake(spiLock(), portMAX_DELAY);  // shared SPI bus
  size_t len = rGetPacketLength();
  if (len == 0 || len > sizeof(buf)) {
    rStartReceive();
    xSemaphoreGive(spiLock());
    return;
  }
  int st = rReadData(buf, len);
  int16_t rssi = (int16_t)rGetRSSI();
  float snr = rGetSNR();
  rStartReceive();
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
