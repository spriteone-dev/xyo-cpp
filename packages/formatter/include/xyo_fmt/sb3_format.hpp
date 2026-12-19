// xyo-fmt: TurboWarp「きれいにする+」(Clean up Blocks +) 互換の高速 SB3 フォーマッタ。
// xyo-mir のみに依存し、xyo-cpp ランタイム・GC・LLVM には一切依存しない。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace xyo::fmt {

/// レイアウトモード。
enum class LayoutMode {
    /// TurboWarp「きれいにする+」互換: 元の X 位置から列を自動グルーピングし、
    /// 各列内で Y 順に整列・グリッドスナップする。
    Columns,
    /// Scratch 標準の「ブロックをきれいにする」互換: 全スクリプトを 1 列に縦積みする。
    SingleColumn,
    /// ハット種別（緑旗→イベント→クローン→定義→その他→孤立）で列を整理する。
    ByCategory,
};

struct FormatOptions {
    LayoutMode mode = LayoutMode::Columns;

    /// グリッドスナップ単位（Scratch 3 / TurboWarp 既定 40px、0 でスナップ無効）。
    double gridSize = 40.0;

    /// 列同士の水平余白（px）。
    double columnGap = 64.0;

    /// 同一列内のスクリプト同士の垂直余白（px）。
    double rowGap = 48.0;

    /// ワークスペース左上の開始座標（px）。
    double startX = 40.0;
    double startY = 40.0;

    /// 列グルーピング時の水平オーバーラップ許容余白（px）。
    /// 2 つのスクリプトの X 範囲がこの余白込みで重なれば同じ列とみなす。
    double columnOverlapTolerance = 20.0;

    /// ハットを持たない孤立トップレベルブロックを削除する（TurboWarp Clean up+ の
    /// "Delete unused/orphaned blocks" 相当）。既定 false（可逆）。
    bool deleteOrphans = false;

    /// どの procedures_call からも呼ばれないカスタムブロック定義を削除する。既定 false。
    bool deleteUnusedProcedures = false;

    /// ブロックに紐づくコメントを親スクリプトの移動量 (dx, dy) に追従させる。
    bool shiftAttachedComments = true;

    /// 未紐づけコメント（blockId == null）も列レイアウトに含めて整列する。
    bool alignFloatingComments = false;

    /// SB3 出力時に zip を deflate 圧縮する。
    bool compress = true;
    int compressLevel = 6;
};

struct TargetFormatStats {
    std::string targetName;
    size_t scriptsTotal = 0;
    size_t scriptsMoved = 0;
    size_t columnsCreated = 0;
    size_t orphansFound = 0;
    size_t orphansDeleted = 0;
    size_t unusedProcsFound = 0;
    size_t unusedProcsDeleted = 0;
    size_t commentsShifted = 0;
};

struct FormatStats {
    size_t targetsProcessed = 0;
    size_t scriptsTotal = 0;
    size_t scriptsMoved = 0;
    size_t columnsTotal = 0;
    size_t orphansFound = 0;
    size_t orphansDeleted = 0;
    size_t unusedProcsFound = 0;
    size_t unusedProcsDeleted = 0;
    size_t commentsShifted = 0;
    bool changed = false;
    std::vector<TargetFormatStats> targets;
};

struct FormatResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> data;
    FormatStats stats;
};

struct FormatJsonResult {
    bool ok = false;
    std::string error;
    std::string json;
    FormatStats stats;
};

/// project.json テキストを直接フォーマットする。
FormatJsonResult formatProjectJson(std::string_view jsonText,
                                   const FormatOptions& options = {});

/// .sb3 の ZIP バイト列をフォーマットする。
FormatResult formatSb3(const uint8_t* data, size_t size,
                       const FormatOptions& options = {});

/// .sb3 ファイルを読み、フォーマットして outPath へ書き出す（outPath == nullptr なら書き込みせず検証のみ）。
FormatResult formatSb3File(const char* inPath, const char* outPath,
                           const FormatOptions& options = {});

/// project.json ファイルを読み、フォーマットして outPath へ書き出す。
FormatJsonResult formatProjectJsonFile(const char* inPath, const char* outPath,
                                       const FormatOptions& options = {});

} // namespace xyo::fmt
