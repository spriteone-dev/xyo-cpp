// xyo-cpp: jsnum::toNumber の source-level A/B microbenchmark.
// scratch-bench より前段の primitive 計測用で、配布バイナリにはリンクしない。
#include "core/jsnum.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace {

constexpr std::u16string_view kCases[] = {
    u"1",
    u"3.25",
    u"123456789.25",
    u"0.3333333333333333",
    u"1e-7",
    u"2.2250738585072014e-308",
    u"9007199254740993",
    u".5",
    u"5.",
    u"-123.75",
};

} // namespace

int main(int argc, char** argv) {
    uint64_t repeat = 500000;
    if (argc > 2 && std::strcmp(argv[1], "--repeat") == 0)
        repeat = std::strtoull(argv[2], nullptr, 10);
    if (!repeat) return 2;

    double accumulated = 0;
    for (std::u16string_view text : kCases) accumulated += xyo::jsnum::toNumber(text);

    const auto started = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < repeat; ++i) {
        for (std::u16string_view text : kCases)
            accumulated += xyo::jsnum::toNumber(text);
    }
    const auto stopped = std::chrono::steady_clock::now();

    const double calls = static_cast<double>(repeat) * std::size(kCases);
    const double ns =
        static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(stopped - started).count());
    std::printf("number_parse calls=%.0f ns_per_call=%.3f checksum=%.9f\n",
                calls, ns / calls, accumulated);
    return 0;
}
