// xyo-mir: コア IR の型情報（Rust `src/ir/types.rs` の移植）。
// ValType / 14 ビット TypeMask ラティス / EffectMask / IntRange / VarFacts / ListFacts。
#pragma once

#include <cstdint>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>

namespace xyo::mir {

/// Concrete SSA value type.（serde: snake_case 文字列）
enum class ValType {
    Any,
    F64,
    I64,
    Bool,
    Str,
    Color,
};

inline const char* valTypeName(ValType ty) {
    switch (ty) {
        case ValType::Any: return "any";
        case ValType::F64: return "f64";
        case ValType::I64: return "i64";
        case ValType::Bool: return "bool";
        case ValType::Str: return "str";
        case ValType::Color: return "color";
    }
    return "any";
}
inline std::string_view valTypeToString(ValType ty) { return valTypeName(ty); }

inline std::optional<ValType> valTypeFromName(std::string_view s) {
    if (s == "any") return ValType::Any;
    if (s == "f64") return ValType::F64;
    if (s == "i64") return ValType::I64;
    if (s == "bool") return ValType::Bool;
    if (s == "str") return ValType::Str;
    if (s == "color") return ValType::Color;
    return std::nullopt;
}
inline std::optional<ValType> valTypeFromString(std::string_view s) { return valTypeFromName(s); }

/// 14-bit Scratch/TurboWarp `InputType` lattice bitmask.（serde: transparent な数値）
struct TypeMask {
    uint16_t bits = 0;

    constexpr TypeMask() = default;
    constexpr explicit TypeMask(uint16_t b) : bits(b) {}

    static const TypeMask NONE;
    static const TypeMask NUMBER_POS_INF;
    static const TypeMask NUMBER_POS_INT;
    static const TypeMask NUMBER_POS_FRACT;
    static const TypeMask NUMBER_POS_FRAC;
    static const TypeMask NUMBER_POS_REAL;
    static const TypeMask NUMBER_ZERO;
    static const TypeMask NUMBER_NEG_ZERO;
    static const TypeMask NUMBER_NEG_INT;
    static const TypeMask NUMBER_NEG_FRACT;
    static const TypeMask NUMBER_NEG_FRAC;
    static const TypeMask NUMBER_NEG_REAL;
    static const TypeMask NUMBER_NEG_INF;
    static const TypeMask NUMBER_NAN;
    static const TypeMask NUMBER_ANY_ZERO;
    static const TypeMask NUMBER_INF;
    static const TypeMask NUMBER_WHOLE;
    static const TypeMask NUMBER_INT;
    static const TypeMask NUMBER_REAL;
    static const TypeMask NUMBER;
    static const TypeMask NUMBER_OR_NAN;

    static const TypeMask STRING_NUM;
    static const TypeMask STRING_NAN;
    static const TypeMask STRING_BOOLEAN;
    static const TypeMask STRING_BOOL;
    static const TypeMask STRING;

    static const TypeMask BOOLEAN;
    static const TypeMask COLOR;
    static const TypeMask ANY;

    constexpr uint16_t value() const { return bits; }
    constexpr uint16_t get() const { return bits; }
    constexpr bool isNone() const { return bits == 0; }
    explicit constexpr operator bool() const { return bits != 0; }

    constexpr bool always(TypeMask want) const {
        return (bits & want.bits) == bits && bits != 0;
    }
    constexpr bool sometimes(TypeMask want) const {
        return (bits & want.bits) != 0;
    }
    constexpr bool contains(TypeMask other) const {
        return (bits & other.bits) == other.bits;
    }
    constexpr TypeMask unionWith(TypeMask other) const {
        return TypeMask(static_cast<uint16_t>(bits | other.bits));
    }
    constexpr TypeMask union_with(TypeMask other) const { return unionWith(other); }
    constexpr TypeMask intersect(TypeMask other) const {
        return TypeMask(static_cast<uint16_t>(bits & other.bits));
    }
    constexpr TypeMask intersection(TypeMask other) const { return intersect(other); }

    static inline TypeMask fromF64(double n) {
        if (std::isnan(n)) return NUMBER_NAN;
        if (std::isinf(n)) return std::signbit(n) ? NUMBER_NEG_INF : NUMBER_POS_INF;
        if (n == 0.0) return std::signbit(n) ? NUMBER_NEG_ZERO : NUMBER_ZERO;
        const bool whole = std::trunc(n) == n;
        if (n > 0.0) return whole ? NUMBER_POS_INT : NUMBER_POS_FRACT;
        return whole ? NUMBER_NEG_INT : NUMBER_NEG_FRACT;
    }
    static inline TypeMask from_f64(double n) { return fromF64(n); }

    static const TypeMask fromValType(ValType ty) {
        switch (ty) {
            case ValType::Any: return ANY;
            case ValType::F64: return NUMBER_OR_NAN;
            case ValType::I64: return NUMBER_INT;
            case ValType::Bool: return BOOLEAN;
            case ValType::Str: return STRING;
            case ValType::Color: return COLOR;
        }
        return NONE;
    }
    static const TypeMask from_val_type(ValType ty) { return fromValType(ty); }

    constexpr TypeMask operator|(TypeMask o) const {
        return TypeMask(static_cast<uint16_t>(bits | o.bits));
    }
    constexpr TypeMask operator&(TypeMask o) const {
        return TypeMask(static_cast<uint16_t>(bits & o.bits));
    }
    constexpr TypeMask operator~() const { return TypeMask(static_cast<uint16_t>(~bits)); }
    constexpr TypeMask& operator|=(TypeMask o) { bits = static_cast<uint16_t>(bits | o.bits); return *this; }
    constexpr TypeMask& operator&=(TypeMask o) { bits = static_cast<uint16_t>(bits & o.bits); return *this; }
    constexpr bool operator==(TypeMask o) const { return bits == o.bits; }
    constexpr bool operator!=(TypeMask o) const { return bits != o.bits; }
};

inline const TypeMask TypeMask::NONE{0x0000};
inline const TypeMask TypeMask::NUMBER_POS_INF{0x0001};
inline const TypeMask TypeMask::NUMBER_POS_INT{0x0002};
inline const TypeMask TypeMask::NUMBER_POS_FRACT{0x0004};
inline const TypeMask TypeMask::NUMBER_POS_FRAC{0x0004};
inline const TypeMask TypeMask::NUMBER_POS_REAL{0x0006};
inline const TypeMask TypeMask::NUMBER_ZERO{0x0008};
inline const TypeMask TypeMask::NUMBER_NEG_ZERO{0x0010};
inline const TypeMask TypeMask::NUMBER_NEG_INT{0x0020};
inline const TypeMask TypeMask::NUMBER_NEG_FRACT{0x0040};
inline const TypeMask TypeMask::NUMBER_NEG_FRAC{0x0040};
inline const TypeMask TypeMask::NUMBER_NEG_REAL{0x0060};
inline const TypeMask TypeMask::NUMBER_NEG_INF{0x0080};
inline const TypeMask TypeMask::NUMBER_NAN{0x0100};
inline const TypeMask TypeMask::NUMBER_ANY_ZERO{0x0018};
inline const TypeMask TypeMask::NUMBER_INF{0x0081};
inline const TypeMask TypeMask::NUMBER_WHOLE{0x000A};
inline const TypeMask TypeMask::NUMBER_INT{0x003A};
inline const TypeMask TypeMask::NUMBER_REAL{0x007E};
inline const TypeMask TypeMask::NUMBER{0x00FF};
inline const TypeMask TypeMask::NUMBER_OR_NAN{0x01FF};
inline const TypeMask TypeMask::STRING_NUM{0x0200};
inline const TypeMask TypeMask::STRING_NAN{0x0400};
inline const TypeMask TypeMask::STRING_BOOLEAN{0x0800};
inline const TypeMask TypeMask::STRING_BOOL{0x0800};
inline const TypeMask TypeMask::STRING{0x0E00};
inline const TypeMask TypeMask::BOOLEAN{0x1000};
inline const TypeMask TypeMask::COLOR{0x2000};
inline const TypeMask TypeMask::ANY{0x1FFF};

/// Static side-effect classification bitmask.（serde: transparent な数値）
struct EffectMask {
    uint16_t bits = 0;

    constexpr EffectMask() = default;
    constexpr explicit EffectMask(uint16_t b) : bits(b) {}

    static const EffectMask PURE;
    static const EffectMask NONE;
    static const EffectMask READS_VAR;
    static const EffectMask WRITES_VAR;
    static const EffectMask READS_LIST;
    static const EffectMask WRITES_LIST;
    static const EffectMask READS_HOST;
    static const EffectMask WRITES_HOST;
    static const EffectMask MAY_YIELD;
    static const EffectMask SPAWNS_OR_STOPS;
    static const EffectMask ALL;

    static constexpr uint16_t kReadsMemory = 0x0015;
    static constexpr uint16_t kWritesMemory = 0x002A;

    constexpr uint16_t value() const { return bits; }
    constexpr uint16_t get() const { return bits; }
    constexpr bool isPure() const { return bits == 0; }
    constexpr bool is_pure() const { return bits == 0; }
    constexpr bool contains(EffectMask other) const { return (bits & other.bits) == other.bits; }
    constexpr bool intersects(EffectMask other) const { return (bits & other.bits) != 0; }
    constexpr bool readsMemory() const { return (bits & kReadsMemory) != 0; }
    constexpr bool reads_memory() const { return readsMemory(); }
    constexpr bool writesMemory() const { return (bits & kWritesMemory) != 0; }
    constexpr bool writes_memory() const { return writesMemory(); }
    bool mayYield() const { return contains(MAY_YIELD); }
    explicit constexpr operator bool() const { return bits != 0; }

    constexpr EffectMask operator|(EffectMask o) const {
        return EffectMask(static_cast<uint16_t>(bits | o.bits));
    }
    constexpr EffectMask operator&(EffectMask o) const {
        return EffectMask(static_cast<uint16_t>(bits & o.bits));
    }
    constexpr EffectMask operator~() const { return EffectMask(static_cast<uint16_t>(~bits)); }
    constexpr EffectMask& operator|=(EffectMask o) { bits = static_cast<uint16_t>(bits | o.bits); return *this; }
    constexpr EffectMask& operator&=(EffectMask o) { bits = static_cast<uint16_t>(bits & o.bits); return *this; }
    constexpr bool operator==(EffectMask o) const { return bits == o.bits; }
    constexpr bool operator!=(EffectMask o) const { return bits != o.bits; }
};

inline const EffectMask EffectMask::PURE{0x0000};
inline const EffectMask EffectMask::NONE{0x0000};
inline const EffectMask EffectMask::READS_VAR{0x0001};
inline const EffectMask EffectMask::WRITES_VAR{0x0002};
inline const EffectMask EffectMask::READS_LIST{0x0004};
inline const EffectMask EffectMask::WRITES_LIST{0x0008};
inline const EffectMask EffectMask::READS_HOST{0x0010};
inline const EffectMask EffectMask::WRITES_HOST{0x0020};
inline const EffectMask EffectMask::MAY_YIELD{0x0040};
inline const EffectMask EffectMask::SPAWNS_OR_STOPS{0x0080};
inline const EffectMask EffectMask::ALL{0x00FF};

/// 閉じた整数範囲 [min, max]。
struct IntRange {
    int64_t min = 0;
    int64_t max = 0;

    constexpr IntRange() = default;
    constexpr IntRange(int64_t lo, int64_t hi) : min(lo), max(hi) {}

    static constexpr IntRange exactValue(int64_t v) { return IntRange(v, v); }
    constexpr bool isExact() const { return min == max; }
    constexpr bool contains(int64_t v) const { return v >= min && v <= max; }
    constexpr bool contains(const IntRange& o) const { return o.min >= min && o.max <= max; }
    constexpr IntRange unionWith(const IntRange& o) const {
        return IntRange(min < o.min ? min : o.min, max > o.max ? max : o.max);
    }
    constexpr IntRange union_with(const IntRange& o) const { return unionWith(o); }
    constexpr IntRange intersect(const IntRange& o) const {
        const int64_t lo = min > o.min ? min : o.min;
        const int64_t hi = max < o.max ? max : o.max;
        return IntRange(lo, hi);
    }
    constexpr bool operator==(const IntRange& o) const { return min == o.min && max == o.max; }
    constexpr bool operator!=(const IntRange& o) const { return !(*this == o); }
};

struct VarFacts {
    TypeMask typeMask{};
    std::optional<IntRange> intRange;
    bool isCloud = false;
    bool isMonitoredSlider = false;

    bool operator==(const VarFacts& o) const {
        return typeMask == o.typeMask && intRange == o.intRange &&
               isCloud == o.isCloud && isMonitoredSlider == o.isMonitoredSlider;
    }
    bool operator!=(const VarFacts& o) const { return !(*this == o); }
};

struct ListFacts {
    TypeMask elemMask{};
    std::optional<IntRange> elemIntRange;
    std::optional<uint32_t> fixedLength;
    bool denseNumeric = false;

    bool operator==(const ListFacts& o) const {
        return elemMask == o.elemMask && elemIntRange == o.elemIntRange &&
               fixedLength == o.fixedLength && denseNumeric == o.denseNumeric;
    }
    bool operator!=(const ListFacts& o) const { return !(*this == o); }
};

} // namespace xyo::mir
