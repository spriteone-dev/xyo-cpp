#pragma once

#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xyo::render::svg {

inline std::string fmtNum(double v) {
  if (!std::isfinite(v)) return "0";
  if (std::abs(v) < 1e-12) return "0";
  double rounded = std::round(v);
  if (std::abs(v - rounded) < 1e-9 && std::abs(rounded) < 1e15) {
    return std::to_string(static_cast<long long>(rounded));
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.10g", v);
  return std::string(buf);
}

inline std::string fmtFixed2(double v) {
  if (!std::isfinite(v)) return "0";
  double r = std::round(v * 100.0) / 100.0;
  if (std::abs(r) < 1e-9) return "0";
  double ri = std::round(r);
  if (std::abs(r - ri) < 1e-9) {
    return std::to_string(static_cast<long long>(ri));
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.2f", r);
  std::string s(buf);
  while (!s.empty() && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  return s;
}

inline std::string escapeXml(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

struct Elem {
  std::string tag;
  std::vector<std::pair<std::string, std::string>> attrs;
  std::string text;
  std::string rawXml; // If non-empty and tag is empty, emits rawXml verbatim
  std::vector<Elem> children;

  static Elem raw(std::string xml) {
    Elem e;
    e.rawXml = std::move(xml);
    return e;
  }

  static Elem make(std::string tagName) {
    Elem e;
    e.tag = std::move(tagName);
    return e;
  }

  Elem& attr(std::string key, std::string val) {
    for (auto& kv : attrs) {
      if (kv.first == key) {
        kv.second = std::move(val);
        return *this;
      }
    }
    attrs.emplace_back(std::move(key), std::move(val));
    return *this;
  }

  Elem& attrNum(std::string key, double val) {
    return attr(std::move(key), fmtNum(val));
  }

  Elem& addClass(std::string_view cls) {
    if (cls.empty()) return *this;
    for (auto& kv : attrs) {
      if (kv.first == "class") {
        if (!kv.second.empty()) kv.second.push_back(' ');
        kv.second += cls;
        return *this;
      }
    }
    attrs.emplace_back("class", std::string(cls));
    return *this;
  }

  Elem& removeClass(std::string_view cls) {
    for (auto& kv : attrs) {
      if (kv.first == "class") {
        std::string res;
        std::size_t i = 0;
        while (i < kv.second.size()) {
          while (i < kv.second.size() && kv.second[i] == ' ') ++i;
          std::size_t j = i;
          while (j < kv.second.size() && kv.second[j] != ' ') ++j;
          if (j > i) {
            std::string_view tok(kv.second.data() + i, j - i);
            if (tok != cls) {
              if (!res.empty()) res.push_back(' ');
              res += tok;
            }
          }
          i = j;
        }
        kv.second = std::move(res);
        return *this;
      }
    }
    return *this;
  }

  Elem& addChild(Elem child) {
    children.push_back(std::move(child));
    return *this;
  }

  Elem& move(double dx, double dy) {
    return attr("transform", "translate(" + fmtNum(dx) + " " + fmtNum(dy) + ")");
  }

  void serializeInto(std::string& out) const {
    if (tag.empty()) {
      out += rawXml;
      return;
    }
    out.push_back('<');
    out += tag;
    for (const auto& [k, v] : attrs) {
      out.push_back(' ');
      out += k;
      out += "=\"";
      out += escapeXml(v);
      out.push_back('"');
    }
    if (children.empty() && text.empty() && rawXml.empty()) {
      out += "/>";
      return;
    }
    out.push_back('>');
    if (!text.empty()) {
      out += escapeXml(text);
    }
    if (!rawXml.empty()) {
      out += rawXml;
    }
    for (const auto& c : children) {
      c.serializeInto(out);
    }
    out += "</";
    out += tag;
    out.push_back('>');
  }

  std::string serialize() const {
    std::string out;
    serializeInto(out);
    return out;
  }
};

inline Elem group(std::vector<Elem> children = {}) {
  Elem g = Elem::make("g");
  g.children = std::move(children);
  return g;
}

inline Elem moved(double dx, double dy, Elem el) {
  el.move(dx, dy);
  return el;
}

inline Elem rect(double w, double h) {
  Elem r = Elem::make("rect");
  r.attr("x", "0").attr("y", "0").attrNum("width", w).attrNum("height", h);
  return r;
}

inline Elem roundRect(double w, double h) {
  return rect(w, h).attr("rx", "4").attr("ry", "4");
}

inline Elem pillRect(double w, double h) {
  double r = h / 2.0;
  return rect(w, h).attrNum("rx", r).attrNum("ry", r);
}

inline Elem textEl(double x, double y, std::string content, std::string cls) {
  Elem t = Elem::make("text");
  t.attr("class", std::move(cls)).attrNum("x", x).attrNum("y", y);
  t.text = std::move(content);
  return t;
}

inline Elem useSymbol(std::string href) {
  Elem u = Elem::make("use");
  u.attr("href", std::move(href));
  return u;
}

inline Elem pathEl(std::string d, std::string cls = "") {
  Elem p = Elem::make("path");
  if (!cls.empty()) p.attr("class", std::move(cls));
  p.attr("d", std::move(d));
  return p;
}

} // namespace xyo::render::svg
