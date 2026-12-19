// tiny JSON parser / serializer (UTF-8), enough for the console's config & IPC
#pragma once
#include <string>
#include <vector>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <cmath>

struct Json {
  enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
  bool b = false;
  double num = 0;
  std::string str;
  std::vector<Json> arr;
  std::vector<std::pair<std::string, Json>> obj;

  static Json nullv() { return Json(); }
  static Json boolean(bool v) { Json j; j.type = BOOL; j.b = v; return j; }
  static Json number(double v) { Json j; j.type = NUM; j.num = v; return j; }
  static Json string(const std::string& s) { Json j; j.type = STR; j.str = s; return j; }
  static Json array() { Json j; j.type = ARR; return j; }
  static Json object() { Json j; j.type = OBJ; return j; }

  bool isNull() const { return type == NUL; }
  bool isObj() const { return type == OBJ; }
  bool isArr() const { return type == ARR; }
  bool isStr() const { return type == STR; }
  bool isNum() const { return type == NUM; }
  bool isBool() const { return type == BOOL; }

  const Json* find(const std::string& k) const {
    if (type != OBJ) return nullptr;
    for (const auto& p : obj) if (p.first == k) return &p.second;
    return nullptr;
  }
  bool has(const std::string& k) const { return find(k) != nullptr; }
  const Json& at(const std::string& k) const {
    static const Json nullv_;
    const Json* p = find(k);
    return p ? *p : nullv_;
  }
  Json& operator[](const std::string& k) {
    if (type != OBJ) type = OBJ;
    for (auto& p : obj) if (p.first == k) return p.second;
    obj.push_back({k, Json()});
    return obj.back().second;
  }
  void push(const Json& v) { if (type != ARR) type = ARR; arr.push_back(v); }
  size_t size() const { return type == ARR ? arr.size() : (type == OBJ ? obj.size() : 0); }
  const Json& operator[](size_t i) const { return arr[i]; }
  Json& operator[](size_t i) { return arr[i]; }

  std::string s() const { return type == STR ? str : std::string(); }
  int i(int d = 0) const { return type == NUM ? (int)num : d; }
  double d(double dv = 0) const { return type == NUM ? num : dv; }
  bool asBool(bool dv = false) const { return type == BOOL ? b : dv; }

  // ---------------- serialize ----------------
  std::string dump(int indent = -1) const {
    std::string o;
    dumpTo(o, indent, 0);
    return o;
  }
  void dumpTo(std::string& o, int indent, int depth) const {
    switch (type) {
      case NUL: o += "null"; break;
      case BOOL: o += b ? "true" : "false"; break;
      case NUM: {
        double v = num;
        if (!std::isfinite(v)) { o += "null"; break; }
        char buf[64];
        if (std::fabs(v - std::floor(v + 0.5)) < 1e-9 && std::fabs(v) < 1e15)
          snprintf(buf, sizeof(buf), "%.0f", v);
        else
          snprintf(buf, sizeof(buf), "%.15g", v);
        o += buf;
        break;
      }
      case STR: escapeTo(o); break;
      case ARR: {
        if (arr.empty()) { o += "[]"; break; }
        o += '[';
        for (size_t i = 0; i < arr.size(); ++i) {
          if (i) o += ',';
          if (indent >= 0) { o += '\n'; o.append((depth + 1) * indent, ' '); }
          arr[i].dumpTo(o, indent, depth + 1);
        }
        if (indent >= 0) { o += '\n'; o.append(depth * indent, ' '); }
        o += ']';
        break;
      }
      case OBJ: {
        if (obj.empty()) { o += "{}"; break; }
        o += '{';
        for (size_t i = 0; i < obj.size(); ++i) {
          if (i) o += ',';
          if (indent >= 0) { o += '\n'; o.append((depth + 1) * indent, ' '); }
          Json k; k.type = STR; k.str = obj[i].first; k.escapeTo(o);
          o += ':';
          if (indent >= 0) o += ' ';
          obj[i].second.dumpTo(o, indent, depth + 1);
        }
        if (indent >= 0) { o += '\n'; o.append(depth * indent, ' '); }
        o += '}';
        break;
      }
    }
  }
  void escapeTo(std::string& o) const {
    o += '"';
    for (unsigned char c : str) {
      switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
          if (c < 0x20) { char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c); o += buf; }
          else o += (char)c;
      }
    }
    o += '"';
  }

  // ---------------- parse ----------------
  static bool parse(const std::string& text, Json& out) {
    size_t i = 0;
    if (!parseValue(text, i, out, 0)) return false;
    skipWs(text, i);
    return i == text.size();
  }

private:
  static const int kMaxDepth = 64;
  static void skipWs(const std::string& t, size_t& i) {
    while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i;
  }
  static bool parseValue(const std::string& t, size_t& i, Json& out, int depth) {
    if (depth > kMaxDepth) return false;
    skipWs(t, i);
    if (i >= t.size()) return false;
    char c = t[i];
    if (c == '{') return parseObject(t, i, out, depth + 1);
    if (c == '[') return parseArray(t, i, out, depth + 1);
    if (c == '"') { std::string s; if (!parseString(t, i, s)) return false; out = Json::string(s); return true; }
    if (c == 't') { if (t.compare(i, 4, "true") == 0) { i += 4; out = Json::boolean(true); return true; } return false; }
    if (c == 'f') { if (t.compare(i, 5, "false") == 0) { i += 5; out = Json::boolean(false); return true; } return false; }
    if (c == 'n') { if (t.compare(i, 4, "null") == 0) { i += 4; out = Json(); return true; } return false; }
    // number
    if (!(c == '-' || (c >= '0' && c <= '9'))) return false;
    char* end = nullptr;
    double v = strtod(t.c_str() + i, &end);
    if (end == t.c_str() + i || !std::isfinite(v)) return false;
    i = (size_t)(end - t.c_str());
    out = Json::number(v);
    return true;
  }
  static bool parseString(const std::string& t, size_t& i, std::string& out) {
    if (t[i] != '"') return false;
    ++i;
    out.clear();
    while (i < t.size()) {
      char c = t[i++];
      if (c == '"') return true;
      if (c == '\\') {
        if (i >= t.size()) return false;
        char e = t[i++];
        switch (e) {
          case '"': out += '"'; break;
          case '\\': out += '\\'; break;
          case '/': out += '/'; break;
          case 'b': out += '\b'; break;
          case 'f': out += '\f'; break;
          case 'n': out += '\n'; break;
          case 'r': out += '\r'; break;
          case 't': out += '\t'; break;
          case 'u': {
            unsigned cp = 0;
            if (!parseHex4(t, i, cp)) return false;
            i += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= t.size() && t[i] == '\\' && t[i+1] == 'u') {
              unsigned lo = 0;
              if (parseHex4(t, i + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
              }
            }
            appendUtf8(out, cp);
            break;
          }
          default: return false;
        }
      } else {
        out += c;
      }
    }
    return false;
  }
  static bool parseHex4(const std::string& t, size_t i, unsigned& out) {
    if (i + 4 > t.size()) return false;
    unsigned v = 0;
    for (size_t k = 0; k < 4; ++k) {
      char ch = t[i + k];
      v <<= 4;
      if (ch >= '0' && ch <= '9') v |= (unsigned)(ch - '0');
      else if (ch >= 'a' && ch <= 'f') v |= (unsigned)(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') v |= (unsigned)(ch - 'A' + 10);
      else return false;
    }
    out = v;
    return true;
  }
  static void appendUtf8(std::string& o, unsigned cp) {
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
  }
  static bool parseArray(const std::string& t, size_t& i, Json& out, int depth) {
    if (t[i] != '[') return false;
    ++i;
    out = Json::array();
    skipWs(t, i);
    if (i < t.size() && t[i] == ']') { ++i; return true; }
    while (true) {
      Json v;
      if (!parseValue(t, i, v, depth)) return false;
      out.push(v);
      skipWs(t, i);
      if (i >= t.size()) return false;
      if (t[i] == ',') { ++i; continue; }
      if (t[i] == ']') { ++i; return true; }
      return false;
    }
  }
  static bool parseObject(const std::string& t, size_t& i, Json& out, int depth) {
    if (t[i] != '{') return false;
    ++i;
    out = Json::object();
    skipWs(t, i);
    if (i < t.size() && t[i] == '}') { ++i; return true; }
    while (true) {
      skipWs(t, i);
      std::string key;
      if (!parseString(t, i, key)) return false;
      skipWs(t, i);
      if (i >= t.size() || t[i] != ':') return false;
      ++i;
      Json v;
      if (!parseValue(t, i, v, depth)) return false;
      out[key] = v;
      skipWs(t, i);
      if (i >= t.size()) return false;
      if (t[i] == ',') { ++i; continue; }
      if (t[i] == '}') { ++i; return true; }
      return false;
    }
  }
};
