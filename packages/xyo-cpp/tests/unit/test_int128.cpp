// Portable 128-bit fallback (used on 32-bit ARM, where __int128 does not
// exist).  The soft type is compiled and tested on every platform so its
// arithmetic is covered by normal unit runs as well.
#include <cstdint>
#include <cstdio>

#include "xyo_mir/int128_compat.hpp"

namespace {
int g_fail = 0;

void expectBits(xyo_i128_soft v, uint64_t hi, uint64_t lo, const char* what) {
    if (static_cast<uint64_t>(v.hi) != hi || v.lo != lo) {
        std::fprintf(stderr,
                     "test_int128 %s: got %016llx:%016llx want %016llx:%016llx\n",
                     what,
                     static_cast<unsigned long long>(static_cast<uint64_t>(v.hi)),
                     static_cast<unsigned long long>(v.lo),
                     static_cast<unsigned long long>(hi),
                     static_cast<unsigned long long>(lo));
        ++g_fail;
    }
}

void expectTrue(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "test_int128 %s failed\n", what);
        ++g_fail;
    }
}
} // namespace

int test_int128_main() {
    using S = xyo_i128_soft;
    const S a = (S(1) << 60) + S(12345);
    const S b = (S(1) << 40) - S(7);
    expectBits(a, 0, 0x1000000000003039ull, "a");
    expectBits(b, 0, 0x000000fffffffff9ull, "b");
    expectBits(a + b, 0, 0x1000010000003032ull, "add");
    expectBits(a - b, 0, 0x0fffff0000003040ull, "sub");
    expectBits(a * b, 0x0000000fffffffffull, 0x903038fffffeae71ull, "mul");
    expectBits(a << 3, 0, 0x80000000000181c8ull, "shl3");
    expectBits(a << 64, 0x1000000000003039ull, 0, "shl64");
    expectBits((S(1) << 127), 0x8000000000000000ull, 0, "shl127");
    expectBits((S(1) << 128), 0, 0, "shl128");
    expectBits((S(1) << 33) + 1, 0, 0x0000000200000001ull, "pre-sq");
    const S sq = ((S(1) << 33) + 1) * ((S(1) << 33) + 1);
    expectBits(sq, 4, 0x0000000400000001ull, "sq");

    const S neg = -a;
    expectBits(neg, 0xffffffffffffffffull, 0xefffffffffffcfc7ull, "neg-a");
    expectTrue((neg + a) == S(0), "neg-add-self");
    expectTrue(neg < S(0), "neg-sign");
    expectTrue((neg >> 64) == S(-1), "sar64");
    expectTrue((neg >> 127) == S(-1), "sar127");
    expectTrue((a >> 1).lo == 0x080000000000181cull && (a >> 1).hi == 0, "shr1");
    expectBits(S(-3) * S(7), 0xffffffffffffffffull,
               0xffffffffffffffebull, "mul-neg");
    expectTrue((S(0x7fffffffffffffffll) + S(1)) >
                   S(0x7fffffffffffffffll),
               "positive-overflow");
    expectTrue((S(-1) & S(0xff)) == S(0xff), "bit-and");
    expectTrue((S(-1) ^ S(-1)) == S(0), "bit-xor");
    expectTrue((S(5) < S(6)) && (S(6) <= S(6)) && (S(-1) < S(0)) &&
                   (S(5) != S(6)) && (S(5) == S(5)),
               "compare");
    expectTrue(static_cast<int64_t>(S(-123456789)) == -123456789,
               "to-int64-neg");
    return g_fail;
}
