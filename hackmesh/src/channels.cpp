#include "channels.h"

#include <Preferences.h>
#include <SD.h>
#include <esp_random.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "hm_log.h"
#include "hwlock.h"
#include "sdcap.h"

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
  if (!pb_encode(&os, fields, in)) return;
  // proto3 omits every zero-valued scalar, so a message with no non-zero fields
  // encodes to ZERO bytes; putBytes(k, buf, 0) is a no-op in NVS and leaves the
  // PRIOR blob intact. Treat an empty encode as "clear the override": remove the
  // key so loadBlob() returns false and the caller keeps its code defaults. NOTE:
  // Config sidesteps this entirely — it uses explicit field presence (see
  // proto/hackmesh.options) so it always encodes non-empty and round-trips
  // verbatim; this branch is a generic guard for the other blobs.
  if (os.bytes_written == 0) prefs.remove(k);
  else prefs.putBytes(k, buf, os.bytes_written);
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
  hackmesh_Config c = hackmesh_Config_init_zero;  // absent on first boot -> keep defaults
  bool cok = loadBlob("cfg", hackmesh_Config_fields, &c);
  logf("cfg boot-load: ok=%d len=%u modem=%u region=%u radio=%u hop=%u",
       cok, (unsigned)prefs.getBytesLength("cfg"), c.modem, c.region, c.radio, c.hop);
  if (cok) configApply(c);
}

void configSaveNVS() {
  hackmesh_Config c = hackmesh_Config_init_zero;
  configFill(&c);
  saveBlob("cfg", hackmesh_Config_fields, &c);
  // DIAG: read straight back so we can see what actually landed in NVS.
  hackmesh_Config v = hackmesh_Config_init_zero;
  bool ok = loadBlob("cfg", hackmesh_Config_fields, &v);
  logf("cfg save: modem=%u region=%u radio=%u -> nvs len=%u readback ok=%d modem=%u region=%u",
       c.modem, c.region, c.radio, (unsigned)prefs.getBytesLength("cfg"), ok, v.modem, v.region);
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

// --- NVS backup/restore to microSD -------------------------------------------
// Serialize the meaningful settings (identity, keys, channels, wifi, config) as
// a framed file of nanopb blobs, rather than a raw NVS-partition image — so a
// backup survives a Launcher reflash/repartition and can be copied between
// devices. Framing: [u32 magic]{[u8 tag][u16 len][len bytes]}*. NOTE: WiFi
// passwords are written in the clear (a restore needs them); it's the user's SD.
#define NVS_BAK_FILE "/hackmesh-nvs.bin"
static const uint32_t NVS_BAK_MAGIC = 0x314E4D48;  // "HMN1" (LE)

static bool bakSection(File &f, uint8_t tag, const pb_msgdesc_t *fields, const void *msg) {
  uint8_t buf[1200];
  pb_ostream_t os = pb_ostream_from_buffer(buf, sizeof(buf));
  if (!pb_encode(&os, fields, msg)) return false;
  uint16_t len = (uint16_t)os.bytes_written;
  return f.write(&tag, 1) == 1 && f.write((uint8_t *)&len, 2) == 2 && f.write(buf, len) == len;
}

bool storeBackupSd() {
  if (!sdcapPresent()) { logf("nvs backup: no SD"); return false; }
  hackmesh_Config cfg;
  configFill(&cfg);
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(NVS_BAK_FILE, FILE_WRITE);  // truncates/rewrites
  bool ok = false;
  if (f) {
    uint32_t magic = NVS_BAK_MAGIC;
    ok = f.write((uint8_t *)&magic, 4) == 4;
    ok = ok && bakSection(f, 1, hackmesh_Identity_fields, &g_identity);
    ok = ok && bakSection(f, 2, hackmesh_Keys_fields, &g_keys);
    ok = ok && bakSection(f, 3, hackmesh_Channels_fields, &g_channels);
    ok = ok && bakSection(f, 4, hackmesh_WifiConfig_fields, &g_wifi);
    ok = ok && bakSection(f, 5, hackmesh_Config_fields, &cfg);
    f.close();
  }
  xSemaphoreGive(spiLock());
  logf(ok ? "nvs backup: wrote %s" : "nvs backup: FAILED", NVS_BAK_FILE);
  return ok;
}

bool storeRestoreSd() {
  if (!sdcapPresent()) { logf("nvs restore: no SD"); return false; }
  uint8_t *buf = nullptr;
  size_t n = 0;
  xSemaphoreTake(spiLock(), portMAX_DELAY);
  File f = SD.open(NVS_BAK_FILE, FILE_READ);
  if (f) {
    n = f.size();
    if (n > 4 && n <= 8192) {
      buf = (uint8_t *)malloc(n);
      if (buf && (size_t)f.read(buf, n) != n) { free(buf); buf = nullptr; }
    }
    f.close();
  }
  xSemaphoreGive(spiLock());  // release SPI before applying (setters touch NVS, not SD)
  if (!buf) { logf("nvs restore: read failed"); return false; }

  bool ok = false;
  uint32_t magic;
  memcpy(&magic, buf, 4);
  if (magic == NVS_BAK_MAGIC) {
    size_t i = 4;
    while (i + 3 <= n) {
      uint8_t tag = buf[i];
      uint16_t len;
      memcpy(&len, buf + i + 1, 2);
      i += 3;
      if (i + len > n) break;
      pb_istream_t is = pb_istream_from_buffer(buf + i, len);
      switch (tag) {
        case 1: { hackmesh_Identity m = hackmesh_Identity_init_zero; if (pb_decode(&is, hackmesh_Identity_fields, &m)) identitySet(m); } break;
        case 2: { hackmesh_Keys m = hackmesh_Keys_init_zero; if (pb_decode(&is, hackmesh_Keys_fields, &m)) keysSet(m); } break;
        case 3: { hackmesh_Channels m = hackmesh_Channels_init_zero; if (pb_decode(&is, hackmesh_Channels_fields, &m)) channelsSet(m); } break;
        case 4: { hackmesh_WifiConfig m = hackmesh_WifiConfig_init_zero; if (pb_decode(&is, hackmesh_WifiConfig_fields, &m)) wifiSet(m); } break;
        case 5: { hackmesh_Config m = hackmesh_Config_init_zero; if (pb_decode(&is, hackmesh_Config_fields, &m)) { configApply(m); configSaveNVS(); } } break;
      }
      i += len;
      ok = true;
    }
  }
  free(buf);
  logf(ok ? "nvs restore: applied %s (reboot to fully apply radio/wifi)" : "nvs restore: bad file", NVS_BAK_FILE);
  return ok;
}

}  // namespace hm
