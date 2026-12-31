// Timed-text web module: configure periodic user messages (stored in NVS).
// Registers the "定时文字" page and /api/timed-text.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "app.hpp"
#include "json_lite.hpp"
#include "sdkconfig.h"
#include "timed_text.hpp"
#include "web.hpp"

extern "C" {
extern const char timed_text_html_start[] asm("_binary_timed_text_html_start");
extern const char timed_text_html_end[] asm("_binary_timed_text_html_end");
}

namespace {

esp_err_t handleGet(httpd_req_t *req) {
  app::TimedTextConfig c;
  app::timedText().get(c);
  char banner[app::TIMED_TEXT_MAX_BYTES] = {};
  float elapsed = 0.0f, duration = 0.0f;
  const bool shown =
      app::timedText().activeBanner(banner, sizeof(banner), elapsed, duration);
  char out[4096];
  web::JsonBuf j(out, sizeof(out));
  j.add("{\"ok\":true,\"enabled\":%s,\"intervalMin\":%u,\"durationSec\":%u,"
        "\"active\":%s,\"activeText\":\"",
        c.enabled ? "true" : "false", (unsigned)c.intervalMin,
        (unsigned)c.durationSec, shown ? "true" : "false");
  j.addEscaped(banner);
  j.add("\",\"messages\":[");
  for (int i = 0; i < c.count; i++) {
    if (i) j.add(",");
    j.add("\"");
    j.addEscaped(c.messages[i]);
    j.add("\"");
  }
  j.add("]}");
  if (!j.ok) return web::sendErrorJson(req, HTTPD_500, "response too large");
  return web::sendJson(req, HTTPD_200, out);
}

esp_err_t handlePost(httpd_req_t *req) {
  char body[4096];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "invalid JSON body");
  }
  const json_lite::Node *act = doc->get(doc->root, "action");
  const char *action = doc->string(act, nullptr);
  if (action && !std::strcmp(action, "show")) {
    delete doc;
    app::timedText().triggerNext();
    return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"shown\":true}");
  }
  app::TimedTextConfig c;
  app::timedText().get(c);
  const json_lite::Node *en = doc->get(doc->root, "enabled");
  if (en && en->type == json_lite::Node::BOOL) c.enabled = en->boolean;
  const double iv = doc->numberOf(doc->get(doc->root, "intervalMin"), NAN);
  if (iv == iv) c.intervalMin = (uint16_t)(iv < 1 ? 1 : (iv > 1440 ? 1440 : iv));
  const double du = doc->numberOf(doc->get(doc->root, "durationSec"), NAN);
  if (du == du) c.durationSec = (uint16_t)(du < 1 ? 1 : (du > 120 ? 120 : du));
  const json_lite::Node *msgs = doc->get(doc->root, "messages");
  if (msgs && msgs->type == json_lite::Node::ARRAY) {
    app::TimedTextConfig fresh;
    fresh.enabled = c.enabled;
    fresh.intervalMin = c.intervalMin;
    fresh.durationSec = c.durationSec;
    const int n = doc->size(msgs);
    fresh.count = n > app::TIMED_TEXT_MAX_MESSAGES ? app::TIMED_TEXT_MAX_MESSAGES : n;
    for (int i = 0; i < fresh.count; i++) {
      const char *m = doc->string(doc->at(msgs, i), "");
      std::snprintf(fresh.messages[i], sizeof(fresh.messages[i]), "%s", m ? m : "");
    }
    c = fresh;
  }
  delete doc;
  if (!app::timedText().set(c)) return web::sendErrorJson(req, HTTPD_500, "保存失败");
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

const web::Route kRoutes[] = {
    {"/api/timed-text", HTTP_GET, handleGet},
    {"/api/timed-text", HTTP_POST, handlePost},
};

}  // namespace

void registerTimedTextWebModule() {
  web::Module m = {};
  m.id = "timed-text";
  m.title = "定时文字";
  m.html = timed_text_html_start;
  m.routes = kRoutes;
  m.routeCount = (int)(sizeof(kRoutes) / sizeof(kRoutes[0]));
  web::registerModule(m);
}
