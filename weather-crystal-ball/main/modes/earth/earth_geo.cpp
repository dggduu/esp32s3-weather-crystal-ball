#include "earth_geo.hpp"
#include "snow_log.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "json_lite.hpp"
#include "network.hpp"

namespace earth_geo {

namespace {

constexpr int kBodyCap = 4096;
constexpr const char *TAG = "earth_geo";

portMUX_TYPE sMux = portMUX_INITIALIZER_UNLOCKED;
Location sPending;
bool sHasPending = false;
bool sStarted = false;

struct BodyCtx {
  char *buf = nullptr;
  int cap = 0;
  int len = 0;
  bool overflow = false;
};

esp_err_t httpEvent(esp_http_client_event_t *evt) {
  auto *ctx = static_cast<BodyCtx *>(evt->user_data);
  if (evt->event_id == HTTP_EVENT_ON_DATA && ctx && evt->data && evt->data_len > 0) {
    const int room = ctx->cap - 1 - ctx->len;
    const int copy = evt->data_len < room ? evt->data_len : room;
    if (copy > 0) {
      std::memcpy(ctx->buf + ctx->len, evt->data, static_cast<size_t>(copy));
      ctx->len += copy;
      ctx->buf[ctx->len] = 0;
    }
    if (evt->data_len > copy) ctx->overflow = true;
  }
  return ESP_OK;
}

bool httpGet(const char *url, char *body, int cap, int &len) {
  len = 0;
  body[0] = 0;
  BodyCtx ctx{body, cap, 0, false};
  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.method = HTTP_METHOD_GET;
  cfg.timeout_ms = 8000;
  cfg.buffer_size = 1024;
  cfg.buffer_size_tx = 512;
  cfg.user_agent = "snowglobe-earth/1.0";
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.event_handler = httpEvent;
  cfg.user_data = &ctx;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) return false;
  esp_http_client_set_header(client, "Accept", "application/json");
  const int64_t t0 = esp_timer_get_time();
  const esp_err_t err = esp_http_client_perform(client);
  const int status = esp_http_client_get_status_code(client);
  esp_http_client_cleanup(client);
  if (err != ESP_OK || status != 200 || ctx.overflow || ctx.len <= 0) {
    SNOW_LOG("earth_geo: GET failed (%s, status %d, err %s)\n", url, status,
                esp_err_to_name(err));
    return false;
  }
  len = ctx.len;
  SNOW_LOG("earth_geo: GET %s -> %d bytes in %lld ms\n", url, len,
              (long long)((esp_timer_get_time() - t0) / 1000));
  return true;
}

void copyField(char *dst, size_t cap, const char *src) {
  if (!dst || cap == 0) return;
  std::snprintf(dst, cap, "%s", src ? src : "");
}

bool parseOffsetText(const char *text, int &minutes) {
  if (!text || !*text) return false;
  if (!std::strcmp(text, "Z") || !std::strcmp(text, "UTC") || !std::strcmp(text, "GMT")) {
    minutes = 0;
    return true;
  }
  int sign = 1;
  const char *p = text;
  if (!std::strncmp(p, "UTC", 3) || !std::strncmp(p, "GMT", 3)) p += 3;
  if (*p == '+' || *p == '-') {
    sign = (*p == '-') ? -1 : 1;
    p++;
  }
  int hh = 0, mm = 0;
  const int n = std::sscanf(p, "%2d:%2d", &hh, &mm);
  if (n < 2) {
    char digits[8] = {};
    size_t k = 0;
    for (const char *q = p; *q && k + 1 < sizeof(digits); ++q) {
      if (*q < '0' || *q > '9') return false;
      digits[k++] = *q;
    }
    if (k == 4) {
      hh = (digits[0] - '0') * 10 + (digits[1] - '0');
      mm = (digits[2] - '0') * 10 + (digits[3] - '0');
    } else if (k == 2) {
      hh = (digits[0] - '0') * 10 + (digits[1] - '0');
    } else {
      return false;
    }
  }
  if (hh > 14 || mm > 59) return false;
  minutes = sign * (hh * 60 + mm);
  return true;
}

bool parseIpApiCom(const json_lite::Document &doc, Location &out) {
  const json_lite::Node *root = doc.root;
  const char *status = doc.string(doc.get(root, "status"), "");
  if (std::strcmp(status, "success") != 0) return false;
  const double lat = doc.numberOf(doc.get(root, "lat"), NAN);
  const double lon = doc.numberOf(doc.get(root, "lon"), NAN);
  if (!std::isfinite(lat) || !std::isfinite(lon) || lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
  Location g;
  g.valid = true;
  g.lat = static_cast<float>(lat);
  g.lon = static_cast<float>(lon);
  copyField(g.city, sizeof(g.city), doc.string(doc.get(root, "city"), ""));
  copyField(g.country, sizeof(g.country), doc.string(doc.get(root, "country"), ""));
  copyField(g.timezoneId, sizeof(g.timezoneId), doc.string(doc.get(root, "timezone"), ""));
  const json_lite::Node *off = doc.get(root, "offset");
  if (off && off->type == json_lite::Node::NUMBER) {
    g.utcOffsetMin = static_cast<int>(std::lround(off->number / 60.0));
    g.hasOffset = true;
  }
  out = g;
  return true;
}

bool parseIpWhoIs(const json_lite::Document &doc, Location &out) {
  const json_lite::Node *root = doc.root;
  const json_lite::Node *ok = doc.get(root, "success");
  if (ok && ok->type == json_lite::Node::BOOL && !ok->boolean) return false;
  const double lat = doc.numberOf(doc.get(root, "latitude"), NAN);
  const double lon = doc.numberOf(doc.get(root, "longitude"), NAN);
  if (!std::isfinite(lat) || !std::isfinite(lon) || lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
  Location g;
  g.valid = true;
  g.lat = static_cast<float>(lat);
  g.lon = static_cast<float>(lon);
  copyField(g.city, sizeof(g.city), doc.string(doc.get(root, "city"), ""));
  copyField(g.country, sizeof(g.country), doc.string(doc.get(root, "country"), ""));
  const json_lite::Node *tz = doc.get(root, "timezone");
  if (tz && tz->type == json_lite::Node::OBJECT) {
    copyField(g.timezoneId, sizeof(g.timezoneId), doc.string(doc.get(tz, "id"), ""));
    const json_lite::Node *off = doc.get(tz, "offset");
    if (off && off->type == json_lite::Node::NUMBER) {
      g.utcOffsetMin = static_cast<int>(std::lround(off->number / 60.0));
      g.hasOffset = true;
    } else {
      int minutes = 0;
      if (parseOffsetText(doc.string(doc.get(tz, "utc"), ""), minutes)) {
        g.utcOffsetMin = minutes;
        g.hasOffset = true;
      }
    }
  }
  out = g;
  return true;
}

bool parseIpApiCo(const json_lite::Document &doc, Location &out) {
  const json_lite::Node *root = doc.root;
  const double lat = doc.numberOf(doc.get(root, "latitude"), NAN);
  const double lon = doc.numberOf(doc.get(root, "longitude"), NAN);
  if (!std::isfinite(lat) || !std::isfinite(lon) || lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
  Location g;
  g.valid = true;
  g.lat = static_cast<float>(lat);
  g.lon = static_cast<float>(lon);
  copyField(g.city, sizeof(g.city), doc.string(doc.get(root, "city"), ""));
  copyField(g.country, sizeof(g.country), doc.string(doc.get(root, "country_name"), ""));
  copyField(g.timezoneId, sizeof(g.timezoneId), doc.string(doc.get(root, "timezone"), ""));
  int minutes = 0;
  if (parseOffsetText(doc.string(doc.get(root, "utc_offset"), ""), minutes)) {
    g.utcOffsetMin = minutes;
    g.hasOffset = true;
  }
  out = g;
  return true;
}

bool fetchOnce(Location &out) {
  // Verbose-build diagnostic: this fetch used to run while internal RAM was
  // at its boot-time low (see geoTask), so log the headroom it starts with.
  SNOW_LOG("earth_geo: heap before fetch: internal free %u largest %u, "
           "PSRAM free %u largest %u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  char *body = static_cast<char *>(heap_caps_malloc(kBodyCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!body) body = static_cast<char *>(std::malloc(kBodyCap));
  void *docMem = heap_caps_malloc(sizeof(json_lite::Document), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!docMem) docMem = std::malloc(sizeof(json_lite::Document));
  if (!body || !docMem) {
    if (body) std::free(body);
    if (docMem) std::free(docMem);
    return false;
  }
  json_lite::Document *doc = new (docMem) json_lite::Document();

  struct Endpoint {
    const char *url;
    int kind;  // 0 ip-api, 1 ipwho, 2 ipapi.co
  };
  static const Endpoint kEndpoints[] = {
      {"http://ip-api.com/json/?fields=status,message,country,regionName,city,lat,lon,timezone,offset,query", 0},
      {"https://ipwho.is/", 1},
      {"https://ipapi.co/json/", 2},
  };

  bool ok = false;
  for (const Endpoint &ep : kEndpoints) {
    if (!net::connected()) break;
    int len = 0;
    if (!httpGet(ep.url, body, kBodyCap, len)) continue;
    doc->nodeCount = 0;
    doc->strUsed = 0;
    doc->root = nullptr;
    if (!doc->parse(body, static_cast<size_t>(len)) || !doc->root) {
      SNOW_LOG("earth_geo: JSON parse failed (%d bytes)\n", len);
      continue;
    }
    bool parsed = false;
    if (ep.kind == 0) parsed = parseIpApiCom(*doc, out);
    else if (ep.kind == 1) parsed = parseIpWhoIs(*doc, out);
    else parsed = parseIpApiCo(*doc, out);
    if (parsed) {
      ok = true;
      break;
    }
  }

  doc->~Document();
  std::free(docMem);
  std::free(body);
  return ok;
}

void geoTask(void *) {
  for (;;) {
    // The first fetch used to run immediately after Wi-Fi connects -- exactly
    // at the boot burst (SNTP, mDNS, httpd and the first weather refresh all
    // together). Internal RAM bottomed out there: lwIP failed to allocate its
    // 84-byte per-thread semaphore ("thread_sem_init: out of memory") and
    // netconn_gethostbyname_n crashed on the NULL. IP location is not
    // time-critical, so wait out the burst before the first HTTPS request.
    if (!net::connected() || net::uptimeSeconds() < 20) {
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }
    Location loc;
    bool ok = false;
    {
      net::BusyGuard busy;
      ok = fetchOnce(loc);
    }
    if (ok) {
      taskENTER_CRITICAL(&sMux);
      sPending = loc;
      sHasPending = true;
      taskEXIT_CRITICAL(&sMux);
      SNOW_LOG("earth_geo: IP location %s, %s (%.2f, %.2f) tz %s offset %+d min\n",
                  loc.city, loc.country, (double)loc.lat, (double)loc.lon,
                  loc.timezoneId, loc.utcOffsetMin);
      // One successful lookup is enough; the Earth stays on this location.
      vTaskDelete(nullptr);
      return;
    }
    vTaskDelay(pdMS_TO_TICKS(15000));
  }
}

}  // namespace

void start() {
  if (sStarted) return;
  sStarted = true;
  // 10 KiB from internal RAM right at the boot peak was part of why lwIP's
  // thread-semaphore allocation ran out of internal memory (see geoTask):
  // keep the stack in PSRAM like netTask / dnsTask, with an internal-stack
  // fallback if PSRAM is unavailable.
  constexpr uint32_t kGeoStackBytes = 10240;
  static StackType_t *s_stack = nullptr;
  static StaticTask_t s_tcb;
  s_stack = static_cast<StackType_t *>(heap_caps_aligned_alloc(
      16, kGeoStackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  TaskHandle_t handle = nullptr;
  if (s_stack) {
    handle = xTaskCreateStaticPinnedToCore(geoTask, "earth_geo", kGeoStackBytes,
                                           nullptr, 3, s_stack, &s_tcb, 1);
    if (handle == nullptr) {
      heap_caps_free(s_stack);
      s_stack = nullptr;
    }
  }
  if (handle == nullptr &&
      xTaskCreate(geoTask, "earth_geo", kGeoStackBytes, nullptr, 3,
                  nullptr) != pdPASS) {
    SNOW_LOG("earth_geo: task creation failed, using city_store fallback\n");
    sStarted = false;
  }
}

bool take(Location &out) {
  bool has = false;
  taskENTER_CRITICAL(&sMux);
  if (sHasPending) {
    out = sPending;
    sHasPending = false;
    has = true;
  }
  taskEXIT_CRITICAL(&sMux);
  return has;
}

}  // namespace earth_geo
