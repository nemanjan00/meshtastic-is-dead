#pragma once
#include <Arduino.h>
// The Linux board has no managed WiFi here (NetworkManager owns wlan0); stub so
// the firmware's WiFi page compiles. Real status can be wired to nmcli later.
class IPAddress {
public:
  uint8_t b[4] = {0, 0, 0, 0};
  IPAddress() {}
  IPAddress(uint8_t a, uint8_t c, uint8_t d, uint8_t e) { b[0]=a;b[1]=c;b[2]=d;b[3]=e; }
  String toString() const { char s[20]; snprintf(s,sizeof(s),"%u.%u.%u.%u",b[0],b[1],b[2],b[3]); return String(s); }
  operator uint32_t() const { return 0; }
};
enum { WIFI_MODE_NULL=0, WIFI_MODE_STA=1, WIFI_MODE_AP=2, WIFI_AP=2, WIFI_STA=1, WIFI_AP_STA=3 };
#define WIFI_SCAN_RUNNING -1
#define WIFI_SCAN_FAILED -2
enum { WL_CONNECTED=3, WL_DISCONNECTED=6, WL_NO_SSID_AVAIL=1, WL_IDLE_STATUS=0 };
class WiFiClass {
public:
  bool mode(int) { return true; }
  bool softAP(const char*, const char*) { return true; }
  bool begin(const char*, const char*) { return true; }
  int status() { return WL_DISCONNECTED; }
  IPAddress softAPIP() { return IPAddress(); }
  IPAddress localIP() { return IPAddress(); }
  IPAddress gatewayIP() { return IPAddress(); }
  IPAddress dnsIP() { return IPAddress(); }
  int scanNetworks(bool=false, bool=false) { return 0; }
  void scanDelete() {}
  int scanComplete() { return 0; }
  String SSID(int=0) { return String(); }
  int RSSI(int=0) { return 0; }
  void disconnect(bool=false) {}
  String macAddress() { return String("00:00:00:00:00:00"); }
};
extern WiFiClass WiFi;
