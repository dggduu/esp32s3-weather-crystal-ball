// Timed-text web module: configure daily time-point reminders (stored in NVS).
// Registers the "定时文字" page and /api/timed-text.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "app.hpp"
#include "json_lite.hpp"
#include "sdkconfig.h"
#include "storage.hpp"
#include "timed_text.hpp"
#include "web.hpp"

extern "C" {
extern const char timed_text_html_start[] asm("_binary_timed_text_html_start");
extern const char timed_text_html_end[] asm("_binary_timed_text_html_end");
}

namespace {

bool parseClock(const char *s, int &hour, int &minute) {
  if (!s) return false;
  int h = -1, m = -1;
  if (std::sscanf(s, "%d:%d", &h, &m) != 2) return false;
  if (h < 0 || h > 23 || m < 0 || m > 59) return false;
  hour = h;
  minute = m;
  return true;
}

esp_err_t handleGet(httpd_req_t *req) {
  app::TimedTextConfig c;
  app::timedText().get(c);
  char banner[app::TIMED_TEXT_MAX_BYTES] = {};
  float elapsed = 0.0f, duration = 0.0f;
  const bool shown =
      app::timedText().activeBanner(banner, sizeof(banner), elapsed, duration);
  char out[6144];
  web::JsonBuf j(out, sizeof(out));
  j.add("{\"ok\":true,\"enabled\":%s,\"durationSec\":%u,"
        "\"active\":%s,\"activeText\":\"",
        c.enabled ? "true" : "false", (unsigned)c.durationSec,
        shown ? "true" : "false");
  j.addEscaped(banner);
  j.add("\",\"entries\":[");
  for (int i = 0; i < c.count; i++) {
    const app::TimedTextEntry &e = c.entries[i];
    if (i) j.add(",");
    j.add("{\"time\":\"%02u:%02u\",\"text\":\"", (unsigned)e.hour,
          (unsigned)e.minute);
    j.addEscaped(e.text);
    j.add("\"}");
  }
  j.add("]}");
  if (!j.ok) return web::sendErrorJson(req, HTTPD_500, "response too large");
  return web::sendJson(req, HTTPD_200, out);
}

esp_err_t handlePost(httpd_req_t *req) {
  char body[8192];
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
  const double du = doc->numberOf(doc->get(doc->root, "durationSec"), NAN);
  if (du == du) c.durationSec = (uint16_t)(du < 1 ? 1 : (du > 120 ? 120 : du));
  const json_lite::Node *entries = doc->get(doc->root, "entries");
  if (entries && entries->type == json_lite::Node::ARRAY) {
    app::TimedTextConfig fresh = c;
    fresh.count = 0;
    const int n = doc->size(entries);
    for (int i = 0; i < n && fresh.count < app::TIMED_TEXT_MAX_ENTRIES; i++) {
      const json_lite::Node *item = doc->at(entries, i);
      if (!item || item->type != json_lite::Node::OBJECT) continue;
      const char *timeStr = doc->string(doc->get(item, "time"), "");
      int h = 0, m = 0;
      if (!parseClock(timeStr, h, m)) continue;
      const char *text = doc->string(doc->get(item, "text"), "");
      if (!text || !*text) continue;
      app::TimedTextEntry &e = fresh.entries[fresh.count++];
      e = app::TimedTextEntry{};
      e.hour = (uint8_t)h;
      e.minute = (uint8_t)m;
      std::snprintf(e.text, sizeof(e.text), "%s", text);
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

// Resource panel on the files page: /timed_text/*.json resources owned by
// this mode.
int listTimedTextPanel(web::ResourceItem *out, int max, char *activeId,
                       size_t activeCap) {
  char files[32][storage::kMaxName];
  const int fileCount = storage::listFiles("/timed_text", ".json", files, 32);
  char sel[storage::kMaxName] = {};
  storage::getSelection("timed_text", sel, sizeof(sel), "default");
  if (activeId && activeCap) std::snprintf(activeId, activeCap, "%s", sel);
  int count = 0;
  for (int i = 0; i < fileCount && count < max; i++) {
    char id[storage::kMaxName] = {};
    std::snprintf(id, sizeof(id), "%s", files[i]);
    char *dot = std::strrchr(id, '.');
    if (dot) *dot = 0;
    web::ResourceItem &it = out[count++];
    it = web::ResourceItem{};
    std::snprintf(it.id, sizeof(it.id), "%s", id);
    std::snprintf(it.name, sizeof(it.name), "%s", id);
    std::snprintf(it.file, sizeof(it.file), "/timed_text/%s", files[i]);
    it.active = !std::strcmp(id, sel);
  }
  return count;
}

bool selectTimedTextPanel(const char *id) {
  if (!id || !*id) return false;
  char rel[128];
  std::snprintf(rel, sizeof(rel), "/timed_text/%s.json", id);
  if (!storage::exists(rel)) return false;
  return app::requestResourceSelect(app::ResourceKind::TimedText, id);
}

const web::ResourcePanel kTimedTextPanel = {
    "timed_text",
    "定时文字资源（/timed_text/*.json）",
    "在“定时文字”页面编辑每日提醒并用 tools/snowglobe_cli.py 管理资源文件；"
    "点击“使用”切换当前定时文字资源。",
    listTimedTextPanel,
    selectTimedTextPanel,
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
  web::registerResourcePanel(kTimedTextPanel);
}
