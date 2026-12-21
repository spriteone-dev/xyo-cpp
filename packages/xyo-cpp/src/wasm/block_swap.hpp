// xyo-cpp: WASM バックエンドのブロック差し替え API。
//
// HotCode は「prefix モジュール + ループごとの body/condition/suffix モジュール」
// （または hybrid region モジュール）として instantiate 済みのホストモジュール
// ハンドル群を保持する。ここでは、同一のスロット ABI を持つ置換 Program を
// コンパイル・instantiate し、対象ハンドルをアトミックな 1 パス境界で
// 差し替える。差し替えはモジュール単位でトランザクション的:
//
//   - compile/instantiate に失敗した場合、既存コードは一切変更されない
//   - 成功時は古いハンドルが release され、新しいハンドルが以降の
//     executeHot/executeHybridRegion 呼び出しから即座に使われる
//
// 前提（ABI 契約）:
//   - 置換 Program は対象コードと同じ slotIds/nSlots レイアウトを持つこと。
//     レイアウトが違う場合は SwapResult::AbiMismatch で拒否される。
//   - 差し替えはスケジューラパスの境界（どの invokeSegment も実行中でない
//     タイミング）で行うこと。Emscripten はメインスレッド同期実行なので、
//     invoke 中でなければ常に安全。実行中のループ継続 (wasmLoopIndex/
//     wasmLoopRemaining) は差し替え後のモジュールでも同じ意味で継続する
//     （挙動を変えるのが目的なので、意味的整合は呼び出し側の責任）。
#pragma once

#include <cstdint>
#include <string>
#include "wasm_compile.hpp"

namespace xyo::wasm {

struct HotCode;

/// 差し替え対象。kind ごとに index の意味が変わる。
enum class SwapKind : uint8_t {
    Prefix,        // HotCode::handle（スクリプト先頭モジュール/全体モジュール）
    LoopBody,      // loops[index].bodyHandle
    LoopCondition, // loops[index].conditionHandle（until/while/forEach のみ）
    LoopSuffix,    // loops[index].suffixHandle
    Region,        // hybridRegions[index].code->handle
};

enum class SwapError : uint8_t {
    None = 0,
    NullCode,          // HotCode が null、または対象 region/loop が無い
    IndexOutOfRange,   // index が対象範囲外
    TargetMissing,     // 対象ハンドルが無い（例: Repeat に condition は無い）
    AbiMismatch,       // 置換 Program のスロット ABI が既存と不一致
    CompileFailed,     // compileWithBackend が失敗
    InstantiateFailed, // ホスト instantiate が失敗
};

struct SwapResult {
    SwapError error = SwapError::None;
    std::string detail;   // 失敗理由（コンパイラ/ホストからのメッセージ）
    int oldHandle = -1;   // 差し替えられた（release 済みの）旧ハンドル
    int newHandle = -1;   // 新たにインストールされたハンドル
    size_t bytes = 0;     // 新モジュールの wasm バイト数
    bool ok() const { return error == SwapError::None; }
    const char* errorName() const;
};

struct SwapOptions {
    // body/suffix/condition を組み立てるとき、元の Program 全体ではなく
    // 部分 main を持つ Program を渡すのが通常。その場合 capture 追加は
    // 呼び出し側が済ませておく（captureCount=false）。
    // captureCount=true なら、compile 前にスクラッチスロットへの
    // count キャプチャ（SetVar nSlots = main 先頭ループの expr 相当）を
    // 追加する。condition/suffix の捕捉 ABI を手で再現する代わりの簡便策。
    bool captureCount = false;
    uint32_t captureExpr = 0;  // captureCount 時に捕捉する式
    bool optimizeWithHost = false; // ホスト側 Binaryen 等で最適化してから登録
};

/// `replacement` をコンパイルし、`code` の kind/index で指定される
/// モジュールハンドルを差し替える。replacement は対象と同じ slotIds を
/// 持つ必要がある（program.slotIds が空の場合は code.slotIds が使われる
/// — 手組み Program はスロット数 nSlots のみが検査される）。
SwapResult swapHotModule(HotCode& code, SwapKind kind, uint32_t index,
                         const Program& replacement,
                         const SwapOptions& options = {});

/// `bytes` を直接 instantiate して差し替える低レベル版。
/// 既に最適化済み/独自エミッタの wasm バイト列がある場合向け。
SwapResult swapHotModuleBytes(HotCode& code, SwapKind kind, uint32_t index,
                              const void* bytes, size_t size,
                              bool optimizeWithHost = false);

/// 差し替え可能な対象を診断用に列挙する（XYO_JIT_VERBOSE 的な確認用）。
/// 戻り値は "prefix"/"body0"/"cond0"/"suffix0"/"region0" ... のハンドル。
std::string describeHotModules(const HotCode& code);

} // namespace xyo::wasm
