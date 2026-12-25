// xyo-cpp: MLIR 風 IR の公開ヘッダ（薄い転送層）。
//
// 実体（IR 型・verifier・pass pipeline）は packages/xyo-mir の
// `xyo::mir::dialect` に一元化された。このヘッダはそれを
// `xyo::mlir` 名前空間へ転送し、既存の呼び出し側
// （frontend / lower_llvm / native backend / テスト）が
// `xyo::mlir::Module` 等のまま使えるようにする。
//
// 転送は `using namespace` ではなく明示的な型エイリアスと
// 関数 using 宣言で行う。`using namespace xyo::mir::dialect` は
// dialect の `Value` / `Block` を `xyo::mlir` 内へ持ち込み、
// 外側の `xyo::Value` / `xyo::Block`（モデル層）と曖昧になるため。
// エイリアスなら `xyo::mlir` 内の無修飾名は dialect 型に解決され、
// ランタイム値への参照は従来どおり `xyo::Value` と書く。
//
// Module::pinnedStrings は xyo-mir 側で `std::vector<void*>`
// （不透明ポインタ、所有はホスト側）になっている点に注意。
#pragma once

#include <xyo_mir/dialect_ir.hpp>

namespace xyo::mlir {

// --- 型（xyo::mir::dialect と同一実体へのエイリアス） ---
using ::xyo::mir::dialect::TypeKind;
using ::xyo::mir::dialect::Type;
using ::xyo::mir::dialect::Attr;
using ::xyo::mir::dialect::AttrMap;
using ::xyo::mir::dialect::Op;
using ::xyo::mir::dialect::OpName;
using ::xyo::mir::dialect::Block;
using ::xyo::mir::dialect::Region;
using ::xyo::mir::dialect::Module;
using ::xyo::mir::dialect::Value;
using ::xyo::mir::dialect::Builder;
using ::xyo::mir::dialect::Diagnostic;
using ::xyo::mir::dialect::VerifyResult;
using ::xyo::mir::dialect::EvalHooks;
using ::xyo::mir::dialect::PassStats;

// --- 関数 ---
using ::xyo::mir::dialect::verify;
using ::xyo::mir::dialect::setEvalHooks;
using ::xyo::mir::dialect::getEvalHooks;
using ::xyo::mir::dialect::intLiteralBits;
using ::xyo::mir::dialect::canonicalize;
using ::xyo::mir::dialect::cse;
using ::xyo::mir::dialect::hoistIfDuplicates;
using ::xyo::mir::dialect::dce;
using ::xyo::mir::dialect::promoteNumericLoopVars;
using ::xyo::mir::dialect::runStandardPipeline;
using ::xyo::mir::dialect::inlineSmallProcedures;

// `dialect::isPure(...)` 等の呼び出し（lower_llvm.cpp）を解決する。
namespace dialect = xyo::mir::dialect;

/// xyo-mir の定数評価フックへ実ランタイムの評価器を一度だけ登録する。
/// 実装は frontend_analysis.cpp。`runStandardPipeline` や
/// `intLiteralBits` を呼ぶ前に必ず入れておくこと（冪等）。
void ensureRuntimeEvalHooks();

} // namespace xyo::mlir
