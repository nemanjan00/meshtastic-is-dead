#pragma once
// Linux shim for hackmesh's Api (an ESPAsyncWebServer facade on the firmware).
// On the Linux board the web dashboard is served by httpd.cpp, and the on-device
// UI drives the attack tools through the control queue (CMD_* -> Tool::applyCmd),
// so the tools' REST routes are never served here — Api::post just drops the
// handler. This provides just enough surface for tools/*.cpp to compile.
#include <Arduino.h>  // String
#include <functional>
#include <cstdint>
#include <cstddef>

namespace hm {

class Res {
 public:
  Res() = default;
  void json(const String & = String(), int = 200) {}
  void text(const String & = String(), int = 200) {}
  void proto(const uint8_t * = nullptr, size_t = 0, int = 200) {}
  void status(int = 200, const String & = String()) {}
};

class Req {
 public:
  Req() = default;
  const String &body() const { return body_; }
  String query(const char *) const { return String(); }

 private:
  String body_;
};

using Handler = std::function<void(Req &, Res &)>;

class Api {
 public:
  Api() = default;
  void get(const char *, Handler) {}
  void post(const char *, Handler) {}
  void put(const char *, Handler) {}
};

}  // namespace hm
