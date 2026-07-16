#include "channels.h"

#include <Preferences.h>
#include <stdlib.h>
#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>

namespace hm {

static hackmesh_Keys g_keys = hackmesh_Keys_init_zero;
static hackmesh_Channels g_channels = hackmesh_Channels_init_zero;
static Preferences prefs;

static void seedDefaults() {
  g_keys = hackmesh_Keys_init_zero;
  g_keys.keys_count = 1;
  g_keys.keys[0].id = 1;
  strlcpy(g_keys.keys[0].name, "default", sizeof(g_keys.keys[0].name));
  g_keys.keys[0].psk.size = 1;
  g_keys.keys[0].psk.bytes[0] = 0x01;  // "AQ==" default channel key

  g_channels = hackmesh_Channels_init_zero;
  g_channels.channels_count = 1;
  strlcpy(g_channels.channels[0].name, "LongFast", sizeof(g_channels.channels[0].name));
  g_channels.channels[0].hash = 0x08;
  g_channels.channels[0].key_id = 1;
}

template <typename T>
static bool loadBlob(const char *k, const pb_msgdesc_t *fields, T *out) {
  size_t n = prefs.getBytesLength(k);
  if (!n) return false;
  uint8_t *buf = (uint8_t *)malloc(n);
  prefs.getBytes(k, buf, n);
  pb_istream_t is = pb_istream_from_buffer(buf, n);
  bool ok = pb_decode(&is, fields, out);
  free(buf);
  return ok;
}

template <typename T>
static void saveBlob(const char *k, const pb_msgdesc_t *fields, const T *in) {
  uint8_t buf[1024];
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (pb_encode(&os, fields, in)) prefs.putBytes(k, buf, os.bytes_written);
}

void storeBegin() {
  prefs.begin("hm", false);  // NVS; survives app reflash
  bool haveKeys = loadBlob("keys", hackmesh_Keys_fields, &g_keys);
  bool haveChans = loadBlob("chan", hackmesh_Channels_fields, &g_channels);
  if (!haveKeys || !haveChans) seedDefaults();
}

void keysGet(hackmesh_Keys *out) { *out = g_keys; }
void keysSet(const hackmesh_Keys &in) {
  g_keys = in;
  saveBlob("keys", hackmesh_Keys_fields, &g_keys);
}
void channelsGet(hackmesh_Channels *out) { *out = g_channels; }
void channelsSet(const hackmesh_Channels &in) {
  g_channels = in;
  saveBlob("chan", hackmesh_Channels_fields, &g_channels);
}

}  // namespace hm
