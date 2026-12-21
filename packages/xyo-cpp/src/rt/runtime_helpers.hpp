// xyo-cpp: jsexecute.js runtimeFunctions + プリミティブ共通ヘルパ。
// インタプリタ・JIT 双方から呼ばれる「Scratch 意味論の正本」。
#pragma once

#include "../core/cast.hpp"
#include "../core/color.hpp"
#include "../core/rng.hpp"
#include "../core/slist.hpp"
#include "../core/sstr.hpp"
#include "../core/value.hpp"

#include <atomic>
#include <bit>
#include <chrono>
#include <ctime>

#if defined(__x86_64__) || defined(__i386__)
#  include <immintrin.h>
#endif

namespace xyo::rt {

// --- 比較（jsexecute の fast/slow 2 段構成）---
bool compareEqualSlow(Value v1, Value v2);
bool compareEqual(Value v1, Value v2);
bool compareGreaterThanSlow(Value v1, Value v2);
bool compareGreaterThan(Value v1, Value v2);
bool compareLessThanSlow(Value v1, Value v2);
bool compareLessThan(Value v1, Value v2);

// --- 算術 ---
double mod(double n, double m);                  // floored
double tanDeg(double angle);                     // ±90/270 → ±Inf
double limitPrecision(double v);
double randomInt(double low, double high);
double randomFloat(double low, double high);
double randomIntWithout(double low, double high, double excluded); // inclusiveRandIntWithout

// --- 文字列演算（scratch3_operators + jsgen の OP_*）---
Value join(Value a, Value b);
/// Typed string/string case for JIT dispatch after both Value tags are checked.
Value joinStrings(Value a, Value b);
SStr* letterCached(uint32_t cp); // shared immutable ASCII leaf cache
Value letterOf(Value letter, Value str);
double strLength(Value s);                        // toString(s).length
bool  strContains(Value hay, Value needle);
SStr* toLowerSStr(Value v);

// --- リスト（jsexecute listGet/Insert/Replace/Delete/Contains/IndexOf/Contents）---
Value  listGet(SList* list, Value idx);
void   listReplace(SList* list, Value idx, Value v);
void   listInsert(SList* list, Value idx, Value v);
void   listDelete(SList* list, Value idx);
void   listDeleteAll(SList* list);
bool   listContains(SList* list, Value item);
double listIndexOf(SList* list, Value item);
Value  listContents(SList* list, bool turboWarpCompilerJoin = false);

// --- 色 ---
Rgb colorToList(Value v);

// --- その他 jsexecute 補助 ---
// daysSince2000 の TSC ゲート状態。inline 変数なので全 TU で 1 実体
// （JIT 生成コードが &g_daysLastTsc 等を直接参照する）。
inline std::atomic<uint64_t> g_daysLastTsc{0};
inline std::atomic<uint64_t> g_daysCachedBits{0};
inline std::atomic<uint64_t> g_daysGateCycles{0}; // 0 = 未校正

// days since 2000 (Scratch `sensing_dayssince2000`)。ms 精度必須 —
// `days*86400` 差分を取るプロジェクトが整数秒へ量子化されないよう
// chrono ms で読む。ホットループ（scratch-bench loops の until 条件等）
// から毎反復呼ばれるため、x86 では TSC を ~50µs ゲートにして
// clock_gettime(CLOCK_REALTIME)（vDSO ~20ns）を間引く。ゲート内は
// キャッシュした days を返すので、値は最大 ~50µs 古い有効な ms 値
// （ms 量子化後は境界またぎの 1ms ずれのみ）。TSC 周波数は初回に
// 5ms busy-wait で校正する。
#if defined(__EMSCRIPTEN__)
// Defined once in runtime_helpers.cpp through a direct Date.now() EM_JS
// bridge. wasm32 is not the x86 TSC path, and an out-of-line wasm call is
// still much cheaper than Emscripten's clock_gettime indirection.
double daysSince2000();
// Raw Date.now()-equivalent milliseconds. Generated clock-validation code
// compares this value directly; converting fractional days back to ms is not
// integer-exact.
double unixEpochMilliseconds();
#else
inline double daysSince2000() {
    // Scratch と同じ UTC 起点・ms 精度（scratch-vm の local/DST 補正は
    // 代数的に打ち消し合い Date.now()-Date.UTC(2000,0,1) に帰着する）。
    // std::time は秒精度で fps.time のような差分計測を整数秒へ量子化
    // してしまうため chrono/clock_gettime を使う。
#if defined(__x86_64__) || defined(__i386__)
    // TSC ゲート付き壁時計: clock_gettime(CLOCK_REALTIME) の vDSO 読みは
    // ~20ns かかるが、scratch-bench のように until 条件で毎反復呼ぶ
    // ワークロードではこれが支配的になる。そこで invariant TSC の
    // rdtsc（~7ns）で経過を見て、直近 ~50µs 以内ならキャッシュした
    // wall-ms 由来の値を返し、それを超えたときだけ実時計を読む。
    // 返り値は真の壁時計より最大 ~50µs 古いが、ms 切り捨て後は
    // ms 境界 ±50µs を跨ぐ場合を除き fresh な読みと一致し、跨いだ
    // 場合も「1ms 前の有効な ms 値」を返すだけ（Scratch の ms 精度の
    // 範囲内）。NTP 等の壁時計ジャンプはゲート周期以内に追従する。
    uint64_t gate = g_daysGateCycles.load(std::memory_order_relaxed);
    if (gate == 0) {
        // 初回: 周波数を校正してグローバルへ書き戻す（JIT fast path
        // もこの値を読む）。
        auto t0 = std::chrono::steady_clock::now();
        const uint64_t c0 = __rdtsc();
        while (std::chrono::steady_clock::now() - t0 <
               std::chrono::milliseconds(5)) {
        }
        const double hz =
            double(__rdtsc() - c0) /
            std::chrono::duration<double>(
                std::chrono::steady_clock::now() - t0).count();
        // ~50µs 分のサイクル。invariant TSC 前提（2010 年以降の x86）。
        gate = uint64_t(hz * 50e-6);
        g_daysGateCycles.store(gate, std::memory_order_relaxed);
    }
    const uint64_t t = __rdtsc();
    const uint64_t last = g_daysLastTsc.load(std::memory_order_relaxed);
    if (t - last < gate) {
        const uint64_t bits =
            g_daysCachedBits.load(std::memory_order_relaxed);
        if (bits != 0) return std::bit_cast<double>(bits);
    }
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    const double nowMs =
        double(ts.tv_sec) * 1000.0 +
        double(uint32_t(ts.tv_nsec) / 1000000u);
    const double days = (nowMs - 946684800000.0) / 86400000.0;
    g_daysCachedBits.store(std::bit_cast<uint64_t>(days),
                           std::memory_order_relaxed);
    g_daysLastTsc.store(t, std::memory_order_relaxed);
    return days;
#else
    const double nowMs = double(std::chrono::duration_cast<
        std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    return (nowMs - 946684800000.0) / (24 * 60 * 60 * 1000);
#endif
}
inline double unixEpochMilliseconds() {
    return double(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}
#endif
std::time_t wallTimeForCurrent(bool deterministic);

} // namespace xyo::rt
