#ifndef APP_WEB_HPP
#define APP_WEB_HPP

// Lightweight web portal core (mDNS HTTP server).
//
// The HTTP server itself lives here; every feature / display mode registers a
// WebModule describing its nav title, its standalone page (shown inside the
// station shell iframe) and its API routes. The station page is only a shell:
// GET /api/modules lists the registered modules and GET /m/<id> serves each
// module's own page, so adding a mode never touches the server core.
//
// Mode scoping: a module with a non-empty `mode` only exists while the active
// display mode id (installed by the application with setActiveModeProvider())
// matches it -- it is not listed, its page is not served and its API routes
// answer 404 in other modes. Modes also own their resource
// panels on the files page through registerResourcePanel(), so the files
// module never needs to know about other modes' resources.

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
  // /api/modules only while the active mode id matches; nullptr / "" means
  // always visible (common features like weather or files).
  const char *mode;
};

// Registration must happen before web::start() (i.e. before net::init()).
bool registerModule(const Module &m);
int moduleCount();
const Module *moduleAt(int index);

// Supplies the current display mode id (e.g. "dog", "standee"); the app sets
// this once before web::start(). Without a provider no mode is active and
// only modules without a `mode` are visible.
void setActiveModeProvider(const char *(*fn)());

// --- Resource panels ---------------------------------------------------------
// A selectable resource group shown on the "模型与文件" page. Each mode
// registers its own panels together with its web module (e.g. standee ->
// "standee", text -> "text", timed text -> "timed_text"), so the files page
// only ever renders panels of compiled/active modes and carries no
// mode-specific code or markup.
constexpr int kMaxResourceItems = 32;

struct ResourceItem {
  char id[64] = {};    // id sent back to /api/resources/select
  char name[64] = {};  // display title (UTF-8)
  char file[80] = {};  // littlefs path for delete ("" = not deletable)
  bool active = false;
};

struct ResourcePanel {
  const char *kind;    // "standee" / "text" / "timed_text" / ...
  const char *title;   // section heading (UTF-8)
  const char *hint;    // muted hint under the list (UTF-8)
  // Fill `items` (up to max) and return the count; `activeId` receives the
  // active resource id (optional).
  int (*list)(ResourceItem *items, int max, char *activeId, size_t activeCap);
  // Select the item with the given id; false when it does not exist.
  bool (*select)(const char *id);
};

bool registerResourcePanel(const ResourcePanel &panel);
const ResourcePanel *findResourcePanel(const char *kind);
int resourcePanelCount();
const ResourcePanel *resourcePanelAt(int index);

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
