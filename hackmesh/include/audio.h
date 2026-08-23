#pragma once
//
// DF audio: a sine tone on the ES8311 codec / I2S whose PITCH tracks RSSI, so you
// can direction-find by ear on headphones. Self-contained: enables the amp, inits
// the ES8311 (16 kHz / 16-bit / slave, ESP supplies MCLK=256·fs), and runs a tone
// task fed by audioTone(). NOTE: bench-tune — ES8311 clocking is finicky.

#include <stdint.h>

namespace hm {

void audioBegin();            // idempotent: amp + codec/I2S + tone task
void audioTone(uint16_t hz);  // steady tone at the given frequency (0 = silence)
void audioPulse(uint16_t hz, uint16_t onMs, uint16_t offMs);  // rate-coded beep
void audioPulseSquare(uint16_t hz, uint16_t onMs, uint16_t offMs);  // square-wave beeps
void audioStop();             // silence + power the amp down
void audioSetMute(bool on);   // mute/unmute the output (T-Deck speaker)
bool audioMuted();            // current mute state
void audioSetVolume(uint8_t pct);  // 1..100 output level
uint8_t audioVolume();
void audioMelody(const uint16_t *notes, const uint16_t *durs, int n);  // note table player
void audioSetSpeaker(bool on);  // T-Pager ES8311: true = speaker, false = headphones
bool audioSpeaker();            // current output path

}  // namespace hm
