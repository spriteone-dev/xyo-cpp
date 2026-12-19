#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "utf8.hpp"

namespace xyo::render::json {

enum class Type { Null, Bool, Number, String, Array, Object };

struct Value {
  Type type = Type::Null;
  bool boolVal = false;
  double numVal = 0.0;
  std::string strVal;
  std::vector<Value> arrVal;
  // Preserve insertion order for deterministic serialization & key lookup
  std::vector<std::pair<std::string, Value>> objVal;

  static Value null() { return Value{}; }
  static Value boolean(bool b) {
    Value v;
    v.type = Type::Bool;
    v.boolVal = b;
    return v;
  }
  static Value number(double n) {
    Value v;
    v.type = Type::Number;
    v.numVal = n;
    return v;
  }
  static Value string(std::string s) {
    Value v;
    v.type = Type::String;
    v.strVal = std::move(s);
    return v;
  }
  static Value array() {
    Value v;
    v.type = Type::Array;
    return v;
  }
  static Value object() {
    Value v;
    v.type = Type::Object;
    return v;
  }

  bool isNull() const { return type == Type::Null; }
  bool isBool() const { return type == Type::Bool; }
  bool isNumber() const { return type == Type::Number; }
  bool isString() const { return type == Type::String; }
  bool isArray() const { return type == Type::Array; }
  bool isObject() const { return type == Type::Object; }

  void push(Value v) { arrVal.push_back(std::move(v)); }

  void set(std::string key, Value val) {
    for (auto& kv : objVal) {
      if (kv.first == key) {
        kv.second = std::move(val);
        return;
      }
    }
    objVal.emplace_back(std::move(key), std::move(val));
  }

  const Value* get(std::string_view key) const {
    if (type != Type::Object) return nullptr;
    for (const auto& kv : objVal) {
      if (kv.first == key) return &kv.second;
    }
    return nullptr;
  }

  std::string getString(std::string_view key, std::string_view def = "") const {
    const Value* v = get(key);
    return (v && v->isString()) ? v->strVal : std::string(def);
  }

  bool getBool(std::string_view key, bool def = false) const {
    const Value* v = get(key);
    return (v && v->isBool()) ? v->boolVal : def;
  }
};

class Parser {
 public:
  explicit Parser(std::string_view src) : src_(src) {}

  bool parse(Value& out, std::string* err = nullptr) {
    skipWs();
    if (!parseValue(out, err)) return false;
    skipWs();
    if (pos_ != src_.size()) {
      if (err) *err = "Unexpected trailing characters in JSON";
      return false;
    }
    return true;
  }

 private:
  void skipWs() {
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool parseValue(Value& out, std::string* err) {
    skipWs();
    if (pos_ >= src_.size()) {
      if (err) *err = "Unexpected end of JSON";
      return false;
    }
    char c = src_[pos_];
    if (c == '{') return parseObject(out, err);
    if (c == '[') return parseArray(out, err);
    if (c == '"') {
      out.type = Type::String;
      return parseString(out.strVal, err);
    }
    if (c == 't' && src_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out = Value::boolean(true);
      return true;
    }
    if (c == 'f' && src_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out = Value::boolean(false);
      return true;
    }
    if (c == 'n' && src_.substr(pos_, 4) == "null") {
      pos_ += 4;
      out = Value::null();
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      return parseNumber(out, err);
    }
    if (err) *err = std::string("Unexpected character in JSON: ") + c;
    return false;
  }

  bool parseObject(Value& out, std::string* err) {
    out = Value::object();
    ++pos_; // '{'
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == '}') {
      ++pos_;
      return true;
    }
    while (pos_ < src_.size()) {
      skipWs();
      if (pos_ >= src_.size() || src_[pos_] != '"') {
        if (err) *err = "Expected string key in JSON object";
        return false;
      }
      std::string key;
      if (!parseString(key, err)) return false;
      skipWs();
      if (pos_ >= src_.size() || src_[pos_] != ':') {
        if (err) *err = "Expected ':' after JSON object key";
        return false;
      }
      ++pos_;
      Value val;
      if (!parseValue(val, err)) return false;
      out.objVal.emplace_back(std::move(key), std::move(val));
      skipWs();
      if (pos_ < src_.size() && src_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < src_.size() && src_[pos_] == '}') {
        ++pos_;
        return true;
      }
      if (err) *err = "Expected ',' or '}' in JSON object";
      return false;
    }
    if (err) *err = "Unterminated JSON object";
    return false;
  }

  bool parseArray(Value& out, std::string* err) {
    out = Value::array();
    ++pos_; // '['
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (pos_ < src_.size()) {
      Value val;
      if (!parseValue(val, err)) return false;
      out.arrVal.push_back(std::move(val));
      skipWs();
      if (pos_ < src_.size() && src_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < src_.size() && src_[pos_] == ']') {
        ++pos_;
        return true;
      }
      if (err) *err = "Expected ',' or ']' in JSON array";
      return false;
    }
    if (err) *err = "Unterminated JSON array";
    return false;
  }

  bool parseHex4(uint32_t& out) {
    if (pos_ + 4 > src_.size()) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      char c = src_[pos_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
      else return false;
    }
    out = v;
    return true;
  }

  bool parseString(std::string& out, std::string* err) {
    ++pos_; // '"'
    out.clear();
    while (pos_ < src_.size()) {
      char c = src_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= src_.size()) {
          if (err) *err = "Unterminated escape in JSON string";
          return false;
        }
        char esc = src_[pos_++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            uint32_t u1 = 0;
            if (!parseHex4(u1)) {
              if (err) *err = "Invalid \\u escape in JSON string";
              return false;
            }
            if (u1 >= 0xD800 && u1 <= 0xDBFF && pos_ + 6 <= src_.size() &&
                src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
              pos_ += 2;
              uint32_t u2 = 0;
              if (!parseHex4(u2)) {
                if (err) *err = "Invalid surrogate pair in JSON string";
                return false;
              }
              uint32_t cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
              utf8::appendCodepoint(out, cp);
            } else {
              utf8::appendCodepoint(out, u1);
            }
            break;
          }
          default:
            out.push_back(esc);
            break;
        }
      } else {
        out.push_back(c);
      }
    }
    if (err) *err = "Unterminated JSON string";
    return false;
  }

  bool parseNumber(Value& out, std::string* err) {
    std::size_t start = pos_;
    if (src_[pos_] == '-') ++pos_;
    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    if (pos_ < src_.size() && src_[pos_] == '.') {
      ++pos_;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
    }
    std::string token(src_.substr(start, pos_ - start));
    char* endPtr = nullptr;
    double val = std::strtod(token.c_str(), &endPtr);
    if (!endPtr || endPtr != token.c_str() + token.size()) {
      if (err) *err = "Invalid JSON number: " + token;
      return false;
    }
    out = Value::number(val);
    return true;
  }

  std::string_view src_;
  std::size_t pos_ = 0;
};

inline void escapeString(std::string& out, std::string_view s) {
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
}

inline void stringifyInto(std::string& out, const Value& v) {
  switch (v.type) {
    case Type::Null:
      out += "null";
      break;
    case Type::Bool:
      out += v.boolVal ? "true" : "false";
      break;
    case Type::Number: {
      if (!std::isfinite(v.numVal)) {
        out += "null";
      } else {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", v.numVal);
        out += buf;
      }
      break;
    }
    case Type::String:
      escapeString(out, v.strVal);
      break;
    case Type::Array:
      out.push_back('[');
      for (std::size_t i = 0; i < v.arrVal.size(); ++i) {
        if (i > 0) out.push_back(',');
        stringifyInto(out, v.arrVal[i]);
      }
      out.push_back(']');
      break;
    case Type::Object:
      out.push_back('{');
      for (std::size_t i = 0; i < v.objVal.size(); ++i) {
        if (i > 0) out.push_back(',');
        escapeString(out, v.objVal[i].first);
        out.push_back(':');
        stringifyInto(out, v.objVal[i].second);
      }
      out.push_back('}');
      break;
  }
}

inline std::string stringify(const Value& v) {
  std::string out;
  stringifyInto(out, v);
  return out;
}

inline bool parse(std::string_view src, Value& out, std::string* err = nullptr) {
  Parser p(src);
  return p.parse(out, err);
}

} // namespace xyo::render::json
