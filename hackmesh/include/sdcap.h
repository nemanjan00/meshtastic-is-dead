#pragma once
//
// microSD capture + replay — bus leg #4. Appends every RF frame (with rx meta:
// rssi/snr/freq/geotag) to an append-only file on the SD card, and can replay a
// file by re-TXing its frames on-air. Shares the FSPI bus (SD_CS 21) so all SD
// I/O is under hm::spiLock().

#include "frame.h"

namespace hm {

void sdcapBegin(PacketBus &bus);   // mount SD, subscribe the capture handler
bool sdcapPresent();               // card mounted?
bool sdcapCapturing();
bool sdcapReplaying();
uint32_t sdcapCount();             // frames written in the current/last capture
const char *sdcapLastFile();       // most recent capture filename ("" if none)
const char *sdcapStartCapture(const char *name = nullptr);  // named flow, or auto (cap-NNNN)
void sdcapStopCapture();
bool sdcapReplayLast();            // replay the last captured file (re-TX on-air)
bool sdcapReplay(const char *name);  // replay a chosen previous capture
bool sdcapLoadLast();              // load the last captured file into the bus as RX (no on-air TX)
bool sdcapLoad(const char *name);    // load a chosen previous capture as RX (analyze/decode, no TX)
int sdcapList(char (*out)[32], int max);  // previous captures (cap-*.hmc), newest-first
// Dump memory-resident frames (e.g. the packet-history ring) to a fresh
// auto-named HMC1 file - same format as a live capture, so it's replayable.
struct SdCapRec { uint32_t ts; uint8_t dir; int16_t rssi; float snr; const uint8_t *payload; uint16_t len; };
bool sdcapSaveRecords(const SdCapRec *recs, int count);
// Append-only event log on the card (e.g. BINGO history) + tail reader for the UI.
void sdcapLogEvent(const char *path, const char *line);   // one line, under spiLock
int sdcapTail(const char *path, char (*out)[64], int max);  // last N lines, oldest-first
bool sdcapFormat();                // user-initiated FAT32 format (only if no valid FAT; never wipes a working card)
void sdcapTick();                  // paces replay; call from loop()

}  // namespace hm
