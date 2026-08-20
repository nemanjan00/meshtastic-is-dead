#pragma once
//
// Meshtastic payload parsers — pure, hardware-free byte→struct decoders so they
// can be unit-tested natively (see test/test_meshparse). No Arduino/LVGL deps.
// All are defensive: every varint/length is bounds-checked against the input, so
// truncated or hostile frames can't read out of bounds.

#include <stddef.h>
#include <stdint.h>

namespace hm {

// Data protobuf: f1 portnum (varint), f2 payload (bytes), f3 want_response (bool).
// Returns true only if it parses cleanly AND carries a portnum — a strong "this
// key actually decrypted it" signal for keyring trial-decryption. On success
// `pl`/`plLen` point into the input buffer (not copied).
bool parseData(const uint8_t *dec, size_t elen, uint32_t *port,
               const uint8_t **pl, size_t *plLen, bool *wantResp);

// Position: f1 latitude_i (sfixed32, 1e-7 deg), f2 longitude_i, f3 altitude (m).
// Returns true if a lat/lon was present.
bool parsePosition(const uint8_t *p, size_t n, double *lat, double *lon, int32_t *alt);

// User (NodeInfo payload): f2 long_name, f3 short_name, f5 hw_model. Always
// null-terminates lng/sht within their caps.
void parseUser(const uint8_t *p, size_t n, char *lng, size_t lc, char *sht, size_t sc, uint32_t *hw);

}  // namespace hm
