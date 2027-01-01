// Open-Meteo backend for the weather provider interface.
// API: https://api.open-meteo.com/v1/forecast (HTTPS, custom CA chain).

#include "weather_openmeteo.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "json_lite.hpp"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

namespace weather_openmeteo {
namespace {

const char *TAG = "WEATHER_OM";
constexpr int kMaxResponseBytes = 16384;

void *allocLargeRam(size_t bytes) {
  void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = std::malloc(bytes);
  return p;
}

void freeLargeRam(void *p) {
  if (p) heap_caps_free(p);
}

struct LargeBuffer {
  char *ptr = nullptr;
  explicit LargeBuffer(size_t bytes) : ptr((char *)allocLargeRam(bytes)) {}
  ~LargeBuffer() { freeLargeRam(ptr); }
  char *data() const { return ptr; }
};

struct JsonDocument {
  void *mem = nullptr;
  json_lite::Document *doc = nullptr;
  JsonDocument() : mem(allocLargeRam(sizeof(json_lite::Document))) {
    if (mem) doc = new (mem) json_lite::Document();
  }
  ~JsonDocument() {
    if (doc) doc->~Document();
    freeLargeRam(mem);
  }
};

void setError(char *err, size_t errSize, const char *msg) {
  if (err && errSize) std::snprintf(err, errSize, "%s", msg);
}

// Private / loopback / link-local / CGNAT / multicast answers mean the DNS was
// hijacked (captive portal or hotspot redirection): connecting there only
// burns the 15 s timeout and internal RAM on TLS setup.
bool isPublicIpv4(uint32_t addrNetOrder) {
  const uint32_t h = ntohl(addrNetOrder);
  const uint8_t a = (uint8_t)(h >> 24);
  const uint8_t b = (uint8_t)(h >> 16);
  if (a == 0 || a == 10 || a == 127) return false;
  if (a == 172 && b >= 16 && b <= 31) return false;
  if (a == 192 && b == 168) return false;
  if (a == 169 && b == 254) return false;
  if (a == 100 && b >= 64 && b <= 127) return false;
  if (a >= 224) return false;
  return true;
}

void ipv4ToStr(uint32_t addrNetOrder, char *buf, size_t cap) {
  const uint8_t *b = (const uint8_t *)&addrNetOrder;
  std::snprintf(buf, cap, "%u.%u.%u.%u", (unsigned)b[0], (unsigned)b[1],
                (unsigned)b[2], (unsigned)b[3]);
}

// True when `host` resolves to at least one public IPv4 address. `resolvedAny`
// tells whether DNS returned any address at all, `firstIp` receives the first
// answer (for logging).
bool hostHasPublicIpv4(const char *host, bool &resolvedAny, char *firstIp,
                       size_t firstIpCap) {
  resolvedAny = false;
  if (firstIp && firstIpCap) firstIp[0] = 0;
  struct addrinfo hints = {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = nullptr;
  if (getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) {
    if (res) freeaddrinfo(res);
    return false;
  }
  bool ok = false;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    if (ai->ai_family != AF_INET || !ai->ai_addr) continue;
    const auto *sin = (const struct sockaddr_in *)ai->ai_addr;
    resolvedAny = true;
    if (firstIp && firstIpCap && !firstIp[0]) {
      ipv4ToStr(sin->sin_addr.s_addr, firstIp, firstIpCap);
    }
    if (isPublicIpv4(sin->sin_addr.s_addr)) {
      ok = true;
      break;
    }
  }
  freeaddrinfo(res);
  return ok;
}

// Extract the host part from "scheme://host[:port]/...".
void urlHost(const char *url, char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = 0;
  const char *p = url ? std::strstr(url, "://") : nullptr;
  p = p ? p + 3 : url;
  if (!p) return;
  size_t n = 0;
  while (p[n] && p[n] != '/' && p[n] != ':' && p[n] != '?' &&
         n + 1 < cap) {
    out[n] = p[n];
    n++;
  }
  out[n] = 0;
}

bool isUrlUnreserved(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
         c == '~';
}

bool urlEncode(const char *in, char *out, size_t cap) {
  if (!in || !out || cap == 0) return false;
  size_t n = 0;
  for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
    if (isUrlUnreserved(*p)) {
      if (n + 1 >= cap) return false;
      out[n++] = (char)*p;
    } else {
      if (n + 3 >= cap) return false;
      std::snprintf(out + n, 4, "%%%02X", (unsigned)*p);
      n += 3;
    }
  }
  out[n] = 0;
  return true;
}

void copyUtf8(char *dst, size_t cap, const char *src) {
  if (!dst || cap == 0) return;
  dst[0] = 0;
  if (!src) return;
  const size_t n = std::strlen(src);
  size_t used = 0, i = 0;
  while (i < n) {
    const unsigned char c = (unsigned char)src[i];
    size_t len = 1;
    if ((c & 0x80) == 0) {
      len = 1;
    } else if ((c & 0xE0) == 0xC0) {
      len = 2;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4;
    } else {
      break;
    }
    if (i + len > n || used + len + 1 > cap) break;
    std::memcpy(dst + used, src + i, len);
    used += len;
    i += len;
  }
  dst[used] = 0;
}

app::Sky skyFromWmo(int code) {
  switch (code) {
    case 0:
      return app::Sky::Clear;
    case 1:
    case 2:
      return app::Sky::PartlyCloudy;
    case 3:
      return app::Sky::Cloudy;
    case 45:
    case 48:
      return app::Sky::Fog;
    case 51:
    case 53:
    case 55:
    case 56:
    case 57:
      return app::Sky::LightRain;
    case 61:
    case 80:
      return app::Sky::LightRain;
    case 63:
    case 81:
      return app::Sky::Rain;
    case 65:
    case 82:
      return app::Sky::HeavyRain;
    case 66:
    case 67:
      return app::Sky::Sleet;
    case 71:
    case 77:
    case 85:
      return app::Sky::LightSnow;
    case 73:
      return app::Sky::Snow;
    case 75:
    case 86:
      return app::Sky::HeavySnow;
    case 95:
    case 96:
    case 99:
      return app::Sky::Thunder;
    default:
      return app::Sky::Cloudy;
  }
}

bool parseTime(const char *s, int &year, int &month, int &day, int &hour,
               int &minute) {
  if (!s) return false;
  return std::sscanf(s, "%d-%d-%dT%d:%d", &year, &month, &day, &hour,
                     &minute) >= 5;
}

int timeOfDayMinutes(const char *iso) {
  if (!iso) return -1;
  const char *t = std::strchr(iso, 'T');
  if (!t) return -1;
  int hh = 0, mm = 0;
  if (std::sscanf(t + 1, "%d:%d", &hh, &mm) < 2) return -1;
  if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return -1;
  return hh * 60 + mm;
}

struct BodyCtx {
  char *buf = nullptr;
  int cap = 0;
  int len = 0;
  bool overflow = false;
};

esp_err_t openMeteoHttpEventHandler(esp_http_client_event_t *evt) {
  auto *ctx = (BodyCtx *)evt->user_data;
  switch (evt->event_id) {
    case HTTP_EVENT_ERROR:
      ESP_LOGW(TAG, "HTTP event: ERROR");
      break;
    case HTTP_EVENT_ON_CONNECTED:
      ESP_LOGD(TAG, "HTTP event: TCP/TLS connected");
      break;
    case HTTP_EVENT_ON_DATA:
      if (ctx && evt->data && evt->data_len > 0) {
        const int room = ctx->cap - 1 - ctx->len;
        const int copy = evt->data_len < room ? evt->data_len : room;
        if (copy > 0) {
          std::memcpy(ctx->buf + ctx->len, evt->data, (size_t)copy);
          ctx->len += copy;
          ctx->buf[ctx->len] = 0;
        }
        if (evt->data_len > copy) ctx->overflow = true;
      }
      break;
    case HTTP_EVENT_DISCONNECTED:
      ESP_LOGD(TAG, "HTTP event: disconnected");
      break;
    default:
      break;
  }
  return ESP_OK;
}

// Simple esp_http_client request matching the test-helloworld project: pass
// the full URL (hostname), attach the ESP-IDF certificate bundle and let
// esp_http_client_perform handle DNS, SNI, TLS verification and redirects.
// No custom DNS / direct-IP / pinned-cert logic (connecting by IP broke TLS
// SNI and the DNS pre-check could abort before any HTTP request was made).
bool httpGetUrl(const char *url, char *body, int bodySize, int &total,
                char *why, size_t whyCap) {
  auto setWhy = [&](const char *msg) {
    if (why && whyCap) std::snprintf(why, whyCap, "%s", msg ? msg : "");
  };
  if (!url || !body || bodySize <= 1) {
    setWhy("无效请求");
    return false;
  }
  body[0] = 0;
  total = 0;
  // Resolve the host first and bail out on hijacked answers (captive portal).
  char host[128] = {};
  urlHost(url, host, sizeof(host));
  if (host[0]) {
    bool resolvedAny = false;
    char firstIp[16] = {};
    if (!hostHasPublicIpv4(host, resolvedAny, firstIp, sizeof(firstIp))) {
      if (!resolvedAny) {
        ESP_LOGW(TAG, "DNS lookup failed for %s", host);
        setWhy("域名解析失败");
      } else {
        ESP_LOGW(TAG, "DNS for %s -> %s (non-public, hijacked); skipping",
                 host, firstIp);
        setWhy("DNS 被劫持（网络认证门户）");
      }
      return false;
    }
  }
  BodyCtx ctx{body, bodySize};
  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.method = HTTP_METHOD_GET;
  cfg.timeout_ms = 15000;
  // RX buffer holds response header lines; TX buffer must fit the whole
  // request line ("GET /v1/forecast?latitude=...&hourly=... HTTP/1.1" ~ 300 B),
  // otherwise esp_http_client fails with "Out of buffer".
  cfg.buffer_size = 1024;
  cfg.buffer_size_tx = 512;
  cfg.user_agent = "snowglobe-esp32/1.0";
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.event_handler = openMeteoHttpEventHandler;
  cfg.user_data = &ctx;

  ESP_LOGI(TAG, "GET %s", url);
  const int64_t startedUs = esp_timer_get_time();
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) {
    setWhy("HTTP客户端初始化失败");
    return false;
  }
  esp_http_client_set_header(client, "Accept", "application/json");
  const esp_err_t err = esp_http_client_perform(client);
  const int status = esp_http_client_get_status_code(client);
  esp_http_client_cleanup(client);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "request failed: %s", esp_err_to_name(err));
    setWhy(esp_err_to_name(err));
    return false;
  }
  if (status != 200) {
    ESP_LOGW(TAG, "HTTP status %d", status);
    char msg[48];
    std::snprintf(msg, sizeof(msg), "HTTP状态%d", status);
    setWhy(msg);
    return false;
  }
  if (ctx.overflow) {
    ESP_LOGW(TAG, "response truncated at %d bytes", bodySize - 1);
    setWhy("响应数据过大");
    return false;
  }
  total = ctx.len;
  ESP_LOGI(TAG, "body %d bytes in %lld ms", total,
           (long long)((esp_timer_get_time() - startedUs) / 1000));
  if (total <= 0) {
    setWhy("响应为空");
    return false;
  }
  return true;
}

// Try HTTPS first (hostname + system certificate bundle), then plain HTTP as a
// fallback (redirects are followed automatically by esp_http_client_perform).
bool httpsGet(const char *url, char *body, int bodySize, int &total,
              char *why = nullptr, size_t whyCap = 0) {
  char msg[96] = {};
  if (httpGetUrl(url, body, bodySize, total, msg, sizeof(msg))) return true;
  if (!std::strncmp(url, "https://", 8)) {
    char httpUrl[448];
    const int n = std::snprintf(httpUrl, sizeof(httpUrl), "http://%s", url + 8);
    if (n > 0 && (size_t)n < sizeof(httpUrl)) {
      ESP_LOGW(TAG, "HTTPS failed (%s); retrying over HTTP", msg);
      char msg2[96] = {};
      if (httpGetUrl(httpUrl, body, bodySize, total, msg2, sizeof(msg2))) {
        return true;
      }
      if (why && whyCap) std::snprintf(why, whyCap, "%s", msg2[0] ? msg2 : msg);
      return false;
    }
  }
  if (why && whyCap) std::snprintf(why, whyCap, "%s", msg);
  return false;
}

class OpenMeteoProvider : public weather::Provider {
 public:
  const char *name() const override { return "open-meteo"; }

  bool fetch(const weather::Location &loc, weather::Report &out) const override {
    if (!std::isfinite(loc.latitude) || !std::isfinite(loc.longitude)) {
      return false;
    }
    char url[384];
    std::snprintf(
        url, sizeof(url),
        "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
        "&current=temperature_2m,relative_humidity_2m,weather_code,"
        "wind_speed_10m,wind_direction_10m"
        "&hourly=temperature_2m,weather_code&daily=sunrise,sunset"
        "&timezone=auto&forecast_days=1&wind_speed_unit=ms",
        (double)loc.latitude, (double)loc.longitude);

    LargeBuffer bodyBuf(kMaxResponseBytes);
    char *body = bodyBuf.data();
    if (!body) return false;
    int total = 0;
    if (!httpsGet(url, body, kMaxResponseBytes, total)) return false;

    JsonDocument json;
    json_lite::Document *doc = json.doc;
    if (!doc) return false;
    const bool parsed = doc->parse(body, (size_t)total);
    if (!parsed || !doc->root) {
      ESP_LOGW(TAG, "JSON parse failed (%d bytes): %.80s", total, body);
      return false;
    }

    weather::Report report{};
    const json_lite::Node *cur = doc->get(doc->root, "current");
    if (!cur) {
      ESP_LOGW(TAG, "response has no 'current' object");
      return false;
    }

    const char *curTime = doc->string(doc->get(cur, "time"), nullptr);
    int y = 2026, mo = 1, d = 1, hh = 12, mm = 0;
    if (!parseTime(curTime, y, mo, d, hh, mm)) {
      hh = 12;
      mm = 0;
    }

    app::Weather &w = report.current;
    const double temp = doc->numberOf(doc->get(cur, "temperature_2m"), NAN);
    if (!std::isfinite(temp)) {
      ESP_LOGW(TAG, "current temperature missing");
      return false;
    }
    w.tempC = (float)temp;
    const double rh = doc->numberOf(doc->get(cur, "relative_humidity_2m"), 60.0);
    w.humidity = (float)(rh / 100.0);
    const int wmo = doc->intOf(doc->get(cur, "weather_code"), 3);
    w.sky = skyFromWmo(wmo);
    w.wmoCode = wmo;
    w.windMps = (float)doc->numberOf(doc->get(cur, "wind_speed_10m"), 0.0);
    w.windFromDeg =
        (float)doc->numberOf(doc->get(cur, "wind_direction_10m"), 0.0);
    w.hour = hh;
    w.minute = mm;
    w.sunriseMin = 7 * 60 + 20;
    w.sunsetMin = 17 * 60 + 10;
    const int offsetSec =
        doc->intOf(doc->get(doc->root, "utc_offset_seconds"), 0);
    report.utcOffsetMin = offsetSec / 60;
    const json_lite::Node *daily = doc->get(doc->root, "daily");
    if (daily) {
      const int rise = timeOfDayMinutes(
          doc->string(doc->at(doc->get(daily, "sunrise"), 0), nullptr));
      const int set = timeOfDayMinutes(
          doc->string(doc->at(doc->get(daily, "sunset"), 0), nullptr));
      if (rise >= 0) w.sunriseMin = rise;
      if (set >= 0) w.sunsetMin = set;
    }
    w.valid = true;

    // Hourly: find the entry matching the current local hour.
    report.hourlyCount = 0;
    const json_lite::Node *hourly = doc->get(doc->root, "hourly");
    if (hourly) {
      const json_lite::Node *times = doc->get(hourly, "time");
      const json_lite::Node *temps = doc->get(hourly, "temperature_2m");
      const json_lite::Node *codes = doc->get(hourly, "weather_code");
      const int n = doc->size(times);
      int start = 0;
      if (curTime && std::strlen(curTime) >= 13) {
        for (int i = 0; i < n; i++) {
          const char *t = doc->string(doc->at(times, i), nullptr);
          if (t && !std::strncmp(t, curTime, 13)) {
            start = i;
            break;
          }
        }
      }
      for (int i = 0; i < weather::MAX_HOURLY && start + i < n; i++) {
        const char *t = doc->string(doc->at(times, start + i), nullptr);
        const double tt = doc->numberOf(doc->at(temps, start + i), NAN);
        const int code = doc->intOf(doc->at(codes, start + i), wmo);
        if (!t || !std::isfinite(tt)) break;
        int iy, imo, id, ih, imin;
        if (!parseTime(t, iy, imo, id, ih, imin)) break;
        weather::Hour &h = report.hourly[report.hourlyCount++];
        h.hour = ih;
        h.tempC = (float)tt;
        h.sky = skyFromWmo(code);
        h.wmoCode = code;
      }
    }
    if (report.hourlyCount == 0) {
      weather::Hour &h = report.hourly[0];
      h.hour = w.hour;
      h.tempC = w.tempC;
      h.sky = w.sky;
      h.wmoCode = w.wmoCode;
      report.hourlyCount = 1;
    }
    while (report.hourlyCount < weather::MAX_HOURLY) {
      weather::Hour &h = report.hourly[report.hourlyCount];
      const weather::Hour &last = report.hourly[report.hourlyCount - 1];
      h = last;
      h.hour = (last.hour + 1) % 24;
      report.hourlyCount++;
    }

    report.valid = true;
    report.fetchedAt = (int)(esp_timer_get_time() / 1000000LL);
    out = report;

    ESP_LOGI(TAG, "%.4f,%.4f: %d C, code %d -> %s, wind %.1f m/s from %.0f deg",
             (double)loc.latitude, (double)loc.longitude, (int)std::lround(w.tempC),
             wmo, app::skyName(w.sky), (double)w.windMps,
             (double)w.windFromDeg);
    return true;
  }

  int searchCities(const char *query, weather::GeoResult *out, int maxOut,
                   char *err, size_t errSize) const override {
    return weather_openmeteo::searchCities(query, out, maxOut, err, errSize);
  }

  bool geocode(const char *query, weather::GeoResult &out, char *err,
               size_t errSize) const override {
    return weather_openmeteo::geocode(query, out, err, errSize);
  }

};

weather::Provider *createProvider() {
  static OpenMeteoProvider provider;
  return &provider;
}

}  // namespace

const weather::ProviderDescriptor &descriptor() {
  static const weather::ProviderDescriptor desc = {"open-meteo",
                                                   &createProvider};
  return desc;
}

struct GeoCandidate {
  GeoResult geo;
  double score = 0;
};

bool appendCandidate(GeoCandidate *list, int &count, int cap,
                     const GeoCandidate &c) {
  for (int i = 0; i < count; i++) {
    if (std::fabs(list[i].geo.latitude - c.geo.latitude) < 0.05 &&
        std::fabs(list[i].geo.longitude - c.geo.longitude) < 0.05) {
      if (c.score > list[i].score) list[i] = c;
      return true;
    }
  }
  if (count >= cap) return false;
  list[count++] = c;
  return true;
}

// Queries one search string. Returns count added (0..limit), or -1 on error.
int geocodeQueryCandidates(const char *searchName, GeoCandidate *list,
                           int &count, int cap, char *err, size_t errSize) {
  char encoded[240];
  if (!urlEncode(searchName, encoded, sizeof(encoded))) {
    setError(err, errSize, "城市名称过长");
    return -1;
  }
  char url[448];
  const int n = std::snprintf(
      url, sizeof(url),
      "https://geocoding-api.open-meteo.com/v1/search"
      "?name=%s&count=10&language=zh&format=json",
      encoded);
  if (n < 0 || (size_t)n >= sizeof(url)) {
    setError(err, errSize, "城市名称过长");
    return -1;
  }

  constexpr int kMaxGeoBytes = 10240;
  LargeBuffer bodyBuf(kMaxGeoBytes);
  char *body = bodyBuf.data();
  if (!body) {
    setError(err, errSize, "内存不足，无法查询城市");
    return -1;
  }
  int total = 0;
  char why[128] = {};
  if (!httpsGet(url, body, kMaxGeoBytes, total, why, sizeof(why))) {
    setError(err, errSize, why[0] ? why : "城市查询失败，请检查网络后重试");
    return -1;
  }

  JsonDocument json;
  json_lite::Document *doc = json.doc;
  if (!doc) {
    setError(err, errSize, "内存不足，无法解析城市");
    return -1;
  }
  if (!doc->parse(body, (size_t)total) || !doc->root ||
      doc->root->type != json_lite::Node::OBJECT) {
    ESP_LOGW(TAG, "geocode JSON parse failed (%d bytes): %.120s", total, body);
    setError(err, errSize, "城市查询响应异常，请稍后重试");
    return -1;
  }
  const json_lite::Node *results = doc->get(doc->root, "results");
  const int cnt = results && results->type == json_lite::Node::ARRAY
                      ? doc->size(results)
                      : 0;
  int added = 0;
  for (int i = 0; i < cnt; i++) {
    const json_lite::Node *e = doc->at(results, i);
    if (!e || e->type != json_lite::Node::OBJECT) continue;
    const char *name = doc->string(doc->get(e, "name"), nullptr);
    const double lat = doc->numberOf(doc->get(e, "latitude"), NAN);
    const double lon = doc->numberOf(doc->get(e, "longitude"), NAN);
    if (!std::isfinite(lat) || !std::isfinite(lon) || lat < -90.0 || lat > 90.0 ||
        lon < -180.0 || lon > 180.0) {
      continue;
    }
    const char *admin1 = doc->string(doc->get(e, "admin1"), "");
    const char *fc = doc->string(doc->get(e, "feature_code"), "");
    const double pop = doc->numberOf(doc->get(e, "population"), 0);
    int tier = 120;
    if (std::strcmp(fc, "PPLC") == 0) {
      tier = 600;
    } else if (std::strcmp(fc, "PPLA") == 0) {
      tier = 450;
    } else if (std::strcmp(fc, "PPLA2") == 0) {
      tier = 380;
    } else if (std::strcmp(fc, "PPLA3") == 0) {
      tier = 320;
    } else if (std::strcmp(fc, "PPLA4") == 0) {
      tier = 150;
    } else if (std::strcmp(fc, "PPL") == 0) {
      tier = 100;
    }
    double bonus = pop > 0 ? pop / 20000.0 : 0.0;
    if (bonus > 2000.0) bonus = 2000.0;
    GeoCandidate c;
    copyUtf8(c.geo.name, sizeof(c.geo.name), (name && *name) ? name : searchName);
    copyUtf8(c.geo.admin1, sizeof(c.geo.admin1), admin1 ? admin1 : "");
    c.geo.latitude = (float)lat;
    c.geo.longitude = (float)lon;
    c.score = tier + bonus;
    if (appendCandidate(list, count, cap, c)) added++;
  }
  return added;
}

int searchCities(const char *query, GeoResult *out, int maxOut,
                 char *err, size_t errSize) {
  if (!query || !*query) {
    setError(err, errSize, "请输入城市名称");
    return -1;
  }
  if (!out || maxOut <= 0) return -1;

  GeoCandidate cands[16];
  int count = 0;
  char err1[128] = {};
  const int r1 = geocodeQueryCandidates(query, cands, count, 16, err1,
                                        sizeof(err1));

  // With language=zh, major cities like Changsha are indexed as "长沙市".
  // Also query "<input>市" so candidates include both the exact name and the
  // "市"-suffixed city entry, letting the user choose explicitly.
  bool canTryShi = false;
  const size_t qlen = std::strlen(query);
  if (qlen > 0 && qlen + 4 < 200) {
    const char *suffixes[] = {"市", "省", "县", "区", "州"};
    bool hasSuffix = false;
    for (const char *suf : suffixes) {
      const size_t sl = std::strlen(suf);
      if (qlen >= sl && std::memcmp(query + qlen - sl, suf, sl) == 0) {
        hasSuffix = true;
        break;
      }
    }
    canTryShi = !hasSuffix;
  }

  if (canTryShi && count < 16) {
    char queryShi[208];
    std::snprintf(queryShi, sizeof(queryShi), "%s市", query);
    char err2[128] = {};
    geocodeQueryCandidates(queryShi, cands, count, 16, err2, sizeof(err2));
  }

  if (count == 0 && r1 < 0) {
    setError(err, errSize, err1[0] ? err1 : "城市查询失败，请检查网络后重试");
    return -1;
  }

  // Sort descending by score (insertion sort on small list).
  for (int i = 1; i < count; i++) {
    GeoCandidate key = cands[i];
    int j = i - 1;
    while (j >= 0 && cands[j].score < key.score) {
      cands[j + 1] = cands[j];
      j--;
    }
    cands[j + 1] = key;
  }

  const int n = count < maxOut ? count : maxOut;
  for (int i = 0; i < n; i++) out[i] = cands[i].geo;
  return n;
}

bool geocode(const char *query, GeoResult &out, char *err, size_t errSize) {
  out = GeoResult{};
  const int n = searchCities(query, &out, 1, err, errSize);
  if (n < 1) {
    if (n == 0) setError(err, errSize, "未找到该城市，请尝试输入完整的中文城市名");
    return false;
  }
  ESP_LOGI(TAG, "geocode '%s' -> '%s' (%s), %.5f, %.5f", query, out.name,
           out.admin1, (double)out.latitude, (double)out.longitude);
  return out.name[0] != 0;
}

}  // namespace weather_openmeteo
