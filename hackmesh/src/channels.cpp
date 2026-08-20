#include "channels.h"

#include <Preferences.h>
#include <esp_random.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"

#include <pb_decode.h>
#include <pb_encode.h>

namespace hm {

static hackmesh_Keys g_keys = hackmesh_Keys_init_zero;
static hackmesh_Channels g_channels = hackmesh_Channels_init_zero;
static hackmesh_WifiConfig g_wifi = hackmesh_WifiConfig_init_zero;
static hackmesh_Identity g_identity = hackmesh_Identity_init_zero;
static Preferences prefs;

static void seedWifi() {
  g_wifi = hackmesh_WifiConfig_init_zero;
  g_wifi.mode = hackmesh_WifiMode_WIFI_MODE_AP;  // SoftAP-only until told otherwise
  strlcpy(g_wifi.ap_ssid, "hackmesh", sizeof(g_wifi.ap_ssid));
  strlcpy(g_wifi.ap_pass, "hackmesh", sizeof(g_wifi.ap_pass));
}

static void seedKeys() {
  g_keys = hackmesh_Keys_init_zero;
  g_keys.keys_count = 1;
  g_keys.keys[0].id = 1;
  strlcpy(g_keys.keys[0].name, "default", sizeof(g_keys.keys[0].name));
  g_keys.keys[0].psk.size = 1;
  g_keys.keys[0].psk.bytes[0] = 0x01;  // "AQ==" default channel key
}

static void seedChannels() {
  g_channels = hackmesh_Channels_init_zero;
  g_channels.channels_count = 1;
  strlcpy(g_channels.channels[0].name, "LongFast", sizeof(g_channels.channels[0].name));
  g_channels.channels[0].hash = 0x08;
  g_channels.channels[0].key_id = 1;
}

// First-boot identity: a random non-zero node id (high bit set so it's never 0
// or mistaken for a small reserved num) plus derived default names. The user can
// rename it / repick the id later.
static void seedIdentity() {
  g_identity = hackmesh_Identity_init_zero;
  g_identity.id = esp_random() | 0x80000000u;
  snprintf(g_identity.long_name, sizeof(g_identity.long_name), "hackmesh-%04x",
           (unsigned)(g_identity.id & 0xffff));
  snprintf(g_identity.short_name, sizeof(g_identity.short_name), "HM%02x",
           (unsigned)(g_identity.id & 0xff));
}

template <typename T>
static bool loadBlob(const char *k, const pb_msgdesc_t *fields, T *out) {
  size_t n = prefs.getBytesLength(k);
  if (!n) return false;
  uint8_t *buf = (uint8_t *)malloc(n);
  if (!buf) return false;  // heap exhaustion -> keep defaults, don't null-deref in getBytes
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
  // Seed + persist EACH blob independently. (The old both-or-nothing seed
  // clobbered saved channels: keys aren't written until the user edits them, so
  // the missing "keys" blob re-seeded and wiped the just-loaded channels.)
  if (!loadBlob("keys", hackmesh_Keys_fields, &g_keys)) { seedKeys(); saveBlob("keys", hackmesh_Keys_fields, &g_keys); }
  if (!loadBlob("chan", hackmesh_Channels_fields, &g_channels)) { seedChannels(); saveBlob("chan", hackmesh_Channels_fields, &g_channels); }
  if (!loadBlob("wifi", hackmesh_WifiConfig_fields, &g_wifi)) seedWifi();
  // Identity: seed + persist on first boot so the node id is stable across reboots.
  if (!loadBlob("ident", hackmesh_Identity_fields, &g_identity) || !g_identity.id) {
    seedIdentity();
    saveBlob("ident", hackmesh_Identity_fields, &g_identity);
  }
  hackmesh_Config c;  // region + modem; absent on first boot -> keep defaults
  if (loadBlob("cfg", hackmesh_Config_fields, &c)) configApply(c);
}

void configSaveNVS() {
  hackmesh_Config c;
  configFill(&c);
  saveBlob("cfg", hackmesh_Config_fields, &c);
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

void identityGet(hackmesh_Identity *out) { *out = g_identity; }
void identitySet(const hackmesh_Identity &in) {
  hackmesh_Identity id = in;
  if (!id.id) id.id = g_identity.id;  // 0 => keep the current node id (rename-only edit)
  g_identity = id;
  saveBlob("ident", hackmesh_Identity_fields, &g_identity);
}

void wifiGet(hackmesh_WifiConfig *out) { *out = g_wifi; }
// Passwords never leave the device — every read path that reaches a client goes
// through here, so the "don't expose secrets" rule lives in one place.
void wifiGetPublic(hackmesh_WifiConfig *out) {
  *out = g_wifi;
  out->ap_pass[0] = 0;
  out->sta_pass[0] = 0;
}
void wifiSet(const hackmesh_WifiConfig &in) {
  // An empty field means "keep the stored value" — so a partial update (e.g.
  // hmctl setting only STA) or a password-hiding front-end can't blank creds.
  hackmesh_WifiConfig w = in;
  if (!w.ap_ssid[0]) strlcpy(w.ap_ssid, g_wifi.ap_ssid, sizeof(w.ap_ssid));
  if (!w.ap_pass[0]) strlcpy(w.ap_pass, g_wifi.ap_pass, sizeof(w.ap_pass));
  if (!w.sta_ssid[0]) strlcpy(w.sta_ssid, g_wifi.sta_ssid, sizeof(w.sta_ssid));
  if (!w.sta_pass[0]) strlcpy(w.sta_pass, g_wifi.sta_pass, sizeof(w.sta_pass));
  g_wifi = w;
  saveBlob("wifi", hackmesh_WifiConfig_fields, &g_wifi);
}

}  // namespace hm
