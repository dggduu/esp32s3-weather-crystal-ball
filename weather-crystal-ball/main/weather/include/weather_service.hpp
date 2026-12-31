#ifndef WEATHER_SERVICE_HPP
#define WEATHER_SERVICE_HPP

// Weather provider interface, registry and in-RAM forecast cache.
//
// Providers are registered like IMU drivers / models:
//   weather::registerProvider(weather_openmeteo::descriptor());
//   const weather::Provider *p = weather::findProvider("open-meteo");
//   if (p) p->fetch({lat, lon}, report);
//
// The network task fetches reports for the cities in city_store and puts
// them in this cache; the HUD and the globe read the cached reports without
// touching the network.

#include <cstddef>
#include <cstdint>

#include "weather.hpp"

namespace weather {

struct Location {
  float latitude = 0.0f;
  float longitude = 0.0f;
};

struct Hour {
  int hour = 0;          // local hour 0..23
  float tempC = 0.0f;
  app::Sky sky = app::Sky::Cloudy;
  int wmoCode = -1;      // raw Open-Meteo WMO weather code (-1 unknown)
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

// A concrete weather API backend (Open-Meteo now; another API later).
class Provider {
 public:
  virtual ~Provider() = default;
  virtual const char *name() const = 0;
  // Blocking network fetch. Fills `out` on success; returns false on any
  // network / TLS / parse error.
  virtual bool fetch(const Location &loc, Report &out) const = 0;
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

// --- Cache ------------------------------------------------------------------
constexpr int MAX_CACHE_ENTRIES = 8;

bool cachePut(const char *cityId, const Report &report);
bool cacheGet(const char *cityId, Report &out);
uint32_t cacheRevision();
int cacheCount();
bool cacheAt(int index, char *outCityId, size_t outCityIdSize, Report &out);

}  // namespace weather

#endif
