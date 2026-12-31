#ifndef APP_WEB_HPP
#define APP_WEB_HPP

// Lightweight web portal core (mDNS HTTP server).
//
// The HTTP server itself lives here; every feature / display mode registers a
// WebModule describing its nav title, its standalone page (shown inside the
// station shell iframe) and its API routes. The station page is only a shell:
// GET /api/modules lists the registered modules and GET /m/<id> serves each
// module's own page, so adding a mode never touches the server core.

#include <cstddef>
#include <cstdint>
#include <cstdarg>
#include <cstdio>

#include "esp_http_server.h"
#include "json_lite.hpp"

namespace web {

using Handler = esp_err_t (*)(httpd_req_t *);

struct Route {
  const char *uri;
  httpd_method_t method;
  Handler handler;
};

struct Module {
  const char *id;       // url-safe id, e.g. "weather"
  const char *title;    // nav label (UTF-8)
  const char *html;     // complete page for /m/<id>, nullptr for API-only modules
  const Route *routes;  // API routes registered on start()
  int routeCount;
  // Display mode that owns this module (e.g. "dog"). The module is listed by
  // /api/modules only while app::activeModeId() matches; nullptr / "" means
  // always visible (common features like weather or files).
  const char *mode;
};

// Registration must happen before web::start() (i.e. before net::init()).
bool registerModule(const Module &m);
int moduleCount();
const Module *moduleAt(int index);

// Start / stop the HTTP server on port 80. Idempotent.
bool start();
void stop();
httpd_handle_t server();

// --- Shared HTTP helpers ----------------------------------------------------
struct JsonBuf {
  char *buf;
  size_t cap;
  size_t len = 0;
  bool ok = true;

  JsonBuf(char *b, size_t c) : buf(b), cap(c) {
    if (buf && cap) buf[0] = 0;
  }
  void add(const char *fmt, ...) {
    if (!ok) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf + len, cap - len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - len) {
      ok = false;
      return;
    }
    len += (size_t)n;
  }
  void addEscaped(const char *s);
};

esp_err_t sendJson(httpd_req_t *req, const char *status, const char *body);
esp_err_t sendErrorJson(httpd_req_t *req, const char *status, const char *msg);
int readBody(httpd_req_t *req, char *buf, size_t cap);
bool parseBody(httpd_req_t *req, char *body, size_t cap,
               json_lite::Document **docOut);

}  // namespace web

#endif  // APP_WEB_HPP
