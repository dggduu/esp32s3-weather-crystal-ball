#ifndef JSON_LITE_HPP
#define JSON_LITE_HPP

// Tiny dependency-free JSON DOM parser for the small API payloads this
// firmware handles (Open-Meteo response, web portal request bodies).
// Not for huge documents: fixed node pool, numbers as double.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace json_lite {

struct Node {
  enum Type : uint8_t { NIL, BOOL, NUMBER, STRING, ARRAY, OBJECT };
  Type type = NIL;
  bool boolean = false;
  double number = 0.0;
  char *str = nullptr;  // string value or object key
  Node *child = nullptr;  // first array element / first object member value
  Node *next = nullptr;   // next sibling
  const char *key = nullptr;  // key when this node is an object member
};

struct Document {
  static constexpr int MAX_NODES = 384;
  static constexpr size_t MAX_STR_BYTES = 4096;

  Node nodes[MAX_NODES];
  char strings[MAX_STR_BYTES];
  int nodeCount = 0;
  size_t strUsed = 0;
  Node *root = nullptr;

  const Node *get(const Node *obj, const char *key) const {
    if (!obj || obj->type != Node::OBJECT || !key) return nullptr;
    for (const Node *v = obj->child; v; v = v->next) {
      if (v->key && !std::strcmp(v->key, key)) return v;
    }
    return nullptr;
  }
  const Node *at(const Node *arr, int index) const {
    if (!arr || arr->type != Node::ARRAY || index < 0) return nullptr;
    int i = 0;
    for (const Node *v = arr->child; v; v = v->next, i++) {
      if (i == index) return v;
    }
    return nullptr;
  }
  int size(const Node *arr) const {
    if (!arr || arr->type != Node::ARRAY) return 0;
    int n = 0;
    for (const Node *v = arr->child; v; v = v->next) n++;
    return n;
  }
  const char *string(const Node *n, const char *def = nullptr) const {
    return (n && n->type == Node::STRING && n->str) ? n->str : def;
  }
  double numberOf(const Node *n, double def = NAN) const {
    return (n && n->type == Node::NUMBER) ? n->number : def;
  }
  int intOf(const Node *n, int def = 0) const {
    if (!n || n->type != Node::NUMBER) return def;
    return (int)std::lround(n->number);
  }
  bool parse(const char *text, size_t len);
};

namespace detail {

class Parser {
 public:
  Parser(Document &doc, const char *text, size_t len)
      : d_(doc), p_(text), end_(text + len) {}

  bool run() {
    skipWs();
    d_.root = parseValue(0);
    if (!d_.root) return false;
    skipWs();
    return p_ == end_;
  }

 private:
  Document &d_;
  const char *p_;
  const char *end_;

  void skipWs() {
    while (p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n')) p_++;
  }

  Node *alloc() {
    if (d_.nodeCount >= Document::MAX_NODES) return nullptr;
    Node *n = &d_.nodes[d_.nodeCount++];
    *n = Node{};
    return n;
  }

  bool putChar(char c) {
    if (d_.strUsed + 1 >= Document::MAX_STR_BYTES) return false;
    d_.strings[d_.strUsed++] = c;
    return true;
  }

  static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  char *parseStringRaw() {
    if (p_ >= end_ || *p_ != '"') return nullptr;
    p_++;
    if (d_.strUsed + 1 >= Document::MAX_STR_BYTES) return nullptr;
    char *out = &d_.strings[d_.strUsed];
    while (p_ < end_) {
      char c = *p_++;
      if (c == '"') {
        if (!putChar('\0')) return nullptr;
        return out;
      }
      if (c == '\\') {
        if (p_ >= end_) return nullptr;
        char e = *p_++;
        switch (e) {
          case '"': c = '"'; break;
          case '\\': c = '\\'; break;
          case '/': c = '/'; break;
          case 'b': c = '\b'; break;
          case 'f': c = '\f'; break;
          case 'n': c = '\n'; break;
          case 'r': c = '\r'; break;
          case 't': c = '\t'; break;
          case 'u': {
            if (end_ - p_ < 4) return nullptr;
            int v = 0;
            for (int i = 0; i < 4; i++) {
              int h = hexVal(p_[i]);
              if (h < 0) return nullptr;
              v = (v << 4) | h;
            }
            p_ += 4;
            // Encode BMP code point as UTF-8 (surrogate pairs are rare in
            // these payloads and decoded as replacement).
            if (v < 0x80) {
              if (!putChar((char)v)) return nullptr;
            } else if (v < 0x800) {
              if (!putChar((char)(0xC0 | (v >> 6)))) return nullptr;
              if (!putChar((char)(0x80 | (v & 0x3F)))) return nullptr;
            } else {
              if (!putChar((char)(0xE0 | (v >> 12)))) return nullptr;
              if (!putChar((char)(0x80 | ((v >> 6) & 0x3F)))) return nullptr;
              if (!putChar((char)(0x80 | (v & 0x3F)))) return nullptr;
            }
            continue;
          }
          default: return nullptr;
        }
      }
      if (!putChar(c)) return nullptr;
    }
    return nullptr;
  }

  Node *parseValue(int depth) {
    if (depth > 16) return nullptr;
    skipWs();
    if (p_ >= end_) return nullptr;
    const char c = *p_;
    if (c == '"') {
      Node *n = alloc();
      if (!n) return nullptr;
      n->type = Node::STRING;
      n->str = parseStringRaw();
      return n->str ? n : nullptr;
    }
    if (c == '{') return parseObject(depth);
    if (c == '[') return parseArray(depth);
    if (c == 't' && end_ - p_ >= 4 && !std::memcmp(p_, "true", 4)) {
      p_ += 4;
      Node *n = alloc();
      if (!n) return nullptr;
      n->type = Node::BOOL;
      n->boolean = true;
      return n;
    }
    if (c == 'f' && end_ - p_ >= 5 && !std::memcmp(p_, "false", 5)) {
      p_ += 5;
      Node *n = alloc();
      if (!n) return nullptr;
      n->type = Node::BOOL;
      n->boolean = false;
      return n;
    }
    if (c == 'n' && end_ - p_ >= 4 && !std::memcmp(p_, "null", 4)) {
      p_ += 4;
      Node *n = alloc();
      if (!n) return nullptr;
      n->type = Node::NIL;
      return n;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      // Copy the token into a bounded, NUL-terminated buffer: strtod() must
      // not read past `end_` when the caller's buffer is not terminated.
      char num[64];
      size_t numLen = 0;
      const char *q = p_;
      while (q < end_ && numLen + 1 < sizeof(num)) {
        const char ch = *q;
        if (!((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' ||
              ch == '.' || ch == 'e' || ch == 'E')) {
          break;
        }
        num[numLen++] = ch;
        q++;
      }
      if (numLen == 0 || (q < end_ && numLen + 1 >= sizeof(num))) return nullptr;
      num[numLen] = 0;
      char *endp = nullptr;
      const double v = std::strtod(num, &endp);
      if (!endp || endp != num + numLen) return nullptr;
      p_ = q;
      Node *n = alloc();
      if (!n) return nullptr;
      n->type = Node::NUMBER;
      n->number = v;
      return n;
    }
    return nullptr;
  }

  Node *parseArray(int depth) {
    Node *arr = alloc();
    if (!arr) return nullptr;
    arr->type = Node::ARRAY;
    p_++;  // '['
    skipWs();
    if (p_ < end_ && *p_ == ']') {
      p_++;
      return arr;
    }
    Node *tail = nullptr;
    for (;;) {
      Node *v = parseValue(depth + 1);
      if (!v) return nullptr;
      if (!tail) arr->child = v;
      else tail->next = v;
      tail = v;
      skipWs();
      if (p_ >= end_) return nullptr;
      if (*p_ == ',') {
        p_++;
        continue;
      }
      if (*p_ == ']') {
        p_++;
        return arr;
      }
      return nullptr;
    }
  }

  Node *parseObject(int depth) {
    Node *obj = alloc();
    if (!obj) return nullptr;
    obj->type = Node::OBJECT;
    p_++;  // '{'
    skipWs();
    if (p_ < end_ && *p_ == '}') {
      p_++;
      return obj;
    }
    Node *tail = nullptr;
    for (;;) {
      skipWs();
      char *key = parseStringRaw();
      if (!key) return nullptr;
      skipWs();
      if (p_ >= end_ || *p_ != ':') return nullptr;
      p_++;
      Node *v = parseValue(depth + 1);
      if (!v) return nullptr;
      v->key = key;
      if (!tail) obj->child = v;
      else tail->next = v;
      tail = v;
      skipWs();
      if (p_ >= end_) return nullptr;
      if (*p_ == ',') {
        p_++;
        continue;
      }
      if (*p_ == '}') {
        p_++;
        return obj;
      }
      return nullptr;
    }
  }
};

}  // namespace detail

inline bool Document::parse(const char *text, size_t len) {
  nodeCount = 0;
  strUsed = 0;
  root = nullptr;
  detail::Parser parser(*this, text, len);
  return parser.run();
}

}  // namespace json_lite

#endif
