// xyo-cpp: 並列 append ループ（par-for）の検出。
//
//   repeat <n>
//     change <i> by <整数k>        （0 回以上・無条件）
//     add <式> to <L1>
//     ...
//
// この形は「反復ごとに各リストへちょうど 1 個ずつ append し、カウンタ <i> は
// 整数の等差」なので、**索引書き込みに privatize すると反復独立**になる。
// append 順 = 反復順なので、出来上がるリストは逐次実行と 1 要素も変わらない。
//
// JIT は本体を `(JitCtx*, iter, ctr, SList**, i64*)` の別関数へ emit し、
// ワーカープールで反復範囲を分割実行する（`xyo_par_for`）。カウンタは
// 反復ごとのローカルへ差し替え、ループ後に `init + trip*delta` を書き戻す。
//
// 判定は保守側: 本体に制御構文・手続き呼出し・カウンタ以外の変数書き込み・
// append 先リストの読み取りが 1 つでもあれば諦める（逐次ループへ）。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../core/value.hpp"

namespace xyo {

struct Block;
struct BlockField;
struct Blocks;

namespace jit {

struct ParForPlan {
    const Block* loop = nullptr;
    Block* bodyHead = nullptr;
    /// 反復カウンタ（VARIABLE フィールド）。v1 は 1 本だけ。
    const BlockField* counterField = nullptr;
    /// 1 反復あたりのカウンタ増分（整数・1 以上）。
    double delta = 1.0;
    /// append 先リスト（VARIABLE ではなく LIST フィールド）。重複なし。
    std::vector<const BlockField*> lists;
};

/// `loop` が par-for 化できる `control_repeat` なら plan を返す。
/// 不可なら nullopt と理由（why 非 null のとき）。
std::optional<ParForPlan> analyzeParFor(Blocks& blocks, const Block* loop,
                                        std::string* why);

/// 連続 index への定数 fill ループ:
///   repeat <n>
///     change <counter> by <step>
///     replace item <counter> of <list> with <const>
/// を検出する plan。counter は change→replace の順で、index は counter
/// 変数そのもの、値は数値定数。検出できれば list[counter範囲]=const を
/// 一括 fill へ置き換えられる。
struct ListFillPlan {
    const Block* loop = nullptr;
    /// 反復カウンタ（VARIABLE フィールド）。fill 後に start+count*step を書き戻す。
    const BlockField* counterField = nullptr;
    /// 書き込み先リスト（LIST フィールド）。
    const BlockField* listField = nullptr;
    /// change の定数ステップ（整数。符号で昇順/降順を区別）。
    double step = 1.0;
    /// change が replace より先に来るか（先なら初回 index=start+step、
    /// 後なら start）。
    bool changeBeforeReplace = true;
    /// ループ反復回数（control_repeat の TIMES が数値定数のときのみ）。
    double count = 0.0;
    /// fill する値（ITEM の生の定数 Value）。constFromValue で pin/正規化
    /// してから格納する — 文字列リテラル等も通常経路と同じ bits になる。
    xyo::Value itemValue;
};

/// `loop` が list-fill 化できる `control_repeat` なら plan を返す。
/// 不可なら nullopt と理由（why 非 null のとき）。
std::optional<ListFillPlan> analyzeListFill(Blocks& blocks, const Block* loop,
                                            std::string* why);

}  // namespace jit
}  // namespace xyo
