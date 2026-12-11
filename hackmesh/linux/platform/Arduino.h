// Linux shim for <Arduino.h> — just enough of the Arduino core for hackmesh's
// portable firmware code to compile on the Linux board. No Arduino runtime.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <chrono>
#include <cmath>
#include <cctype>
#include <thread>

// ---- time ----
inline uint32_t millis() {
  using namespace std::chrono;
  static const auto t0 = steady_clock::now();
  return (uint32_t)duration_cast<milliseconds>(steady_clock::now() - t0).count();
}
inline uint32_t micros() {
  using namespace std::chrono;
  static const auto t0 = steady_clock::now();
  return (uint32_t)duration_cast<microseconds>(steady_clock::now() - t0).count();
}
inline void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline void delayMicroseconds(uint32_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
inline void yield() {}

// ---- gpio/pin no-ops (the Linux board has no Arduino pins) ----
#ifndef INPUT
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define HIGH 1
#define LOW 0
#endif
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline int digitalRead(int) { return 0; }
inline int analogRead(int) { return 0; }
inline long random(long max) { return max ? (::rand() % max) : 0; }
inline long random(long lo, long hi) { return hi > lo ? lo + (::rand() % (hi - lo)) : lo; }
inline void randomSeed(unsigned) {}

// ---- a minimal Arduino String (std::string-backed) ----
class String {
public:
  std::string s;
  String() {}
  String(const char* p) : s(p ? p : "") {}
  String(const std::string& o) : s(o) {}
  String(char c) : s(1, c) {}
  String(int v) : s(std::to_string(v)) {}
  String(unsigned v) : s(std::to_string(v)) {}
  String(long v) : s(std::to_string(v)) {}
  String(unsigned long v) : s(std::to_string(v)) {}
  String(float v) { char b[32]; snprintf(b, sizeof(b), "%g", v); s = b; }
  String(double v) { char b[32]; snprintf(b, sizeof(b), "%g", v); s = b; }
  const char* c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
  bool isEmpty() const { return s.empty(); }
  char charAt(size_t i) const { return i < s.size() ? s[i] : 0; }
  char operator[](size_t i) const { return i < s.size() ? s[i] : 0; }
  int indexOf(char c) const { auto p = s.find(c); return p == std::string::npos ? -1 : (int)p; }
  int indexOf(const char* c) const { auto p = s.find(c); return p == std::string::npos ? -1 : (int)p; }
  int indexOf(char c, int from) const { auto p = s.find(c, from<0?0:from); return p == std::string::npos ? -1 : (int)p; }
  int indexOf(const char* c, int from) const { auto p = s.find(c, from<0?0:from); return p == std::string::npos ? -1 : (int)p; }
  int lastIndexOf(char c) const { auto p = s.rfind(c); return p == std::string::npos ? -1 : (int)p; }
  String substring(size_t a) const { return String(s.substr(a < s.size() ? a : s.size())); }
  String substring(size_t a, size_t b) const {
    if (a > s.size()) a = s.size();
    if (b > s.size()) b = s.size();
    return String(b > a ? s.substr(a, b - a) : std::string());
  }
  void toLowerCase() { for (auto& c : s) c = (char)tolower((unsigned char)c); }
  void toUpperCase() { for (auto& c : s) c = (char)toupper((unsigned char)c); }
  void trim() {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    s = (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
  }
  int toInt() const { return atoi(s.c_str()); }
  float toFloat() const { return (float)atof(s.c_str()); }
  bool startsWith(const String& o) const { return s.rfind(o.s, 0) == 0; }
  bool endsWith(const String& o) const {
    return o.s.size() <= s.size() && s.compare(s.size() - o.s.size(), o.s.size(), o.s) == 0;
  }
  String& operator+=(const String& o) { s += o.s; return *this; }
  String& operator+=(const char* o) { s += o; return *this; }
  String& operator+=(char c) { s += c; return *this; }
  bool operator==(const String& o) const { return s == o.s; }
  bool operator==(const char* o) const { return s == o; }
  bool operator!=(const String& o) const { return s != o.s; }
  operator const char*() const { return s.c_str(); }
};
inline String operator+(const String& a, const String& b) { return String(a.s + b.s); }
inline String operator+(const String& a, const char* b) { return String(a.s + b); }
inline String operator+(const char* a, const String& b) { return String(std::string(a) + b.s); }

using std::min;
using std::max;
#ifndef constrain
#define constrain(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#endif

// ---- ESP heap-caps + interrupt-gate shims (no-ops / plain malloc on Linux) ----
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_8BIT 0
#define MALLOC_CAP_INTERNAL 0
#define MALLOC_CAP_DMA 0
inline void* heap_caps_malloc(size_t n, int) { return malloc(n); }
inline void* heap_caps_calloc(size_t c, size_t s, int) { return calloc(c, s); }
inline void* heap_caps_realloc(void* p, size_t n, int) { return realloc(p, n); }
inline void heap_caps_free(void* p) { free(p); }
inline size_t heap_caps_get_free_size(int) { return 4 * 1024 * 1024; }
inline size_t heap_caps_get_largest_free_block(int) { return 4 * 1024 * 1024; }
inline void noInterrupts() {}
inline void interrupts() {}
inline uint32_t ESP_getFreeHeap() { return 4 * 1024 * 1024; }

// ---- ESP / interrupt / random shims ----
#ifndef CHANGE
#define CHANGE 3
#define RISING 1
#define FALLING 2
#endif
inline int digitalPinToInterrupt(int p) { return p; }
inline void attachInterrupt(int, void (*)(), int) {}
inline void detachInterrupt(int) {}
inline uint32_t esp_random() { return ((uint32_t)rand() << 16) ^ (uint32_t)rand(); }
inline void esp_fill_random(void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  for (size_t i = 0; i < len; i++) p[i] = (uint8_t)esp_random();
}
struct EspClass {
  uint32_t getFreeHeap() { return 4 * 1024 * 1024; }
  uint32_t getMinFreeHeap() { return 4 * 1024 * 1024; }
  uint32_t getHeapSize() { return 8 * 1024 * 1024; }
  uint32_t getMaxAllocHeap() { return 4 * 1024 * 1024; }
  uint32_t getPsramSize() { return 8 * 1024 * 1024; }
  uint32_t getFreePsram() { return 4 * 1024 * 1024; }
  uint64_t getEfuseMac() { return 0; }
  void restart() {}
};
extern EspClass ESP;

using std::powf; using std::sqrtf; using std::fabsf; using std::roundf; using std::floorf; using std::ceilf;

// ---- Serial -> stdout ----
#include <cstdarg>
struct HardwareSerial {
  void begin(unsigned long) {}
  void begin(unsigned long, int, int, int) {}
  size_t print(const char* s) { return fputs(s, stdout) < 0 ? 0 : strlen(s); }
  size_t print(const String& s) { return print(s.c_str()); }
  size_t print(int v) { return printf("%d", v); }
  size_t println(const char* s) { fputs(s, stdout); fputc('\n', stdout); return strlen(s) + 1; }
  size_t println(const String& s) { return println(s.c_str()); }
  size_t println() { fputc('\n', stdout); return 1; }
  size_t printf(const char* f, ...) { va_list a; va_start(a, f); int r = vfprintf(stdout, f, a); va_end(a); return r < 0 ? 0 : (size_t)r; }
  size_t write(uint8_t c) { return fputc(c, stdout) == EOF ? 0 : 1; }
  size_t write(const uint8_t* b, size_t n) { return fwrite(b, 1, n, stdout); }
  int available() { return 0; }
  int read() { return -1; }
  void flush() { fflush(stdout); }
  operator bool() const { return true; }
};
extern HardwareSerial Serial;
