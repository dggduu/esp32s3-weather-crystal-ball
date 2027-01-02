// Text overlay web module: edit / save the line script, play / stop the 2D
// overlay drawn on top of the 3D scene.
// Registers the "文字显示" page and /api/text routes.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "app.hpp"
#include "json_lite.hpp"
#include "storage.hpp"
#include "text_store.hpp"
#include "web.hpp"

extern "C" {
extern const char text_html_start[] asm("_binary_text_html_start");
extern const char text_html_end[] asm("_binary_text_html_end");
}

namespace {

uint32_t parseColor(const json_lite::Document *doc, const json_lite::Node *n, uint32_t def) {
  if (!n) return def;
  if (n->type == json_lite::Node::NUMBER) {
    const int v = (int)n->number;
    if (v == 0) return 0xFFFFFFu;
    return (uint32_t)v & 0xFFFFFFu;
  }
  const char *s = doc->string(n, nullptr);
  if (!s) return def;
  if (*s == '#') s++;
  else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  uint32_t v = 0;
  int digits = 0;
  while (*s && digits < 6) {
    char c = *s++;
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return def;
    v = (v << 4) | (uint32_t)d;
    digits++;
  }
  return v & 0xFFFFFFu;
}

esp_err_t handleTextGet(httpd_req_t *req) {
  app::TextScript script;
  app::text::effectiveScript(script);
  const size_t cap = 16384;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  web::JsonBuf j(buf, cap);
  j.add("{\"ok\":true,\"source\":\"%s\",\"playing\":%s,\"current\":%d,\"lines\":[",
        app::text::hasSaved() ? "saved" : "builtin",
        app::textPlaying() ? "true" : "false", app::textCurrentLine());
  for (int i = 0; i < script.count; i++) {
    const app::TextLineData &l = script.lines[i];
    if (i) j.add(",");
    j.add("{\"text\":\"");
    j.addEscaped(l.text);
    j.add("\",\"durationMs\":%u,\"in\":\"%s\",\"out\":\"%s\",\"pos\":\"%s\","
          "\"x\":%d,\"y\":%d,\"font\":%u,\"color\":\"#%06x\",\"shadow\":%s}",
          (unsigned)l.durationMs, app::textAnimName(l.inAnim),
          app::textAnimName(l.outAnim), app::textPosName(l.pos), (int)l.x,
          (int)l.y, (unsigned)l.font, (unsigned)(l.color ? l.color : 0xFFFFFFu),
          l.shadow ? "true" : "false");
  }
  j.add("]}");
  const esp_err_t err =
      j.ok ? web::sendJson(req, HTTPD_200, buf)
           : web::sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return err;
}

esp_err_t handleTextPost(httpd_req_t *req) {
  const size_t cap = 16384;
  char *body = (char *)std::malloc(cap);
  if (!body) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, cap, &doc)) {
    std::free(body);
    return web::sendErrorJson(req, HTTPD_400, "invalid JSON body");
  }
  std::free(body);
  const json_lite::Node *reset = doc->get(doc->root, "reset");
  bool play = false;
  const json_lite::Node *pn = doc->get(doc->root, "play");
  if (pn && pn->type == json_lite::Node::BOOL) play = pn->boolean;
  if (reset && reset->type == json_lite::Node::BOOL && reset->boolean) {
    app::text::clearSaved();
    delete doc;
    if (play) app::textPlay();
    return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"reset\":true}");
  }
  const json_lite::Node *lines = doc->get(doc->root, "lines");
  if (!lines || lines->type != json_lite::Node::ARRAY) {
    delete doc;
    return web::sendErrorJson(req, HTTPD_400, "lines array required");
  }
  app::TextScript script;
  const int n = doc->size(lines);
  script.count = n > app::TEXT_MAX_LINES ? app::TEXT_MAX_LINES : n;
  for (int i = 0; i < script.count; i++) {
    const json_lite::Node *ln = doc->at(lines, i);
    app::TextLineData &d = script.lines[i];
    const char *text = doc->string(doc->get(ln, "text"), "");
    std::snprintf(d.text, sizeof(d.text), "%s", text ? text : "");
    const double dur = doc->numberOf(doc->get(ln, "durationMs"), 4000.0);
    d.durationMs = (uint16_t)(dur < 300 ? 300 : (dur > 60000 ? 60000 : dur));
    app::TextAnim a = app::TextAnim::Fade;
    if (app::parseTextAnim(doc->string(doc->get(ln, "in"), "fade"), a)) d.inAnim = a;
    if (app::parseTextAnim(doc->string(doc->get(ln, "out"), "fade"), a)) d.outAnim = a;
    app::TextPos p = app::TextPos::Center;
    if (app::parseTextPos(doc->string(doc->get(ln, "pos"), "center"), p)) d.pos = p;
    d.x = (int16_t)doc->intOf(doc->get(ln, "x"), 180);
    d.y = (int16_t)doc->intOf(doc->get(ln, "y"), 180);
    d.font = (uint8_t)doc->intOf(doc->get(ln, "font"), 0);
    d.color = parseColor(doc, doc->get(ln, "color"), 0xFFFFFFu);
    const json_lite::Node *sh = doc->get(ln, "shadow");
    if (sh && sh->type == json_lite::Node::BOOL) d.shadow = sh->boolean;
    else if (sh && sh->type == json_lite::Node::NUMBER) d.shadow = sh->number != 0;
  }
  delete doc;
  const bool ok = app::text::save(script);
  if (play) app::textPlay();
  if (!ok) return web::sendErrorJson(req, HTTPD_500, "保存失败");
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

esp_err_t handleTextPlay(httpd_req_t *req) {
  app::textPlay();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"playing\":true}");
}

esp_err_t handleTextStop(httpd_req_t *req) {
  app::textStop();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"playing\":false}");
}

const web::Route kRoutes[] = {
    {"/api/text", HTTP_GET, handleTextGet},
    {"/api/text", HTTP_POST, handleTextPost},
    {"/api/text/play", HTTP_POST, handleTextPlay},
    {"/api/text/stop", HTTP_POST, handleTextStop},
};

// Resource panel on the files page: /text/*.json scripts owned by this mode.
int listTextPanel(web::ResourceItem *out, int max, char *activeId,
                  size_t activeCap) {
  char files[32][storage::kMaxName];
  const int fileCount = storage::listFiles("/text", ".json", files, 32);
  char sel[storage::kMaxName] = {};
  storage::getSelection("text", sel, sizeof(sel), "default");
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
    std::snprintf(it.file, sizeof(it.file), "/text/%s", files[i]);
    it.active = !std::strcmp(id, sel);
  }
  return count;
}

bool selectTextPanel(const char *id) {
  if (!id || !*id) return false;
  char rel[128];
  std::snprintf(rel, sizeof(rel), "/text/%s.json", id);
  if (!storage::exists(rel)) return false;
  return app::requestResourceSelect(app::ResourceKind::Text, id);
}

const web::ResourcePanel kTextPanel = {
    "text",
    "文字脚本资源（/text/*.json）",
    "在“文字浮层”页面编辑并保存脚本，或用 tools/snowglobe_cli.py 生成；"
    "点击“使用”切换当前文字脚本。",
    listTextPanel,
    selectTextPanel,
};

}  // namespace

void registerTextWebModule() {
  web::Module m = {};
  m.id = "text";
  m.title = "文字浮层";
  m.html = text_html_start;
  m.routes = kRoutes;
  m.routeCount = (int)(sizeof(kRoutes) / sizeof(kRoutes[0]));
  web::registerModule(m);
  web::registerResourcePanel(kTextPanel);
}
