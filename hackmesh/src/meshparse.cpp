#include "meshparse.h"

#include <string.h>

namespace hm {

bool parseData(const uint8_t *dec, size_t elen, uint32_t *port,
               const uint8_t **pl, size_t *plLen, bool *wantResp) {
  *port = 0; *pl = nullptr; *plLen = 0; *wantResp = false;
  bool sawPort = false;
  for (size_t i = 0; i < elen;) {
    uint8_t tag = dec[i++], field = tag >> 3, wire = tag & 7;
    if (wire == 0) {
      uint32_t v = 0; int s = 0;
      while (i < elen) { uint8_t b = dec[i++]; v |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (field == 1) { *port = v; sawPort = true; }
      else if (field == 3) *wantResp = v;
    } else if (wire == 2) {
      uint32_t nn = 0; int s = 0;
      while (i < elen) { uint8_t b = dec[i++]; nn |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (i + nn > elen) return false;
      if (field == 2) { *pl = dec + i; *plLen = nn; }
      i += nn;
    } else if (wire == 5) i += 4;
    else if (wire == 1) i += 8;
    else return false;  // bad wire type -> wrong key
  }
  return sawPort;
}

bool parsePosition(const uint8_t *p, size_t n, double *lat, double *lon, int32_t *alt) {
  *lat = 0; *lon = 0; *alt = 0; bool got = false;
  for (size_t i = 0; i < n;) {
    uint8_t tag = p[i++], f = tag >> 3, w = tag & 7;
    if (w == 5) {
      if (i + 4 > n) break;
      int32_t v = (int32_t)((uint32_t)p[i] | ((uint32_t)p[i + 1] << 8) | ((uint32_t)p[i + 2] << 16) | ((uint32_t)p[i + 3] << 24));
      i += 4;
      if (f == 1) { *lat = v / 1e7; got = true; } else if (f == 2) { *lon = v / 1e7; got = true; }
    } else if (w == 0) {
      int32_t v = 0; int s = 0;
      while (i < n) { uint8_t b = p[i++]; v |= (int32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (f == 3) *alt = v;
    } else if (w == 2) {
      uint32_t nn = 0; int s = 0;
      while (i < n) { uint8_t b = p[i++]; nn |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (i + nn > n) break;  // truncated length -> stop, don't over-read
      i += nn;
    } else if (w == 1) i += 8;
    else break;
  }
  return got;
}

void parseUser(const uint8_t *p, size_t n, char *lng, size_t lc, char *sht, size_t sc, uint32_t *hw) {
  lng[0] = 0; sht[0] = 0; *hw = 0;
  for (size_t i = 0; i < n;) {
    uint8_t tag = p[i++], f = tag >> 3, w = tag & 7;
    if (w == 2) {
      uint32_t nn = 0; int s = 0;
      while (i < n) { uint8_t b = p[i++]; nn |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (i + nn > n) return;
      if (f == 2) { size_t m = nn < lc - 1 ? nn : lc - 1; memcpy(lng, p + i, m); lng[m] = 0; }
      else if (f == 3) { size_t m = nn < sc - 1 ? nn : sc - 1; memcpy(sht, p + i, m); sht[m] = 0; }
      i += nn;
    } else if (w == 0) {
      uint32_t v = 0; int s = 0;
      while (i < n) { uint8_t b = p[i++]; v |= (uint32_t)(b & 0x7f) << s; if (!(b & 0x80)) break; s += 7; }
      if (f == 5) *hw = v;
    } else if (w == 5) i += 4;
    else if (w == 1) i += 8;
    else return;
  }
}

}  // namespace hm
