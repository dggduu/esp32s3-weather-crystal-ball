#ifndef EARTH_GEO_HPP
#define EARTH_GEO_HPP

// Asynchronous IP geolocation for the Earth mode. A small worker task waits
// for Wi-Fi, queries public IP geolocation endpoints (ip-api.com first for
// plain HTTP, then ipwho.is / ipapi.co over HTTPS) and publishes the city /
// coordinates / UTC offset. The render loop only polls take().
namespace earth_geo {

struct Location {
  bool valid = false;
  char city[40] = {};
  char country[40] = {};
  char timezoneId[40] = {};
  float lat = 0.0f;
  float lon = 0.0f;
  int utcOffsetMin = 0;
  bool hasOffset = false;
};

// Start the worker once (safe to call repeatedly).
void start();

// Take the latest successful IP location (returns true once per result).
bool take(Location &out);

}  // namespace earth_geo

#endif  // EARTH_GEO_HPP
