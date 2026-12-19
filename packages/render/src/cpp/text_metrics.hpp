#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include "utf8.hpp"
#include "xyo_render/render.hpp"

namespace xyo::render {

namespace detail {

// Approximate proportional character width ratio relative to font size in px
// calibrated for Helvetica Neue / Arial / sans-serif.
inline double charAdvanceRatio(uint32_t cp) {
  if (cp == ' ') return 0.278;
  if (cp == '!' || cp == 'i' || cp == 'l' || cp == '|' || cp == '.' || cp == ',' || cp == ':' || cp == ';') return 0.278;
  if (cp == 'I' || cp == 'j' || cp == '\'' || cp == '`') return 0.278;
  if (cp == 'f' || cp == 'r' || cp == 't' || cp == '(' || cp == ')' || cp == '[' || cp == ']' || cp == '{' || cp == '}' || cp == '/' || cp == '\\') return 0.333;
  if (cp == '"' || cp == '-') return 0.355;
  if (cp == 's' || cp == 'c' || cp == 'z' || cp == 'x' || cp == 'v' || cp == 'k' || cp == 'y' || cp == 'J') return 0.500;
  if (cp == 'a' || cp == 'b' || cp == 'd' || cp == 'e' || cp == 'g' || cp == 'h' || cp == 'n' || cp == 'o' || cp == 'p' || cp == 'q' || cp == 'u') return 0.556;
  if (cp >= '0' && cp <= '9') return 0.556;
  if (cp == 'm' || cp == 'W') return 0.889;
  if (cp == 'w' || cp == 'M') return 0.778;
  if (cp == 'G' || cp == 'O' || cp == 'Q' || cp == 'C' || cp == 'D' || cp == 'H' || cp == 'N' || cp == 'R' || cp == 'U') return 0.722;
  if (cp >= 'A' && cp <= 'Z') return 0.667;
  if (cp == '%' || cp == '@' || cp == '&') return 0.85;
  if (cp == '+' || cp == '=' || cp == '<' || cp == '>' || cp == '#' || cp == '$' || cp == '?') return 0.584;
  if (cp < 0x80) return 0.55;
  // Full-width CJK, Hiragana, Katakana, Hangul, CJK punctuation
  if ((cp >= 0x1100 && cp <= 0x11FF) ||
      (cp >= 0x2E80 && cp <= 0x9FFF) ||
      (cp >= 0xAC00 && cp <= 0xD7AF) ||
      (cp >= 0xF900 && cp <= 0xFAFF) ||
      (cp >= 0xFE30 && cp <= 0xFE6F) ||
      (cp >= 0xFF00 && cp <= 0xFF60) ||
      (cp >= 0xFFE0 && cp <= 0xFFE6) ||
      (cp >= 0x20000 && cp <= 0x2FA1F)) {
    return 1.0;
  }
  // Latin-1 / Cyrillic / Greek / Arabic / Hebrew / symbols
  return 0.58;
}

inline double parseFontSizePx(std::string_view font, double fallbackPx) {
  for (std::size_t i = 0; i < font.size(); ++i) {
    if (font[i] >= '0' && font[i] <= '9') {
      std::size_t j = i;
      while (j < font.size() && ((font[j] >= '0' && font[j] <= '9') || font[j] == '.')) ++j;
      if (j + 2 <= font.size()) {
        std::string_view unit = font.substr(j, 2);
        if (unit == "pt" || unit == "px") {
          double val = std::strtod(std::string(font.substr(i, j - i)).c_str(), nullptr);
          if (val > 0.0) {
            return (unit == "pt") ? (val * (4.0 / 3.0)) : val;
          }
        }
      }
      i = j;
    }
  }
  return fallbackPx;
}

inline bool isBoldFont(std::string_view font) {
  return font.find("bold") != std::string_view::npos ||
         font.find("600") != std::string_view::npos ||
         font.find("700") != std::string_view::npos;
}

inline bool isMediumFont(std::string_view font) {
  return font.find("500") != std::string_view::npos;
}

inline double fallbackMeasureText(std::string_view text, std::string_view font, bool isScratch2) {
  double sizePx = parseFontSizePx(font, isScratch2 ? 10.0 : 16.0);
  double weightFactor = isBoldFont(font) ? 1.06 : (isMediumFont(font) ? 1.02 : 1.0);
  double total = 0.0;
  std::size_t pos = 0;
  while (pos < text.size()) {
    uint32_t cp = utf8::nextCodepoint(text, pos);
    total += charAdvanceRatio(cp) * sizePx * weightFactor;
  }
  if (isScratch2) {
    return static_cast<double>(static_cast<int>(total + 0.5));
  }
  return total;
}

} // namespace detail

inline double measureTextWidth(
    std::string_view text,
    std::string_view font,
    bool isScratch2,
    const TextMeasureFn& customFn) {
  if (customFn) {
    double w = customFn(text, font, isScratch2);
    if (std::isfinite(w) && w >= 0.0) {
      return isScratch2 ? static_cast<double>(static_cast<int>(w + 0.5)) : w;
    }
  }
  return detail::fallbackMeasureText(text, font, isScratch2);
}

} // namespace xyo::render
