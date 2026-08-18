#pragma once
//
// Thin Express-flavoured facade over ESPAsyncWebServer. Just enough sugar for a
// backend brain: get/post/put with (req, res) handlers and JSON helpers. The
// body is accumulated for you, so POST/PUT handlers can read req.body()
// directly. Intentionally minimal — no middleware chains on an MCU.

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

#include <functional>

namespace hm {

class Res {
 public:
  explicit Res(AsyncWebServerRequest *req) : req_(req) {}
  void json(const String &body, int code = 200) {
    auto *r = req_->beginResponse(code, "application/json", body);
    req_->send(r);
  }
  void text(const String &body, int code = 200) {
    req_->send(code, "text/plain", body);
  }
  void proto(const uint8_t *body, size_t len, int code = 200) {
    // MUST copy: beginResponse(code,type,ptr,len) makes an AsyncProgmemResponse
    // that keeps only the pointer and reads it asynchronously — a caller's stack
    // buffer would be gone by send time (use-after-scope -> garbage). A response
    // stream owns its bytes.
    auto *r = req_->beginResponseStream("application/x-protobuf", len + 16);
    r->setCode(code);
    if (len) r->write(body, len);
    req_->send(r);
  }
  void status(int code, const String &msg = String()) {
    req_->send(code, "text/plain", msg);
  }
  AsyncWebServerRequest *raw() { return req_; }

 private:
  AsyncWebServerRequest *req_;
};

class Req {
 public:
  Req(AsyncWebServerRequest *req, const String &body) : req_(req), body_(body) {}
  const String &body() const { return body_; }
  String query(const char *name) const {
    auto *p = req_->getParam(name);
    return p ? p->value() : String();
  }
  AsyncWebServerRequest *raw() { return req_; }

 private:
  AsyncWebServerRequest *req_;
  String body_;
};

using Handler = std::function<void(Req &, Res &)>;

class Api {
 public:
  explicit Api(AsyncWebServer &server) : server_(server) {}
  void get(const char *path, Handler h) { route(HTTP_GET, path, std::move(h)); }
  void post(const char *path, Handler h) { route(HTTP_POST, path, std::move(h)); }
  void put(const char *path, Handler h) { route(HTTP_PUT, path, std::move(h)); }

 private:
  void route(WebRequestMethodComposite method, const char *path, Handler h);
  AsyncWebServer &server_;
};

}  // namespace hm
