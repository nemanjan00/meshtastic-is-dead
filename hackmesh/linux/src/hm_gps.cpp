// GNSS for the Linux board: the u-blox on the Cap LoRa-1262-GPS header speaks
// NMEA on /dev/ttyS0 @ 115200 8N1, powered by the EXT5V rail (shared with the
// LoRa cap — the radio enables it too; we never cut it here). A reader thread
// parses $GxGGA (fix/sats/lat/lon) + $GxRMC (time valid), matching the firmware's
// minimal NMEA parse. No fix / no module -> valid stays false (safe).
#include "gps.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

namespace hm {
namespace {

const char *DEV = "/dev/ttyS0";
std::atomic<bool> g_enabled{true};
std::atomic<bool> g_run{false};
std::atomic<uint32_t> g_lastRx{0};
std::mutex g_mu;
GpsFix g_fix;
std::thread g_th;

void ext5v(bool on) {  // same rail the LoRa cap uses; group-writable
  std::ofstream f("/sys/class/leds/ext_5v_out/brightness");
  if (f) f << (on ? "1" : "0") << std::endl;
}

void split(const std::string &s, std::vector<std::string> &out) {
  out.clear();
  size_t p = 0, c;
  while ((c = s.find(',', p)) != std::string::npos) { out.push_back(s.substr(p, c - p)); p = c + 1; }
  out.push_back(s.substr(p));
}

// NMEA ddmm.mmmm (lat, degDigits=2) / dddmm.mmmm (lon, degDigits=3) -> decimal deg
float nmeaDeg(const std::string &v, const std::string &hemi, int degDigits) {
  if ((int)v.size() < degDigits + 2) return 0.0f;
  double deg = atof(v.substr(0, degDigits).c_str());
  double min = atof(v.substr(degDigits).c_str());
  double d = deg + min / 60.0;
  if (hemi == "S" || hemi == "W") d = -d;
  return (float)d;
}

void openAndRead() {
  int fd = open(DEV, O_RDONLY | O_NOCTTY | O_NONBLOCK);
  if (fd < 0) return;
  termios t{};
  if (tcgetattr(fd, &t) == 0) {
    cfmakeraw(&t);
    cfsetispeed(&t, B115200);
    cfsetospeed(&t, B115200);
    t.c_cflag |= (CLOCAL | CREAD);
    tcsetattr(fd, TCSANOW, &t);
  }
  std::string buf;
  char tmp[512];
  std::vector<std::string> f;
  while (g_run.load() && g_enabled.load()) {
    ssize_t n = read(fd, tmp, sizeof tmp);
    if (n > 0) { g_lastRx = millis(); buf.append(tmp, n); }
    else { usleep(50000); }
    size_t nl;
    while ((nl = buf.find('\n')) != std::string::npos) {
      std::string line = buf.substr(0, nl);
      buf.erase(0, nl + 1);
      if (line.size() < 7 || line[0] != '$') continue;
      std::string type = line.substr(3, 3);  // after $GN / $GP / $GL / $GA
      if (type == "GGA") {
        split(line, f);
        if (f.size() >= 8) {
          int fixq = atoi(f[6].c_str());
          int sats = atoi(f[7].c_str());
          std::lock_guard<std::mutex> lk(g_mu);
          g_fix.sats = (uint8_t)sats;
          if (fixq > 0 && f[2].size() && f[4].size()) {
            g_fix.lat = nmeaDeg(f[2], f[3], 2);
            g_fix.lon = nmeaDeg(f[4], f[5], 3);
            g_fix.valid = true;
          } else {
            g_fix.valid = false;
          }
        }
      } else if (type == "RMC") {
        split(line, f);
        if (f.size() >= 3) {
          std::lock_guard<std::mutex> lk(g_mu);
          g_fix.timeValid = (f[2] == "A");
        }
      }
    }
  }
  close(fd);
}

void readerLoop() {
  while (g_run.load()) {
    if (!g_enabled.load()) { usleep(300000); continue; }
    ext5v(true);       // power the cap/GNSS rail (shared with LoRa — never cut here)
    openAndRead();
    usleep(500000);    // closed/vanished -> retry
  }
}

}  // namespace

void gpsBegin() {
  if (g_run.exchange(true)) return;
  g_th = std::thread(readerLoop);
  g_th.detach();  // process-lifetime worker; detach so exit doesn't std::terminate
}
void gpsLoop() {}  // the reader runs in its own thread
GpsFix gpsFix() {
  std::lock_guard<std::mutex> lk(g_mu);
  return g_fix;
}
uint32_t gpsLastRxMs() { return g_lastRx.load(); }
void gpsSetEnabled(bool on) {
  g_enabled = on;  // NB: do NOT cut EXT5V on off — the LoRa radio shares that rail
  if (!on) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_fix.valid = false;
  }
}
bool gpsEnabled() { return g_enabled.load(); }

}  // namespace hm
