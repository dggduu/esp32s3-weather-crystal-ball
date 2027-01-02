#ifndef WEATHER_SERVICE_HPP
#define WEATHER_SERVICE_HPP

// Weather provider interface, registry and in-RAM forecast cache.
//
// Providers are registered like IMU drivers / models:
//   weather::registerProvider(my_provider::descriptor());
//   const weather::Provider *p = weather::activeProvider();
//   if (p) p->fetch({lat, lon}, report);
//
// Only the Kconfig-selected provider under components/drivers/net/<name>/ is compiled
// and registered (see choice SNOWGLOBE_WEATHER_PROVIDER); the network task
// uses activeProvider() to fetch reports into the cache, and the weather web
// page uses its optional geocoding methods. The provider is only available
// while the Weather feature is enabled; Snow-only / Disabled builds register
// none and activeProvider() returns nullptr.
//
// The network task fetches reports for the cities in city_store and puts
// them in this cache; the HUD and the globe read the cached reports without
// touching the network.

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "weather.hpp"

namespace weather {

struct Location {
  float latitude = 0.0f;
  float longitude = 0.0f;
};

// One geocoding candidate returned by a provider's city lookup.
struct GeoResult {
  char name[64] = {};
  char admin1[32] = {};  // province / first-level region for disambiguation
  float latitude = 0.0f;
  float longitude = 0.0f;
};

struct Hour {
  int hour = 0;          // local hour 0..23
  float tempC = 0.0f;
  app::Sky sky = app::Sky::Cloudy;
  int wmoCode = -1;      // raw provider weather code (-1 unknown)
};

constexpr int MAX_HOURLY = 4;

struct Report {
  bool valid = false;
  app::Weather current;
  Hour hourly[MAX_HOURLY] = {};
  int hourlyCount = 0;
  int fetchedAt = 0;  // esp_timer seconds when fetched (0 unknown)
  int utcOffsetMin = 0;  // city local time offset from UTC, from the API
};

// A concrete weather API backend (e.g. Open-Meteo under components/drivers/net/).
class Provider {
 public:
  virtual ~Provider() = default;
  virtual const char *name() const = 0;
  // Blocking network fetch. Fills `out` on success; returns false on any
  // network / TLS / parse error.
  virtual bool fetch(const Location &loc, Report &out) const = 0;

  // Optional city geocoding used by the weather web page ("查询候选" and
  // auto-matching cities added by name). Providers without a lookup may leave
  // these defaults: the page then reports that the active provider does not
  // support city search and users can still add cities with lat/lon.
  // Returns the number of candidates (0..maxOut, best first), or -1 on error.
  virtual int searchCities(const char *query, GeoResult *out, int maxOut,
                           char *err = nullptr, size_t errSize = 0) const {
    (void)query;
    (void)out;
    (void)maxOut;
    if (err && errSize) {
      std::snprintf(err, errSize, "当前天气来源不支持城市搜索");
    }
    return -1;
  }

  // Resolve a city name to the best candidate. Default: unsupported.
  virtual bool geocode(const char *query, GeoResult &out, char *err = nullptr,
                       size_t errSize = 0) const {
    (void)query;
    (void)out;
    if (err && errSize) {
      std::snprintf(err, errSize, "当前天气来源不支持城市搜索");
    }
    return false;
  }
};

using ProviderFactory = Provider *(*)();

struct ProviderDescriptor {
  const char *name;
  ProviderFactory create;
};

bool registerProvider(const ProviderDescriptor &desc);
int providerCount();
const ProviderDescriptor *providerAt(int index);
const Provider *findProvider(const char *name);
// First registered provider: the Kconfig-selected implementation compiled
// into this firmware. nullptr when no provider is compiled/registered
// (Snow-only / Weather disabled builds).
const Provider *activeProvider();
const char *activeProviderName();

// --- Cache ------------------------------------------------------------------
constexpr int MAX_CACHE_ENTRIES = 8;

bool cachePut(const char *cityId, const Report &report);
bool cacheGet(const char *cityId, Report &out);
uint32_t cacheRevision();
int cacheCount();
bool cacheAt(int index, char *outCityId, size_t outCityIdSize, Report &out);

}  // namespace weather

#endif
