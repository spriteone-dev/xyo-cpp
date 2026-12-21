// xyo-cpp: WASM バックエンドのブロック差し替え API 実装。
//
// すべての差し替えは「新モジュールの compile+instantiate が完全に成功して
// から」ハンドルを書き換える。失敗パスでは HotCode を一切変更しない
// （ホスト instantiate は同期・JS 側で完全に完了するため、部分的に公開
// された状態は存在しない）。
#include "block_swap.hpp"
#include "hot_jit.hpp"
#include "host_bridge.hpp"
#include "binaryen_backend.hpp"
#include "binaryen_c_api.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace xyo::wasm {
namespace {

SwapResult fail(SwapError error, std::string detail = {}) {
    SwapResult result;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

// 対象ハンドルスロットへの参照を解決する。Region のみ shared_ptr 経由。
int* resolveHandle(HotCode& code, SwapKind kind, uint32_t index,
                   SwapResult* error) {
    switch (kind) {
    case SwapKind::Prefix:
        // loops/hybrid 構成でも prefix 自体は常に差し替え可能。
        return &code.handle;
    case SwapKind::LoopBody:
    case SwapKind::LoopCondition:
    case SwapKind::LoopSuffix: {
        if (index >= code.loops.size()) {
            *error = fail(SwapError::IndexOutOfRange,
                "loop index " + std::to_string(index) + " >= " +
                std::to_string(code.loops.size()));
            return nullptr;
        }
        auto& loop = code.loops[size_t(index)];
        int* slot = kind == SwapKind::LoopBody ? &loop.bodyHandle
                  : kind == SwapKind::LoopCondition ? &loop.conditionHandle
                  : &loop.suffixHandle;
        if (*slot < 0) {
            *error = fail(SwapError::TargetMissing,
                "loop " + std::to_string(index) + " has no such module");
            return nullptr;
        }
        return slot;
    }
    case SwapKind::Region: {
        if (index >= code.hybridRegions.size()) {
            *error = fail(SwapError::IndexOutOfRange,
                "region index " + std::to_string(index) + " >= " +
                std::to_string(code.hybridRegions.size()));
            return nullptr;
        }
        auto& region = code.hybridRegions[size_t(index)];
        if (!region.code) {
            *error = fail(SwapError::TargetMissing,
                "region " + std::to_string(index) +
                " is interpreter-owned (no compiled module)");
            return nullptr;
        }
        return &region.code->handle;
    }
    }
    *error = fail(SwapError::TargetMissing, "unknown swap kind");
    return nullptr;
}

SwapResult installSwap(int* slot, int newHandle, size_t bytes) {
    const int oldHandle = *slot;
    *slot = newHandle;
    // 旧ハンドルの release は新ハンドルのインストール後。実行は
    // スケジューラパス境界でしか起きないので、ここで即 release しても
    // in-flight の呼び出しは存在しない。
    release(oldHandle);
    SwapResult result;
    result.oldHandle = oldHandle;
    result.newHandle = newHandle;
    result.bytes = bytes;
    if (std::getenv("XYO_JIT_VERBOSE"))
        std::fprintf(stderr,
            "xyo-wasm-swap: installed handle=%d replacing=%d bytes=%zu\n",
            newHandle, oldHandle, bytes);
    return result;
}

bool abiCompatible(const HotCode& code, const Program& replacement,
                   std::string* why) {
    // slotIds を明示した Program は完全一致が必須。空なら手組み
    // Program とみなし、スロット数の一致のみ検査する（ブリッジは
    // code.slotIds でバインドするため変数の意味は変わらない）。
    if (!replacement.slotIds.empty() &&
        replacement.slotIds != code.slotIds) {
        *why = "slotIds differ (replacement has " +
            std::to_string(replacement.slotIds.size()) + ", code has " +
            std::to_string(code.slotIds.size()) + ")";
        return false;
    }
    const uint32_t baseSlots = uint32_t(code.slotIds.size());
    // コンパイル時の capture 追加は nSlots を 1 増やすので、capture 付き
    // モジュールは nSlots == base+1 も受理する。本体（capture 無し）は
    // nSlots == base。loop body は変数オーバーライドのみでスロットを
    // 増やさない。
    if (replacement.nSlots != baseSlots &&
        replacement.nSlots != baseSlots + 1) {
        *why = "nSlots " + std::to_string(replacement.nSlots) +
            " incompatible with " + std::to_string(baseSlots) + " base slots";
        return false;
    }
    if (replacement.listIds != code.listIds) {
        *why = "listIds differ";
        return false;
    }
    return true;
}

} // namespace

const char* SwapResult::errorName() const {
    switch (error) {
    case SwapError::None: return "none";
    case SwapError::NullCode: return "null-code";
    case SwapError::IndexOutOfRange: return "index-out-of-range";
    case SwapError::TargetMissing: return "target-missing";
    case SwapError::AbiMismatch: return "abi-mismatch";
    case SwapError::CompileFailed: return "compile-failed";
    case SwapError::InstantiateFailed: return "instantiate-failed";
    }
    return "unknown";
}

SwapResult swapHotModuleBytes(HotCode& code, SwapKind kind, uint32_t index,
                              const void* bytes, size_t size,
                              bool optimizeWithHost) {
    if (!bytes || !size)
        return fail(SwapError::CompileFailed, "empty module bytes");
    SwapResult error;
    int* slot = resolveHandle(code, kind, index, &error);
    if (!slot) return error;
    const int handle = instantiate(
        bytes, static_cast<int>(size), optimizeWithHost);
    if (handle < 0)
        return fail(SwapError::InstantiateFailed,
            "host instantiate rejected module bytes=" + std::to_string(size));
    return installSwap(slot, handle, size);
}

SwapResult swapHotModule(HotCode& code, SwapKind kind, uint32_t index,
                         const Program& replacement,
                         const SwapOptions& options) {
    SwapResult error;
    int* slot = resolveHandle(code, kind, index, &error);
    if (!slot) return error;
    std::string abiWhy;
    if (!abiCompatible(code, replacement, &abiWhy))
        return fail(SwapError::AbiMismatch, abiWhy);

    Program program = replacement;
    if (options.captureCount) {
        // 元のコンパイラの capture（SetVar nSlots = expr）と同じ形を再現。
        Stmt capture;
        capture.k = SK::SetVar;
        capture.var = program.nSlots;
        capture.expr = options.captureExpr;
        program.main.insert(program.main.begin(),
                            program.stmt(std::move(capture)));
        ++program.nSlots;
    }

    // 選択ロジックはホットスポットの初回コンパイルと同じヒューリスティック
    // （環境変数 XYO_WASM_HOT_EMITTER / ホスト最適化の有無）を使う。
    const auto selection = selectHotWasmBackend(
        std::getenv("XYO_WASM_HOT_EMITTER"),
        hasBinaryenCAPI(), hasHostOptimizer());
    if (!selection.valid())
        return fail(SwapError::CompileFailed, selection.error);

    auto emitted = compileWithBackend(program, selection.emitter, 1);
    if (!emitted.error.empty() || emitted.bytes.empty())
        return fail(SwapError::CompileFailed,
            emitted.error.empty() ? "emitter produced no bytes"
                                  : emitted.error);
    if (emitted.bytes.size() > 4 * 1024 * 1024)
        return fail(SwapError::CompileFailed, "module exceeds 4MiB cap");

    const int handle = instantiate(
        emitted.bytes.data(), static_cast<int>(emitted.bytes.size()),
        options.optimizeWithHost || selection.hostOptimize);
    if (handle < 0)
        return fail(SwapError::InstantiateFailed,
            "host instantiate rejected module bytes=" +
            std::to_string(emitted.bytes.size()));
    return installSwap(slot, handle, emitted.bytes.size());
}

std::string describeHotModules(const HotCode& code) {
    std::string out = "prefix=" + std::to_string(code.handle);
    for (size_t i = 0; i < code.loops.size(); ++i) {
        const auto& loop = code.loops[i];
        out += " body" + std::to_string(i) + "=" +
               std::to_string(loop.bodyHandle);
        out += " cond" + std::to_string(i) + "=" +
               std::to_string(loop.conditionHandle);
        out += " suffix" + std::to_string(i) + "=" +
               std::to_string(loop.suffixHandle);
    }
    for (size_t i = 0; i < code.hybridRegions.size(); ++i) {
        const auto& region = code.hybridRegions[i];
        out += " region" + std::to_string(i) + "=" +
               std::to_string(region.code ? region.code->handle : -1);
    }
    return out;
}

} // namespace xyo::wasm
