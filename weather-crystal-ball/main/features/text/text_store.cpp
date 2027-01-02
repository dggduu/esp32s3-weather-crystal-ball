#include "text_store.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "json_lite.hpp"
#include "nvs.h"
#include "storage.hpp"

namespace app {

const char *textAnimName(TextAnim a) {
  switch (a) {
    case TextAnim::Typewriter: return "typewriter";
    case TextAnim::Fade: return "fade";
    case TextAnim::RuneDecode: return "rune";
    case TextAnim::Ripple: return "ripple";
    default: return "fade";
  }
}

bool parseTextAnim(const char *name, TextAnim &out) {
  if (!name) return false;
  if (!std::strcmp(name, "typewriter") || !std::strcmp(name, "type")) {
    out = TextAnim::Typewriter;
  } else if (!std::strcmp(name, "fade")) {
    out = TextAnim::Fade;
  } else if (!std::strcmp(name, "rune") || !std::strcmp(name, "decode") ||
             !std::strcmp(name, "runedecode")) {
    out = TextAnim::RuneDecode;
  } else if (!std::strcmp(name, "ripple") || !std::strcmp(name, "wave")) {
    out = TextAnim::Ripple;
  } else {
    return false;
  }
  return true;
}

const char *textPosName(TextPos p) {
  switch (p) {
    case TextPos::Top: return "top";
    case TextPos::Upper: return "upper";
    case TextPos::Center: return "center";
    case TextPos::Lower: return "lower";
    case TextPos::Bottom: return "bottom";
    case TextPos::Custom: return "custom";
    default: return "center";
  }
}

bool parseTextPos(const char *name, TextPos &out) {
  if (!name) return false;
  if (!std::strcmp(name, "top")) out = TextPos::Top;
  else if (!std::strcmp(name, "upper")) out = TextPos::Upper;
  else if (!std::strcmp(name, "center") || !std::strcmp(name, "middle")) out = TextPos::Center;
  else if (!std::strcmp(name, "lower")) out = TextPos::Lower;
  else if (!std::strcmp(name, "bottom")) out = TextPos::Bottom;
  else if (!std::strcmp(name, "custom")) out = TextPos::Custom;
  else return false;
  return true;
}

namespace text {
namespace {

constexpr const char *kNs = "sgtext";
constexpr const char *kKey = "script";
constexpr uint32_t kMagic = 0x54585431u;  // "TXT1"
std::atomic<uint32_t> g_rev{1};

struct Blob {
  uint32_t magic;
  uint16_t version;
  uint16_t count;
  TextLineData lines[TEXT_MAX_LINES];
};

void sanitize(TextScript &s) {
  if (s.count < 0) s.count = 0;
  if (s.count > TEXT_MAX_LINES) s.count = TEXT_MAX_LINES;
  for (int i = 0; i < s.count; i++) {
    TextLineData &l = s.lines[i];
    l.text[TEXT_MAX_BYTES - 1] = 0;
    if (l.durationMs < 300) l.durationMs = 300;
    if (l.durationMs > 60000) l.durationMs = 60000;
    if ((uint8_t)l.inAnim >= (uint8_t)TextAnim::Count) l.inAnim = TextAnim::Fade;
    if ((uint8_t)l.outAnim >= (uint8_t)TextAnim::Count) l.outAnim = TextAnim::Fade;
    if ((uint8_t)l.pos > (uint8_t)TextPos::Custom) l.pos = TextPos::Center;
    if (l.font > 3) l.font = 0;
    if (l.pos == TextPos::Custom) {
      if (l.x < 0) l.x = 0;
      if (l.x > 360) l.x = 360;
      if (l.y < 0) l.y = 0;
      if (l.y > 360) l.y = 360;
    }
  }
}

}  // namespace

namespace {

uint32_t parseJsonColor(const json_lite::Document *doc, const json_lite::Node *n,
                        uint32_t def) {
  if (!n) return def;
  if (n->type == json_lite::Node::NUMBER) {
    const uint32_t v = (uint32_t)n->number;
    return v == 0 ? 0xFFFFFFu : (v & 0xFFFFFFu);
  }
  const char *s = doc->string(n, nullptr);
  if (!s) return def;
  if (*s == '#') s++;
  else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  uint32_t v = 0;
  int digits = 0;
  while (*s && digits < 6) {
    const char c = *s++;
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return def;
    v = (v << 4) | (uint32_t)d;
    digits++;
  }
  return digits ? (v & 0xFFFFFFu) : def;
}

// Load a text resource JSON file from littlefs: /text/<id>.json
// Format: {"title":"...","lines":[{"text":"...","durationMs":4000,
//          "in":"fade","out":"fade","pos":"center","x":180,"y":180,
//          "font":0,"color":"#ffffff","shadow":true}, ...]}
bool loadResourceScript(const char *id, TextScript &out) {
  if (!id || !*id) return false;
  char rel[128];
  std::snprintf(rel, sizeof(rel), "/text/%s.json", id);
  constexpr size_t kCap = 16384;
  char *buf = (char *)std::malloc(kCap);
  if (!buf) return false;
  size_t len = 0;
  const bool readOk = storage::readText(rel, buf, kCap, &len);
  if (!readOk) {
    std::free(buf);
    return false;
  }
  auto *doc = new (std::nothrow) json_lite::Document();
  if (!doc) {
    std::free(buf);
    return false;
  }
  const bool parsed = doc->parse(buf, len);
  std::free(buf);
  if (!parsed || !doc->root || doc->root->type != json_lite::Node::OBJECT) {
    delete doc;
    return false;
  }
  const json_lite::Node *lines = doc->get(doc->root, "lines");
  if (!lines || lines->type != json_lite::Node::ARRAY) {
    delete doc;
    return false;
  }
  out = TextScript{};
  const int n = doc->size(lines);
  out.count = n > TEXT_MAX_LINES ? TEXT_MAX_LINES : n;
  for (int i = 0; i < out.count; i++) {
    const json_lite::Node *ln = doc->at(lines, i);
    TextLineData &d = out.lines[i];
    const char *text = doc->string(doc->get(ln, "text"), "");
    std::snprintf(d.text, sizeof(d.text), "%s", text ? text : "");
    const double dur = doc->numberOf(doc->get(ln, "durationMs"),
                                     doc->numberOf(doc->get(ln, "duration_ms"), 4000.0));
    d.durationMs = (uint16_t)(dur < 300 ? 300 : (dur > 60000 ? 60000 : dur));
    const json_lite::Node *inN = doc->get(ln, "in");
    if (!inN) inN = doc->get(ln, "inAnim");
    const json_lite::Node *outN = doc->get(ln, "out");
    if (!outN) outN = doc->get(ln, "outAnim");
    TextAnim a = TextAnim::Fade;
    if (parseTextAnim(doc->string(inN, "fade"), a)) d.inAnim = a;
    a = TextAnim::Fade;
    if (parseTextAnim(doc->string(outN, "fade"), a)) d.outAnim = a;
    TextPos p = TextPos::Center;
    if (parseTextPos(doc->string(doc->get(ln, "pos"), "center"), p)) d.pos = p;
    d.x = (int16_t)doc->intOf(doc->get(ln, "x"), 180);
    d.y = (int16_t)doc->intOf(doc->get(ln, "y"), 180);
    d.font = (uint8_t)doc->intOf(doc->get(ln, "font"), 0);
    d.color = parseJsonColor(doc, doc->get(ln, "color"), 0xFFFFFFu);
    const json_lite::Node *sh = doc->get(ln, "shadow");
    if (sh && sh->type == json_lite::Node::BOOL) d.shadow = sh->boolean;
    else if (sh && sh->type == json_lite::Node::NUMBER) d.shadow = sh->number != 0;
  }
  delete doc;
  return out.count > 0;
}

void builtinFallbackScript(TextScript &out) {
  out = TextScript{};
  auto add = [&](const char *text, uint16_t dur, TextAnim in, TextAnim animOut,
                 TextPos pos, int16_t y, uint32_t color) {
    if (out.count >= TEXT_MAX_LINES) return;
    TextLineData &d = out.lines[out.count++];
    std::snprintf(d.text, sizeof(d.text), "%s", text);
    d.durationMs = dur;
    d.inAnim = in;
    d.outAnim = animOut;
    d.pos = pos;
    d.x = 180;
    d.y = y;
    d.font = 0;
    d.color = color;
    d.shadow = true;
  };
  add("雪落无声，灯火可亲", 4600, TextAnim::Typewriter, TextAnim::Fade,
      TextPos::Center, 180, 0xFFFFFFu);
  add("透明渐显的第二行文字", 4200, TextAnim::Fade, TextAnim::Fade,
      TextPos::Upper, 110, 0xBFE3FFu);
  add("符文解码 RUNE DECODE", 4600, TextAnim::RuneDecode, TextAnim::Fade,
      TextPos::Center, 180, 0xFFE6A8u);
  add("像水波一样浮起，又慢慢消失", 5200, TextAnim::Ripple, TextAnim::Ripple,
      TextPos::Lower, 260, 0xFFFFFFu);
}

}  // namespace

void defaultScript(TextScript &out) {
  // Active text resource stored in littlefs (/littlefs/text/<id>.json,
  // selected in the web portal or via the CLI). Falls back to a small
  // built-in script when the filesystem has no usable resource.
  char id[storage::kMaxName] = {};
  storage::getSelection("text", id, sizeof(id), "default");
  if (!loadResourceScript(id, out)) {
    if (std::strcmp(id, "default") != 0 && loadResourceScript("default", out)) {
      return;
    }
    builtinFallbackScript(out);
  }
  sanitize(out);
}

bool loadSaved(TextScript &out) {
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READONLY, &h) != ESP_OK) return false;
  Blob blob = {};
  size_t len = sizeof(blob);
  const esp_err_t err = nvs_get_blob(h, kKey, &blob, &len);
  nvs_close(h);
  if (err != ESP_OK || len < 8 || blob.magic != kMagic || blob.count > TEXT_MAX_LINES) {
    return false;
  }
  out = TextScript{};
  out.count = (int)blob.count;
  for (int i = 0; i < out.count; i++) out.lines[i] = blob.lines[i];
  sanitize(out);
  return true;
}

bool save(const TextScript &script) {
  TextScript clean = script;
  sanitize(clean);
  if (clean.count <= 0) return clearSaved();
  Blob blob = {};
  blob.magic = kMagic;
  blob.version = 1;
  blob.count = (uint16_t)clean.count;
  for (int i = 0; i < clean.count; i++) blob.lines[i] = clean.lines[i];
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
  const esp_err_t err = nvs_set_blob(h, kKey, &blob, sizeof(blob));
  if (err == ESP_OK) nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK) return false;
  bumpRevision();
  return true;
}

bool clearSaved() {
  nvs_handle_t h = 0;
  if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
  const esp_err_t err = nvs_erase_key(h, kKey);
  if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) nvs_commit(h);
  nvs_close(h);
  bumpRevision();
  return true;
}

bool hasSaved() {
  TextScript tmp;
  return loadSaved(tmp);
}

void effectiveScript(TextScript &out) {
  if (!loadSaved(out)) defaultScript(out);
}

uint32_t revision() { return g_rev.load(std::memory_order_relaxed); }
void bumpRevision() { g_rev.fetch_add(1, std::memory_order_relaxed); }

}  // namespace text
}  // namespace app
