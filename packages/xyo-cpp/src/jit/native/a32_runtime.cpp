#if defined(__arm__) && !defined(__EMSCRIPTEN__)
// xyo-cpp: AArch32 (armv7) JIT runtime operation helpers.
// The generated code keeps x86-style virtual registers in a per-function
// memory block and calls these helpers for arithmetic, FP, memory access and
// flags.  That keeps the ARM emitter small and makes x86 flag semantics
// exact while remaining LLVM-free.
#include "a32_abi.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

extern "C" uint64_t a32_host_call(uint64_t*, uint32_t, uint32_t);

namespace {

using namespace xyo::native::a32;

constexpr uint32_t R_RAX = 0, R_RCX = 1, R_RDX = 2, R_RSI = 6, R_RDI = 7;

inline uint32_t& flagsOf(uint64_t* vr) {
    return *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(vr) +
                                        kFlagsOff);
}
inline uint32_t parityFlag(uint64_t v) {
    return __builtin_parityll(v & 0xffu) ? 0u : kFlagPF;
}
inline uint32_t szpFlags(uint64_t r) {
    return (r == 0 ? kFlagZF : 0u) | ((r >> 63) ? kFlagSF : 0u) |
           parityFlag(r);
}
inline void setFlags(uint64_t* vr, uint32_t f) { flagsOf(vr) = f; }
inline void setLogicFlags(uint64_t* vr, uint64_t r) {
    setFlags(vr, szpFlags(r));
}
inline void setAddFlags(uint64_t* vr, uint64_t a, uint64_t b, uint64_t r) {
    uint32_t f = szpFlags(r);
    if (r < a) f |= kFlagCF;
    if (((~(a ^ b)) & (a ^ r)) >> 63) f |= kFlagOF;
    setFlags(vr, f);
}
inline void setSubFlags(uint64_t* vr, uint64_t a, uint64_t b, uint64_t r) {
    uint32_t f = szpFlags(r);
    if (a < b) f |= kFlagCF;
    if (((a ^ b) & (a ^ r)) >> 63) f |= kFlagOF;
    setFlags(vr, f);
}

inline bool evalCond(uint32_t flags, uint32_t cc) {
    const bool cf = flags & kFlagCF;
    const bool pf = flags & kFlagPF;
    const bool zf = flags & kFlagZF;
    const bool sf = flags & kFlagSF;
    const bool of = flags & kFlagOF;
    switch (cc) {
    case 0: case 10: return zf;                 // e/z
    case 1: case 11: return !zf;                // ne/nz
    case 2: return sf != of;                    // l
    case 3: return zf || (sf != of);            // le
    case 4: return !zf && (sf == of);           // g
    case 5: return sf == of;                    // ge
    case 6: return cf;                          // b
    case 7: return cf || zf;                    // be
    case 8: return !cf && !zf;                  // a
    case 9: return !cf;                         // ae
    case 12: return sf;                         // s
    case 13: return !sf;                        // ns
    case 14: return pf;                         // p
    case 15: return !pf;                        // np
    default: return false;
    }
}

inline uint64_t sext32(uint32_t v) {
    return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v)));
}

// 64x64 -> 128 unsigned product using 32-bit limbs (no __int128 on armv7).
inline uint64_t mul64Full(uint64_t a, uint64_t b, uint64_t& hi) {
    const uint64_t a0 = static_cast<uint32_t>(a), a1 = a >> 32;
    const uint64_t b0 = static_cast<uint32_t>(b), b1 = b >> 32;
    const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    const uint64_t mid = (p00 >> 32) + static_cast<uint32_t>(p01) +
                         static_cast<uint32_t>(p10);
    hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return (mid << 32) | static_cast<uint32_t>(p00);
}
inline uint64_t dblBits(double d) { return std::bit_cast<uint64_t>(d); }
inline double bitsDbl(uint64_t b) { return std::bit_cast<double>(b); }
inline double& xmmLow(uint64_t* vr, uint32_t x) {
    return *reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(vr) +
                                      kXmmOff(x));
}
inline uint64_t* xmmRaw(uint64_t* vr, uint32_t x) {
    return reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(vr) +
                                       kXmmOff(x));
}
inline uint64_t* slot64(uint64_t* vr, uint32_t idx) {
    if (idx < kGprCount) return &vr[idx];
    return reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(vr) +
                                      kXmmOff(idx - kGprCount));
}
inline uint8_t* memPtr(uint32_t addr) {
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(addr));
}
inline uint64_t read64(uint32_t addr) {
    uint64_t v;
    std::memcpy(&v, memPtr(addr), sizeof(v));
    return v;
}
inline uint32_t read32(uint32_t addr) {
    uint32_t v;
    std::memcpy(&v, memPtr(addr), sizeof(v));
    return v;
}
inline uint16_t read16(uint32_t addr) {
    uint16_t v;
    std::memcpy(&v, memPtr(addr), sizeof(v));
    return v;
}
inline void write64(uint32_t addr, uint64_t v) {
    std::memcpy(memPtr(addr), &v, sizeof(v));
}
inline void write32(uint32_t addr, uint32_t v) {
    std::memcpy(memPtr(addr), &v, sizeof(v));
}
inline void write8(uint32_t addr, uint8_t v) { *memPtr(addr) = v; }

uint64_t h_add_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t x = vr[a], y = vr[b];
    const uint64_t r = x + y;
    vr[a] = r;
    setAddFlags(vr, x, y, r);
    return 0;
}
uint64_t h_sub_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t x = vr[a], y = vr[b];
    const uint64_t r = x - y;
    vr[a] = r;
    setSubFlags(vr, x, y, r);
    return 0;
}
uint64_t h_and_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t r = vr[a] & vr[b];
    vr[a] = r;
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_or_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t r = vr[a] | vr[b];
    vr[a] = r;
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_xor_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t r = vr[a] ^ vr[b];
    vr[a] = r;
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_imul_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t x = vr[a], y = vr[b];
    uint64_t hi = 0;
    const uint64_t r = mul64Full(x, y, hi);
    vr[a] = r;
    // x86 two-operand IMUL sets CF/OF when the signed result does not fit.
    const bool sx = (x >> 63) != 0, sy = (y >> 63) != 0;
    const bool sr = (r >> 63) != 0;
    const bool overflow = (x == 0 || y == 0) ? false : (sx == sy) ? sr : !sr;
    uint32_t f = szpFlags(r);
    if (overflow) f |= kFlagCF | kFlagOF;
    setFlags(vr, f);
    (void)hi;
    return 0;
}
uint64_t h_add_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t x = vr[a], y = (uint64_t(hi) << 32) | lo;
    const uint64_t r = x + y;
    vr[a] = r;
    setAddFlags(vr, x, y, r);
    return 0;
}
uint64_t h_sub_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t x = vr[a], y = (uint64_t(hi) << 32) | lo;
    const uint64_t r = x - y;
    vr[a] = r;
    setSubFlags(vr, x, y, r);
    return 0;
}
uint64_t h_and_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t r = vr[a] & ((uint64_t(hi) << 32) | lo);
    vr[a] = r;
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_or_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t r = vr[a] | ((uint64_t(hi) << 32) | lo);
    vr[a] = r;
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_xor_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t r = vr[a] ^ ((uint64_t(hi) << 32) | lo);
    vr[a] = r;
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_cmp_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t x = vr[a], y = (uint64_t(hi) << 32) | lo;
    setSubFlags(vr, x, y, x - y);
    return 0;
}
uint64_t h_test_imm(uint64_t* vr, uint32_t a, uint32_t lo, uint32_t hi) {
    const uint64_t r = vr[a] & ((uint64_t(hi) << 32) | lo);
    setLogicFlags(vr, r);
    return 0;
}
uint64_t h_cmp_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint64_t x = vr[a], y = vr[b];
    setSubFlags(vr, x, y, x - y);
    return 0;
}
uint64_t h_test_rr(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    setLogicFlags(vr, vr[a] & vr[b]);
    return 0;
}
uint64_t h_neg(uint64_t* vr, uint32_t a, uint32_t, uint32_t) {
    const uint64_t x = vr[a];
    const uint64_t r = uint64_t(0) - x;
    vr[a] = r;
    uint32_t f = szpFlags(r);
    if (x != 0) f |= kFlagCF;
    if (x == (uint64_t(1) << 63)) f |= kFlagOF;
    setFlags(vr, f);
    return 0;
}
uint64_t h_not(uint64_t* vr, uint32_t a, uint32_t, uint32_t) {
    vr[a] = ~vr[a];
    return 0;
}
uint64_t h_shl_imm(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint32_t n = b & 63u;
    if (n == 0) return 0;
    const uint64_t x = vr[a];
    const uint64_t r = x << n;
    vr[a] = r;
    uint32_t f = szpFlags(r);
    if (n <= 63 && ((x >> (64 - n)) & 1u)) f |= kFlagCF;
    if (n == 1 && (((r >> 63) != 0) != ((f & kFlagCF) != 0)))
        f |= kFlagOF;
    setFlags(vr, f);
    return 0;
}
uint64_t h_shr_imm(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint32_t n = b & 63u;
    if (n == 0) return 0;
    const uint64_t x = vr[a];
    const uint64_t r = x >> n;
    vr[a] = r;
    uint32_t f = szpFlags(r);
    if (n <= 63 && ((x >> (n - 1)) & 1u)) f |= kFlagCF;
    if (n == 1 && (x >> 63)) f |= kFlagOF;
    setFlags(vr, f);
    return 0;
}
uint64_t h_sar_imm(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const uint32_t n = b & 63u;
    if (n == 0) return 0;
    const uint64_t x = vr[a];
    const int64_t sx = static_cast<int64_t>(x);
    const uint64_t r = static_cast<uint64_t>(sx >> n);
    vr[a] = r;
    uint32_t f = szpFlags(r);
    if ((x >> (n - 1)) & 1u) f |= kFlagCF;
    setFlags(vr, f);
    return 0;
}
uint64_t h_cond(uint64_t* vr, uint32_t cc, uint32_t, uint32_t) {
    return evalCond(flagsOf(vr), cc) ? 1 : 0;
}
uint64_t h_setcc(uint64_t* vr, uint32_t a, uint32_t cc, uint32_t) {
    const uint64_t old = vr[a];
    const uint64_t v = evalCond(flagsOf(vr), cc) ? 1u : 0u;
    vr[a] = (old & ~uint64_t(0xff)) | v;
    return 0;
}
uint64_t h_cmovcc(uint64_t* vr, uint32_t a, uint32_t b, uint32_t cc) {
    if (evalCond(flagsOf(vr), cc)) vr[a] = vr[b];
    return 0;
}
uint64_t h_movzx8(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    vr[a] = vr[b] & 0xffu;
    return 0;
}
uint64_t h_movsxd(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    vr[a] = static_cast<uint64_t>(static_cast<int64_t>(
        static_cast<int32_t>(static_cast<uint32_t>(vr[b]))));
    return 0;
}
uint64_t h_movsxd_mr(uint64_t* vr, uint32_t dst, uint32_t base,
                     uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    vr[dst] = static_cast<uint64_t>(static_cast<int64_t>(
        static_cast<int32_t>(read32(addr))));
    return 0;
}
uint64_t h_cqo(uint64_t* vr, uint32_t, uint32_t, uint32_t) {
    vr[R_RDX] = (vr[R_RAX] >> 63) ? ~uint64_t(0) : 0;
    return 0;
}
uint64_t h_idiv(uint64_t* vr, uint32_t a, uint32_t, uint32_t) {
    const int64_t num = static_cast<int64_t>(vr[R_RAX]);
    const int64_t den = static_cast<int64_t>(vr[a]);
    if (den == 0) return 0;
    if (num == std::numeric_limits<int64_t>::min() && den == -1) {
        vr[R_RAX] = static_cast<uint64_t>(num);
        vr[R_RDX] = 0;
        return 0;
    }
    vr[R_RAX] = static_cast<uint64_t>(num / den);
    vr[R_RDX] = static_cast<uint64_t>(num % den);
    return 0;
}
uint64_t h_div(uint64_t* vr, uint32_t a, uint32_t, uint32_t) {
    const uint64_t den = vr[a];
    if (den == 0) return 0;
    const uint64_t num = vr[R_RAX];
    vr[R_RAX] = num / den;
    vr[R_RDX] = num % den;
    return 0;
}
uint64_t h_mul(uint64_t* vr, uint32_t a, uint32_t, uint32_t) {
    uint64_t hi = 0;
    const uint64_t lo = mul64Full(vr[R_RAX], vr[a], hi);
    vr[R_RAX] = lo;
    vr[R_RDX] = hi;
    return 0;
}
uint64_t h_cvtsi2sd32(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    const int32_t v = static_cast<int32_t>(static_cast<uint32_t>(vr[src]));
    *xmmRaw(vr, dst) = dblBits(static_cast<double>(v));
    return 0;
}
uint64_t h_cvttsd2si32(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    const double d = bitsDbl(*xmmRaw(vr, src));
    int32_t r = INT32_MIN;
    if (d >= -2147483648.0 && d < 2147483648.0) {
        r = static_cast<int32_t>(d);
    } else if (std::isnan(d)) {
        r = INT32_MIN;
    }
    vr[dst] = static_cast<uint64_t>(static_cast<uint32_t>(r));
    return 0;
}
uint64_t h_cvtsi2sd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    *xmmRaw(vr, dst) = dblBits(static_cast<double>(static_cast<int64_t>(vr[src])));
    return 0;
}
uint64_t h_cvttsd2si(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    const double d = bitsDbl(*xmmRaw(vr, src));
    int64_t r = std::numeric_limits<int64_t>::min();
    if (d >= -9223372036854775808.0 && d < 9223372036854775808.0)
        r = static_cast<int64_t>(d);
    vr[dst] = static_cast<uint64_t>(r);
    return 0;
}
uint64_t h_addsd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    *xmmRaw(vr, dst) = dblBits(bitsDbl(*xmmRaw(vr, dst)) +
                               bitsDbl(*xmmRaw(vr, src)));
    return 0;
}
uint64_t h_subsd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    *xmmRaw(vr, dst) = dblBits(bitsDbl(*xmmRaw(vr, dst)) -
                               bitsDbl(*xmmRaw(vr, src)));
    return 0;
}
uint64_t h_mulsd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    *xmmRaw(vr, dst) = dblBits(bitsDbl(*xmmRaw(vr, dst)) *
                               bitsDbl(*xmmRaw(vr, src)));
    return 0;
}
uint64_t h_divsd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    *xmmRaw(vr, dst) = dblBits(bitsDbl(*xmmRaw(vr, dst)) /
                               bitsDbl(*xmmRaw(vr, src)));
    return 0;
}
uint64_t h_sqrtsd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t) {
    *xmmRaw(vr, dst) = dblBits(std::sqrt(bitsDbl(*xmmRaw(vr, src))));
    return 0;
}
uint64_t h_roundsd(uint64_t* vr, uint32_t dst, uint32_t src, uint32_t mode) {
    const double d = bitsDbl(*xmmRaw(vr, src));
    double r = d;
    switch (mode & 3u) {
    case 1: r = std::floor(d); break;
    case 2: r = std::ceil(d); break;
    case 3: r = std::trunc(d); break;
    default: r = std::nearbyint(d); break;
    }
    *xmmRaw(vr, dst) = dblBits(r);
    return 0;
}
uint64_t h_ucomisd(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    const double x = bitsDbl(*xmmRaw(vr, a));
    const double y = bitsDbl(*xmmRaw(vr, b));
    uint32_t f = 0;
    if (std::isnan(x) || std::isnan(y)) {
        f = kFlagCF | kFlagPF | kFlagZF;
    } else if (x < y) {
        f = kFlagCF;
    } else if (x == y) {
        f = kFlagZF;
    }
    setFlags(vr, f);
    return 0;
}
uint64_t h_andpd(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    uint64_t* x = xmmRaw(vr, a);
    const uint64_t* y = xmmRaw(vr, b);
    x[0] &= y[0];
    x[1] &= y[1];
    return 0;
}
uint64_t h_cmppd(uint64_t* vr, uint32_t a, uint32_t b, uint32_t imm) {
    double xa[2], xb[2];
    uint64_t* xr = xmmRaw(vr, a);
    const uint64_t* yr = xmmRaw(vr, b);
    xa[0] = bitsDbl(xr[0]); xa[1] = bitsDbl(xr[1]);
    xb[0] = bitsDbl(yr[0]); xb[1] = bitsDbl(yr[1]);
    for (int i = 0; i < 2; ++i) {
        const double x = xa[i], y = xb[i];
        const bool unord = std::isnan(x) || std::isnan(y);
        bool r = false;
        switch (imm & 7u) {
        case 0: r = !unord && x == y; break;
        case 1: r = !unord && x < y; break;
        case 2: r = !unord && x <= y; break;
        case 3: r = unord; break;
        case 4: r = unord || x != y; break;
        case 5: r = unord || !(x < y); break;
        case 6: r = unord || !(x <= y); break;
        case 7: r = !unord; break;
        }
        xr[i] = r ? ~uint64_t(0) : 0;
    }
    return 0;
}
uint64_t h_cmpordpd(uint64_t* vr, uint32_t a, uint32_t b, uint32_t) {
    return h_cmppd(vr, a, b, 7);
}
uint64_t h_load64(uint64_t* vr, uint32_t dst, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    *slot64(vr, dst) = read64(addr);
    return 0;
}
uint64_t h_store64(uint64_t* vr, uint32_t src, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    write64(addr, *slot64(vr, src));
    return 0;
}
uint64_t h_load64_idx(uint64_t* vr, uint32_t dst, uint32_t packed,
                      uint32_t disp) {
    const uint32_t base = packed & 0xffu;
    const uint32_t index = (packed >> 8) & 0xffu;
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(vr[index] * 8u) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    *slot64(vr, dst) = read64(addr);
    return 0;
}
uint64_t h_store64_idx(uint64_t* vr, uint32_t src, uint32_t packed,
                       uint32_t disp) {
    const uint32_t base = packed & 0xffu;
    const uint32_t index = (packed >> 8) & 0xffu;
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(vr[index] * 8u) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    write64(addr, *slot64(vr, src));
    return 0;
}
uint64_t h_load32(uint64_t* vr, uint32_t dst, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    vr[dst] = static_cast<uint64_t>(read32(addr));
    return 0;
}
uint64_t h_store32(uint64_t* vr, uint32_t src, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    write32(addr, static_cast<uint32_t>(vr[src]));
    return 0;
}
uint64_t h_load8(uint64_t* vr, uint32_t dst, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    vr[dst] = static_cast<uint64_t>(*memPtr(addr));
    return 0;
}
uint64_t h_store8(uint64_t* vr, uint32_t src, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    write8(addr, static_cast<uint8_t>(vr[src]));
    return 0;
}
uint64_t h_load16zx(uint64_t* vr, uint32_t dst, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    vr[dst] = static_cast<uint64_t>(read16(addr));
    return 0;
}
uint64_t h_load32sign(uint64_t* vr, uint32_t dst, uint32_t base,
                      uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    vr[dst] = static_cast<uint64_t>(static_cast<int64_t>(
        static_cast<int32_t>(read32(addr))));
    return 0;
}
uint64_t h_lea(uint64_t* vr, uint32_t dst, uint32_t base, uint32_t disp) {
    const uint32_t addr = static_cast<uint32_t>(vr[base]) +
                          static_cast<uint32_t>(static_cast<int32_t>(disp));
    vr[dst] = static_cast<uint64_t>(addr);
    return 0;
}
uint64_t h_rep_movsq(uint64_t* vr, uint32_t, uint32_t, uint32_t) {
    uint32_t src = static_cast<uint32_t>(vr[R_RSI]);
    uint32_t dst = static_cast<uint32_t>(vr[R_RDI]);
    uint64_t count = vr[R_RCX];
    while (count--) {
        write64(dst, read64(src));
        src += 8;
        dst += 8;
    }
    vr[R_RSI] = src;
    vr[R_RDI] = dst;
    vr[R_RCX] = 0;
    return 0;
}

// Host helper dispatch/wrappers are appended below.
uint64_t h_host_call(uint64_t* vr, uint32_t oldsp, uint32_t target, uint32_t) {
    return a32_host_call(vr, oldsp, target);
}

} // namespace

// Table order must match NativeHelper in a32_abi.hpp.
#define XYO_A32_H(fn) reinterpret_cast<uintptr_t>(&fn)
extern "C" const uintptr_t xyo_a32_helper_table[kHelperCount] = {
    XYO_A32_H(h_add_rr), XYO_A32_H(h_sub_rr), XYO_A32_H(h_and_rr),
    XYO_A32_H(h_or_rr), XYO_A32_H(h_xor_rr), XYO_A32_H(h_imul_rr),
    XYO_A32_H(h_add_imm), XYO_A32_H(h_sub_imm), XYO_A32_H(h_and_imm),
    XYO_A32_H(h_or_imm), XYO_A32_H(h_xor_imm), XYO_A32_H(h_cmp_imm),
    XYO_A32_H(h_test_imm), XYO_A32_H(h_cmp_rr), XYO_A32_H(h_test_rr),
    XYO_A32_H(h_neg), XYO_A32_H(h_not), XYO_A32_H(h_shl_imm),
    XYO_A32_H(h_shr_imm), XYO_A32_H(h_sar_imm), XYO_A32_H(h_cond),
    XYO_A32_H(h_setcc), XYO_A32_H(h_cmovcc), XYO_A32_H(h_movzx8),
    XYO_A32_H(h_movsxd), XYO_A32_H(h_movsxd_mr), XYO_A32_H(h_cqo),
    XYO_A32_H(h_idiv), XYO_A32_H(h_div), XYO_A32_H(h_mul),
    XYO_A32_H(h_cvtsi2sd32), XYO_A32_H(h_cvttsd2si32),
    XYO_A32_H(h_cvtsi2sd), XYO_A32_H(h_cvttsd2si),
    XYO_A32_H(h_addsd), XYO_A32_H(h_subsd), XYO_A32_H(h_mulsd),
    XYO_A32_H(h_divsd), XYO_A32_H(h_sqrtsd), XYO_A32_H(h_roundsd),
    XYO_A32_H(h_ucomisd), XYO_A32_H(h_andpd), XYO_A32_H(h_cmpordpd),
    XYO_A32_H(h_cmppd), XYO_A32_H(h_load64), XYO_A32_H(h_store64),
    XYO_A32_H(h_load64_idx), XYO_A32_H(h_store64_idx),
    XYO_A32_H(h_load32), XYO_A32_H(h_store32), XYO_A32_H(h_load8),
    XYO_A32_H(h_store8), XYO_A32_H(h_load16zx), XYO_A32_H(h_load32sign),
    XYO_A32_H(h_lea), XYO_A32_H(h_rep_movsq), XYO_A32_H(h_host_call),
};
#undef XYO_A32_H


#endif // __arm__ && !__EMSCRIPTEN__
