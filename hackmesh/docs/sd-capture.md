# microSD — capture, flows, replay

Bus leg #4: every RF frame (with rx meta: rssi/snr/freq/geotag) can be
appended to a file on the microSD card, and any saved file can be replayed
on-air. The HMC1 format is shared between live captures, memory dumps, and
replay.

## The HMC1 format

File starts with magic `HMC1`, then records of
`{u32 ts, u8 dir, i16 rssi, float snr, u32 freq, float lat, float lon,
u16 len, u8 payload[len]}`. All SD I/O is under `spiLock` (shared FSPI bus),
writes flush every 16 frames and on stop.

## Flows (named captures + history)

- **Capture**: the microSD page (Settings) has a name field — blank keeps the
  auto `cap-NNNN.hmc`; a name becomes `/cap-<name>.hmc` (sanitized lowercase,
  refuses to clobber an existing name).
- **Previous captures** list every `cap-*.hmc` on the card, newest first;
  tap = replay on-air (re-TX paced at 500 ms/frame).
- **Save all to SD** (Packets page) dumps the 24-frame history ring into a
  fresh HMC1 file — a capture of memory, replayable like any other flow.
  (Ring entries lack freq/geotag, so those fields are 0 in such files.)
- **Format card**: unconditional FAT32 reformat, gated behind its own confirm
  page.

## Caveats

- Shared-SPI write latency under heavy RX is the known risk (a frame can be
  dropped while the SD flushes). Untested at mesh-saturation rates.
- Replay re-transmits captured traffic verbatim — replays of encrypted
  traffic stay encrypted (the bytes are the bytes).

## Implementation pointers

- `src/sdcap.cpp` / `include/sdcap.h` — capture leg, `sdcapStartCapture(name)`,
  `sdcapList`, `sdcapReplay`, `sdcapSaveRecords`, format. Boards without a
  card slot get inert stubs (`#ifdef SD_CS`, board.h).
- UI: `src/screen.cpp` (`openSdCap`).
