#ifndef NETWORK_HPP
#define NETWORK_HPP

// Wi-Fi provisioning + mDNS web portal + Aliyun SNTP + weather refresh task.
//
// Boot flow:
//   - boots in APSTA mode so the SoftAP "SnowGlobe-Setup" is reachable if the
//     station cannot connect; the SoftAP uses 192.168.7.0/24 (not
//     192.168.4.0/24) to avoid colliding with upstream captive portals / LANs.
//   - no stored credentials (or saved network unreachable) -> AP provisioning
//     page via http://192.168.7.1/ or http://snowglobe.local (mDNS on AP+STA).
//   - POST /api/provision tries the credentials in APSTA; on success saves
//     them to NVS and serves the city/weather dashboard over the LAN / mDNS
//     address. With CONFIG_SNOWGLOBE_WIFI_STA_ONLY=y the SoftAP is stopped on
//     success (STA-only + WIFI_PS_MIN_MODEM); with the option off (default,
//     e.g. test setups) the device stays in APSTA and the SoftAP remains up.
//   - POST /api/reprovision (station page button) clears the saved credentials
//     and returns to provisioning mode (re-enabling the SoftAP when it had
//     been turned off).
//   - on station connect: Aliyun SNTP starts, Open-Meteo weather refreshes in
//     the background and fills weather::cache for the HUD/globe.

#include <cstdint>

namespace net {

constexpr const char *HOSTNAME = "snowglobe";
constexpr const char *AP_SSID = "SnowGlobe-Setup";

struct Status {
  bool apActive = false;     // SoftAP running (provisioning; or always when STA_ONLY is off)
  bool stationMode = false;  // credentials accepted, station configured
  bool connected = false;
  bool connecting = false;
  bool timeSynced = false;
  char ip[16] = {};
  char ssid[33] = {};
  char lastError[96] = {};
  int rssi = 0;
};

// Start the network task. Call after nvs_flash_init().
bool init();

Status status();
const char *weatherProviderName();

// True while a blocking network operation (DNS/HTTP/TLS/geocoding) is running.
bool networkBusy();

// True once the device has joined a Wi-Fi network (station mode).
bool provisioned();
bool connected();
bool timeSynced();

// True when NVS has saved Wi-Fi credentials (boot starts with Connecting...
// screen instead of the provisioning URL page).
bool hasSavedCredentials();

// One-shot event for the app: true once the device is in AP provisioning mode
// (no credentials, or saved credentials failed to connect).
bool takeProvisionEvent();

// One-shot event for the app: true exactly once after the first successful
// station connection in this boot (switches the white URL page to the main scene).
bool takeConnectedEvent();

// One-shot event for the app: true after Wi-Fi credentials were cleared from
// the station page ("重新配网"), so the app returns to the white URL page.
bool takeReprovisionEvent();

// Ask the weather task to refresh all cities now.
void requestWeatherRefresh();

// Seconds since network init (for app-side timers if needed).
int64_t uptimeSeconds();

// Helpers for web feature modules that run blocking DNS/HTTP work:
// BusyGuard tells the board layer to render on one core while a blocking
// call is in flight; IoLock serializes getaddrinfo/HTTP with netTask.
struct BusyGuard {
  BusyGuard();
  ~BusyGuard();
};
struct IoLock {
  IoLock();
  ~IoLock();
};

}  // namespace net

#endif
