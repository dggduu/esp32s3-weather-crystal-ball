// Network stack for the snowglobe device:
//   - AP + mDNS provisioning portal (Element Plus style page)
//   - station mode mDNS weather/city CRUD dashboard
//   - Aliyun SNTP time sync
//   - Open-Meteo HTTPS weather refresh into weather::cache

#include "network.hpp"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <ctime>
#include <new>
#include <sys/time.h>

#include "city_store.hpp"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "json_lite.hpp"
#include "lwip/dns.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
#include "mdns.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "web.hpp"
#include "weather_service.hpp"

#include "features.hpp"

namespace net {
namespace {

const char *TAG = "NET";
const char *TAG_HTTP = "NET_HTTP";
const char *TAG_WIFI = "NET_WIFI";

// SoftAP uses 192.168.7.0/24 instead of the ESP-IDF default 192.168.4.0/24:
// many upstream captive portals / LANs use 192.168.4.1, which would collide
// with the SoftAP address and shadow the upstream portal while in APSTA mode.
constexpr const char *kApIp = "192.168.7.1";
constexpr uint32_t kApIpHost = 0xC0A80701u;
// SoftAP subnet 192.168.7.0/24 (host byte order, masked).
constexpr uint32_t kApSubnetHost = 0xC0A80700u;
constexpr uint32_t kWeatherPeriodS = 300;
constexpr uint32_t kNetTaskStack = 20480;
constexpr uint32_t kDnsTaskStack = 2560;  // captive DNS: lwIP socket only, no flash
constexpr uint32_t kHttpdStack = 20480;  // city lookup runs HTTPS inline here

constexpr int kEvtGotIp = BIT0;
constexpr int kEvtFail = BIT1;
constexpr int kEvtStaStart = BIT2;
constexpr int kEvtApStart = BIT3;

struct State {
  bool apActive = false;
  bool stationMode = false;
  bool connected = false;
  bool connecting = false;
  bool timeSynced = false;
  bool wifiStarted = false;
  char ip[16] = {};
  char ssid[33] = {};
  char lastError[96] = {};
  int rssi = 0;
};

State g_state;
SemaphoreHandle_t g_stateMux = nullptr;
SemaphoreHandle_t g_reqMux = nullptr;
// Serializes external DNS + HTTP requests between netTask (weather/time) and
// the httpd task (city geocoding), avoiding concurrent getaddrinfo races.
SemaphoreHandle_t g_netIoMux = nullptr;
EventGroupHandle_t g_evt = nullptr;
TaskHandle_t g_netTask = nullptr;
esp_netif_t *g_staNetif = nullptr;
esp_netif_t *g_apNetif = nullptr;
// Static TCB + PSRAM stack for the network task (frees 20 KB internal RAM).
StaticTask_t s_netTaskTcb;
StackType_t *s_netTaskStack = nullptr;
// Same for the captive-portal DNS task: it only serves lwIP UDP sockets and
// never touches flash, so its stack can live in PSRAM too.
StaticTask_t s_dnsTaskTcb;
StackType_t *s_dnsTaskStack = nullptr;
std::atomic<bool> g_trialActive{false};
std::atomic<bool> g_mdnsReady{false};
void announceApMdns();
void announceStationMdns();
#if CONFIG_SNOWGLOBE_FEATURE_TIME
void startSntp();
#endif
std::atomic<bool> g_everConnected{false};
std::atomic<bool> g_connectedPending{false};
std::atomic<bool> g_refreshRequested{false};
#if CONFIG_SNOWGLOBE_FEATURE_TIME
// Set from the SNTP callback (lwIP tcpip task, small stack); consumed by netTask.
std::atomic<bool> g_sntpSyncedFlag{false};
#endif
// 0 = not checked, 1 = DNS resolves public hosts, 2 = DNS unusable (portal).
std::atomic<int> g_dnsState{0};
// When DNS was hijacked/unusable, re-probe periodically so a later recovery
// (portal login, hotspot DNS flapping) is picked up without reconnecting.
int64_t g_dnsProbeNextUs = 0;
std::atomic<bool> g_portalProbed{false};
std::atomic<bool> g_reprovisionReq{false};
std::atomic<bool> g_reprovisionEvent{false};
std::atomic<bool> g_provisionEvent{false};
// >0 while a blocking network operation (DNS/HTTP/TLS/geocoding) runs; the
// board layer then renders on one core so netTask (higher priority) can use
// the other core without freezing the animation.
std::atomic<int> g_netBusyCount{0};
// Router-provided DNS and gateway (network order). DNS always uses the router
// resolver / gateway forwarding, never external public DNS servers.
uint32_t g_routerDnsMain = 0;
uint32_t g_routerDnsBackup = 0;
uint32_t g_routerGw = 0;
#if CONFIG_SNOWGLOBE_FEATURE_TIME
bool g_sntpStarted = false;
#endif
std::atomic<int64_t> g_startUs{0};
int64_t g_connectedAtUs = 0;
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
int64_t g_weatherRetryUs = 0;
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIME
int64_t g_httpTimeNextUs = 0;
// Written by the Wi-Fi event task (GOT_IP) and by netTask: atomic because a
// 64-bit store/load is not atomic on the 32-bit bus.
std::atomic<int64_t> g_sntpRestartUs{0};
#endif
// Station IPv4 address as stored in lwIP (network order), 0 when not connected.
std::atomic<uint32_t> g_staIp{0};

char g_reqSsid[33] = {};
char g_reqPass[65] = {};
bool g_reqPending = false;

struct SharedView {
  State s;
};
SharedView snapshotState() {
  SharedView v;
  if (g_stateMux) {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    v.s = g_state;
    xSemaphoreGive(g_stateMux);
  }
  return v;
}

template <typename F>
void mutateState(F &&fn) {
  if (!g_stateMux) return;
  xSemaphoreTake(g_stateMux, portMAX_DELAY);
  fn(g_state);
  xSemaphoreGive(g_stateMux);
}


struct NetBusyGuard {
  NetBusyGuard() { g_netBusyCount.fetch_add(1); }
  ~NetBusyGuard() { g_netBusyCount.fetch_sub(1); }
};

struct NetIoLock {
  NetIoLock() {
    if (g_netIoMux) xSemaphoreTake(g_netIoMux, portMAX_DELAY);
  }
  ~NetIoLock() {
    if (g_netIoMux) xSemaphoreGive(g_netIoMux);
  }
};

void logState() {
  const State s = snapshotState().s;
  ESP_LOGI(TAG, "state: station=%d connected=%d ap=%d ip=%s ssid=%s err='%s'",
           (int)s.stationMode, (int)s.connected, (int)s.apActive, s.ip, s.ssid,
           s.lastError);
}

void configureDiagnosticLogs() {
#if CONFIG_SNOWGLOBE_SERIAL_LOGS_QUIET
  // Quiet release build: keep every tag (including these) silent.
  return;
#endif
  // Keep INFO as the runtime level. Wi-Fi / lwIP / esp-tls DEBUG logging over
  // the 115200 UART floods the console and starves SNTP and TLS handshakes
  // (the blocking console writes delay packets and trigger timeouts). Individual
  // tags can still be raised at runtime with `esp_log_level_set` when debugging.
  esp_log_level_set("NET", ESP_LOG_INFO);
  esp_log_level_set("NET_WIFI", ESP_LOG_INFO);
  esp_log_level_set("NET_HTTP", ESP_LOG_INFO);
  esp_log_level_set("WEATHER_OM", ESP_LOG_INFO);
}

// --- NVS credentials ---------------------------------------------------------
bool loadWifiCreds(char *ssid, size_t ssidSize, char *pass,
                   size_t passSize) {
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open("wifi", NVS_READONLY, &h);
  if (err != ESP_OK) {
    ESP_LOGD(TAG, "NVS open (wifi) failed: %s", esp_err_to_name(err));
    return false;
  }
  char s[33] = {};
  char p[65] = {};
  size_t sl = sizeof(s), pl = sizeof(p);
  const esp_err_t e1 = nvs_get_str(h, "ssid", s, &sl);
  const esp_err_t e2 = nvs_get_str(h, "pass", p, &pl);
  nvs_close(h);
  if (e1 != ESP_OK || e2 != ESP_OK || !s[0]) {
    ESP_LOGI(TAG, "NVS Wi-Fi credentials not present (ssid=%s pass=%s)",
             esp_err_to_name(e1), esp_err_to_name(e2));
    return false;
  }
  std::snprintf(ssid, ssidSize, "%s", s);
  std::snprintf(pass, passSize, "%s", p);
  ESP_LOGI(TAG, "NVS Wi-Fi credentials loaded for '%s'", ssid);
  return true;
}

bool saveWifiCreds(const char *ssid, const char *pass) {
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open("wifi", NVS_READWRITE, &h);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "NVS open failed: %s", esp_err_to_name(err));
    return false;
  }
  err = nvs_set_str(h, "ssid", ssid);
  if (err == ESP_OK) err = nvs_set_str(h, "pass", pass);
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "NVS save Wi-Fi credentials failed: %s",
             esp_err_to_name(err));
    return false;
  }
  ESP_LOGI(TAG, "Wi-Fi credentials saved to NVS for '%s'", ssid);
  return true;
}

// NVS reads and commits disable flash caches and assert that the calling
// task's stack is in internal RAM. netTask runs on a PSRAM stack, so both
// credential loading and saving are delegated to short-lived internal tasks.
struct CredsArgs {
  char ssid[33];
  char pass[65];
  SemaphoreHandle_t done;
  bool ok;
};

// Static in internal RAM: the helper must not read flash/PSRAM-backed data
// while NVS has caches disabled during a flash operation.
CredsArgs s_credsArgs;

void loadCredsTask(void *arg) {
  auto *a = (CredsArgs *)arg;
  const SemaphoreHandle_t done = a->done;
  a->ok = loadWifiCreds(a->ssid, sizeof(a->ssid), a->pass, sizeof(a->pass));
  xSemaphoreGive(done);
  vTaskDelete(nullptr);
}

void saveCredsTask(void *arg) {
  auto *a = (CredsArgs *)arg;
  char ssid[33];
  char pass[65];
  std::memcpy(ssid, a->ssid, sizeof(ssid));
  std::memcpy(pass, a->pass, sizeof(pass));
  const SemaphoreHandle_t done = a->done;
  a->ok = saveWifiCreds(ssid, pass);
  xSemaphoreGive(done);
  vTaskDelete(nullptr);
}

bool loadWifiCredsOffStack(char *ssid, size_t ssidSize, char *pass,
                           size_t passSize) {
  std::memset(s_credsArgs.ssid, 0, sizeof(s_credsArgs.ssid));
  std::memset(s_credsArgs.pass, 0, sizeof(s_credsArgs.pass));
  s_credsArgs.ok = false;
  s_credsArgs.done = xSemaphoreCreateBinary();
  if (!s_credsArgs.done) return false;
  if (xTaskCreate(loadCredsTask, "nvs_load", 3072, &s_credsArgs, 2, nullptr) !=
      pdPASS) {
    vSemaphoreDelete(s_credsArgs.done);
    s_credsArgs.done = nullptr;
    return false;
  }
  xSemaphoreTake(s_credsArgs.done, portMAX_DELAY);
  vSemaphoreDelete(s_credsArgs.done);
  s_credsArgs.done = nullptr;
  if (!s_credsArgs.ok) return false;
  std::snprintf(ssid, ssidSize, "%s", s_credsArgs.ssid);
  std::snprintf(pass, passSize, "%s", s_credsArgs.pass);
  return true;
}

bool saveWifiCredsOffStack(const char *ssid, const char *pass) {
  std::snprintf(s_credsArgs.ssid, sizeof(s_credsArgs.ssid), "%s",
                ssid ? ssid : "");
  std::snprintf(s_credsArgs.pass, sizeof(s_credsArgs.pass), "%s",
                pass ? pass : "");
  s_credsArgs.ok = false;
  s_credsArgs.done = xSemaphoreCreateBinary();
  if (!s_credsArgs.done) return false;
  if (xTaskCreate(saveCredsTask, "nvs_save", 3072, &s_credsArgs, 2, nullptr) !=
      pdPASS) {
    vSemaphoreDelete(s_credsArgs.done);
    s_credsArgs.done = nullptr;
    return false;
  }
  xSemaphoreTake(s_credsArgs.done, portMAX_DELAY);
  vSemaphoreDelete(s_credsArgs.done);
  s_credsArgs.done = nullptr;
  return s_credsArgs.ok;
}

bool clearWifiCreds() {
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open("wifi", NVS_READWRITE, &h);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "NVS open (wifi) for clear failed: %s", esp_err_to_name(err));
    return err == ESP_ERR_NVS_NOT_FOUND;  // nothing stored
  }
  err = nvs_erase_all(h);
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "NVS clear Wi-Fi credentials failed: %s",
             esp_err_to_name(err));
    return false;
  }
  ESP_LOGI(TAG, "Wi-Fi credentials cleared from NVS");
  return true;
}

void clearCredsTask(void *arg) {
  auto *a = (CredsArgs *)arg;
  const SemaphoreHandle_t done = a->done;
  a->ok = clearWifiCreds();
  xSemaphoreGive(done);
  vTaskDelete(nullptr);
}

bool clearWifiCredsOffStack() {
  s_credsArgs.ok = false;
  s_credsArgs.done = xSemaphoreCreateBinary();
  if (!s_credsArgs.done) return false;
  if (xTaskCreate(clearCredsTask, "nvs_clear", 3072, &s_credsArgs, 2,
                  nullptr) != pdPASS) {
    vSemaphoreDelete(s_credsArgs.done);
    s_credsArgs.done = nullptr;
    return false;
  }
  xSemaphoreTake(s_credsArgs.done, portMAX_DELAY);
  vSemaphoreDelete(s_credsArgs.done);
  s_credsArgs.done = nullptr;
  return s_credsArgs.ok;
}

// --- Station DNS forwarding --------------------------------------------------

// A router-advertised DNS server inside our SoftAP subnet 192.168.7.0/24 is
// unusable: lwIP would hand the query to the local captive DNS (which answers
// every name with the SoftAP IP), so SNTP/weather/HTTP would talk to the ESP32
// itself and never reach the internet.
bool dnsServerUsable(const esp_netif_dns_info_t &dns) {
  if (dns.ip.type != ESP_IPADDR_TYPE_V4) return false;
  const uint32_t addr = dns.ip.u_addr.ip4.addr;
  if (addr == 0) return false;
  return (ntohl(addr) & 0xFFFFFF00u) != kApSubnetHost;
}

const char *ip4ToStr(uint32_t addrNetOrder, char *buf, size_t cap) {
  const uint8_t *b = (const uint8_t *)&addrNetOrder;
  std::snprintf(buf, cap, "%u.%u.%u.%u", (unsigned)b[0], (unsigned)b[1],
                (unsigned)b[2], (unsigned)b[3]);
  return buf;
}

void logStationDns(const char *why) {
  if (!g_staNetif) return;
  esp_netif_dns_info_t mainDns = {}, backupDns = {}, fallbackDns = {};
  esp_netif_get_dns_info(g_staNetif, ESP_NETIF_DNS_MAIN, &mainDns);
  esp_netif_get_dns_info(g_staNetif, ESP_NETIF_DNS_BACKUP, &backupDns);
  esp_netif_get_dns_info(g_staNetif, ESP_NETIF_DNS_FALLBACK, &fallbackDns);
  char a[16], b[16], c[16];
  ESP_LOGI(TAG, "station DNS (%s): main=%s backup=%s fallback=%s", why,
           ip4ToStr(mainDns.ip.u_addr.ip4.addr, a, sizeof(a)),
           ip4ToStr(backupDns.ip.u_addr.ip4.addr, b, sizeof(b)),
           ip4ToStr(fallbackDns.ip.u_addr.ip4.addr, c, sizeof(c)));
}

void flushDnsCacheTask(void *) { dns_clear_cache(); }

void flushDnsCache() {
  if (tcpip_callback_with_block(flushDnsCacheTask, nullptr, 1) != ERR_OK) {
    ESP_LOGW(TAG, "dns cache flush failed");
  }
}

void writeDnsAddr(esp_netif_dns_type_t type, uint32_t addrNetOrder) {
  if (!g_staNetif || addrNetOrder == 0) return;
  esp_netif_dns_info_t info = {};
  info.ip.type = ESP_IPADDR_TYPE_V4;
  info.ip.u_addr.ip4.addr = addrNetOrder;
  esp_netif_set_dns_info(g_staNetif, type, &info);
}

uint32_t readDnsAddr(esp_netif_dns_type_t type) {
  if (!g_staNetif) return 0;
  esp_netif_dns_info_t info = {};
  if (esp_netif_get_dns_info(g_staNetif, type, &info) != ESP_OK) return 0;
  if (info.ip.type != ESP_IPADDR_TYPE_V4) return 0;
  return info.ip.u_addr.ip4.addr;
}

// DNS forwarding only: queries are sent to the router's DNS relay (or gateway),
// which forwards them upstream. External resolvers are unreachable on this
// network (UDP 53 / raw-IP DoH blocked), so never override with public IPs.
void applyForwardingDns(bool forceFlush) {
  if (!g_staNetif) return;
  uint32_t mainAddr = g_routerDnsMain != 0 ? g_routerDnsMain : g_routerGw;
  if (mainAddr == 0) mainAddr = readDnsAddr(ESP_NETIF_DNS_MAIN);
  if (mainAddr == 0) return;

  uint32_t backupAddr = 0;
  if (g_routerDnsBackup != 0 && g_routerDnsBackup != mainAddr) {
    backupAddr = g_routerDnsBackup;
  } else if (g_routerGw != 0 && g_routerGw != mainAddr) {
    backupAddr = g_routerGw;
  } else {
    backupAddr = mainAddr;
  }

  bool changed = false;
  if (readDnsAddr(ESP_NETIF_DNS_MAIN) != mainAddr) {
    writeDnsAddr(ESP_NETIF_DNS_MAIN, mainAddr);
    changed = true;
  }
  if (readDnsAddr(ESP_NETIF_DNS_BACKUP) != backupAddr) {
    writeDnsAddr(ESP_NETIF_DNS_BACKUP, backupAddr);
    changed = true;
  }
  if (readDnsAddr(ESP_NETIF_DNS_FALLBACK) != backupAddr) {
    writeDnsAddr(ESP_NETIF_DNS_FALLBACK, backupAddr);
    changed = true;
  }
  if (changed) logStationDns("forwarding DNS applied");
  if (changed || forceFlush) flushDnsCache();
}

void restoreRouterDns() { applyForwardingDns(true); }

void ensureStationDns() { applyForwardingDns(false); }

// True when an address is not a usable remote IPv4 host (0.0.0.0, loopback,
// our SoftAP or our own station address). Seeing this from a DNS lookup means
// the query was hijacked to the device itself.
// A public hostname must resolve to a public unicast IPv4 address. Private /
// loopback / link-local / CGNAT / multicast answers mean the DNS was hijacked
// (captive portal or broken router resolver).
bool isSuspiciousDnsIp(uint32_t addrNetOrder) {
  const uint32_t h = ntohl(addrNetOrder);
  const uint8_t a = (uint8_t)(h >> 24);
  const uint8_t b = (uint8_t)(h >> 16);
  if (a == 0 || a == 10 || a == 127) return true;
  if (a == 172 && b >= 16 && b <= 31) return true;
  if (a == 192 && b == 168) return true;
  if (a == 169 && b == 254) return true;
  if (a == 100 && b >= 64 && b <= 127) return true;  // CGNAT
  if (a >= 224) return true;
  const uint32_t sta = g_staIp.load();
  if (sta != 0 && addrNetOrder == sta) return true;
  if (h == kApIpHost) return true;
  return false;
}

int resolveIpv4(const char *host, uint32_t &outAddr) {
  outAddr = 0;
  struct addrinfo hints = {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = nullptr;
  const int r = getaddrinfo(host, nullptr, &hints, &res);
  if (r != 0 || !res) {
    if (res) freeaddrinfo(res);
    return 0;
  }
  const auto *sin = (const struct sockaddr_in *)res->ai_addr;
  outAddr = sin->sin_addr.s_addr;
  freeaddrinfo(res);
  return 1;
}

void setPortalWarning(bool portal) {
  mutateState([&](State &s) {
    if (portal) {
      if (std::strstr(s.lastError, "强制门户") == nullptr) {
        std::snprintf(s.lastError, sizeof(s.lastError),
                      "网络需要网页认证（强制门户），请先登录该 Wi-Fi");
      }
    } else if (std::strstr(s.lastError, "强制门户") != nullptr) {
      s.lastError[0] = 0;
    }
  });
}

// --- WiFi event handling -----------------------------------------------------

void onWifiEvent(void *, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT) {
    switch (id) {
      case WIFI_EVENT_STA_START:
        if (g_evt) xEventGroupSetBits(g_evt, kEvtStaStart);
        break;
      case WIFI_EVENT_AP_START:
        mutateState([&](State &s) {
          s.apActive = true;
        });
        if (g_evt) xEventGroupSetBits(g_evt, kEvtApStart);
        ESP_LOGI(TAG_WIFI, "SoftAP started, ssid '%s'", AP_SSID);
        announceApMdns();
        break;
      case WIFI_EVENT_AP_STOP:
        mutateState([&](State &s) {
          s.apActive = false;
        });
        break;
      case WIFI_EVENT_STA_CONNECTED: {
        auto *ev = (wifi_event_sta_connected_t *)data;
        ESP_LOGI(TAG_WIFI, "connected to SSID '%.*s' channel %d",
                 (int)ev->ssid_len, (const char *)ev->ssid, ev->channel);
        mutateState([&](State &s) {
          s.rssi = 0;
        });
        break;
      }
      case WIFI_EVENT_STA_DISCONNECTED: {
        auto *ev = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG_WIFI, "disconnected, reason %d", (int)ev->reason);
        g_staIp.store(0);
        g_dnsState.store(0);
        g_portalProbed.store(false);
        mutateState([&](State &s) {
          s.connected = false;
          s.rssi = 0;
        });
        if (g_trialActive.load() && g_evt) {
          xEventGroupSetBits(g_evt, kEvtFail);
        }
        break;
      }
      case WIFI_EVENT_AP_STACONNECTED:
        ESP_LOGI(TAG_WIFI, "client joined SoftAP");
        break;
      case WIFI_EVENT_AP_STADISCONNECTED:
        ESP_LOGI(TAG_WIFI, "client left SoftAP");
        break;
      default:
        break;
    }
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    auto *ev = (ip_event_got_ip_t *)data;
    char ip[16];
    std::snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ev->ip_info.ip));
    ESP_LOGI(TAG_WIFI, "got IP %s", ip);
    g_staIp.store(ev->ip_info.ip.addr);
#if CONFIG_SNOWGLOBE_FEATURE_TIME
    g_sntpSyncedFlag.store(false);
    g_sntpRestartUs.store(esp_timer_get_time() + 45000000LL);
#endif
    g_dnsState.store(0);
    g_portalProbed.store(false);
    g_reprovisionEvent.store(false);
    esp_netif_dns_info_t routerDns = {};
    if (esp_netif_get_dns_info(g_staNetif, ESP_NETIF_DNS_MAIN, &routerDns) ==
            ESP_OK &&
        dnsServerUsable(routerDns)) {
      g_routerDnsMain = routerDns.ip.u_addr.ip4.addr;
    } else {
      g_routerDnsMain = 0;
    }
    esp_netif_dns_info_t routerDnsBak = {};
    if (esp_netif_get_dns_info(g_staNetif, ESP_NETIF_DNS_BACKUP, &routerDnsBak) ==
            ESP_OK &&
        dnsServerUsable(routerDnsBak)) {
      g_routerDnsBackup = routerDnsBak.ip.u_addr.ip4.addr;
    } else {
      g_routerDnsBackup = 0;
    }
    g_routerGw = ev->ip_info.gw.addr;
    ensureStationDns();
    logStationDns("got IP");
    mutateState([&](State &s) {
      s.connected = true;
      s.connecting = false;
      s.rssi = 0;
      std::snprintf(s.ip, sizeof(s.ip), "%s", ip);
    });
    if (g_evt) xEventGroupSetBits(g_evt, kEvtGotIp);
    // SNTP is started from netTask (never block the Wi-Fi event task in DNS).
    g_refreshRequested.store(true);
    announceStationMdns();
  }
}

// --- Time sync ---------------------------------------------------------------
#if CONFIG_SNOWGLOBE_FEATURE_TIME
void markTimeSynced(const char *source) {
  mutateState([&](State &s) {
    s.timeSynced = true;
  });
  const std::time_t now = std::time(nullptr);
  std::tm tm = {};
  localtime_r(&now, &tm);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  ESP_LOGI(TAG, "time synced via %s: %s (CST-8)", source, buf);
  setPortalWarning(false);
  g_refreshRequested.store(true);
}

void onTimeSync(struct timeval *) {
  // Runs in the lwIP tcpip task (CONFIG_LWIP_TCPIP_TASK_STACK_SIZE=3072).
  // Only set a flag here; netTask performs the state update and logging.
  g_sntpSyncedFlag.store(true);
}

void startSntp() {
  if (g_sntpStarted) return;
  g_sntpStarted = true;
  g_sntpSyncedFlag.store(false);
  setenv("TZ", "CST-8", 1);
  tzset();
  // Pick SNTP servers via the router DNS forwarder, skipping names hijacked to
  // private IPs. Pass resolved IP strings (static storage for lwIP lifetime).
  static const char *kCandidates[] = {
      "ntp.aliyun.com", "ntp1.aliyun.com", "cn.pool.ntp.org",
      "pool.ntp.org", "time.cloudflare.com"};
  static char s_server0[16] = {};
  static char s_server1[16] = {};
  for (const char *cand : kCandidates) {
    uint32_t ip = 0;
    if (resolveIpv4(cand, ip) != 1 || isSuspiciousDnsIp(ip)) continue;
    if (s_server0[0] == 0) {
      ip4ToStr(ip, s_server0, sizeof(s_server0));
    } else {
      ip4ToStr(ip, s_server1, sizeof(s_server1));
      break;
    }
  }
  if (s_server0[0] == 0) {
    std::snprintf(s_server0, sizeof(s_server0), "pool.ntp.org");
  }
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, s_server0);
#if defined(CONFIG_LWIP_SNTP_MAX_SERVERS) && CONFIG_LWIP_SNTP_MAX_SERVERS > 1
  if (s_server1[0]) esp_sntp_setservername(1, s_server1);
#endif
  sntp_set_time_sync_notification_cb(onTimeSync);
  esp_sntp_init();
  ESP_LOGI(TAG, "SNTP started via router-DNS resolved servers: %s, %s",
           s_server0, s_server1[0] ? s_server1 : "-");
}

bool parseHttpDate(const char *s, std::time_t &out) {
  if (!s) return false;
  char wday[4] = {};
  char mon[4] = {};
  int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
  if (std::sscanf(s, "%3[^,], %d %3s %d %d:%d:%d", wday, &day, mon, &year,
                  &hh, &mm, &ss) != 7) {
    return false;
  }
  static const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int mo = 0;
  for (int i = 0; i < 12; i++) {
    if (strcasecmp(mon, kMonths[i]) == 0) {
      mo = i + 1;
      break;
    }
  }
  if (mo < 1 || day < 1 || day > 31 || hh > 23 || mm > 59 || ss > 60) {
    return false;
  }
  // Howard Hinnant's civil-to-days algorithm (UTC, no TZ mutation needed).
  const int64_t y = (int64_t)year - (mo <= 2 ? 1 : 0);
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy =
      (unsigned)((153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + day - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = era * 146097 + (int64_t)doe - 719468;
  out = (std::time_t)(days * 86400 + hh * 3600 + mm * 60 + ss);
  return year >= 2024;
}

struct HttpDateCtx {
  char date[64] = {};
  bool got = false;
};

esp_err_t httpDateEventHandler(esp_http_client_event_t *evt) {
  if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key &&
      evt->header_value && strcasecmp(evt->header_key, "Date") == 0) {
    auto *ctx = (HttpDateCtx *)evt->user_data;
    if (ctx) {
      std::snprintf(ctx->date, sizeof(ctx->date), "%s", evt->header_value);
      ctx->got = true;
    }
  }
  return ESP_OK;
}

bool syncTimeViaHttp() {
  NetIoLock ioLock;
  NetBusyGuard busy;
  static const struct {
    const char *url;
    const char *host;
  } kUrls[] = {
      // api.open-meteo.com resolves cleanly through router DNS even on networks
      // that hijack baidu/aliyun/qq, and serves plain HTTP with a Date header.
      {"http://api.open-meteo.com/", "api.open-meteo.com"},
      {"http://www.qq.com/", "www.qq.com"},
      {"http://www.aliyun.com/", "www.aliyun.com"},
      {"http://www.baidu.com/", "www.baidu.com"},
  };
  for (const auto &entry : kUrls) {
    uint32_t ip = 0;
    char ipbuf[16];
    if (resolveIpv4(entry.host, ip) == 1) {
      ESP_LOGI(TAG, "HTTP time DNS %s -> %s", entry.host,
               ip4ToStr(ip, ipbuf, sizeof(ipbuf)));
      if (isSuspiciousDnsIp(ip)) {
        ESP_LOGW(TAG, "HTTP time skip %s (DNS hijacked to %s)", entry.host,
                 ip4ToStr(ip, ipbuf, sizeof(ipbuf)));
        continue;
      }
    } else {
      ESP_LOGW(TAG, "HTTP time DNS %s failed", entry.host);
    }
    HttpDateCtx ctx;
    esp_http_client_config_t cfg = {};
    cfg.url = entry.url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = 3000;
    cfg.buffer_size = 512;
    cfg.buffer_size_tx = 256;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = httpDateEventHandler;
    cfg.user_data = &ctx;
    cfg.user_agent = "snowglobe-esp32/1.0";

    ESP_LOGI(TAG, "HTTP time sync: GET %s", entry.url);
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
      ESP_LOGW(TAG, "HTTP time client init failed");
      continue;
    }
    esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK) {
      const int64_t hdr = esp_http_client_fetch_headers(client);
      ESP_LOGI(TAG, "HTTP time response status %d headers %lld Date='%s'",
               esp_http_client_get_status_code(client), (long long)hdr,
               ctx.date);
      esp_http_client_close(client);
    } else {
      ESP_LOGW(TAG, "HTTP time open failed: %s", esp_err_to_name(err));
    }
    esp_http_client_cleanup(client);
    std::time_t epoch = 0;
    if (ctx.got && parseHttpDate(ctx.date, epoch)) {
      struct timeval tv = {};
      tv.tv_sec = epoch;
      settimeofday(&tv, nullptr);
      markTimeSynced("HTTP Date header");
      return true;
    }
  }
  return false;
}
#endif  // CONFIG_SNOWGLOBE_FEATURE_TIME

// Probe a 204 endpoint: a captive portal / HTTP proxy answers 200/302 instead.
bool detectCaptivePortal() {
  NetBusyGuard busy;
  esp_http_client_config_t cfg = {};
  cfg.url = "http://connect.rom.miui.com/generate_204";
  cfg.method = HTTP_METHOD_GET;
  cfg.timeout_ms = 3000;
  cfg.buffer_size = 512;
  cfg.buffer_size_tx = 256;
  cfg.disable_auto_redirect = true;
  cfg.user_agent = "snowglobe-esp32/1.0";
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) return false;
  bool portal = false;
  if (esp_http_client_open(client, 0) == ESP_OK) {
    const int64_t hdr = esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "captive portal probe: HTTP %d headers %lld", status,
             (long long)hdr);
    portal = (status != 204);
    esp_http_client_close(client);
  }
  // Connect timeout/unreachable alone does NOT prove a captive portal (could be
  // transient packet loss); only a real HTTP response != 204 counts.
  esp_http_client_cleanup(client);
  if (portal) {
    // Diagnose where router-DNS answers (192.168.4.1) actually point to.
    esp_http_client_config_t pcfg = {};
    pcfg.url = "http://192.168.4.1/";
    pcfg.method = HTTP_METHOD_GET;
    pcfg.timeout_ms = 3000;
    pcfg.disable_auto_redirect = true;
    esp_http_client_handle_t pc = esp_http_client_init(&pcfg);
    if (pc) {
      if (esp_http_client_open(pc, 0) == ESP_OK) {
        const int64_t phdr = esp_http_client_fetch_headers(pc);
        ESP_LOGW(TAG, "probe http://192.168.4.1/ -> status %d content-length %lld",
                 esp_http_client_get_status_code(pc), (long long)phdr);
        esp_http_client_close(pc);
      } else {
        ESP_LOGW(TAG, "probe http://192.168.4.1/ connect failed (unreachable)");
      }
      esp_http_client_cleanup(pc);
    }
  }
  return portal;
}

// --- Weather refresh ---------------------------------------------------------
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
// Returns the number of cities refreshed; `total` receives the city count.
int refreshAllWeather(int &total) {
  NetIoLock ioLock;
  NetBusyGuard busy;
  total = 0;
  const weather::Provider *provider = weather::activeProvider();
  if (!provider) {
    ESP_LOGW(TAG, "no weather provider registered");
    return 0;
  }
  city::Snapshot snap;
  city::snapshot(snap);
  if (snap.count <= 0) return 0;
  total = snap.count;

  ESP_LOGI(TAG,
           "heap before weather: internal free %u largest %u, DMA internal largest %u, "
           "PSRAM free %u largest %u",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));

  int order[city::MAX_CITIES];
  int count = 0;
  if (snap.selected >= 0 && snap.selected < snap.count) {
    order[count++] = snap.selected;
  }
  for (int i = 0; i < snap.count; i++) {
    if (i != snap.selected) order[count++] = i;
  }

  int ok = 0;
  for (int k = 0; k < count; k++) {
    const city::City &c = snap.cities[order[k]];
    weather::Location loc{c.latitude, c.longitude};
    weather::Report report;
    if (provider->fetch(loc, report)) {
      weather::cachePut(c.id, report);
      ok++;
    } else {
      ESP_LOGW(TAG, "weather fetch failed for %s (%.4f, %.4f)", c.name,
               (double)c.latitude, (double)c.longitude);
      if (ok == 0 && k >= 1) {
        ESP_LOGW(TAG, "2 cities failed and 0 succeeded; aborting weather "
                      "cycle early (network unreachable)");
        break;
      }
    }
  }
  ESP_LOGI(TAG, "weather refresh done: %d/%d cities (provider %s)", ok, count,
           provider->name());
  return ok;
}
#endif  // CONFIG_SNOWGLOBE_FEATURE_WEATHER

// --- mDNS --------------------------------------------------------------------
void announceMdnsOn(esp_netif_t *netif, const char *iface) {
  if (!g_mdnsReady.load() || !netif) return;
  const esp_err_t err = mdns_netif_action(
      netif,
      static_cast<mdns_event_actions_t>(MDNS_EVENT_ENABLE_IP4 | MDNS_EVENT_ANNOUNCE_IP4));
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "mDNS announce failed on %s: %s", iface,
             esp_err_to_name(err));
  } else {
    ESP_LOGI(TAG, "mDNS announced on %s: http://%s.local", iface, HOSTNAME);
  }
}

void announceApMdns() { announceMdnsOn(g_apNetif, "SoftAP"); }

void announceStationMdns() { announceMdnsOn(g_staNetif, "station"); }

void startMdns() {
  esp_err_t err = mdns_init();
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "mdns_init failed: %s", esp_err_to_name(err));
    return;
  }
  mdns_hostname_set(HOSTNAME);
  mdns_instance_name_set("SnowGlobe");
  mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
  g_mdnsReady.store(true);
  ESP_LOGI(TAG, "mDNS ready: http://%s.local", HOSTNAME);
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  announceApMdns();
#endif
  if (snapshotState().s.connected) announceStationMdns();
}

void notifyNetTask() {
  if (g_netTask) xTaskNotifyGive(g_netTask);
}

#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
esp_err_t handleReprovision(httpd_req_t *req) {
  g_reprovisionReq.store(true);
  notifyNetTask();
  return web::sendJson(req, HTTPD_200,
                  "{\"ok\":true,\"status\":\"reprovisioning\"}");
}

esp_err_t handleScan(httpd_req_t *req) {
  if (snapshotState().s.connecting) {
    return web::sendErrorJson(req, "409 Conflict", "正在连接 Wi-Fi，请稍后再扫描");
  }
  wifi_scan_config_t scan = {};
  scan.show_hidden = false;
  esp_err_t err = esp_wifi_scan_start(&scan, true);
  if (err != ESP_OK) {
    char msg[96];
    std::snprintf(msg, sizeof(msg), "Wi-Fi 扫描失败: %s", esp_err_to_name(err));
    return web::sendErrorJson(req, HTTPD_500, msg);
  }
  uint16_t num = 0;
  esp_wifi_scan_get_ap_num(&num);
  if (num > 16) num = 16;
  wifi_ap_record_t records[16] = {};
  uint16_t got = num;
  if (num > 0) {
    esp_err_t e2 = esp_wifi_scan_get_ap_records(&got, records);
    if (e2 != ESP_OK) got = 0;
  } else {
    esp_wifi_clear_ap_list();
  }
  // simple sort by RSSI desc
  for (int i = 0; i < (int)got; i++) {
    for (int k = i + 1; k < (int)got; k++) {
      if (records[k].rssi > records[i].rssi) {
        wifi_ap_record_t tmp = records[i];
        records[i] = records[k];
        records[k] = tmp;
      }
    }
  }
  const size_t cap = 3072;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  web::JsonBuf j(buf, cap);
  j.add("{\"ok\":true,\"networks\":[");
  bool first = true;
  for (int i = 0; i < (int)got; i++) {
    if (!records[i].ssid[0]) continue;
    if (!first) j.add(",");
    first = false;
    j.add("{\"ssid\":\"");
    j.addEscaped((const char *)records[i].ssid);
    j.add("\",\"rssi\":%d,\"auth\":%s}", (int)records[i].rssi,
          records[i].authmode != WIFI_AUTH_OPEN ? "true" : "false");
  }
  j.add("]}");
  const esp_err_t sendErr =
      j.ok ? web::sendJson(req, HTTPD_200, buf)
           : web::sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return sendErr;
}

esp_err_t handleProvision(httpd_req_t *req) {
  if (snapshotState().s.stationMode) {
    return web::sendErrorJson(req, HTTPD_400, "设备已完成配网");
  }
  char body[512];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "invalid JSON body");
  }
  const char *ssid = doc->string(doc->get(doc->root, "ssid"), nullptr);
  const char *pass = doc->string(doc->get(doc->root, "password"), "");
  bool ok = false;
  char errMsg[96] = {};
  if (!ssid || !*ssid) {
    std::snprintf(errMsg, sizeof(errMsg), "Wi-Fi 名称不能为空");
  } else if (std::strlen(ssid) > 31) {
    std::snprintf(errMsg, sizeof(errMsg), "Wi-Fi 名称过长 (max 31)");
  } else if (pass && std::strlen(pass) > 63) {
    std::snprintf(errMsg, sizeof(errMsg), "Wi-Fi 密码过长 (max 63)");
  } else {
    ok = true;
  }
  if (!ok) {
    delete doc;
    return web::sendErrorJson(req, HTTPD_400, errMsg);
  }
  bool busy = false;
  xSemaphoreTake(g_reqMux, portMAX_DELAY);
  if (g_reqPending || snapshotState().s.connecting) {
    busy = true;
  } else {
    std::snprintf(g_reqSsid, sizeof(g_reqSsid), "%s", ssid);
    std::snprintf(g_reqPass, sizeof(g_reqPass), "%s", pass ? pass : "");
    g_reqPending = true;
  }
  xSemaphoreGive(g_reqMux);
  delete doc;
  if (busy) {
    return web::sendErrorJson(req, "409 Conflict", "正在配网中，请稍候");
  }
  mutateState([&](State &s) {
    s.connecting = true;
    s.lastError[0] = 0;
    std::snprintf(s.ssid, sizeof(s.ssid), "%s", ssid);
  });
  notifyNetTask();
  return web::sendJson(req, HTTPD_200, "{\"ok\":true,\"status\":\"connecting\"}");
}

const web::Route kNetRoutes[] = {
    {"/api/scan", HTTP_GET, handleScan},
    {"/api/provision", HTTP_POST, handleProvision},
    {"/api/reprovision", HTTP_POST, handleReprovision},
};

void registerNetWebModule() {
  web::Module m = {};
  m.id = "provision";
  m.title = "配网";
  m.html = nullptr;
  m.routes = kNetRoutes;
  m.routeCount = (int)(sizeof(kNetRoutes) / sizeof(kNetRoutes[0]));
  web::registerModule(m);
}
#endif  // CONFIG_SNOWGLOBE_FEATURE_PROVISION

// --- Captive portal DNS ------------------------------------------------------
void dnsTask(void *) {
  const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock < 0) {
    ESP_LOGW(TAG, "DNS socket failed");
    vTaskDelete(nullptr);
    return;
  }
  struct timeval tv = {2, 0};
  setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(53);
  // Bind to the SoftAP address only (not INADDR_ANY) so captive DNS can never
  // intercept the station's own DNS traffic.
  addr.sin_addr.s_addr = htonl(kApIpHost);  // SoftAP IP 192.168.7.1
  if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    ESP_LOGW(TAG, "DNS bind :53 failed");
    close(sock);
    vTaskDelete(nullptr);
    return;
  }
  ESP_LOGI(TAG, "captive DNS ready (AP alias -> %s)", kApIp);
  uint8_t req[512];
  uint8_t resp[512];
  for (;;) {
    struct sockaddr_in peer = {};
    socklen_t plen = sizeof(peer);
    const int n = recvfrom(sock, req, sizeof(req), 0, (struct sockaddr *)&peer,
                           &plen);
    if (n < 12) continue;
    if (!snapshotState().s.apActive) continue;
    // Only answer SoftAP clients; never intercept DNS on the station interface.
    if ((ntohl(peer.sin_addr.s_addr) & 0xFFFFFF00u) != kApSubnetHost) continue;
    // Upstream LAN may also be in the SoftAP subnet: never answer our own station.
    const uint32_t staIp = g_staIp.load();
    if (staIp != 0 && peer.sin_addr.s_addr == staIp) continue;
    if (req[2] & 0x80) continue;          // response packet
    if ((req[2] >> 3) & 0x0F) continue;   // opcode must be QUERY
    int pos = 12;
    int labels = 0;
    while (pos < n && req[pos] != 0 && labels < 64) {
      pos += (int)req[pos] + 1;
      labels++;
    }
    if (pos >= n - 4) continue;
    const int qend = pos + 1 + 4;
    if (qend > n) continue;
    const uint16_t qtype = (uint16_t)((req[pos + 1] << 8) | req[pos + 2]);
    const bool answerA = (qtype == 1 || qtype == 255);
    std::memcpy(resp, req, 12);
    resp[2] = 0x81;  // QR=1, RD=1
    resp[3] = 0x80;  // RA=1, RCODE=0
    resp[4] = 0;
    resp[5] = 1;  // QDCOUNT
    resp[6] = 0;
    resp[7] = answerA ? 1 : 0;  // ANCOUNT
    for (int i = 8; i < 12; i++) resp[i] = 0;
    std::memcpy(resp + 12, req + 12, (size_t)(qend - 12));
    int rlen = qend;
    if (answerA) {
      if (rlen + 16 > (int)sizeof(resp)) continue;
      resp[rlen++] = 0xC0;
      resp[rlen++] = 0x0C;  // pointer to question name
      resp[rlen++] = 0;
      resp[rlen++] = 1;  // TYPE A
      resp[rlen++] = 0;
      resp[rlen++] = 1;  // CLASS IN
      resp[rlen++] = 0;
      resp[rlen++] = 0;
      resp[rlen++] = 0;
      resp[rlen++] = 60;  // TTL 60s
      resp[rlen++] = 0;
      resp[rlen++] = 4;  // RDLENGTH
      resp[rlen++] = (uint8_t)(kApIpHost >> 24);
      resp[rlen++] = (uint8_t)(kApIpHost >> 16);
      resp[rlen++] = (uint8_t)(kApIpHost >> 8);
      resp[rlen++] = (uint8_t)kApIpHost;
    }
    sendto(sock, resp, (size_t)rlen, 0, (struct sockaddr *)&peer, plen);
  }
}

// --- WiFi helpers ------------------------------------------------------------
void configureApNetif() {
  if (!g_apNetif) return;
  esp_netif_ip_info_t ip = {};
  ip.ip.addr = htonl(kApIpHost);
  ip.gw.addr = htonl(kApIpHost);
  ip.netmask.addr = htonl(0xFFFFFF00u);
  esp_netif_dhcps_stop(g_apNetif);
  const esp_err_t err = esp_netif_set_ip_info(g_apNetif, &ip);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "set SoftAP IP %s failed: %s", kApIp, esp_err_to_name(err));
  }
  esp_netif_dns_info_t dns = {};
  dns.ip.type = ESP_IPADDR_TYPE_V4;
  dns.ip.u_addr.ip4.addr = htonl(kApIpHost);
  esp_netif_set_dns_info(g_apNetif, ESP_NETIF_DNS_MAIN, &dns);
  esp_netif_dhcps_start(g_apNetif);
  ESP_LOGI(TAG, "SoftAP netif ready: %s/24 (DHCP + DNS alias)", kApIp);
}

bool configureAp() {
  wifi_config_t ap = {};
  std::strncpy((char *)ap.ap.ssid, AP_SSID, sizeof(ap.ap.ssid) - 1);
  ap.ap.ssid_len = (uint8_t)std::strlen(AP_SSID);
  ap.ap.channel = 1;
  ap.ap.authmode = WIFI_AUTH_OPEN;
  ap.ap.max_connection = 4;
  return esp_wifi_set_config(WIFI_IF_AP, &ap) == ESP_OK;
}

bool configureSta(const char *ssid, const char *pass) {
  wifi_config_t sta = {};
  std::snprintf((char *)sta.sta.ssid, sizeof(sta.sta.ssid), "%.31s",
                ssid ? ssid : "");
  std::snprintf((char *)sta.sta.password, sizeof(sta.sta.password), "%.63s",
                pass ? pass : "");
  sta.sta.threshold.authmode = WIFI_AUTH_OPEN;
  sta.sta.pmf_cfg.capable = true;
  sta.sta.pmf_cfg.required = false;
  return esp_wifi_set_config(WIFI_IF_STA, &sta) == ESP_OK;
}

// SoftAP is only needed while provisioning (no credentials, saved network
// unreachable, or the user asked to re-provision). With
// CONFIG_SNOWGLOBE_WIFI_STA_ONLY=y, once the station link is up the Wi-Fi
// switches to STA-only: the radio stops broadcasting SoftAP beacons and
// hopping channels, and the station uses WIFI_PS_MIN_MODEM.
// With the option off (default) the device stays in APSTA after connecting,
// which keeps the SoftAP reachable for test setups.
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION && CONFIG_SNOWGLOBE_WIFI_STA_ONLY
void enterStationOnlyMode() {
  esp_wifi_set_mode(WIFI_MODE_STA);
  // Modem sleep: the radio sleeps between DTIM beacons, which is the main
  // always-on power saving for a connected station (weather refresh and the
  // web portal tolerate the extra ~100 ms latency; TLS handshakes still work).
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
}

void enterProvisioningMode() {
  esp_wifi_set_mode(WIFI_MODE_APSTA);
  configureAp();
  // With the SoftAP up the radio has to hop channels; modem sleep adds
  // latency/loss to DNS, SNTP and TLS handshakes, so it stays off here.
  esp_wifi_set_ps(WIFI_PS_NONE);
}
#endif  // CONFIG_SNOWGLOBE_FEATURE_PROVISION && CONFIG_SNOWGLOBE_WIFI_STA_ONLY

void restoreAp(bool withError, const char *errMsg) {
  mutateState([&](State &s) {
    s.apActive = true;
    s.stationMode = false;
    s.connected = false;
    s.connecting = false;
    s.ssid[0] = 0;
    s.rssi = 0;
    std::snprintf(s.ip, sizeof(s.ip), "%s", kApIp);
    if (withError) {
      std::snprintf(s.lastError, sizeof(s.lastError), "%s", errMsg ? errMsg : "");
    }
  });
}

void finalizeStation(const char *ssid, const char *pass, bool persist) {
  if (persist) {
    if (!saveWifiCredsOffStack(ssid, pass)) {
      ESP_LOGE(TAG, "Wi-Fi credentials were NOT saved to NVS");
    }
  }
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION && CONFIG_SNOWGLOBE_WIFI_STA_ONLY
  // Provisioning is done: drop the SoftAP and let the station sleep between
  // DTIM beacons (mDNS and the web portal keep working over the LAN address).
  enterStationOnlyMode();
#endif
  mutateState([&](State &s) {
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION && !CONFIG_SNOWGLOBE_WIFI_STA_ONLY
    s.apActive = true;  // Kconfig keeps APSTA after connect (test setups)
#else
    s.apActive = false;
#endif
    s.stationMode = true;
    s.connected = true;
    s.connecting = false;
    s.lastError[0] = 0;
    s.rssi = 0;
    std::snprintf(s.ssid, sizeof(s.ssid), "%s", ssid);
  });
  g_connectedAtUs = esp_timer_get_time();
#if CONFIG_SNOWGLOBE_FEATURE_TIME
  g_sntpRestartUs.store(g_connectedAtUs + 45000000LL);
#endif
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
  g_weatherRetryUs = 0;
#endif
  g_refreshRequested.store(true);
  const bool first = !g_everConnected.exchange(true);
  if (first) g_connectedPending.store(true);
#if CONFIG_SNOWGLOBE_FEATURE_TIME
  startSntp();
#endif
  const State s = snapshotState().s;
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION && CONFIG_SNOWGLOBE_WIFI_STA_ONLY
  ESP_LOGI(TAG, "station mode ready (SoftAP off): ssid '%s', ip %s, "
                "mDNS http://%s.local%s",
           s.ssid, s.ip, HOSTNAME, first ? " (first connection)" : "");
#elif CONFIG_SNOWGLOBE_FEATURE_PROVISION
  ESP_LOGI(TAG, "station mode ready (APSTA): ssid '%s', ip %s, "
                "SoftAP '%s', mDNS http://%s.local%s",
           s.ssid, s.ip, AP_SSID, HOSTNAME, first ? " (first connection)" : "");
#else
  ESP_LOGI(TAG, "station mode ready: ssid '%s', ip %s, mDNS http://%s.local%s",
           s.ssid, s.ip, HOSTNAME, first ? " (first connection)" : "");
#endif
  announceStationMdns();
}

void handleProvisionRequest() {
  char ssid[33] = {};
  char pass[65] = {};
  if (g_reqMux) {
    xSemaphoreTake(g_reqMux, portMAX_DELAY);
    if (g_reqPending) {
      std::snprintf(ssid, sizeof(ssid), "%s", g_reqSsid);
      std::snprintf(pass, sizeof(pass), "%s", g_reqPass);
      g_reqPending = false;
    }
    xSemaphoreGive(g_reqMux);
  }
  if (!ssid[0]) return;

  ESP_LOGI(TAG, "provisioning: trying '%s'...", ssid);
  g_trialActive.store(true);
  mutateState([&](State &s) {
    s.connecting = true;
    s.lastError[0] = 0;
    std::snprintf(s.ssid, sizeof(s.ssid), "%s", ssid);
  });

  // Try the credentials while keeping the SoftAP alive so the portal stays
  // reachable if the connection fails.
  if (!configureSta(ssid, pass)) {
    ESP_LOGW(TAG, "configureSta failed for '%s'", ssid);
  }
  vTaskDelay(pdMS_TO_TICKS(80));
  xEventGroupClearBits(g_evt, kEvtGotIp | kEvtFail);
  esp_wifi_connect();
  EventBits_t bits = xEventGroupWaitBits(
      g_evt, kEvtGotIp | kEvtFail, pdTRUE, pdFALSE, pdMS_TO_TICKS(15000));
  const bool ok = (bits & kEvtGotIp) != 0 && (bits & kEvtFail) == 0;
  g_trialActive.store(false);

  if (ok) {
    finalizeStation(ssid, pass, true);
  } else {
    ESP_LOGW(TAG, "provisioning failed for '%s'", ssid);
    esp_wifi_disconnect();
    configureAp();
    restoreAp(true, "无法连接 Wi-Fi，请检查名称、密码或信号");
  }
  logState();
}

void logHeapSnapshot(const char *label) {
  ESP_LOGI(TAG,
           "heap %s: internal free %u largest %u, DMA internal largest %u, "
           "PSRAM free %u largest %u",
           label,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

bool initWifiStack() {
  esp_netif_init();
  esp_err_t err = esp_event_loop_create_default();
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    ESP_LOGW(TAG, "event loop: %s", esp_err_to_name(err));
  }
  g_staNetif = esp_netif_create_default_wifi_sta();
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  g_apNetif = esp_netif_create_default_wifi_ap();
  configureApNetif();
#endif
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  // Cap Wi-Fi driver buffer counts to preserve internal SRAM for the LCD DMA
  // strips, TLS and FreeRTOS tasks while keeping HTTP/HTTPS responsive.
  if (cfg.static_rx_buf_num > 6) cfg.static_rx_buf_num = 6;
  if (cfg.dynamic_rx_buf_num > 12) cfg.dynamic_rx_buf_num = 12;
  if (cfg.static_tx_buf_num > 4) cfg.static_tx_buf_num = 4;
  if (cfg.cache_tx_buf_num > 8) cfg.cache_tx_buf_num = 8;
  if (cfg.rx_ba_win > 6) cfg.rx_ba_win = 6;
  logHeapSnapshot("before esp_wifi_init");
  err = esp_wifi_init(&cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "esp_wifi_init failed: %s (0x%x)", esp_err_to_name(err), (unsigned)err);
    logHeapSnapshot("after esp_wifi_init failed");
    return false;
  }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                      &onWifiEvent, nullptr, nullptr);
  esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                      &onWifiEvent, nullptr, nullptr);
  // esp_wifi_init() resets the "wifi" tag level to the global default.
  configureDiagnosticLogs();
  return true;
}

// esp_wifi_init() opens the "nvs.net80211" namespace, which writes to flash and
// disables caches; the flash driver asserts the caller's stack is in internal
// RAM. netTask runs on a PSRAM stack, so Wi-Fi stack init is delegated to a
// short-lived internal-stack task (same reason as the credential helpers).
struct WifiInitArgs {
  SemaphoreHandle_t done;
  bool ok;
};

WifiInitArgs s_wifiInitArgs;

void wifiInitTask(void *) {
  const SemaphoreHandle_t done = s_wifiInitArgs.done;
  s_wifiInitArgs.ok = initWifiStack();
  xSemaphoreGive(done);
  vTaskDelete(nullptr);
}

bool initWifiStackOffStack() {
  s_wifiInitArgs.ok = false;
  s_wifiInitArgs.done = xSemaphoreCreateBinary();
  if (!s_wifiInitArgs.done) return false;
  if (xTaskCreate(wifiInitTask, "wifi_init", 4096, nullptr, 2, nullptr) !=
      pdPASS) {
    vSemaphoreDelete(s_wifiInitArgs.done);
    s_wifiInitArgs.done = nullptr;
    return false;
  }
  xSemaphoreTake(s_wifiInitArgs.done, portMAX_DELAY);
  vSemaphoreDelete(s_wifiInitArgs.done);
  s_wifiInitArgs.done = nullptr;
  return s_wifiInitArgs.ok;
}

void netTask(void *) {
  configureDiagnosticLogs();
  if (!initWifiStackOffStack()) {
    mutateState([](State &s) {
      s.connecting = false;
      std::snprintf(s.lastError, sizeof(s.lastError), "Wi-Fi 初始化失败（内存不足）");
    });
    vTaskDelete(nullptr);
    return;
  }

  bool connectedAtBoot = false;
  char ssid[33] = {};
  char pass[65] = {};
  const bool haveCreds =
      loadWifiCredsOffStack(ssid, sizeof(ssid), pass, sizeof(pass));

  // esp_wifi_set_config() requires the interface to be enabled by the mode;
  // setting the mode first also fixes saved-credential boot where the STA
  // config was previously applied while the mode was still NULL (so the
  // saved SSID was silently rejected and the device always fell back to AP).
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  esp_wifi_set_mode(WIFI_MODE_APSTA);
  configureAp();  // AP stays active permanently alongside station mode.
#else
  esp_wifi_set_mode(WIFI_MODE_STA);
#endif
  if (haveCreds && !configureSta(ssid, pass)) {
    ESP_LOGW(TAG, "configureSta failed for saved Wi-Fi '%s'", ssid);
  }
  esp_wifi_start();
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  // Boot starts in APSTA so the SoftAP is reachable if saved credentials fail.
  // While the SoftAP is active modem sleep stays off (the radio has to hop
  // channels; power-save adds latency/loss to DNS, SNTP and TLS handshakes).
  // With SNOWGLOBE_WIFI_STA_ONLY, finalizeStation() switches to STA-only +
  // WIFI_PS_MIN_MODEM once connected.
  esp_wifi_set_ps(WIFI_PS_NONE);
#else
  // No SoftAP at all: station-only from boot, so modem sleep can be enabled
  // right away when the Kconfig power saving is selected.
#if CONFIG_SNOWGLOBE_WIFI_STA_ONLY
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#else
  esp_wifi_set_ps(WIFI_PS_NONE);
#endif
#endif
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  xEventGroupWaitBits(g_evt, kEvtApStart | kEvtStaStart, pdTRUE, pdTRUE,
                      pdMS_TO_TICKS(2000));
#else
  xEventGroupWaitBits(g_evt, kEvtStaStart, pdTRUE, pdTRUE, pdMS_TO_TICKS(2000));
#endif

  if (haveCreds) {
    ESP_LOGI(TAG, "saved Wi-Fi '%s' found, connecting (APSTA)...", ssid);
    mutateState([&](State &s) {
      s.connecting = true;
      s.lastError[0] = 0;
      std::snprintf(s.ssid, sizeof(s.ssid), "%s", ssid);
    });
    // Retry a few times: right after boot the STA may return NO_AP_FOUND
    // (reason 201) before the scan/driver is fully settled, which previously
    // made a valid saved network fall back to provisioning mode immediately.
    const int64_t deadlineUs = esp_timer_get_time() + 15000000LL;
    int attempt = 0;
    while (esp_timer_get_time() < deadlineUs) {
      attempt++;
      g_trialActive.store(true);
      xEventGroupClearBits(g_evt, kEvtGotIp | kEvtFail);
      vTaskDelay(pdMS_TO_TICKS(150));
      esp_wifi_connect();
      const EventBits_t bits = xEventGroupWaitBits(
          g_evt, kEvtGotIp | kEvtFail, pdTRUE, pdFALSE, pdMS_TO_TICKS(5000));
      connectedAtBoot = (bits & kEvtGotIp) != 0 && (bits & kEvtFail) == 0;
      if (connectedAtBoot) break;
      ESP_LOGW(TAG, "saved Wi-Fi connect attempt %d failed, retrying...",
               attempt);
      vTaskDelay(pdMS_TO_TICKS(500));
    }
    g_trialActive.store(false);
    if (connectedAtBoot) {
      finalizeStation(ssid, pass, false);
    }
  }

  if (!connectedAtBoot) {
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
    if (haveCreds) {
      esp_wifi_disconnect();
      restoreAp(true, "已保存的 Wi-Fi 连接失败，请重新配网");
    } else {
      restoreAp(false, "");
    }
    ESP_LOGI(TAG, "SoftAP provisioning ready (APSTA): SSID '%s', mDNS "
                  "http://%s.local, portal http://%s/",
             AP_SSID, HOSTNAME, kApIp);
    g_provisionEvent.store(true);
#else
    if (haveCreds) esp_wifi_disconnect();
    ESP_LOGW(TAG, "no Wi-Fi connection (provisioning disabled): %s",
             haveCreds ? "saved network unreachable" : "no saved credentials");
    mutateState([](State &s) {
      s.connecting = false;
      s.connected = false;
      s.stationMode = false;
      s.apActive = false;
      s.lastError[0] = 0;
    });
#endif
  }

  startMdns();
  web::start();
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  s_dnsTaskStack = (StackType_t *)heap_caps_aligned_alloc(
      16, kDnsTaskStack, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (s_dnsTaskStack) {
    xTaskCreateStaticPinnedToCore(dnsTask, "dns", kDnsTaskStack, nullptr, 2,
                                  s_dnsTaskStack, &s_dnsTaskTcb, 1);
  } else {
    ESP_LOGW(TAG, "no PSRAM stack for dns task; using internal stack");
    xTaskCreatePinnedToCore(dnsTask, "dns", kDnsTaskStack, nullptr, 2, nullptr, 1);
  }
#endif

  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));

    bool reqPending = false;
    if (g_reqMux) {
      xSemaphoreTake(g_reqMux, portMAX_DELAY);
      reqPending = g_reqPending;
      xSemaphoreGive(g_reqMux);
    }
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
    if (reqPending) handleProvisionRequest();

    if (g_reprovisionReq.exchange(false)) {
      clearWifiCredsOffStack();
      esp_wifi_disconnect();
#if CONFIG_SNOWGLOBE_FEATURE_TIME
      if (g_sntpStarted) {
        esp_sntp_stop();
        g_sntpStarted = false;
      }
      g_sntpSyncedFlag.store(false);
#endif
      g_dnsState.store(0);
      g_portalProbed.store(false);
      g_everConnected.store(false);
      g_connectedPending.store(false);
      g_refreshRequested.store(false);
      g_connectedAtUs = 0;
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
      g_weatherRetryUs = 0;
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIME
      g_httpTimeNextUs = 0;
#endif
      g_routerDnsMain = 0;
      g_routerDnsBackup = 0;
      g_routerGw = 0;
#if CONFIG_SNOWGLOBE_WIFI_STA_ONLY
      // Station-only mode powered the SoftAP down after provisioning; bring it
      // back (APSTA, modem sleep off) so the phone can reach the setup portal.
      enterProvisioningMode();
#endif
      restoreAp(false, "");
      g_reprovisionEvent.store(true);
      ESP_LOGI(TAG, "reprovision requested: credentials cleared, SoftAP "
                    "provisioning ready at http://%s/", kApIp);
      logState();
    }
#endif  // CONFIG_SNOWGLOBE_FEATURE_PROVISION

    State s = snapshotState().s;

    // SNTP starts as soon as a station link is up. The sync callback only sets
    // a flag; check it (and the sync status / wall clock) from this task.
    if (s.connected) {
      // Verify DNS forwarding through the router for a domain we actually use.
      // Never switch to external DNS servers (blocked by this network); if a
      // lookup fails or hits a stale/private cache entry, flush cache and retry
      // via the router DNS relay.
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
      const int dnsState = g_dnsState.load();
      const int64_t dnsNowUs = esp_timer_get_time();
      if (dnsState == 0 ||
          (dnsState == 2 && dnsNowUs >= g_dnsProbeNextUs)) {
        uint32_t ip = 0;
        char ipbuf[16];
        int r = resolveIpv4("api.open-meteo.com", ip);
        bool bad = (r != 1) || isSuspiciousDnsIp(ip);
        if (bad) {
          ESP_LOGW(TAG, "DNS probe api.open-meteo.com via router failed (%s); "
                        "flushing DNS cache and retrying router DNS forwarding",
                   r == 1 ? ip4ToStr(ip, ipbuf, sizeof(ipbuf)) : "no answer");
          restoreRouterDns();
          ip = 0;
          r = resolveIpv4("api.open-meteo.com", ip);
          bad = (r != 1) || isSuspiciousDnsIp(ip);
        }
        if (!bad) {
          ESP_LOGI(TAG, "DNS probe via router OK: api.open-meteo.com -> %s",
                   ip4ToStr(ip, ipbuf, sizeof(ipbuf)));
          g_dnsState.store(1);
#if CONFIG_SNOWGLOBE_FEATURE_TIME
          if (!s.timeSynced) {
            esp_sntp_restart();
            g_sntpRestartUs.store(esp_timer_get_time() + 45000000LL);
          }
#endif
        } else {
          ESP_LOGW(TAG, "DNS probe api.open-meteo.com still not public (%s); "
                        "keeping router DNS forwarding",
                   r == 1 ? ip4ToStr(ip, ipbuf, sizeof(ipbuf)) : "no answer");
          g_dnsState.store(2);
          g_dnsProbeNextUs = dnsNowUs + 15000000LL;
        }
      }
#endif  // CONFIG_SNOWGLOBE_FEATURE_WEATHER
#if CONFIG_SNOWGLOBE_FEATURE_TIME
      if (!s.timeSynced) {
        startSntp();
        const bool synced =
            g_sntpSyncedFlag.exchange(false) ||
            esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED ||
            std::time(nullptr) >= 1700000000;
        if (synced) {
          markTimeSynced("SNTP");
          s = snapshotState().s;
        } else {
          const int64_t nowUs = esp_timer_get_time();
          if (nowUs >= g_sntpRestartUs.load()) {
            g_sntpRestartUs.store(nowUs + 45000000LL);
            ESP_LOGW(TAG, "SNTP not synced yet, restarting SNTP");
            esp_sntp_restart();
          }
        }
      }
#endif  // CONFIG_SNOWGLOBE_FEATURE_TIME
      // DHCP renewals re-apply the router DNS; keep router/gateway forwarding.
      ensureStationDns();
    }

    // Reconnect a dropped station link periodically.
    if (s.stationMode && !s.connected && !g_trialActive.load()) {
      static int64_t nextReconnectUs = 0;
      const int64_t now = esp_timer_get_time();
      if (now >= nextReconnectUs) {
        nextReconnectUs = now + 5000000;
        ESP_LOGW(TAG, "station link down; reconnecting...");
        esp_wifi_connect();
      }
    }

    s = snapshotState().s;
    if (s.stationMode && s.connected) {
      const int64_t now = esp_timer_get_time();
      if (g_connectedAtUs == 0) g_connectedAtUs = now;
#if CONFIG_SNOWGLOBE_FEATURE_TIME
      if (!s.timeSynced && now - g_connectedAtUs > 4000000LL &&
          now >= g_httpTimeNextUs) {
        g_httpTimeNextUs = now + 30000000LL;
        ESP_LOGW(TAG, "SNTP not synced after %lld ms, trying HTTP Date fallback",
                 (long long)((now - g_connectedAtUs) / 1000));
        if (syncTimeViaHttp()) {
          s = snapshotState().s;
        } else {
          ESP_LOGW(TAG, "HTTP Date time sync failed; will retry");
          if (!g_portalProbed.exchange(true)) {
            if (detectCaptivePortal()) {
              ESP_LOGW(TAG, "captive portal detected: HTTP is intercepted "
                            "(login required before SNTP/weather can work)");
              setPortalWarning(true);
            }
          }
        }
      }
#endif  // CONFIG_SNOWGLOBE_FEATURE_TIME
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
#if CONFIG_SNOWGLOBE_FEATURE_TIME
      const bool clockOk =
          s.timeSynced || (now - g_connectedAtUs > 8000000LL);
#else
      // No clock sync: fetch weather as soon as the station is up.
      const bool clockOk = true;
#endif
      const bool refreshNow = g_refreshRequested.exchange(false);
      if (clockOk && (refreshNow || now >= g_weatherRetryUs)) {
        int total = 0;
        const int ok = refreshAllWeather(total);
        if (ok > 0) {
          setPortalWarning(false);
        } else if (total > 0 && !g_portalProbed.exchange(true)) {
          if (detectCaptivePortal()) {
            ESP_LOGW(TAG, "captive portal detected during weather refresh");
            setPortalWarning(true);
          }
        }
        const int64_t period =
            (total > 0 && ok == total) ? (int64_t)kWeatherPeriodS * 1000000LL
                                       : 30000000LL;
        g_weatherRetryUs = esp_timer_get_time() + period;
      }
#endif  // CONFIG_SNOWGLOBE_FEATURE_WEATHER
    }
  }
}

}  // namespace

bool init() {
  if (g_netTask) return true;
  configureDiagnosticLogs();
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  registerNetWebModule();
#endif
  g_startUs.store(esp_timer_get_time());
  g_stateMux = xSemaphoreCreateMutex();
  g_reqMux = xSemaphoreCreateMutex();
  g_evt = xEventGroupCreate();
  g_netIoMux = xSemaphoreCreateMutex();
  if (!g_stateMux || !g_reqMux || !g_evt || !g_netIoMux) {
    ESP_LOGE(TAG, "failed to allocate sync primitives");
    return false;
  }
  g_state.stationMode = false;
  g_state.apActive = false;
  std::snprintf(g_state.ip, sizeof(g_state.ip), "%s", kApIp);
  // The network task (SNTP + HTTPS weather fetch) runs on a PSRAM stack so
  // internal RAM stays available for Wi-Fi DMA and the LCD strip buffers.
  // CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM / SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
  // are enabled for this; fall back to an internal stack if PSRAM is absent.
  s_netTaskStack = (StackType_t *)heap_caps_aligned_alloc(
      16, kNetTaskStack, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  // Priority 6: above the core-1 render worker (priority 5) so HTTPS
  // handshakes and DNS resolution are not starved by continuous drawing.
  if (s_netTaskStack) {
    g_netTask = xTaskCreateStaticPinnedToCore(netTask, "net", kNetTaskStack,
                                              nullptr, 6, s_netTaskStack,
                                              &s_netTaskTcb, 1);
  }
  if (!g_netTask) {
    ESP_LOGW(TAG, "no PSRAM stack for net task; using internal stack");
    if (xTaskCreatePinnedToCore(netTask, "net", kNetTaskStack, nullptr, 6,
                                &g_netTask, 1) != pdPASS) {
      ESP_LOGE(TAG, "failed to create network task");
      g_netTask = nullptr;
      return false;
    }
  } else {
    ESP_LOGI(TAG, "network task stack: %u bytes in PSRAM", (unsigned)kNetTaskStack);
  }
  return true;
}

Status status() {
  const State s = snapshotState().s;
  Status out;
  out.apActive = s.apActive;
  out.stationMode = s.stationMode;
  out.connected = s.connected;
  out.connecting = s.connecting;
  out.timeSynced = s.timeSynced;
  out.rssi = s.rssi;
  std::snprintf(out.ip, sizeof(out.ip), "%s", s.ip);
  std::snprintf(out.ssid, sizeof(out.ssid), "%s", s.ssid);
  std::snprintf(out.lastError, sizeof(out.lastError), "%s", s.lastError);
  return out;
}

const char *weatherProviderName() { return weather::activeProviderName(); }
bool provisioned() { return snapshotState().s.stationMode; }
bool connected() { return snapshotState().s.connected; }
bool timeSynced() { return snapshotState().s.timeSynced; }

bool takeConnectedEvent() { return g_connectedPending.exchange(false); }

bool takeProvisionEvent() { return g_provisionEvent.exchange(false); }

bool hasSavedCredentials() {
  char ssid[33] = {};
  char pass[65] = {};
  return loadWifiCreds(ssid, sizeof(ssid), pass, sizeof(pass));
}

bool networkBusy() { return g_netBusyCount.load() > 0; }

bool takeReprovisionEvent() { return g_reprovisionEvent.exchange(false); }

void requestWeatherRefresh() {
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
  g_refreshRequested.store(true);
  notifyNetTask();
#endif
}

int64_t uptimeSeconds() {
  return (esp_timer_get_time() - g_startUs.load()) / 1000000LL;
}

BusyGuard::BusyGuard() { g_netBusyCount.fetch_add(1); }
BusyGuard::~BusyGuard() { g_netBusyCount.fetch_sub(1); }
IoLock::IoLock() {
  if (g_netIoMux) xSemaphoreTake(g_netIoMux, portMAX_DELAY);
}
IoLock::~IoLock() {
  if (g_netIoMux) xSemaphoreGive(g_netIoMux);
}

}  // namespace net
