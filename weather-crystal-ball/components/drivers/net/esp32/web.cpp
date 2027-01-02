// Web portal core: HTTP server, module registry, station shell page.
//
// Feature / mode modules (weather, text, timed text, dog, files, provisioning)
// register themselves through web::registerModule() before web::start().
// Each module owns its page (/m/<id>) and its API routes; the shell page
// lists them at /api/modules, filtered by the active display mode (a module
// with a non-empty `mode` only appears while the active mode id matches).

#include "web.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>

#include "city_store.hpp"
#include "esp_log.h"
#include "features.hpp"
#include "network.hpp"
#include "sdkconfig.h"
#include "weather_service.hpp"

extern "C" {
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
extern const char provision_html_start[] asm("_binary_provision_html_start");
extern const char provision_html_end[] asm("_binary_provision_html_end");
#endif
extern const char station_shell_html_start[] asm("_binary_station_shell_html_start");
extern const char station_shell_html_end[] asm("_binary_station_shell_html_end");
}

namespace web {
namespace {

const char *TAG = "WEB";
constexpr int kMaxModules = 12;
// 16 KB: enough for the inline city-search HTTPS handler while keeping
// internal RAM free for the weather TLS fetch (httpd stacks must stay in
// internal RAM because handlers write NVS/LittleFS, which disables flash
// caches).
constexpr uint32_t kHttpdStack = 16384;

Module g_modules[kMaxModules];
int g_moduleCount = 0;
const char *(*g_modeProvider)() = nullptr;

const char *activeMode() { return g_modeProvider ? g_modeProvider() : ""; }
httpd_handle_t g_httpd = nullptr;

// Resource panels (modes register their own).
constexpr int kMaxPanels = 8;
ResourcePanel g_panels[kMaxPanels];
int g_panelCount = 0;

// One bound route per registered module route, carrying the owning module so
// the dispatcher can enforce the module's mode scope.
constexpr int kMaxBoundRoutes = 64;
struct BoundRoute {
  Handler handler;
  int module;
};
BoundRoute g_bound[kMaxBoundRoutes];
int g_boundCount = 0;

bool moduleVisible(const Module &m);

esp_err_t handleBoundRoute(httpd_req_t *req) {
  const BoundRoute *b = (const BoundRoute *)req->user_ctx;
  if (!b || !b->handler) return sendErrorJson(req, HTTPD_404, "not found");
  if (b->module < 0 || b->module >= g_moduleCount ||
      !moduleVisible(g_modules[b->module])) {
    return sendErrorJson(req, HTTPD_404, "module not available in current mode");
  }
  return b->handler(req);
}

const char *moduleIdFromUri(const char *uri) {
  static char id[24];
  if (!uri || std::strncmp(uri, "/m/", 3) != 0) return nullptr;
  const char *p = uri + 3;
  size_t n = 0;
  while (p[n] && p[n] != '/' && p[n] != '?' && n + 1 < sizeof(id)) {
    id[n] = p[n];
    n++;
  }
  id[n] = 0;
  return n ? id : nullptr;
}

esp_err_t handleRoot(httpd_req_t *req) {
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  const bool station = net::status().stationMode;
  const char *data = station ? station_shell_html_start : provision_html_start;
  const size_t len = (size_t)((station ? station_shell_html_end : provision_html_end) - data);
#else
  // Provisioning is not compiled in: the portal root is always the shell.
  const char *data = station_shell_html_start;
  const size_t len = (size_t)(station_shell_html_end - station_shell_html_start);
#endif
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, data, (ssize_t)len);
}

esp_err_t handleStatus(httpd_req_t *req) {
  const net::Status s = net::status();
  city::Snapshot snap;
  city::snapshot(snap);
  char local[16] = {};
#if CONFIG_SNOWGLOBE_FEATURE_TIME
  const std::time_t now = std::time(nullptr);
  if (now >= 1700000000) {
    std::tm tm = {};
    localtime_r(&now, &tm);
    std::snprintf(local, sizeof(local), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
  }
#endif
  const size_t cap = 1280;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return sendErrorJson(req, HTTPD_500, "out of memory");
  JsonBuf j(buf, cap);
  j.add("{\"ok\":true,\"mode\":\"%s\",\"apActive\":%s,\"provisioned\":%s,"
        "\"connected\":%s,\"connecting\":%s,\"timeSynced\":%s,\"ip\":\"",
        s.stationMode ? (s.apActive ? "apsta" : "sta") : "ap",
        s.apActive ? "true" : "false", s.stationMode ? "true" : "false",
        s.connected ? "true" : "false", s.connecting ? "true" : "false",
        s.timeSynced ? "true" : "false");
  j.addEscaped(s.ip);
  j.add("\",\"ssid\":\"");
  j.addEscaped(s.ssid);
  j.add("\",\"apSsid\":\"%s\",\"hostname\":\"%s\",\"rssi\":%d,\"lastError\":\"",
        net::AP_SSID, net::HOSTNAME, s.rssi);
  j.addEscaped(s.lastError);
  j.add("\",\"localTime\":\"%s\",\"weatherProvider\":\"%s\","
        "\"cityCount\":%d,\"weatherCount\":%d,"
        "\"featureWeather\":%s,\"featureTime\":%s,"
        "\"featureSnowOnly\":%s,\"featureTimedText\":%s}",
        local, net::weatherProviderName(), snap.count, weather::cacheCount(),
        CONFIG_SNOWGLOBE_FEATURE_WEATHER ? "true" : "false",
        CONFIG_SNOWGLOBE_FEATURE_TIME ? "true" : "false",
        CONFIG_SNOWGLOBE_SNOW_ONLY ? "true" : "false",
        CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT ? "true" : "false");
  const esp_err_t err =
      j.ok ? sendJson(req, HTTPD_200, buf) : sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return err;
}

bool moduleVisible(const Module &m) {
  if (!m.mode || !m.mode[0]) return true;
  const char *mode = activeMode();
  return mode && mode[0] && std::strcmp(m.mode, mode) == 0;
}

esp_err_t handleModules(httpd_req_t *req) {
  char out[1536];
  JsonBuf j(out, sizeof(out));
  const char *mode = activeMode();
  if (!mode) mode = "";
  j.add("{\"ok\":true,\"mode\":\"");
  j.addEscaped(mode);
  j.add("\",\"modules\":[");
  bool first = true;
  for (int i = 0; i < g_moduleCount; i++) {
    const Module &m = g_modules[i];
    if (!m.html || !m.id || !moduleVisible(m)) continue;
    if (!first) j.add(",");
    first = false;
    j.add("{\"id\":\"%s\",\"title\":\"", m.id);
    j.addEscaped(m.title ? m.title : m.id);
    j.add("\",\"mode\":\"");
    j.addEscaped(m.mode ? m.mode : "");
    j.add("\",\"url\":\"/m/%s\"}", m.id);
  }
  j.add("]}");
  if (!j.ok) return sendErrorJson(req, HTTPD_500, "response too large");
  return sendJson(req, HTTPD_200, out);
}

esp_err_t handleModulePage(httpd_req_t *req) {
  const char *id = moduleIdFromUri(req->uri);
  if (!id) return sendErrorJson(req, HTTPD_404, "module not found");
  for (int i = 0; i < g_moduleCount; i++) {
    if (g_modules[i].id && g_modules[i].html && !std::strcmp(g_modules[i].id, id)) {
      // A mode-scoped page does not exist outside its mode.
      if (!moduleVisible(g_modules[i])) {
        return sendErrorJson(req, HTTPD_404, "module not available in current mode");
      }
      httpd_resp_set_type(req, "text/html; charset=utf-8");
      httpd_resp_set_hdr(req, "Cache-Control", "no-store");
      return httpd_resp_send(req, g_modules[i].html, HTTPD_RESP_USE_STRLEN);
    }
  }
  return sendErrorJson(req, HTTPD_404, "module not found");
}

esp_err_t handleFallback(httpd_req_t *req) {
  if (!net::status().stationMode) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.7.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, nullptr, 0);
  }
  return sendErrorJson(req, HTTPD_404, "not found");
}

esp_err_t handleOptions(httpd_req_t *req) {
  // CORS preflight for pages hosted outside the device (e.g. the standalone
  // standee-maker PWA uploading a generated .sst to /api/files/upload).
  httpd_resp_set_status(req, "204 No Content");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
  httpd_resp_set_hdr(req, "Access-Control-Max-Age", "600");
  return httpd_resp_send(req, nullptr, 0);
}

void registerUri(const char *uri, httpd_method_t method, Handler handler,
                 void *ctx = nullptr) {
  httpd_uri_t h = {};
  h.uri = uri;
  h.method = method;
  h.handler = handler;
  h.user_ctx = ctx;
  const esp_err_t err = httpd_register_uri_handler(g_httpd, &h);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "register %s failed: %s", uri, esp_err_to_name(err));
  }
}

}  // namespace

void JsonBuf::addEscaped(const char *s) {
  if (!s) return;
  for (const char *p = s; *p; p++) {
    const unsigned char c = (unsigned char)*p;
    if (c == '"' || c == '\\') add("\\%c", c);
    else if (c == '\n') add("\\n");
    else if (c == '\r') add("\\r");
    else if (c == '\t') add("\\t");
    else if (c < 0x20) add("\\u%04x", c);
    else add("%c", c);
  }
}

esp_err_t sendJson(httpd_req_t *req, const char *status, const char *body) {
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

esp_err_t sendErrorJson(httpd_req_t *req, const char *status, const char *msg) {
  char buf[256];
  JsonBuf j(buf, sizeof(buf));
  j.add("{\"ok\":false,\"error\":\"");
  j.addEscaped(msg);
  j.add("\"}");
  return sendJson(req, status, buf);
}

int readBody(httpd_req_t *req, char *buf, size_t cap) {
  if (cap == 0) return -1;
  size_t total = 0;
  if (req->content_len >= cap) return -2;
  while (total < req->content_len) {
    const int r = httpd_req_recv(req, buf + total, req->content_len - total);
    if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (r <= 0) return -1;
    total += (size_t)r;
  }
  buf[total] = 0;
  return (int)total;
}

bool parseBody(httpd_req_t *req, char *body, size_t cap, json_lite::Document **docOut) {
  const int n = readBody(req, body, cap);
  if (n <= 0) return false;
  auto *doc = new (std::nothrow) json_lite::Document();
  if (!doc) return false;
  if (!doc->parse(body, (size_t)n) || !doc->root ||
      doc->root->type != json_lite::Node::OBJECT) {
    delete doc;
    return false;
  }
  *docOut = doc;
  return true;
}

bool registerModule(const Module &m) {
  if (!m.id || !*m.id) return false;
  for (int i = 0; i < g_moduleCount; i++) {
    if (g_modules[i].id && !std::strcmp(g_modules[i].id, m.id)) {
      g_modules[i] = m;
      return true;
    }
  }
  if (g_moduleCount >= kMaxModules) {
    ESP_LOGE(TAG, "too many web modules, '%s' ignored", m.id);
    return false;
  }
  g_modules[g_moduleCount++] = m;
  return true;
}

int moduleCount() { return g_moduleCount; }

void setActiveModeProvider(const char *(*fn)()) { g_modeProvider = fn; }

const Module *moduleAt(int index) {
  if (index < 0 || index >= g_moduleCount) return nullptr;
  return &g_modules[index];
}

bool registerResourcePanel(const ResourcePanel &panel) {
  if (!panel.kind || !*panel.kind) return false;
  for (int i = 0; i < g_panelCount; i++) {
    if (g_panels[i].kind && !std::strcmp(g_panels[i].kind, panel.kind)) {
      g_panels[i] = panel;
      return true;
    }
  }
  if (g_panelCount >= kMaxPanels) {
    ESP_LOGE(TAG, "too many resource panels, '%s' ignored", panel.kind);
    return false;
  }
  g_panels[g_panelCount++] = panel;
  return true;
}

const ResourcePanel *findResourcePanel(const char *kind) {
  if (!kind || !*kind) return nullptr;
  for (int i = 0; i < g_panelCount; i++) {
    if (g_panels[i].kind && !std::strcmp(g_panels[i].kind, kind)) {
      return &g_panels[i];
    }
  }
  return nullptr;
}

int resourcePanelCount() { return g_panelCount; }

const ResourcePanel *resourcePanelAt(int index) {
  if (index < 0 || index >= g_panelCount) return nullptr;
  return &g_panels[index];
}

bool start() {
  if (g_httpd) return true;
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = 80;
  cfg.stack_size = kHttpdStack;
  cfg.max_uri_handlers = 48;
  cfg.lru_purge_enable = true;
  cfg.uri_match_fn = httpd_uri_match_wildcard;
  esp_err_t err = httpd_start(&g_httpd, &cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
    g_httpd = nullptr;
    return false;
  }
  registerUri("/", HTTP_GET, handleRoot);
  registerUri("/index.html", HTTP_GET, handleRoot);
  registerUri("/api/status", HTTP_GET, handleStatus);
  registerUri("/api/modules", HTTP_GET, handleModules);
  registerUri("/m/*", HTTP_GET, handleModulePage);
  g_boundCount = 0;
  for (int i = 0; i < g_moduleCount; i++) {
    const Module &m = g_modules[i];
    for (int k = 0; k < m.routeCount; k++) {
      if (!m.routes[k].uri || !m.routes[k].handler) continue;
      if (g_boundCount >= kMaxBoundRoutes) {
        ESP_LOGE(TAG, "too many module routes, '%s' ignored", m.routes[k].uri);
        break;
      }
      g_bound[g_boundCount].handler = m.routes[k].handler;
      g_bound[g_boundCount].module = i;
      registerUri(m.routes[k].uri, m.routes[k].method, handleBoundRoute,
                  &g_bound[g_boundCount]);
      g_boundCount++;
    }
  }
  registerUri("/*", HTTP_OPTIONS, handleOptions);
  registerUri("/*", (httpd_method_t)HTTP_ANY, handleFallback);
  ESP_LOGI(TAG, "HTTP server ready on port 80 (%d modules, %d resource panels, mDNS http://%s.local)",
           g_moduleCount, g_panelCount, net::HOSTNAME);
  return true;
}

void stop() {
  if (!g_httpd) return;
  httpd_stop(g_httpd);
  g_httpd = nullptr;
}

httpd_handle_t server() { return g_httpd; }

}  // namespace web
