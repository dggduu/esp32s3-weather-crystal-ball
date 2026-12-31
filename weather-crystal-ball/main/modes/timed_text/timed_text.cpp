#include "timed_text.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "json_lite.hpp"
#include "nvs.h"
#include "storage.hpp"

namespace app {

namespace {
constexpr const char *kNs = "sgtimed";
constexpr const char *kKey = "cfg";
constexpr uint32_t kMagic = 0x54545832u;  // "TTX2"

struct Blob {
  uint32_t magic;
  uint8_t enabled;
  uint16_t intervalMin;
  uint16_t durationSec;
  uint8_t count;
  char messages[TIMED_TEXT_MAX_MESSAGES][TIMED_TEXT_MAX_BYTES];
};

// Default config from the active littlefs resource
// /timed_text/<id>.json: {"enabled":false,"intervalMin":10,
//   "durationSec":8,"messages":["...", ...]}
void loadResourceDefaults(TimedTextConfig &out) {
  out = TimedTextConfig{};
  out.enabled = false;
  out.intervalMin = 10;
  out.durationSec = 8;
  char id[storage::kMaxName] = {};
  storage::getSelection("timed_text", id, sizeof(id), "default");
  char rel[128];
  std::snprintf(rel, sizeof(rel), "/timed_text/%s.json", id);
  constexpr size_t kCap = 4096;
  char *buf = (char *)std::malloc(kCap);
  if (buf) {
    size_t len = 0;
    if (storage::readText(rel, buf, kCap, &len)) {
      auto *doc = new (std::nothrow) json_lite::Document();
      if (doc) {
        if (doc->parse(buf, len) && doc->root &&
            doc->root->type == json_lite::Node::OBJECT) {
          const json_lite::Node *en = doc->get(doc->root, "enabled");
          if (en && en->type == json_lite::Node::BOOL) out.enabled = en->boolean;
          const double iv = doc->numberOf(doc->get(doc->root, "intervalMin"), 10.0);
          const double du = doc->numberOf(doc->get(doc->root, "durationSec"), 8.0);
          out.intervalMin = (uint16_t)(iv < 1 ? 1 : (iv > 1440 ? 1440 : iv));
          out.durationSec = (uint16_t)(du < 1 ? 1 : (du > 120 ? 120 : du));
          const json_lite::Node *msgs = doc->get(doc->root, "messages");
          if (msgs && msgs->type == json_lite::Node::ARRAY) {
            const int n = doc->size(msgs);
            out.count = n > TIMED_TEXT_MAX_MESSAGES ? TIMED_TEXT_MAX_MESSAGES : n;
            for (int i = 0; i < out.count; i++) {
              const char *m = doc->string(doc->at(msgs, i), "");
              std::snprintf(out.messages[i], TIMED_TEXT_MAX_BYTES, "%s",
                            m ? m : "");
            }
          }
        }
        delete doc;
      }
    }
    std::free(buf);
  }
  if (out.count == 0) {
    // Built-in fallback when littlefs has no usable resource.
    const char *fallback[] = {"记得喝水", "窗外下雪了", "今天也要开心"};
    out.count = 3;
    for (int i = 0; i < out.count; i++) {
      std::snprintf(out.messages[i], TIMED_TEXT_MAX_BYTES, "%s", fallback[i]);
    }
  }
}
}  // namespace

TimedText &timedText() {
  static TimedText instance;
  return instance;
}

void TimedText::sanitize(TimedTextConfig &c) const {
  if (c.intervalMin < 1) c.intervalMin = 1;
  if (c.intervalMin > 1440) c.intervalMin = 1440;
  if (c.durationSec < 1) c.durationSec = 1;
  if (c.durationSec > 120) c.durationSec = 120;
  if (c.count < 0) c.count = 0;
  if (c.count > TIMED_TEXT_MAX_MESSAGES) c.count = TIMED_TEXT_MAX_MESSAGES;
  int w = 0;
  for (int i = 0; i < c.count; i++) {
    c.messages[i][TIMED_TEXT_MAX_BYTES - 1] = 0;
    if (!c.messages[i][0]) continue;
    if (w != i) std::memcpy(c.messages[w], c.messages[i], TIMED_TEXT_MAX_BYTES);
    w++;
  }
  c.count = w;
  if (c.count == 0) c.enabled = false;
}

// Builds the effective config (NVS override, else the active littlefs
// resource) and installs it under the lock. NVS/littlefs I/O stays outside.
void TimedText::load() {
  TimedTextConfig cfg{};
  bool loaded = false;
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READONLY, &h) == ESP_OK) {
    Blob blob = {};
    size_t len = sizeof(blob);
    if (nvs_get_blob(h, kKey, &blob, &len) == ESP_OK && len >= 8 &&
        blob.magic == kMagic) {
      cfg.enabled = blob.enabled != 0;
      cfg.intervalMin = blob.intervalMin;
      cfg.durationSec = blob.durationSec;
      cfg.count = blob.count;
      for (int i = 0; i < TIMED_TEXT_MAX_MESSAGES; i++) {
        std::memcpy(cfg.messages[i], blob.messages[i], TIMED_TEXT_MAX_BYTES);
        cfg.messages[i][TIMED_TEXT_MAX_BYTES - 1] = 0;
      }
      loaded = true;
    }
    nvs_close(h);
  }
  if (!loaded) {
    // No saved config yet: defaults come from the active littlefs resource
    // (/timed_text/<id>.json selected in the web portal or via the CLI).
    loadResourceDefaults(cfg);
  }
  sanitize(cfg);
  lock();
  cfg_ = cfg;
  sinceLast_ = 0.0f;
  nextIdx_ = 0;
  active_ = false;
  activeT_ = 0.0f;
  loaded_ = true;
  unlock();
}

bool TimedText::init() {
  bool needLoad;
  lock();
  needLoad = !loaded_;
  unlock();
  if (needLoad) load();
  return true;
}

bool TimedText::reloadFromResource() {
  // Called when the web portal / CLI selects another timed_text resource:
  // apply its defaults immediately and drop the NVS override so the saved
  // selection stays authoritative across reboots.
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READWRITE, &h) == ESP_OK) {
    if (nvs_erase_key(h, kKey) == ESP_OK) nvs_commit(h);
    nvs_close(h);
  }
  TimedTextConfig cfg{};
  loadResourceDefaults(cfg);
  sanitize(cfg);
  lock();
  cfg_ = cfg;
  sinceLast_ = 0.0f;
  nextIdx_ = 0;
  active_ = false;
  activeT_ = 0.0f;
  loaded_ = true;
  unlock();
  return true;
}

void TimedText::get(TimedTextConfig &out) const {
  lock();
  out = cfg_;
  unlock();
}

bool TimedText::set(const TimedTextConfig &in) {
  TimedTextConfig c = in;
  sanitize(c);
  Blob blob = {};
  blob.magic = kMagic;
  blob.enabled = c.enabled ? 1 : 0;
  blob.intervalMin = c.intervalMin;
  blob.durationSec = c.durationSec;
  blob.count = (uint8_t)c.count;
  for (int i = 0; i < c.count; i++) {
    std::memcpy(blob.messages[i], c.messages[i], TIMED_TEXT_MAX_BYTES);
  }
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
  const esp_err_t err = nvs_set_blob(h, kKey, &blob, sizeof(blob));
  if (err == ESP_OK) nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK) return false;
  lock();
  cfg_ = c;
  sinceLast_ = 0.0f;
  nextIdx_ = 0;
  active_ = false;
  activeT_ = 0.0f;
  loaded_ = true;
  unlock();
  return true;
}

// Caller must hold the lock.
void TimedText::showNext() {
  if (cfg_.count <= 0) return;
  activeIdx_ = nextIdx_ % cfg_.count;
  nextIdx_ = (activeIdx_ + 1) % cfg_.count;
  active_ = true;
  activeT_ = 0.0f;
  sinceLast_ = 0.0f;
}

void TimedText::triggerNext() {
  bool needLoad;
  lock();
  needLoad = !loaded_;
  unlock();
  if (needLoad) load();
  lock();
  showNext();
  unlock();
}

bool TimedText::active() const {
  lock();
  const bool a = active_;
  unlock();
  return a;
}

bool TimedText::enabled() const {
  lock();
  const bool e = cfg_.enabled;
  unlock();
  return e;
}

int TimedText::nextIndex() const {
  lock();
  const int n = nextIdx_;
  unlock();
  return n;
}

bool TimedText::activeBanner(char *textOut, size_t textCap, float &elapsed,
                             float &duration) const {
  if (textOut && textCap) textOut[0] = 0;
  elapsed = 0.0f;
  duration = 0.0f;
  lock();
  const bool shown = active_ && activeIdx_ >= 0 && activeIdx_ < cfg_.count &&
                     cfg_.messages[activeIdx_][0] != 0;
  if (shown) {
    if (textOut && textCap) {
      std::snprintf(textOut, textCap, "%s", cfg_.messages[activeIdx_]);
    }
    elapsed = activeT_;
    duration = (float)cfg_.durationSec;
  }
  unlock();
  return shown;
}

void TimedText::update(float dt) {
  bool needLoad;
  lock();
  needLoad = !loaded_;
  unlock();
  if (needLoad) load();
  lock();
  if (active_) {
    activeT_ += dt;
    if (activeT_ >= (float)cfg_.durationSec) {
      active_ = false;
      activeT_ = 0.0f;
    }
  }
  if (cfg_.enabled && cfg_.count > 0) {
    sinceLast_ += dt;
    if (!active_ && sinceLast_ >= (float)cfg_.intervalMin * 60.0f) {
      showNext();
    }
  }
  unlock();
}

}  // namespace app
