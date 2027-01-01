// Weather / city management web module (the snowglobe weather mode).
// Registers the "城市天气" page and the /api/cities, /api/weather, /api/refresh
// routes into the web portal.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "city_store.hpp"
#include "features.hpp"
#include "json_lite.hpp"
#include "network.hpp"
#include "sdkconfig.h"
#include "weather_service.hpp"
#include "web.hpp"

extern "C" {
extern const char weather_html_start[] asm("_binary_weather_html_start");
extern const char weather_html_end[] asm("_binary_weather_html_end");
}

namespace {

void appendWeatherJson(web::JsonBuf &j, const weather::Report *r) {
  if (!r || !r->valid) {
    j.add("{\"valid\":false}");
    return;
  }
  const app::Weather &w = r->current;
  const char *detail =
      w.wmoCode >= 0 ? app::wmoDescCn(w.wmoCode) : app::skyNameCn(w.sky);
  j.add("{\"valid\":true,\"sky\":\"%s\",\"skyLabel\":\"%s\","
        "\"skyDetail\":\"%s\",\"wmoCode\":%d,\"tempC\":%.2f,"
        "\"humidity\":%.3f,\"windMps\":%.2f,\"windFromDeg\":%.1f,"
        "\"sunriseMin\":%d,\"sunsetMin\":%d,\"fetchedAt\":%d,\"hourly\":[",
        app::skyName(w.sky), app::skyNameCn(w.sky), detail, w.wmoCode,
        (double)w.tempC, (double)w.humidity, (double)w.windMps,
        (double)w.windFromDeg, w.sunriseMin, w.sunsetMin, r->fetchedAt);
  for (int i = 0; i < r->hourlyCount && i < weather::MAX_HOURLY; i++) {
    if (i) j.add(",");
    const weather::Hour &h = r->hourly[i];
    const char *hd = h.wmoCode >= 0 ? app::wmoDescCn(h.wmoCode)
                                    : app::skyNameCn(h.sky);
    j.add("{\"hour\":%d,\"tempC\":%.1f,\"sky\":\"%s\",\"skyLabel\":\"%s\","
          "\"skyDetail\":\"%s\",\"wmoCode\":%d}",
          h.hour, (double)h.tempC, app::skyName(h.sky), app::skyNameCn(h.sky),
          hd, h.wmoCode);
  }
  j.add("]}");
}

esp_err_t handleCities(httpd_req_t *req) {
  city::Snapshot snap;
  city::snapshot(snap);
  const size_t cap = 6144;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  web::JsonBuf j(buf, cap);
  j.add("{\"ok\":true,\"count\":%d,\"selectedId\":\"", snap.count);
  j.addEscaped(snap.selectedId);
  j.add("\",\"cities\":[");
  for (int i = 0; i < snap.count; i++) {
    const city::City &c = snap.cities[i];
    if (i) j.add(",");
    j.add("{\"id\":\"%s\",\"name\":\"", c.id);
    j.addEscaped(c.name);
    j.add("\",\"latitude\":%.4f,\"longitude\":%.4f,\"selected\":%s,"
          "\"weather\":",
          (double)c.latitude, (double)c.longitude,
          i == snap.selected ? "true" : "false");
    weather::Report report;
    if (weather::cacheGet(c.id, report) && report.valid) {
      appendWeatherJson(j, &report);
    } else {
      j.add("{\"valid\":false}");
    }
    j.add("}");
  }
  j.add("]}");
  const esp_err_t err =
      j.ok ? web::sendJson(req, HTTPD_200, buf)
           : web::sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return err;
}

bool resolveCityLocation(const char *query, char *nameOut, size_t nameCap,
                         float &latitude, float &longitude, char *err,
                         size_t errSize) {
  const weather::Provider *provider = weather::activeProvider();
  if (!provider) {
    if (err && errSize) std::snprintf(err, errSize, "未注册天气来源");
    return false;
  }
  net::IoLock ioLock;
  net::BusyGuard busy;
  weather::GeoResult geo;
  if (!provider->geocode(query, geo, err, errSize)) return false;
  if (geo.name[0] && std::strlen(geo.name) < nameCap) {
    std::snprintf(nameOut, nameCap, "%s", geo.name);
  } else {
    std::snprintf(nameOut, nameCap, "%s", query);
  }
  latitude = geo.latitude;
  longitude = geo.longitude;
  return true;
}

int hexCharVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool urlDecodeParam(const char *in, char *out, size_t cap) {
  if (!in || !out || cap == 0) return false;
  size_t o = 0;
  for (size_t i = 0; in[i]; i++) {
    char c = in[i];
    if (c == '%' && in[i + 1] && in[i + 2]) {
      const int h1 = hexCharVal(in[i + 1]);
      const int h2 = hexCharVal(in[i + 2]);
      if (h1 >= 0 && h2 >= 0) {
        c = (char)((h1 << 4) | h2);
        i += 2;
      }
    } else if (c == '+') {
      c = ' ';
    }
    if (o + 1 >= cap) return false;
    out[o++] = c;
  }
  out[o] = 0;
  return o > 0;
}

int searchCityCandidates(const char *q, weather::GeoResult *out, int maxOut,
                         char *err, size_t errSize) {
  const weather::Provider *provider = weather::activeProvider();
  if (!provider) {
    if (err && errSize) std::snprintf(err, errSize, "未注册天气来源");
    return -1;
  }
  net::IoLock ioLock;
  net::BusyGuard busy;
  return provider->searchCities(q, out, maxOut, err, errSize);
}

esp_err_t handleCitySearch(httpd_req_t *req) {
  if (!net::connected()) {
    return web::sendErrorJson(req, "503 Service Unavailable", "请先连接 Wi-Fi");
  }
  char qs[512] = {};
  char rawQ[200] = {};
  char q[200] = {};
  if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) != ESP_OK ||
      httpd_query_key_value(qs, "q", rawQ, sizeof(rawQ)) != ESP_OK ||
      !urlDecodeParam(rawQ, q, sizeof(q))) {
    return web::sendErrorJson(req, HTTPD_400, "请输入要查询的城市名称");
  }
  weather::GeoResult results[6];
  char err[128] = {};
  const int n = searchCityCandidates(q, results, 6, err, sizeof(err));
  if (n < 0) {
    return web::sendErrorJson(req, HTTPD_400, err[0] ? err : "查询候选城市失败");
  }
  if (n == 0) return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"results\":[]}");
  char out[2048];
  web::JsonBuf jb(out, sizeof(out));
  jb.add("{\"ok\":true,\"results\":[");
  for (int i = 0; i < n; i++) {
    if (i > 0) jb.add(",");
    jb.add("{\"name\":\"");
    jb.addEscaped(results[i].name);
    jb.add("\",\"admin1\":\"");
    jb.addEscaped(results[i].admin1);
    jb.add("\",\"lat\":%.4f,\"lon\":%.4f}", (double)results[i].latitude,
           (double)results[i].longitude);
  }
  jb.add("]}");
  if (!jb.ok) return web::sendErrorJson(req, HTTPD_500, "响应生成失败");
  return web::sendJson(req, HTTPD_200, out);
}

bool readExplicitCoords(const json_lite::Document *doc, float &lat, float &lon) {
  if (!doc || !doc->root) return false;
  const double la = doc->numberOf(doc->get(doc->root, "lat"), NAN);
  const double lo = doc->numberOf(doc->get(doc->root, "lon"), NAN);
  if (!std::isfinite(la) || !std::isfinite(lo) || la < -90.0 || la > 90.0 ||
      lo < -180.0 || lo > 180.0) {
    return false;
  }
  lat = (float)la;
  lon = (float)lo;
  return true;
}

esp_err_t handleCityAdd(httpd_req_t *req) {
  char body[512];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "请求内容格式错误");
  }
  const char *rawName = doc->string(doc->get(doc->root, "name"), nullptr);
  char query[256] = {};
  if (rawName) std::snprintf(query, sizeof(query), "%s", rawName);
  float lat = 0.0f, lon = 0.0f;
  const bool hasCoords = readExplicitCoords(doc, lat, lon);
  delete doc;
  if (!query[0]) return web::sendErrorJson(req, HTTPD_400, "请输入城市名称");
  if (!hasCoords && (!net::connected() || !net::timeSynced())) {
    return web::sendErrorJson(req, "503 Service Unavailable",
                              "请先连接 Wi-Fi 并等待时间同步");
  }
  city::Snapshot snap;
  city::snapshot(snap);
  if (snap.count >= city::MAX_CITIES) {
    return web::sendErrorJson(req, HTTPD_400, "最多只能保存 8 个城市");
  }
  char name[city::CITY_NAME_MAX] = {};
  char err[96] = {};
  if (hasCoords) {
    std::snprintf(name, sizeof(name), "%s", query);
  } else if (!resolveCityLocation(query, name, sizeof(name), lat, lon, err, sizeof(err))) {
    return web::sendErrorJson(req, HTTPD_400, err[0] ? err : "城市查询失败");
  }
  city::City added;
  const bool ok = city::add(name, lat, lon, added, err, sizeof(err));
  if (!ok) return web::sendErrorJson(req, HTTPD_400, err[0] ? err : "保存城市失败");
  net::requestWeatherRefresh();
  char out[256];
  web::JsonBuf jb(out, sizeof(out));
  jb.add("{\"ok\":true,\"id\":\"%s\",\"name\":\"", added.id);
  jb.addEscaped(added.name);
  jb.add("\"}");
  return web::sendJson(req, HTTPD_200, out);
}

esp_err_t handleCityUpdate(httpd_req_t *req) {
  char body[512];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "请求内容格式错误");
  }
  const char *rawId = doc->string(doc->get(doc->root, "id"), nullptr);
  const char *rawName = doc->string(doc->get(doc->root, "name"), nullptr);
  char id[12] = {};
  char query[256] = {};
  if (rawId) std::snprintf(id, sizeof(id), "%s", rawId);
  if (rawName) std::snprintf(query, sizeof(query), "%s", rawName);
  float lat = 0.0f, lon = 0.0f;
  const bool hasCoords = readExplicitCoords(doc, lat, lon);
  delete doc;
  if (!id[0]) return web::sendErrorJson(req, HTTPD_400, "未找到该城市");
  if (!query[0]) return web::sendErrorJson(req, HTTPD_400, "请输入城市名称");
  city::City current;
  if (!city::find(id, current)) {
    return web::sendErrorJson(req, HTTPD_400, "未找到该城市");
  }
  if (!hasCoords && (!net::connected() || !net::timeSynced())) {
    return web::sendErrorJson(req, "503 Service Unavailable",
                              "请先连接 Wi-Fi 并等待时间同步");
  }
  char name[city::CITY_NAME_MAX] = {};
  char err[96] = {};
  if (hasCoords) {
    std::snprintf(name, sizeof(name), "%s", query);
  } else if (!resolveCityLocation(query, name, sizeof(name), lat, lon, err, sizeof(err))) {
    return web::sendErrorJson(req, HTTPD_400, err[0] ? err : "城市查询失败");
  }
  if (!city::update(id, name, lat, lon, err, sizeof(err))) {
    return web::sendErrorJson(req, HTTPD_400, err[0] ? err : "保存城市失败");
  }
  net::requestWeatherRefresh();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

esp_err_t handleCityDelete(httpd_req_t *req) {
  char body[768];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "invalid JSON body");
  }
  const char *id = doc->string(doc->get(doc->root, "id"), nullptr);
  char err[80] = {};
  const bool ok = id && city::remove(id, err, sizeof(err));
  delete doc;
  if (!ok) return web::sendErrorJson(req, HTTPD_400, err[0] ? err : "invalid city");
  net::requestWeatherRefresh();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

esp_err_t handleCitySelect(httpd_req_t *req) {
#if !CONFIG_SNOWGLOBE_FEATURE_WEATHER
  // Snow-only / Weather disabled: there is no city UI and city switching is
  // not available.
  return web::sendErrorJson(req, "409 Conflict", "天气功能已关闭，无法切换城市");
#else
  char body[768];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "invalid JSON body");
  }
  const char *id = doc->string(doc->get(doc->root, "id"), nullptr);
  const bool ok = id && city::select(id);
  delete doc;
  if (!ok) return web::sendErrorJson(req, HTTPD_400, "invalid city id");
  net::requestWeatherRefresh();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
#endif
}

esp_err_t handleWeather(httpd_req_t *req) {
  char query[128] = {};
  char cityId[16] = {};
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
    char val[16] = {};
    if (httpd_query_key_value(query, "city", val, sizeof(val)) == ESP_OK) {
      std::snprintf(cityId, sizeof(cityId), "%s", val);
    }
  }
  if (!cityId[0]) {
    city::Snapshot snap;
    city::snapshot(snap);
    std::snprintf(cityId, sizeof(cityId), "%s", snap.selectedId);
  }
  const size_t cap = 1536;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  web::JsonBuf j(buf, cap);
  j.add("{\"ok\":true,\"cityId\":\"");
  j.addEscaped(cityId);
  j.add("\",\"weather\":");
  weather::Report report;
  if (weather::cacheGet(cityId, report) && report.valid) {
    appendWeatherJson(j, &report);
  } else {
    j.add("{\"valid\":false}");
  }
  j.add("}");
  const esp_err_t err =
      j.ok ? web::sendJson(req, HTTPD_200, buf)
           : web::sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return err;
}

esp_err_t handleRefresh(httpd_req_t *req) {
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER && !CONFIG_SNOWGLOBE_SNOW_ONLY
  net::requestWeatherRefresh();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"status\":\"refresh scheduled\"}");
#else
  return web::sendErrorJson(req, "409 Conflict", "天气功能已关闭");
#endif
}

const web::Route kRoutes[] = {
    {"/api/cities", HTTP_GET, handleCities},
    {"/api/cities/search", HTTP_GET, handleCitySearch},
    {"/api/cities", HTTP_POST, handleCityAdd},
    {"/api/cities/update", HTTP_POST, handleCityUpdate},
    {"/api/cities/delete", HTTP_POST, handleCityDelete},
    {"/api/cities/select", HTTP_POST, handleCitySelect},
    {"/api/weather", HTTP_GET, handleWeather},
    {"/api/refresh", HTTP_POST, handleRefresh},
};

}  // namespace

void registerWeatherWebModule() {
  web::Module m = {};
  m.id = "weather";
  m.title = "城市天气";
  m.html = weather_html_start;
  m.routes = kRoutes;
  m.routeCount = (int)(sizeof(kRoutes) / sizeof(kRoutes[0]));
  web::registerModule(m);
}
