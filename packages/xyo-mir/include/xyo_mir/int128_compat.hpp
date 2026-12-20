// Portable 128-bit signed integer for targets without a GCC/Clang
// __int128 type (notably 32-bit ARM).
//
// When the compiler provides __int128, xyo_i128 is a direct alias and no
// runtime cost is added.  Otherwise xyo_i128 is a small two's-complement
// pair storing the low 64 bits and signed high 64 bits.  Operations cover
// the subset used by xyo's numeric/range analyses: +, -, *, shifts,
// bitwise, comparisons and conversion to int64_t.
#pragma once

#include <cstdint>
#include <utility>

struct xyo_i128_soft {
    uint64_t lo;
    int64_t hi;

    constexpr xyo_i128_soft() : lo(0), hi(0) {}
    constexpr xyo_i128_soft(int64_t v)
        : lo(static_cast<uint64_t>(v)), hi(v < 0 ? -1 : 0) {}

    constexpr explicit operator int64_t() const {
        return static_cast<int64_t>(lo);
    }

    constexpr explicit operator uint64_t() const { return lo; }
    explicit operator double() const {
        U u{lo, static_cast<uint64_t>(hi)};
        const bool neg = hi < 0;
        if (neg) u = negU(u);
        const double v = static_cast<double>(u.hi) * 18446744073709551616.0 +
                         static_cast<double>(u.lo);
        return neg ? -v : v;
    }

    friend constexpr xyo_i128_soft operator+(xyo_i128_soft a, xyo_i128_soft b) {
        const uint64_t l = a.lo + b.lo;
        const uint64_t carry = l < a.lo ? 1u : 0u;
        return xyo_i128_soft::fromParts(
            l, static_cast<int64_t>(static_cast<uint64_t>(a.hi) +
                                    static_cast<uint64_t>(b.hi) + carry));
    }
    friend constexpr xyo_i128_soft operator-(xyo_i128_soft a, xyo_i128_soft b) {
        const uint64_t l = a.lo - b.lo;
        const uint64_t borrow = a.lo < b.lo ? 1u : 0u;
        return xyo_i128_soft::fromParts(
            l, static_cast<int64_t>(static_cast<uint64_t>(a.hi) -
                                    static_cast<uint64_t>(b.hi) - borrow));
    }
    friend constexpr xyo_i128_soft operator-(xyo_i128_soft a) {
        return xyo_i128_soft(0) - a;
    }
    friend constexpr xyo_i128_soft operator*(xyo_i128_soft a, xyo_i128_soft b) {
        // Low 128 bits of the unsigned product equal the two's-complement
        // signed product modulo 2^128.
        uint64_t hi00 = 0;
        const uint64_t lo00 = mul64(a.lo, b.lo, hi00);
        const uint64_t lo01 = lowMul64(a.lo, static_cast<uint64_t>(b.hi));
        const uint64_t lo10 = lowMul64(static_cast<uint64_t>(a.hi), b.lo);
        const uint64_t hi = hi00 + lo01 + lo10;
        return xyo_i128_soft::fromParts(lo00, static_cast<int64_t>(hi));
    }
    friend xyo_i128_soft operator/(xyo_i128_soft a, xyo_i128_soft b) {
        return divmod(a, b).first;
    }
    friend xyo_i128_soft operator%(xyo_i128_soft a, xyo_i128_soft b) {
        return divmod(a, b).second;
    }
    xyo_i128_soft& operator/=(xyo_i128_soft b) { return *this = *this / b; }
    xyo_i128_soft& operator%=(xyo_i128_soft b) { return *this = *this % b; }
    friend constexpr xyo_i128_soft operator<<(xyo_i128_soft a, int n) {
        if (n <= 0) return a;
        if (n >= 128) return xyo_i128_soft(0);
        if (n >= 64) {
            return xyo_i128_soft::fromParts(
                0, static_cast<int64_t>(a.lo << (n - 64)));
        }
        const uint64_t l = a.lo << n;
        const uint64_t h = (static_cast<uint64_t>(a.hi) << n) |
                           (a.lo >> (64 - n));
        return xyo_i128_soft::fromParts(l, static_cast<int64_t>(h));
    }
    friend constexpr xyo_i128_soft operator>>(xyo_i128_soft a, int n) {
        if (n <= 0) return a;
        if (n >= 128) {
            return a.hi < 0 ? xyo_i128_soft(-1) : xyo_i128_soft(0);
        }
        const bool neg = a.hi < 0;
        if (n >= 64) {
            const int s = n - 64;
            uint64_t l = static_cast<uint64_t>(a.hi);
            if (s > 0) l = neg ? ~((~l) >> s) : (l >> s);
            const uint64_t high = neg ? ~uint64_t(0) : 0;
            return xyo_i128_soft::fromParts(l, static_cast<int64_t>(high));
        }
        const uint64_t l = (a.lo >> n) |
                           (static_cast<uint64_t>(a.hi) << (64 - n));
        uint64_t hb = static_cast<uint64_t>(a.hi);
        hb = neg ? ~((~hb) >> n) : (hb >> n);
        return xyo_i128_soft::fromParts(l, static_cast<int64_t>(hb));
    }
    friend constexpr xyo_i128_soft operator&(xyo_i128_soft a, xyo_i128_soft b) {
        return xyo_i128_soft::fromParts(a.lo & b.lo, a.hi & b.hi);
    }
    friend constexpr xyo_i128_soft operator|(xyo_i128_soft a, xyo_i128_soft b) {
        return xyo_i128_soft::fromParts(a.lo | b.lo, a.hi | b.hi);
    }
    friend constexpr xyo_i128_soft operator^(xyo_i128_soft a, xyo_i128_soft b) {
        return xyo_i128_soft::fromParts(a.lo ^ b.lo, a.hi ^ b.hi);
    }
    friend constexpr xyo_i128_soft operator~(xyo_i128_soft a) {
        return xyo_i128_soft::fromParts(~a.lo, ~a.hi);
    }
    friend constexpr bool operator==(xyo_i128_soft a, xyo_i128_soft b) {
        return a.hi == b.hi && a.lo == b.lo;
    }
    friend constexpr bool operator!=(xyo_i128_soft a, xyo_i128_soft b) {
        return !(a == b);
    }
    friend constexpr bool operator<(xyo_i128_soft a, xyo_i128_soft b) {
        return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo;
    }
    friend constexpr bool operator>(xyo_i128_soft a, xyo_i128_soft b) { return b < a; }
    friend constexpr bool operator<=(xyo_i128_soft a, xyo_i128_soft b) {
        return !(b < a);
    }
    friend constexpr bool operator>=(xyo_i128_soft a, xyo_i128_soft b) {
        return !(a < b);
    }
    constexpr xyo_i128_soft& operator+=(xyo_i128_soft b) { return *this = *this + b; }
    constexpr xyo_i128_soft& operator-=(xyo_i128_soft b) { return *this = *this - b; }
    constexpr xyo_i128_soft& operator*=(xyo_i128_soft b) { return *this = *this * b; }

private:
    struct U { uint64_t lo; uint64_t hi; };
    static constexpr U negU(U a) {
        const uint64_t lo = ~a.lo + 1u;
        const uint64_t hi = ~a.hi + (lo == 0 ? 1u : 0u);
        return U{lo, hi};
    }
    static constexpr bool geU(U a, U b) {
        return a.hi != b.hi ? a.hi > b.hi : a.lo >= b.lo;
    }
    static constexpr U subU(U a, U b) {
        const uint64_t lo = a.lo - b.lo;
        const uint64_t borrow = a.lo < b.lo ? 1u : 0u;
        return U{lo, a.hi - b.hi - borrow};
    }
    static constexpr std::pair<U, U> udivmod(U a, U b) {
        U q{0, 0}, r{0, 0};
        if (b.hi == 0 && b.lo == 0) return {q, r};
        for (int i = 127; i >= 0; --i) {
            r = U{(r.lo << 1) | (r.hi >> 63), r.hi << 1};
            const uint64_t bit = i >= 64
                ? ((a.hi >> (i - 64)) & 1u) : ((a.lo >> i) & 1u);
            r.lo |= bit;
            if (geU(r, b)) {
                r = subU(r, b);
                if (i >= 64) q.hi |= uint64_t(1) << (i - 64);
                else q.lo |= uint64_t(1) << i;
            }
        }
        return {q, r};
    }
    static constexpr std::pair<xyo_i128_soft, xyo_i128_soft>
    divmod(xyo_i128_soft a, xyo_i128_soft b) {
        const bool negA = a.hi < 0, negB = b.hi < 0;
        U ua{static_cast<uint64_t>(a.lo), static_cast<uint64_t>(a.hi)};
        U ub{static_cast<uint64_t>(b.lo), static_cast<uint64_t>(b.hi)};
        if (negA) ua = negU(ua);
        if (negB) ub = negU(ub);
        auto qr = udivmod(ua, ub);
        U q = qr.first, r = qr.second;
        if (negA != negB) q = negU(q);
        if (negA) r = negU(r);
        return {fromParts(q.lo, static_cast<int64_t>(q.hi)),
                fromParts(r.lo, static_cast<int64_t>(r.hi))};
    }
    static constexpr xyo_i128_soft fromParts(uint64_t l, int64_t h) {
        xyo_i128_soft r;
        r.lo = l;
        r.hi = h;
        return r;
    }
    static constexpr uint64_t lowMul64(uint64_t a, uint64_t b) {
        const uint64_t a0 = static_cast<uint32_t>(a);
        const uint64_t a1 = a >> 32;
        const uint64_t b0 = static_cast<uint32_t>(b);
        const uint64_t b1 = b >> 32;
        const uint64_t p00 = a0 * b0;
        const uint64_t p01 = a0 * b1;
        const uint64_t p10 = a1 * b0;
        const uint64_t mid = (p00 >> 32) +
                             static_cast<uint32_t>(p01) +
                             static_cast<uint32_t>(p10);
        return (mid << 32) | static_cast<uint32_t>(p00);
    }
    static constexpr uint64_t mul64(uint64_t a, uint64_t b,
                                    uint64_t& high) {
        const uint64_t a0 = static_cast<uint32_t>(a);
        const uint64_t a1 = a >> 32;
        const uint64_t b0 = static_cast<uint32_t>(b);
        const uint64_t b1 = b >> 32;
        const uint64_t p00 = a0 * b0;
        const uint64_t p01 = a0 * b1;
        const uint64_t p10 = a1 * b0;
        const uint64_t p11 = a1 * b1;
        const uint64_t mid = (p00 >> 32) +
                             static_cast<uint32_t>(p01) +
                             static_cast<uint32_t>(p10);
        high = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
        return (mid << 32) | static_cast<uint32_t>(p00);
    }
};

#if defined(__SIZEOF_INT128__)
using xyo_i128 = __int128;
#else
using xyo_i128 = xyo_i128_soft;
#endif
