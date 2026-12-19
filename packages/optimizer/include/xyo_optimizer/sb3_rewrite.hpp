// xyo-optimizer: 独立 SB3 静的オプティマイザ・リライタ。
// xyo-mir のみに依存し、xyo-cpp ランタイム・GC・LLVM には一切依存しない。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xyo::optimizer {

struct Sb3RewriteOptions {
    /// ループを含み yield しない手続きを warp 化する。
    bool warp = true;
    /// warp 化する最小ブロック数（これ未満は効果が薄いので触らない）。
    size_t warpMinBlocks = 40;
    /// 一時変数（1 書き込み・条件でのみ 1 読み出し）をインライン化する。
    bool inlineTemps = true;
    /// 非再帰手続きの呼び出しを呼び出し時にインライン展開する（optimize モード）。
    bool inlineProcedures = false;
    /// 定数回の control_repeat を展開する（optimize モード）。
    bool unrollLoops = false;
    /// リテラルだけからなる演算式を静的に畳み込む（optimize モード）。
    bool foldConstants = false;
    /// 線形漸化式ループをガード付きの行列累乗 O(log N) へ変換する（optimize モード）。
    bool optimizeRecurrences = false;
    /// ループ展開する最大反復数。
    size_t unrollLimit = 64;
    /// 1 ループ展開で複製する本体の最大ブロック数。
    size_t unrollBodyLimit = 64;
    /// warp 手続きの外のループも展開する（既定 false）。
    bool unrollNonWarp = false;
    /// インライン化する手続き本体の最大ブロック数。
    size_t inlineLimitBlocks = 64;
    /// 1 ターゲットあたりの書き換え後の最大ブロック数（展開の暴走防止）。
    size_t maxBlocks = 30000;
    /// 書き換え後に minify もかける。
    bool minify = false;
    /// minify で未使用の変数/リスト/ブロードキャストも消す。
    bool minifyAggressive = false;
};

struct Sb3RewriteStats {
    size_t procsScanned = 0;
    size_t procsWarped = 0;
    size_t procsInlined = 0;
    size_t loopsUnrolled = 0;
    size_t foldOps = 0;
    size_t recurrencesOptimized = 0;
    size_t tempsInlined = 0;
    size_t blocksBefore = 0;
    size_t blocksAfter = 0;
    size_t projectJsonIn = 0;
    size_t projectJsonOut = 0;
    size_t outputBytes = 0;
    std::vector<std::string> log;
};

struct Sb3RewriteResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> data;
    Sb3RewriteStats stats;
};

/// `xyo optimize` プリセット（全最適化パス + minify ON）のオプションを返す。
inline Sb3RewriteOptions defaultOptimizeOptions() {
    Sb3RewriteOptions opt;
    opt.warp = true;
    opt.warpMinBlocks = 2;
    opt.inlineTemps = true;
    opt.inlineProcedures = true;
    opt.unrollLoops = true;
    opt.foldConstants = true;
    opt.optimizeRecurrences = true;
    opt.minify = true;
    opt.minifyAggressive = false;
    return opt;
}

Sb3RewriteResult rewriteSb3(const uint8_t* data, size_t size,
                            const Sb3RewriteOptions& options = {});
Sb3RewriteResult rewriteSb3File(const char* inPath, const char* outPath,
                                const Sb3RewriteOptions& options = {});

} // namespace xyo::optimizer
