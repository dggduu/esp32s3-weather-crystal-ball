#include "timed_text.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "json_lite.hpp"
#include "nvs.h"
#include "sarasa_fonts.hpp"
#include "storage.hpp"

namespace app {

namespace {
constexpr const char *kNs = "sgtimed";
constexpr const char *kKey = "cfg";
constexpr uint32_t kMagic = 0x54545833u;       // "TTX3": daily HH:MM schedule
constexpr uint32_t kMagicLegacy = 0x54545832u; // "TTX2": old interval loop

// Default times used when migrating the old interval/messages format.
constexpr uint8_t kDefaultTimes[TIMED_TEXT_MAX_ENTRIES][2] = {
    {8, 0}, {12, 0}, {18, 0}, {20, 0},
    {9, 30}, {14, 0}, {16, 0}, {22, 0},
};

struct Blob {
  uint32_t magic;
  uint8_t enabled;
  uint8_t count;
  uint16_t durationSec;
  TimedTextEntry entries[TIMED_TEXT_MAX_ENTRIES];
};

// Old NVS layout kept only for migrating existing devices.
struct LegacyBlob {
  uint32_t magic;
  uint8_t enabled;
  uint16_t intervalMin;
  uint16_t durationSec;
  uint8_t count;
  char messages[TIMED_TEXT_MAX_ENTRIES][TIMED_TEXT_MAX_BYTES];
};

bool parseClock(const char *s, int &hour, int &minute) {
  if (!s) return false;
  int h = -1, m = -1;
  if (std::sscanf(s, "%d:%d", &h, &m) != 2) return false;
  if (h < 0 || h > 23 || m < 0 || m > 59) return false;
  hour = h;
  minute = m;
  return true;
}

void setEntry(TimedTextEntry &e, int hour, int minute, const char *text) {
  e = TimedTextEntry{};
  e.hour = (uint8_t)hour;
  e.minute = (uint8_t)minute;
  std::snprintf(e.text, sizeof(e.text), "%s", text ? text : "");
}

// Add legacy messages as daily reminders at default times (08:00, 12:00, ...).
void appendLegacyMessages(TimedTextConfig &out, const char *msgs[],
                          int msgCount) {
  const int n = msgCount > TIMED_TEXT_MAX_ENTRIES ? TIMED_TEXT_MAX_ENTRIES : msgCount;
  for (int i = 0; i < n; i++) {
    const char *m = msgs[i] ? msgs[i] : "";
    if (!*m) continue;
    TimedTextEntry &e = out.entries[out.count++];
    setEntry(e, kDefaultTimes[i][0], kDefaultTimes[i][1], m);
  }
}

// Default config from the active littlefs resource /timed_text/<id>.json:
// {"enabled":false,"durationSec":8,
//  "entries":[{"time":"08:00","text":"记得喝水"}, ...]}
// The legacy {"intervalMin":10,"messages":[...]} form is still accepted.
void loadResourceDefaults(TimedTextConfig &out) {
  out = TimedTextConfig{};
  out.enabled = false;
  out.durationSec = 8;
  char id[storage::kMaxName] = {};
  storage::getSelection("timed_text", id, sizeof(id), "default");
  char rel[128];
  std::snprintf(rel, sizeof(rel), "/timed_text/%s.json", id);
  constexpr size_t kCap = 8192;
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
          const double du = doc->numberOf(doc->get(doc->root, "durationSec"), 8.0);
          out.durationSec = (uint16_t)(du < 1 ? 1 : (du > 120 ? 120 : du));
          const json_lite::Node *arr = doc->get(doc->root, "entries");
          if (arr && arr->type == json_lite::Node::ARRAY) {
            const int n = doc->size(arr);
            for (int i = 0; i < n && out.count < TIMED_TEXT_MAX_ENTRIES; i++) {
              const json_lite::Node *item = doc->at(arr, i);
              if (!item || item->type != json_lite::Node::OBJECT) continue;
              int h = 0, m = 0;
              if (!parseClock(doc->string(doc->get(item, "time"), nullptr), h, m)) {
                continue;
              }
              const char *text = doc->string(doc->get(item, "text"), "");
              if (!text || !*text) {
                text = doc->string(doc->get(item, "message"), "");
              }
              if (!text || !*text) continue;
              setEntry(out.entries[out.count++], h, m, text);
            }
          } else {
            // Legacy resource format: messages[] without times.
            const json_lite::Node *msgs = doc->get(doc->root, "messages");
            if (msgs && msgs->type == json_lite::Node::ARRAY) {
              const char *tmp[TIMED_TEXT_MAX_ENTRIES] = {};
              const int n = doc->size(msgs);
              const int lim = n > TIMED_TEXT_MAX_ENTRIES ? TIMED_TEXT_MAX_ENTRIES : n;
              char storageBuf[TIMED_TEXT_MAX_ENTRIES][TIMED_TEXT_MAX_BYTES] = {};
              for (int i = 0; i < lim; i++) {
                const char *s = doc->string(doc->at(msgs, i), "");
                std::snprintf(storageBuf[i], TIMED_TEXT_MAX_BYTES, "%s", s ? s : "");
                tmp[i] = storageBuf[i];
              }
              appendLegacyMessages(out, tmp, lim);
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
    static const char *kFallback[] = {"记得喝水", "窗外下雪了", "今天也要开心"};
    for (int i = 0; i < 3; i++) {
      setEntry(out.entries[out.count++], kDefaultTimes[i][0], kDefaultTimes[i][1],
               kFallback[i]);
    }
  }
}
}  // namespace

TimedText &timedText() {
  static TimedText instance;
  return instance;
}

void TimedText::sanitize(TimedTextConfig &c) const {
  if (c.durationSec < 1) c.durationSec = 1;
  if (c.durationSec > 120) c.durationSec = 120;
  if (c.count < 0) c.count = 0;
  if (c.count > TIMED_TEXT_MAX_ENTRIES) c.count = TIMED_TEXT_MAX_ENTRIES;
  int w = 0;
  for (int i = 0; i < c.count; i++) {
    TimedTextEntry &e = c.entries[i];
    e.text[TIMED_TEXT_MAX_BYTES - 1] = 0;
    if (e.hour > 23 || e.minute > 59 || !e.text[0]) continue;
    if (w != i) c.entries[w] = e;
    w++;
  }
  c.count = w;
  if (c.count == 0) c.enabled = false;
}

void TimedText::resetRuntimeLocked() {
  manualIdx_ = 0;
  active_ = false;
  activeIdx_ = -1;
  activeT_ = 0.0f;
  pendingCount_ = 0;
  for (int i = 0; i < TIMED_TEXT_MAX_ENTRIES; i++) lastFiredDay_[i] = 0;
}

// Builds the effective config (NVS override, else the active littlefs
// resource) and installs it under the lock. NVS/littlefs I/O stays outside.
void TimedText::load() {
  TimedTextConfig cfg{};
  bool loaded = false;
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READONLY, &h) == ESP_OK) {
    uint8_t raw[sizeof(Blob) > sizeof(LegacyBlob) ? sizeof(Blob) : sizeof(LegacyBlob)] = {};
    size_t len = sizeof(raw);
    if (nvs_get_blob(h, kKey, &raw, &len) == ESP_OK && len >= 4) {
      uint32_t magic = 0;
      std::memcpy(&magic, raw, sizeof(magic));
      if (magic == kMagic && len >= sizeof(Blob)) {
        Blob blob = {};
        std::memcpy(&blob, raw, sizeof(blob));
        cfg.enabled = blob.enabled != 0;
        cfg.durationSec = blob.durationSec;
        cfg.count = blob.count;
        for (int i = 0; i < TIMED_TEXT_MAX_ENTRIES; i++) {
          cfg.entries[i] = blob.entries[i];
          cfg.entries[i].text[TIMED_TEXT_MAX_BYTES - 1] = 0;
        }
        loaded = true;
      } else if (magic == kMagicLegacy && len >= sizeof(LegacyBlob)) {
        // Migrate old interval-based messages to daily default time points.
        LegacyBlob blob = {};
        std::memcpy(&blob, raw, sizeof(blob));
        cfg.enabled = blob.enabled != 0;
        cfg.durationSec = blob.durationSec;
        const int n = blob.count > TIMED_TEXT_MAX_ENTRIES ? TIMED_TEXT_MAX_ENTRIES
                                                          : blob.count;
        for (int i = 0; i < n && cfg.count < TIMED_TEXT_MAX_ENTRIES; i++) {
          blob.messages[i][TIMED_TEXT_MAX_BYTES - 1] = 0;
          if (!blob.messages[i][0]) continue;
          setEntry(cfg.entries[cfg.count++], kDefaultTimes[i][0], kDefaultTimes[i][1],
                   blob.messages[i]);
        }
        loaded = true;
      }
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
  resetRuntimeLocked();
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
  resetRuntimeLocked();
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
  blob.count = (uint8_t)c.count;
  blob.durationSec = c.durationSec;
  for (int i = 0; i < c.count; i++) blob.entries[i] = c.entries[i];
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
  const esp_err_t err = nvs_set_blob(h, kKey, &blob, sizeof(blob));
  if (err == ESP_OK) nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK) return false;
  lock();
  cfg_ = c;
  resetRuntimeLocked();
  loaded_ = true;
  unlock();
  return true;
}

// Caller must hold the lock.
void TimedText::startEntryLocked(int index) {
  if (index < 0 || index >= cfg_.count) return;
  if (!cfg_.entries[index].text[0]) return;
  active_ = true;
  activeIdx_ = index;
  activeT_ = 0.0f;
}

// Caller must hold the lock.
void TimedText::enqueueLocked(int index) {
  if (index < 0 || index >= cfg_.count) return;
  if (pendingCount_ >= TIMED_TEXT_MAX_ENTRIES) return;
  pending_[pendingCount_++] = index;
}

void TimedText::triggerNext() {
  bool needLoad;
  lock();
  needLoad = !loaded_;
  unlock();
  if (needLoad) load();
  lock();
  if (cfg_.count > 0) {
    const int idx = manualIdx_ % cfg_.count;
    manualIdx_ = (idx + 1) % cfg_.count;
    startEntryLocked(idx);
  }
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
  const int n = manualIdx_;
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
                     cfg_.entries[activeIdx_].text[0] != 0;
  if (shown) {
    if (textOut && textCap) {
      std::snprintf(textOut, textCap, "%s", cfg_.entries[activeIdx_].text);
    }
    elapsed = activeT_;
    duration = (float)cfg_.durationSec;
  }
  unlock();
  return shown;
}

void TimedText::update(float dt, int hour, int minute, uint32_t dayKey) {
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
      activeIdx_ = -1;
      activeT_ = 0.0f;
    }
  }
  // Show queued entries (e.g. multiple reminders scheduled for the same minute).
  if (!active_ && pendingCount_ > 0) {
    const int idx = pending_[0];
    for (int i = 1; i < pendingCount_; i++) pending_[i - 1] = pending_[i];
    pendingCount_--;
    startEntryLocked(idx);
  }
  // Daily schedule: fire each entry once when the local clock matches HH:MM.
  if (cfg_.enabled && hour >= 0 && hour < 24 && minute >= 0 && minute < 60 &&
      dayKey != 0) {
    for (int i = 0; i < cfg_.count; i++) {
      const TimedTextEntry &e = cfg_.entries[i];
      if (e.hour != hour || e.minute != minute) continue;
      if (lastFiredDay_[i] == dayKey) continue;
      lastFiredDay_[i] = dayKey;
      if (!active_ && pendingCount_ == 0) {
        startEntryLocked(i);
      } else {
        enqueueLocked(i);
      }
    }
  }
  unlock();
}

namespace {

namespace g2 = shapoco::gfx2d;

inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

int utf8Next(const char *&p) {
  const unsigned char c = (unsigned char)*p;
  if (!c) return 0;
  if (c < 0x80) {
    p += 1;
    return c;
  }
  if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
    const int cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
    p += 2;
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
    const int cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) |
                   (p[2] & 0x3F);
    p += 3;
    return cp;
  }
  if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
      (p[3] & 0xC0) == 0x80) {
    const int cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) |
                   ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    p += 4;
    return cp;
  }
  p += 1;
  return '?';
}

int decodeUtf8(const char *s, int *out, int maxOut) {
  int n = 0;
  const char *p = s ? s : "";
  while (*p && n < maxOut) {
    const int cp = utf8Next(p);
    if (cp) out[n++] = cp;
  }
  return n;
}

int advanceOf(g2::Graphics2D &g, int code) {
  const g2::TextMetrics m = g.charMetrics(code);
  return m.width;
}

}  // namespace

void drawTimedTextBanner(g2::Graphics2D &g, int y, int rows, int width,
                         const char *text, float elapsed, float duration) {
  (void)y;
  (void)rows;
  if (!text || !*text) return;
  const float fadeIn = 0.35f, fadeOut = 0.55f;
  float a = 1.0f;
  if (elapsed < fadeIn) a = elapsed / fadeIn;
  if (elapsed > duration - fadeOut) a = (duration - elapsed) / fadeOut;
  a = clampf(a, 0.0f, 1.0f);
  if (a <= 0.01f) return;
  g.setBlendMode(g2::BlendMode::ALPHA);
  g.setAntialias(true);
  g.setOpacity(255);
  g.clearTextEffects();
  g.setFont(&fonts::Sarasa21);
  int codes[TIMED_TEXT_MAX_BYTES] = {};
  const int n = decodeUtf8(text, codes, TIMED_TEXT_MAX_BYTES);
  int totalW = 0;
  for (int i = 0; i < n; i++) totalW += advanceOf(g, codes[i]);
  const int maxW = width - 28;
  if (totalW > maxW) {
    g.setFont(&fonts::Sarasa12);
    totalW = 0;
    for (int i = 0; i < n; i++) totalW += advanceOf(g, codes[i]);
  }
  const g2::TextMetrics m = g.textMetrics(text);
  const int cx = width / 2;
  const int cy = 302;
  const int bx = cx - totalW / 2 - 12;
  const int bw = totalW + 24;
  const int bh = m.inkHeight + 18;
  const int by = cy - bh / 2;
  const int panelA = (int)(a * 165.0f);
  g.setOpacity(255);
  g.fillRoundRect(bx, by, bw, bh, 10, g2::makeColor(8, 12, 24, panelA));
  const int reveal = (int)clampf(elapsed / 0.8f, 0.0f, 1.0f) * n;
  g.setTextColor(g2::makeColor(245, 250, 255, 255));
  g.setAntialias(false);
  int px = cx - totalW / 2;
  const int py = cy - (int)(0.5f * (float)m.inkHeight) - m.inkY;
  for (int i = 0; i < n && i < reveal; i++) {
    g.setOpacity((int)(a * 255.0f));
    g.drawChar(px, py, codes[i]);
    px += advanceOf(g, codes[i]);
  }
  g.setOpacity(255);
  g.clearTextEffects();
}

}  // namespace app
