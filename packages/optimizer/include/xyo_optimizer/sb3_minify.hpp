// xyo-optimizer: 独立 SB3 minify（可逆なサイズ削減 + --aggressive 未使用変数除去）。
// xyo-mir のみに依存し、xyo-cpp ランタイム・GC・LLVM には一切依存しない。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xyo::optimizer {

struct Sb3MinifyOptions {
    /// zip エントリを deflate 圧縮する（level 0 で無効）。
    bool compress = true;
    /// zlib の圧縮レベル（0..9）。0 は無圧縮。
    int level = 9;
    /// ブロック/コメント ID を短い ID へ振り直す（TW compress 準拠）。
    bool compactIds = true;
    /// project.json から参照されていない zip アセットを捨てる。
    bool dropUnusedAssets = true;
    /// topLevel から到達できないブロック（と付随コメント）を捨てる。
    bool dropOrphanBlocks = true;
    /// 未使用の変数/リスト/ブロードキャストを捨てる（非可逆）。
    bool dropUnusedVariables = false;
    /// コメントを全て捨てる（非可逆）。
    bool stripComments = false;
};

struct Sb3MinifyStats {
    size_t inputBytes = 0;
    size_t outputBytes = 0;
    size_t projectJsonIn = 0;
    size_t projectJsonOut = 0;

    size_t blocksBefore = 0;
    size_t blocksAfter = 0;
    size_t commentsBefore = 0;
    size_t commentsAfter = 0;
    size_t variablesBefore = 0;   // variables + lists + broadcasts
    size_t variablesAfter = 0;

    size_t assetsBefore = 0;      // project.json 以外の zip エントリ
    size_t assetsAfter = 0;
    size_t assetsDropped = 0;
    size_t assetsDeduped = 0;

    size_t zipCompressed = 0;
    size_t zipStored = 0;
};

struct Sb3MinifyResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> data;
    Sb3MinifyStats stats;
};

/// sb3 の zip バイト列を minify する。
Sb3MinifyResult minifySb3(const uint8_t* data, size_t size,
                          const Sb3MinifyOptions& options = {});

/// ファイルを読み、minify して outPath へ書く（UTF-8 パス）。
Sb3MinifyResult minifySb3File(const char* inPath, const char* outPath,
                              const Sb3MinifyOptions& options = {});

} // namespace xyo::optimizer
