#ifndef WEATHER_OPENMETEO_HPP
#define WEATHER_OPENMETEO_HPP

// Open-Meteo weather provider (registered into weather::Provider registry).
// HTTPS via esp_http_client with the ESP-IDF certificate bundle.

#include <cstddef>

#include "weather_service.hpp"

namespace weather_openmeteo {

const weather::ProviderDescriptor &descriptor();

struct GeoResult {
  char name[64] = {};
  char admin1[32] = {};  // province / first-level region for disambiguation
  float latitude = 0.0f;
  float longitude = 0.0f;
};

// Search candidate locations for a name (Open-Meteo language=zh). Returns the
// number of candidates (0..maxOut, ordered best first), or -1 on network error.
int searchCities(const char *query, GeoResult *out, int maxOut,
                 char *err = nullptr, size_t errSize = 0);

// Resolve a city name to the best candidate. Returns false on failure.
bool geocode(const char *query, GeoResult &out, char *err = nullptr,
             size_t errSize = 0);

}  // namespace weather_openmeteo

#endif
