// xyo-mir: Scratch / ECMAScript 型変換・演算セマンティクス（ir/cast.rs の移植）。
#include "xyo_mir/cast.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

namespace xyo::mir::cast {

namespace {

bool isEsWhitespace(uint32_t cp) {
    switch (cp) {
    case 0x0009: case 0x000A: case 0x000B: case 0x000C: case 0x000D:
    case 0x0020: case 0x00A0: case 0x1680:
    case 0x2000: case 0x2001: case 0x2002: case 0x2003: case 0x2004:
    case 0x2005: case 0x2006: case 0x2007: case 0x2008: case 0x2009:
    case 0x200A: case 0x2028: case 0x2029: case 0x202F: case 0x205F:
    case 0x3000: case 0xFEFF:
        return true;
    default:
        return false;
    }
}

bool decodeNext(std::string_view s, size_t pos, uint32_t& cp, size_t& len) {
    if (pos >= s.size()) return false;
    const unsigned char b0 = static_cast<unsigned char>(s[pos]);
    if (b0 < 0x80) { cp = b0; len = 1; return true; }
    int need = 0;
    uint32_t v = 0;
    if ((b0 & 0xE0) == 0xC0) { need = 1; v = b0 & 0x1F; }
    else if ((b0 & 0xF0) == 0xE0) { need = 2; v = b0 & 0x0F; }
    else if ((b0 & 0xF8) == 0xF0) { need = 3; v = b0 & 0x07; }
    else { cp = b0; len = 1; return true; }
    for (int i = 1; i <= need; ++i) {
        if (pos + static_cast<size_t>(i) >= s.size()) { cp = b0; len = 1; return true; }
        const unsigned char bi = static_cast<unsigned char>(s[pos + static_cast<size_t>(i)]);
        if ((bi & 0xC0) != 0x80) { cp = b0; len = 1; return true; }
        v = (v << 6) | (bi & 0x3F);
    }
    cp = v;
    len = static_cast<size_t>(need) + 1;
    return true;
}

bool decodePrev(std::string_view s, size_t endPos, uint32_t& cp, size_t& len) {
    if (endPos == 0 || endPos > s.size()) return false;
    size_t start = endPos - 1;
    for (int i = 0; i < 3 && start > 0; ++i) {
        const unsigned char b = static_cast<unsigned char>(s[start]);
        if ((b & 0xC0) == 0x80) --start;
        else break;
    }
    size_t l = 0;
    uint32_t v = 0;
    if (!decodeNext(s, start, v, l)) return false;
    if (start + l != endPos) {
        const unsigned char b = static_cast<unsigned char>(s[endPos - 1]);
        cp = b; len = 1; return true;
    }
    cp = v; len = l; return true;
}

std::string_view trimEs(std::string_view s) {
    while (!s.empty()) {
        uint32_t cp = 0; size_t len = 0;
        if (!decodeNext(s, 0, cp, len) || !isEsWhitespace(cp)) break;
        s.remove_prefix(len);
    }
    while (!s.empty()) {
        uint32_t cp = 0; size_t len = 0;
        if (!decodePrev(s, s.size(), cp, len) || !isEsWhitespace(cp)) break;
        s.remove_suffix(len);
    }
    return s;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

int digitVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string lowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool isWhitespaceStr(const ScratchVal& v) {
    if (!v.isString()) return false;
    return trimEs(v.asString()).empty();
}

} // namespace

double parseEsNumber(std::string_view s) {
    std::string_view t = trimEs(s);
    if (t.empty()) return 0.0;
    if (t == "Infinity" || t == "+Infinity") return std::numeric_limits<double>::infinity();
    if (t == "-Infinity") return -std::numeric_limits<double>::infinity();

    if (t.size() >= 2 && t[0] == '0' &&
        (t[1] == 'x' || t[1] == 'X' || t[1] == 'b' || t[1] == 'B' ||
         t[1] == 'o' || t[1] == 'O')) {
        const int base = (t[1] == 'x' || t[1] == 'X') ? 16 : (t[1] == 'b' || t[1] == 'B') ? 2 : 8;
        std::string_view rest = t.substr(2);
        if (rest.empty()) return std::numeric_limits<double>::quiet_NaN();
        uint64_t exact = 0;
        bool overflow = false;
        const unsigned shift = base == 16 ? 4u : base == 8 ? 3u : 1u;
        long double wide = 0.0L;
        for (char c : rest) {
            const int d = digitVal(c);
            if (d < 0 || d >= base) return std::numeric_limits<double>::quiet_NaN();
            wide = wide * static_cast<long double>(base) + static_cast<long double>(d);
            if (!overflow) {
                if (exact > (std::numeric_limits<uint64_t>::max() >> shift)) {
                    overflow = true;
                } else {
                    exact = (exact << shift) | static_cast<uint64_t>(d);
                }
            }
        }
        if (!overflow) return static_cast<double>(exact);
        return static_cast<double>(wide);
    }

    // StrDecimalLiteral: [+-]? (Digits [. Digits?]? | . Digits) ([eE][+-]? Digits)?
    size_t i = 0;
    const size_t n = t.size();
    bool neg = false;
    if (i < n && (t[i] == '+' || t[i] == '-')) { neg = t[i] == '-'; ++i; }
    bool anyDigit = false;
    while (i < n && isDigit(t[i])) { ++i; anyDigit = true; }
    if (i < n && t[i] == '.') {
        ++i;
        while (i < n && isDigit(t[i])) { ++i; anyDigit = true; }
    }
    if (!anyDigit) return std::numeric_limits<double>::quiet_NaN();
    if (i < n && (t[i] == 'e' || t[i] == 'E')) {
        ++i;
        if (i < n && (t[i] == '+' || t[i] == '-')) ++i;
        if (i >= n || !isDigit(t[i])) return std::numeric_limits<double>::quiet_NaN();
        while (i < n && isDigit(t[i])) ++i;
    }
    if (i != n) return std::numeric_limits<double>::quiet_NaN();

#if !(defined(__APPLE__) && defined(_LIBCPP_VERSION))
    std::string_view body = t;
    if (!body.empty() && body[0] == '+') body.remove_prefix(1);
    // Apple libc++ still lacks floating-point std::from_chars; use the
    // validated strtod fallback below there.
    double result = 0.0;
    auto parsed = std::from_chars(body.data(), body.data() + body.size(), result,
                                  std::chars_format::general);
    if (parsed.ec == std::errc() && parsed.ptr == body.data() + body.size()) {
        // from_chars already applied a leading '-'; a stripped '+' needs none.
        return result;
    }
#endif
    // Fallback (overflow/underflow, or forms from_chars rejects such as "5.").
    std::string tmp(t);
    char* endp = nullptr;
    double v = std::strtod(tmp.c_str(), &endp);
    if (endp != tmp.c_str() + tmp.size()) return std::numeric_limits<double>::quiet_NaN();
    (void)neg;
    return v;
}

double toNumberOrNaN(const ScratchVal& v) {
    if (v.isNumber()) return v.asNumber();
    if (v.isBool()) return v.asBool() ? 1.0 : 0.0;
    return parseEsNumber(v.asString());
}

double toNumber(const ScratchVal& v) {
    const double n = toNumberOrNaN(v);
    return std::isnan(n) ? 0.0 : n;
}

bool toBoolean(const ScratchVal& v) {
    if (v.isBool()) return v.asBool();
    if (v.isNumber()) {
        const double n = v.asNumber();
        return n != 0.0 && !std::isnan(n);
    }
    const std::string& s = v.asString();
    if (s.empty() || s == "0") return false;
    // eq_ignore_ascii_case("false")
    if (s.size() == 5) {
        const char* kFalse = "false";
        bool eq = true;
        for (size_t i = 0; i < 5; ++i) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != kFalse[i]) { eq = false; break; }
        }
        if (eq) return false;
    }
    return true;
}

std::string numberToString(double n) {
    if (std::isnan(n)) return "NaN";
    if (n == 0.0) return "0";
    if (std::isinf(n)) return n > 0 ? "Infinity" : "-Infinity";

    constexpr double kMaxExactInt = 9007199254740992.0;
    if (n >= -kMaxExactInt && n <= kMaxExactInt) {
        const long long iv = static_cast<long long>(n);
        if (static_cast<double>(iv) == n) {
            char buf[32];
            auto r = std::to_chars(buf, buf + sizeof(buf), iv);
            if (r.ec == std::errc()) return std::string(buf, r.ptr);
        }
    }
    if (n < 0.0) return "-" + numberToString(-n);

    char buf[64];
    std::string_view sv;
    {
        auto r = std::to_chars(buf, buf + sizeof(buf), n, std::chars_format::scientific);
        if (r.ec == std::errc()) {
            sv = std::string_view(buf, static_cast<size_t>(r.ptr - buf));
        } else {
            int p = 0;
            for (p = 1; p <= 17; ++p) {
                // Buffer is 64 bytes; "%.*e" with p<=17 fits.
                char tmp[64];
                std::snprintf(tmp, sizeof(tmp), "%.*e", p - 1, n);
                if (std::strtod(tmp, nullptr) == n) {
                    std::string s(tmp);
                    // copy into buf for sv lifetime
                    for (size_t i = 0; i < s.size(); ++i) buf[i] = s[i];
                    sv = std::string_view(buf, s.size());
                    break;
                }
            }
            if (p > 17) return "0";
        }
    }

    int e = 0;
    size_t epos = sv.find('e');
    if (epos == std::string_view::npos) epos = sv.find('E');
    std::string_view mant = sv;
    if (epos != std::string_view::npos) {
        mant = sv.substr(0, epos);
        std::string_view es = sv.substr(epos + 1);
        bool eneg = false;
        if (!es.empty() && (es[0] == '+' || es[0] == '-')) {
            eneg = es[0] == '-';
            es.remove_prefix(1);
        }
        std::from_chars(es.data(), es.data() + es.size(), e);
        if (eneg) e = -e;
    }

    const size_t dot = mant.find('.');
    const int fracLen = dot == std::string_view::npos
        ? 0 : static_cast<int>(mant.size() - dot - 1);
    char digits[32];
    int k = 0;
    for (char c : mant) {
        if (c == '.') continue;
        if (k == 0 && c == '0') continue;
        digits[k++] = c;
    }
    digits[k] = '\0';
    const int ndig = e - fracLen + k;

    std::string out;
    if (k <= ndig && ndig <= 21) {
        out.append(digits, static_cast<size_t>(k)).append(static_cast<size_t>(ndig - k), '0');
    } else if (0 < ndig && ndig <= 21) {
        out.append(digits, static_cast<size_t>(ndig)).push_back('.');
        out.append(digits + ndig, static_cast<size_t>(k - ndig));
    } else if (-6 < ndig && ndig <= 0) {
        out = "0.";
        out.append(static_cast<size_t>(-ndig), '0').append(digits, static_cast<size_t>(k));
    } else {
        out.push_back(digits[0]);
        if (k > 1) {
            out.push_back('.');
            out.append(digits + 1, static_cast<size_t>(k - 1));
        }
        out.push_back('e');
        const int ex = ndig - 1;
        out.push_back(ex < 0 ? '-' : '+');
        char eb[16];
        auto r = std::to_chars(eb, eb + sizeof(eb), ex < 0 ? -ex : ex);
        out.append(eb, r.ptr);
    }
    return out;
}

std::string toString(const ScratchVal& v) {
    if (v.isString()) return v.asString();
    if (v.isBool()) return v.asBool() ? "true" : "false";
    return numberToString(v.asNumber());
}

int compare(const ScratchVal& a, const ScratchVal& b) {
    double n1 = toNumberOrNaN(a);
    double n2 = toNumberOrNaN(b);
    if (n1 == 0.0 && isWhitespaceStr(a)) {
        n1 = std::numeric_limits<double>::quiet_NaN();
    } else if (n2 == 0.0 && isWhitespaceStr(b)) {
        n2 = std::numeric_limits<double>::quiet_NaN();
    }
    if (std::isnan(n1) || std::isnan(n2)) {
        const std::string s1 = lowerAscii(toString(a));
        const std::string s2 = lowerAscii(toString(b));
        if (s1 < s2) return -1;
        if (s1 > s2) return 1;
        return 0;
    }
    if ((n1 == std::numeric_limits<double>::infinity() &&
         n2 == std::numeric_limits<double>::infinity()) ||
        (n1 == -std::numeric_limits<double>::infinity() &&
         n2 == -std::numeric_limits<double>::infinity())) {
        return 0;
    }
    if (n1 < n2) return -1;
    if (n1 > n2) return 1;
    return 0;
}

double scratchMod(double a, double b) {
    double r = std::fmod(a, b);
    if (r / b < 0.0) r += b;
    return r;
}

double scratchSin(double deg) {
    constexpr double kPi = 3.14159265358979323846264338327950288;
    const double raw = std::sin(kPi * deg / 180.0);
    return std::round(raw * 1e10) / 1e10;
}

double scratchCos(double deg) {
    constexpr double kPi = 3.14159265358979323846264338327950288;
    const double raw = std::cos(kPi * deg / 180.0);
    return std::round(raw * 1e10) / 1e10;
}

double scratchTan(double deg) {
    constexpr double kPi = 3.14159265358979323846264338327950288;
    const double angle = std::fmod(deg, 360.0);
    if (angle == -270.0 || angle == 90.0) {
        return std::numeric_limits<double>::infinity();
    }
    if (angle == -90.0 || angle == 270.0) {
        return -std::numeric_limits<double>::infinity();
    }
    const double raw = std::tan(kPi * angle / 180.0);
    return std::round(raw * 1e10) / 1e10;
}

double jsRound(double x) {
    if (!std::isfinite(x) || x == 0.0) return x;
    if (x > 0.0 && x < 0.5) return 0.0;
    if (x < 0.0 && x >= -0.5) return -0.0;
    constexpr double kNoFraction = 4503599627370496.0;
    if (x >= kNoFraction || x <= -kNoFraction) return x;
    return std::floor(x + 0.5);
}

bool intExactOk(double x) {
    if (!std::isfinite(x)) return false;
    if (std::trunc(x) != x) return false;
    return x >= -2147483648.0 && x <= 2147483647.0;
}

} // namespace xyo::mir::cast
