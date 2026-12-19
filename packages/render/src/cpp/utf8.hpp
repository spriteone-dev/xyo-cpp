#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace xyo::render::utf8 {

// Decode one UTF-8 codepoint starting at pos; advances pos.
inline uint32_t nextCodepoint(std::string_view s, std::size_t& pos) {
  if (pos >= s.size()) return 0;
  unsigned char b0 = static_cast<unsigned char>(s[pos]);
  if (b0 < 0x80) {
    pos += 1;
    return b0;
  }
  if ((b0 & 0xE0) == 0xC0 && pos + 1 < s.size()) {
    uint32_t cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[pos + 1]) & 0x3F);
    pos += 2;
    return cp;
  }
  if ((b0 & 0xF0) == 0xE0 && pos + 2 < s.size()) {
    uint32_t cp = ((b0 & 0x0F) << 12) |
                  ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 6) |
                  (static_cast<unsigned char>(s[pos + 2]) & 0x3F);
    pos += 3;
    return cp;
  }
  if ((b0 & 0xF8) == 0xF0 && pos + 3 < s.size()) {
    uint32_t cp = ((b0 & 0x07) << 18) |
                  ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 12) |
                  ((static_cast<unsigned char>(s[pos + 2]) & 0x3F) << 6) |
                  (static_cast<unsigned char>(s[pos + 3]) & 0x3F);
    pos += 4;
    return cp;
  }
  pos += 1;
  return b0;
}

inline void appendCodepoint(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// Unicode simple lowercase mapping covering ASCII, Latin-1 Supplement, Latin Extended-A/B,
// Greek & Coptic, Cyrillic, Armenian, Georgian, and Latin Extended Additional.
inline uint32_t toLowerCodepoint(uint32_t cp) {
  if (cp >= 'A' && cp <= 'Z') return cp + 32;
  // Latin-1 Supplement: À-Ö (0xC0-0xD6), Ø-Þ (0xD8-0xDE)
  if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) {
    return cp + 32;
  }
  // Latin Extended-A: pairs (even -> +1)
  if (cp >= 0x0100 && cp <= 0x012E && (cp & 1) == 0) return cp + 1;
  if (cp == 0x0130) return 'i'; // İ -> i (JS toLowerCase uses i + combining dot, for matching i)
  if (cp >= 0x0132 && cp <= 0x0136 && (cp & 1) == 0) return cp + 1;
  if (cp >= 0x0139 && cp <= 0x0147 && (cp & 1) == 1) return cp + 1;
  if (cp >= 0x014A && cp <= 0x0176 && (cp & 1) == 0) return cp + 1;
  if (cp == 0x0178) return 0x00FF; // Ÿ -> ÿ
  if (cp >= 0x0179 && cp <= 0x017D && (cp & 1) == 1) return cp + 1;
  // Latin Extended-B common
  if (cp >= 0x01CD && cp <= 0x01DB && (cp & 1) == 1) return cp + 1;
  if (cp >= 0x01DE && cp <= 0x01EE && (cp & 1) == 0) return cp + 1;
  if (cp >= 0x01F8 && cp <= 0x021E && (cp & 1) == 0) return cp + 1;
  if (cp >= 0x0222 && cp <= 0x0232 && (cp & 1) == 0) return cp + 1;
  // Greek & Coptic
  if (cp >= 0x0386 && cp <= 0x0386) return 0x03AC;
  if (cp >= 0x0388 && cp <= 0x038A) return cp + 37;
  if (cp == 0x038C) return 0x03CC;
  if (cp >= 0x038E && cp <= 0x038F) return cp + 63;
  if (cp >= 0x0391 && cp <= 0x03A1) return cp + 32;
  if (cp >= 0x03A3 && cp <= 0x03AB) return cp + 32;
  // Cyrillic
  if (cp >= 0x0400 && cp <= 0x040F) return cp + 80;
  if (cp >= 0x0410 && cp <= 0x042F) return cp + 32;
  if (cp >= 0x0460 && cp <= 0x0480 && (cp & 1) == 0) return cp + 1;
  if (cp >= 0x048A && cp <= 0x04BE && (cp & 1) == 0) return cp + 1;
  if (cp >= 0x04C1 && cp <= 0x04CD && (cp & 1) == 1) return cp + 1;
  if (cp >= 0x04D0 && cp <= 0x052E && (cp & 1) == 0) return cp + 1;
  // Armenian
  if (cp >= 0x0531 && cp <= 0x0556) return cp + 48;
  // Latin Extended Additional
  if (cp >= 0x1E00 && cp <= 0x1E94 && (cp & 1) == 0) return cp + 1;
  if (cp >= 0x1EA0 && cp <= 0x1EFE && (cp & 1) == 0) return cp + 1;
  // Fullwidth Latin
  if (cp >= 0xFF21 && cp <= 0xFF3A) return cp + 32;
  return cp;
}

inline std::string toLowerUtf8(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  std::size_t pos = 0;
  while (pos < s.size()) {
    uint32_t cp = nextCodepoint(s, pos);
    appendCodepoint(out, toLowerCodepoint(cp));
  }
  return out;
}

inline bool isWhitespaceCp(uint32_t cp) {
  return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f' || cp == '\v' ||
         cp == 0x00A0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
         cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000 || cp == 0xFEFF;
}

inline std::string trimUtf8(std::string_view s) {
  std::size_t start = 0;
  while (start < s.size()) {
    std::size_t prev = start;
    uint32_t cp = nextCodepoint(s, start);
    if (!isWhitespaceCp(cp)) {
      start = prev;
      break;
    }
  }
  // Find end by scanning from start
  std::size_t end = start;
  std::size_t pos = start;
  while (pos < s.size()) {
    uint32_t cp = nextCodepoint(s, pos);
    if (!isWhitespaceCp(cp)) {
      end = pos;
    }
  }
  return std::string(s.substr(start, end - start));
}

inline std::vector<uint32_t> decodeAll(std::string_view s) {
  std::vector<uint32_t> cps;
  cps.reserve(s.size());
  std::size_t pos = 0;
  while (pos < s.size()) {
    cps.push_back(nextCodepoint(s, pos));
  }
  return cps;
}

} // namespace xyo::render::utf8
