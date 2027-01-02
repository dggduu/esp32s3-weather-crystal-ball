#ifndef CITY_STORE_HPP
#define CITY_STORE_HPP

// City list persisted in NVS. Shared by the mDNS web portal (CRUD) and the
// HUD / network task. Max 8 cities, selected city drives the snowglobe weather.

#include <cstddef>
#include <cstdint>

namespace city {

constexpr int MAX_CITIES = 8;
constexpr int CITY_NAME_MAX = 40;

struct City {
  char id[12] = {};
  char name[CITY_NAME_MAX] = {};
  float latitude = 0.0f;
  float longitude = 0.0f;
};

struct Snapshot {
  int count = 0;
  City cities[MAX_CITIES] = {};
  int selected = 0;
  char selectedId[12] = {};
};

// Call once after nvs_flash_init(). Loads defaults when storage is empty.
bool init();
void snapshot(Snapshot &out);
uint32_t revision();

bool find(const char *id, City &out);
bool getSelected(City &out);
bool select(const char *id);

// CRUD. On failure writes a human-readable message to err (if provided).
bool add(const char *name, float latitude, float longitude, City &out,
         char *err = nullptr, size_t errSize = 0);
bool update(const char *id, const char *name, float latitude, float longitude,
            char *err = nullptr, size_t errSize = 0);
bool remove(const char *id, char *err = nullptr, size_t errSize = 0);

}  // namespace city

#endif
