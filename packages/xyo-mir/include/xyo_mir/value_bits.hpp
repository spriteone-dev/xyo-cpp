// xyo-mir: NaN-boxed Value のビットレイアウト定義（GC・ランタイム非依存）。
#pragma once

#include <cstdint>
#include <cstring>

namespace xyo::mir::val {

inline constexpr uint64_t kTagBase   = 0x7FF8'0000'0000'0000ull;
inline constexpr uint64_t kTagStr    = 0x7FF9'0000'0000'0000ull;
inline constexpr uint64_t kTagColor  = 0x7FFA'0000'0000'0000ull;
inline constexpr uint64_t kPtrMask   = 0x0000'FFFF'FFFF'FFFFull;
inline constexpr uint64_t kNan       = kTagBase | 0;
inline constexpr uint64_t kFalse     = kTagBase | 1;
inline constexpr uint64_t kTrue      = kTagBase | 2;
inline constexpr uint64_t kEmptyStr  = kTagBase | 3;
inline constexpr uint64_t kUndefined = kTagBase | 4;

inline bool isNumberBits(uint64_t bits) {
    return ((bits >> 48) & 0xFFF8) != 0x7FF8 || bits == kNan;
}
inline bool isStringBits(uint64_t bits) {
    return (bits >> 48) == 0x7FF9 || bits == kEmptyStr;
}
inline bool isBoolBits(uint64_t bits) {
    return bits == kFalse || bits == kTrue;
}
inline bool isColorBits(uint64_t bits) {
    return (bits >> 48) == 0x7FFA;
}
inline bool isNaNBits(uint64_t bits) {
    return bits == kNan;
}

inline uint64_t numBits(double d) {
    uint64_t bits = 0;
    std::memcpy(&bits, &d, 8);
    return bits;
}
inline uint64_t numCanonicalBits(double d) {
    return d != d ? kNan : numBits(d);
}
inline double bitsToDoubleUnchecked(uint64_t bits) {
    if (bits == kNan) {
        double d = 0.0;
        uint64_t nb = kNan;
        std::memcpy(&d, &nb, 8);
        return d;
    }
    double d = 0.0;
    std::memcpy(&d, &bits, 8);
    return d;
}

} // namespace xyo::mir::val
