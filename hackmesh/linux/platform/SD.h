#pragma once
#include <Arduino.h>
#include <cstdio>
#include <string>
#define FILE_READ "rb"
#define FILE_WRITE "wb"
#define FILE_APPEND "ab"
class File {
  FILE* fp_ = nullptr;
  std::string name_;
public:
  File() {}
  File(FILE* fp, const std::string& n) : fp_(fp), name_(n) {}
  operator bool() const { return fp_ != nullptr; }
  int read() { return fp_ ? fgetc(fp_) : -1; }
  size_t read(uint8_t* b, size_t n) { return fp_ ? fread(b, 1, n, fp_) : 0; }
  size_t readBytes(char* b, size_t n) { return fp_ ? fread(b, 1, n, fp_) : 0; }
  size_t write(uint8_t c) { return (fp_ && fputc(c, fp_) != EOF) ? 1 : 0; }
  size_t write(const uint8_t* b, size_t n) { return fp_ ? fwrite(b, 1, n, fp_) : 0; }
  size_t size() { if (!fp_) return 0; long p = ftell(fp_); fseek(fp_, 0, SEEK_END); long s = ftell(fp_); fseek(fp_, p, SEEK_SET); return (size_t)s; }
  int available() { if (!fp_) return 0; long p = ftell(fp_); fseek(fp_, 0, SEEK_END); long e = ftell(fp_); fseek(fp_, p, SEEK_SET); return (int)(e - p); }
  const char* name() { return name_.c_str(); }
  void close() { if (fp_) { fclose(fp_); fp_ = nullptr; } }
  void flush() { if (fp_) fflush(fp_); }
  bool seek(uint32_t p) { return fp_ && fseek(fp_, p, SEEK_SET) == 0; }
  uint32_t position() { return fp_ ? (uint32_t)ftell(fp_) : 0; }
};
class SDClass {
  std::string root() { std::string h = getenv("HOME") ? getenv("HOME") : "/tmp"; return h + "/.hackmesh/sd"; }
  std::string full(const char* p) { return root() + (p && p[0] == '/' ? "" : "/") + (p ? p : ""); }
public:
  bool begin() { system(("mkdir -p " + root()).c_str()); return true; }
  bool begin(uint8_t) { return begin(); }
  bool begin(uint8_t, int) { return begin(); }
  File open(const char* p, const char* mode = "rb") { system(("mkdir -p " + root()).c_str()); FILE* fp = fopen(full(p).c_str(), mode); return File(fp, p ? p : ""); }
  bool exists(const char* p) { FILE* fp = fopen(full(p).c_str(), "rb"); if (fp) { fclose(fp); return true; } return false; }
  bool remove(const char* p) { return ::remove(full(p).c_str()) == 0; }
  bool mkdir(const char*) { return true; }
};
extern SDClass SD;
