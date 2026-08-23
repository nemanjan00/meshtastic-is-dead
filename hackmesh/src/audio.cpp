#include "audio.h"

#include <Arduino.h>
#include <ESP_I2S.h>
#include <Wire.h>
#include <math.h>
#include <string.h>

#include "board.h"  // audio pins + BOARD_HAS_I2S_AMP / BOARD_HAS_ES8311
#include "hm_log.h"
#include "power.h"

namespace hm {

#define SAMPLE_RATE 16000
#if defined(BOARD_HAS_I2S_AMP)
// T-Deck audio: MAX98357A I2S amp straight to the on-board speaker — no I2C
// codec, no MCLK. Mute is software (the tone task writes silence). Pins (I2S_*)
// from the board's board.h section.
#elif defined(BOARD_HAS_ES8311)
// T-Pager audio: ES8311 codec @ I2C ES8311_ADDR, amp on XL9555 bit1
// (powerAmpEnable). I2S pins from board.h (I2S_* incl. DIN + MCLK).
#endif

static I2SClass s_i2s;
static volatile uint32_t s_toneHz = 0;
static volatile uint32_t s_onMs = 0, s_offMs = 0;  // pulse envelope (0/0 = steady)
static volatile uint8_t s_vol = 60;   // 1..100 -> sine amplitude (70..7000)
static volatile bool s_square = false;  // waveform: sine (default) / square (DF)
static volatile bool s_muted = false;  // software mute (speaker)
static bool s_begun = false;
// Melody sequencer: a (notes, durs) table stepped by the tone task; overrides
// steady/pulse tones while active (audioStop() cancels).
static const uint16_t *s_melNotes = nullptr;
static const uint16_t *s_melDurs = nullptr;
static volatile int s_melLen = 0;
static int s_melIdx = 0;
static uint32_t s_melNext = 0;
static uint16_t s_melHz = 0;

#if defined(BOARD_HAS_ES8311)
static void es8311W(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}
static uint8_t es8311R(uint8_t reg) {
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.endTransmission(false);
  Wire.requestFrom((int)ES8311_ADDR, 1);
  return Wire.available() ? Wire.read() : 0;
}

// Minimal ES8311 bring-up for DAC playback: 16 kHz, 16-bit, I2S, SLAVE (ESP is
// I2S master + supplies MCLK=256·fs=4.096 MHz). Register sequence + the
// 4.096 MHz/16 kHz clock coefficients ported from LilyGoLib's es8311.c.
static bool es8311Init() {
  if ((es8311R(0x00) == 0xFF)) { /* no ACK reads back all-ones sometimes */ }
  es8311W(0x44, 0x08);
  es8311W(0x44, 0x08);  // datasheet: first write can be dropped, repeat
  es8311W(0x01, 0x30);
  es8311W(0x02, 0x00);
  es8311W(0x03, 0x10);
  es8311W(0x16, 0x24);
  es8311W(0x04, 0x10);
  es8311W(0x05, 0x00);
  es8311W(0x0B, 0x00);
  es8311W(0x0C, 0x00);
  es8311W(0x10, 0x1F);
  es8311W(0x11, 0x7F);
  es8311W(0x00, 0x80);                            // reset digital
  es8311W(0x00, es8311R(0x00) & 0xBF);            // slave mode
  es8311W(0x01, 0x3F & 0x7F);                     // use external MCLK, not inverted
  es8311W(0x06, es8311R(0x06) & ~0x20);           // SCLK not inverted
  es8311W(0x13, 0x10);
  es8311W(0x1B, 0x0A);
  es8311W(0x1C, 0x6A);
  es8311W(0x44, 0x58);                            // internal DAC reference
  // clock coeffs for MCLK 4.096 MHz / 16 kHz (pre_div1 mult1 adc/dac_div1,
  // adc_osr 0x10, dac_osr 0x20, lrck 0x00ff, bclk_div 4).
  es8311W(0x02, 0x00);
  es8311W(0x05, 0x00);
  es8311W(0x03, (es8311R(0x03) & 0x80) | 0x10);
  es8311W(0x04, (es8311R(0x04) & 0x80) | 0x20);
  es8311W(0x07, es8311R(0x07) & 0xC0);            // lrck_h = 0
  es8311W(0x08, 0xFF);                            // lrck_l = 0xff
  es8311W(0x06, (es8311R(0x06) & 0xE0) | 0x03);   // bclk_div = 4 -> 3
  // serial data port: 16-bit I2S; DAC enabled (bit6=0), ADC off (bit6=1)
  es8311W(0x09, 0x0C);
  es8311W(0x0A, 0x4C);
  // start DAC path
  es8311W(0x00, 0x80);
  es8311W(0x01, 0x3F);
  es8311W(0x17, 0xBF);
  es8311W(0x0E, 0x02);
  es8311W(0x12, 0x00);                            // enable DAC
  es8311W(0x14, es8311R(0x14) & ~0x40);           // no digital mic (base 0x1A set above)
  es8311W(0x0D, 0x01);
  es8311W(0x15, 0x40);
  es8311W(0x37, 0x08);
  es8311W(0x45, 0x00);
  es8311W(0x32, 0xBF);                            // DAC volume (high)
  es8311W(0x31, 0x00);                            // unmute
  return true;
}
static bool s_spk = false;  // output path: false = headphones (default), true = speaker
static void es8311ApplyRoute() {  // ES8311 SYS9 (0x13) bit4 HPSW: 1=HP, 0=spk/line
  es8311W(0x13, (es8311R(0x13) & ~0x10) | (s_spk ? 0x00 : 0x10));
}
#endif  // BOARD_HAS_ES8311

static void toneTask(void *) {
  const int N = 256;  // stereo frames per write
  static int16_t buf[N * 2];
  // (per-buffer ms quantization removed — the pulse envelope is per-sample now)
  float phase = 0.0f;
  // Pulse envelope tracked in SAMPLES, not per-buffer: the old per-buffer check
  // quantized the gap to ~16 ms steps (only a handful of audible rates). Per-
  // sample makes the DF rate continuous/interpolated.
  static uint32_t pulsePos = 0;
  static uint32_t lastOn = 0, lastOff = 0;
  for (;;) {
    uint32_t hz = s_toneHz, onMs = s_onMs, offMs = s_offMs;
    if (s_melLen) {  // a melody overrides steady/pulse tones until it ends
      uint32_t now = millis();
      if (now >= s_melNext) {
        if (s_melIdx >= s_melLen) { s_melLen = 0; s_melHz = 0; }
        else { s_melHz = s_melNotes[s_melIdx]; s_melNext = now + s_melDurs[s_melIdx]; s_melIdx++; }
      }
      hz = s_melHz;
      onMs = offMs = 0;  // steady for the note's duration
    }
    if (onMs != lastOn || offMs != lastOff) {  // rate changed -> start on a beep
      lastOn = onMs;
      lastOff = offMs;
      pulsePos = 0;
    }
    bool steady = (onMs == 0 && offMs == 0);
    uint32_t cycSamp = ((onMs + offMs) * SAMPLE_RATE) / 1000;
    uint32_t onSamp = (onMs * SAMPLE_RATE) / 1000;
    float inc = 2.0f * (float)M_PI * (float)hz / (float)SAMPLE_RATE;
    float amp = 70.0f * (float)s_vol;  // volume 1..100 -> 70..7000
    bool sq = s_square;
    for (int i = 0; i < N; i++) {
      bool on = steady || pulsePos < onSamp;
      if (!steady && ++pulsePos >= cycSamp) pulsePos = 0;
      int16_t smp = 0;
      if (on && hz != 0 && !s_muted) {
        float w = sinf(phase);
        smp = (int16_t)((sq ? (w >= 0 ? 1.0f : -1.0f) : w) * amp);
        phase += inc;
        if (phase > 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      }
      buf[2 * i] = smp;
      buf[2 * i + 1] = smp;
    }
    s_i2s.write((uint8_t *)buf, sizeof(buf));  // blocks -> paces at the sample rate
  }
}

void audioBegin() {
#if defined(BOARD_HAS_ES8311)
  powerAmpEnable(true);  // the speaker PA (XL9555 bit1) is gated by audioStop();
                         // re-enable on EVERY begin, not just the first
#endif
  if (s_begun) return;
#if defined(BOARD_HAS_I2S_AMP)
  // MAX98357A: I2S in only (no MCLK, no I2C codec). Amp has no wired enable pin,
  // so it's always powered — mute is software.
  s_i2s.setPins(I2S_BCK, I2S_WS, I2S_DOUT, -1 /*DIN*/, -1 /*MCLK*/);
  if (!s_i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    logf("audio: I2S begin failed");
    return;
  }
  s_begun = true;
  // Core 0: core 1's loop task runs the BLOCKING radio TX leg (RadioLib
  // transmit() spins for the whole airtime) — audio must not share that core.
  xTaskCreatePinnedToCore(toneTask, "df_audio", 4096, nullptr, 1, nullptr, 0);
  logf("audio: MAX98357A up (16kHz speaker)");
#else
  s_i2s.setPins(I2S_BCK, I2S_WS, I2S_DOUT, I2S_DIN, I2S_MCLK);
  if (!s_i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    logf("audio: I2S begin failed");
    powerAmpEnable(false);
    return;
  }
  delay(10);       // let MCLK settle before the codec locks to it
  es8311Init();
  es8311ApplyRoute();  // init hardcodes headphones; restore the saved path
  s_begun = true;
  // Core 0: core 1's loop task runs the BLOCKING radio TX leg (RadioLib
  // transmit() spins for the whole airtime) — audio must not share that core.
  xTaskCreatePinnedToCore(toneTask, "df_audio", 4096, nullptr, 1, nullptr, 0);
  logf("audio: ES8311 up (16kHz DAC)");
#endif
}

void audioTone(uint16_t hz) { s_square = false; s_toneHz = hz; s_onMs = 0; s_offMs = 0; }  // steady

// Rate-coded beep: a fixed tone pulsed on for onMs, off for offMs — the caller
// shortens offMs as a signal strengthens (parking-sensor / Geiger feel).
void audioPulse(uint16_t hz, uint16_t onMs, uint16_t offMs) {
  s_square = false;
  s_toneHz = hz;
  s_onMs = onMs;
  s_offMs = offMs ? offMs : 1;
}

void audioPulseSquare(uint16_t hz, uint16_t onMs, uint16_t offMs) {  // DF Geiger beeps
  s_square = true;
  s_toneHz = hz;
  s_onMs = onMs;
  s_offMs = offMs ? offMs : 1;
}

void audioMelody(const uint16_t *notes, const uint16_t *durs, int n) {  // tables must outlive playback
  s_melNotes = notes;
  s_melDurs = durs;
  s_melIdx = 0;
  s_melNext = 0;
  s_melHz = 0;
  s_melLen = n;
}

void audioStop() {
  s_toneHz = 0;
  s_onMs = 0;
  s_offMs = 0;
  s_melLen = 0;  // cancel any playing melody
#if defined(BOARD_HAS_ES8311)
  powerAmpEnable(false);
#endif
}

void audioSetSpeaker(bool on) {  // UI task (I2C). Safe pre-begin: applied on begin.
#if defined(BOARD_HAS_ES8311)
  s_spk = on;
  if (s_begun) es8311ApplyRoute();
#endif
}
bool audioSpeaker() {
#if defined(BOARD_HAS_ES8311)
  return s_spk;
#else
  return true;  // T-Deck has only a speaker
#endif
}
void audioSetMute(bool on) { s_muted = on; }
bool audioMuted() { return s_muted; }
void audioSetVolume(uint8_t pct) { s_vol = pct < 1 ? 1 : (pct > 100 ? 100 : pct); }
uint8_t audioVolume() { return s_vol; }

}  // namespace hm
