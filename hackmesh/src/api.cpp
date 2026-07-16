#include "api.h"

namespace hm {

// Standard ESPAsyncWebServer body-accumulation pattern: chunks arrive in the
// onBody callback; we stash a String on request->_tempObject and hand the
// assembled body to the user handler in the onRequest callback (which fires
// after the body is complete, or immediately for bodyless methods like GET).
void Api::route(WebRequestMethodComposite method, const char *path, Handler h) {
  server_.on(
      path, method,
      [h](AsyncWebServerRequest *req) {
        auto *buf = static_cast<String *>(req->_tempObject);
        Req rq(req, buf ? *buf : String());
        Res rs(req);
        h(rq, rs);
        if (buf) {
          delete buf;
          req->_tempObject = nullptr;
        }
      },
      nullptr,
      [](AsyncWebServerRequest *req, uint8_t *data, size_t len, size_t index,
         size_t total) {
        if (index == 0) {
          req->_tempObject = new String();
          static_cast<String *>(req->_tempObject)->reserve(total);
        }
        static_cast<String *>(req->_tempObject)
            ->concat(reinterpret_cast<const char *>(data), len);
      });
}

}  // namespace hm
