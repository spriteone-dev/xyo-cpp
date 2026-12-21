// xyo-cpp: WASM ブロック差し替え API（src/wasm/block_swap.cpp）のテスト。
//
// ネイティブビルドでは instantiate が常に失敗するため、検証するのは
//   - 対象解決（Prefix/Loop/Region）と境界外/対象無しエラー
//   - スロット ABI 互換性検査（拒否が早い段階で返ること）
//   - 失敗時に HotCode が一切変更されないこと（トランザクション性）
// 実際の instantiate/意味論差し替えは Emscripten ビルドの
// wasm-selftest（jit_selftest.cpp 第 3 段）で検証する。
#include <cstdio>

#include "wasm/block_swap.hpp"
#include "wasm/hot_jit.hpp"

using namespace xyo::wasm;

namespace {
int g_checks = 0, g_fails = 0;
void check(bool cond, const char* what) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::printf("FAIL wasm_block_swap: %s\n", what);
    }
}

Program makeSetProgram(uint32_t nSlots, double value, uint32_t var = 0) {
    Program p;
    p.nSlots = nSlots;
    Stmt set;
    set.k = SK::SetVar;
    set.var = var;
    set.expr = p.exprNum(value);
    p.main.push_back(p.stmt(std::move(set)));
    return p;
}
} // namespace

int test_wasm_block_swap_main() {
    // --- 対象解決: インデックス境界外 ---
    {
        HotCode hot(-1, {"a", "b"});
        hot.writableSlots = {1, 1};
        hot.loops.emplace_back();
        hot.loops[0].bodyHandle = 10;
        hot.loops[0].suffixHandle = 11;
        // Repeat には condition が無い
        SwapResult r = swapHotModule(hot, SwapKind::LoopCondition, 0,
                                     makeSetProgram(2, 1.0));
        check(!r.ok() && r.error == SwapError::TargetMissing,
              "repeat loop has no condition module");
        r = swapHotModule(hot, SwapKind::LoopBody, 5,
                          makeSetProgram(2, 1.0));
        check(!r.ok() && r.error == SwapError::IndexOutOfRange,
              "loop index out of range");
        r = swapHotModule(hot, SwapKind::Region, 0,
                          makeSetProgram(2, 1.0));
        check(!r.ok() && r.error == SwapError::IndexOutOfRange,
              "region index out of range with no regions");
    }

    // --- interpreter-owned region は差し替え対象外 ---
    {
        HotCode hot(-1, {"a"});
        hot.writableSlots = {1};
        hot.hybridRegions.push_back({"start", "end", {}});  // code 無し
        SwapResult r = swapHotModule(hot, SwapKind::Region, 0,
                                     makeSetProgram(1, 1.0));
        check(!r.ok() && r.error == SwapError::TargetMissing,
              "interpreter-owned region rejected");
    }

    // --- ABI 互換性検査 ---
    {
        HotCode hot(-1, {"a", "b"});
        hot.writableSlots = {1, 1};
        hot.handle = 3;

        // スロット数不一致（2 でも 3(=base+1) でもない）
        SwapResult r = swapHotModule(hot, SwapKind::Prefix, 0,
                                     makeSetProgram(7, 1.0));
        check(!r.ok() && r.error == SwapError::AbiMismatch,
              "nSlots mismatch rejected");
        check(hot.handle == 3, "failed swap preserves handle");

        // slotIds 明示で不一致
        Program badIds = makeSetProgram(2, 1.0);
        badIds.slotIds = {"a", "WRONG"};
        r = swapHotModule(hot, SwapKind::Prefix, 0, badIds);
        check(!r.ok() && r.error == SwapError::AbiMismatch,
              "slotIds mismatch rejected");
        check(hot.handle == 3, "failed swap preserves handle again");

        // listIds 不一致
        Program badLists = makeSetProgram(2, 1.0);
        badLists.listIds = {"L"};
        r = swapHotModule(hot, SwapKind::Prefix, 0, badLists);
        check(!r.ok() && r.error == SwapError::AbiMismatch,
              "listIds mismatch rejected");
    }

    // --- ネイティブでは instantiate 失敗まで ABI が通ること ---
    {
        HotCode hot(-1, {"a", "b"});
        hot.writableSlots = {1, 1};
        hot.handle = 3;
        Program good = makeSetProgram(2, 42.0);
        SwapResult r = swapHotModule(hot, SwapKind::Prefix, 0, good);
#if defined(__EMSCRIPTEN__)
        // ブラウザ/Node では instantiate が成功しハンドルが差し替わる。
        check(r.ok(), "emscripten swap succeeds");
        check(hot.handle != 3, "handle replaced");
#else
        // ネイティブでは instantiate(-1) で失敗するが、ABI 検査は通過
        // している（= InstantiateFailed であること）。そして失敗時は
        // ハンドルが変更されないこと。
        check(!r.ok() && r.error == SwapError::InstantiateFailed,
              "native build reaches instantiate");
        check(hot.handle == 3, "failed instantiate preserves handle");
#endif
    }

    // --- capture 付き差し替え（nSlots == base+1）も ABI 適合 ---
    {
        HotCode hot(-1, {"a"});
        hot.writableSlots = {1};
        hot.handle = 5;
        Program withCapture = makeSetProgram(2, 1.0);  // base 1 + capture 1
        SwapResult r = swapHotModule(hot, SwapKind::Prefix, 0, withCapture);
        // ABI 不一致ではなく instantiate 段階（native）または成功（wasm）
        check(r.error != SwapError::AbiMismatch,
              "capture-sized program passes ABI check");
    }

    // --- captureCount オプションで SetVar キャプチャが組み立てられる ---
    {
        HotCode hot(-1, {"a"});
        hot.writableSlots = {1};
        hot.handle = 5;
        Program base = makeSetProgram(1, 1.0);
        SwapOptions opts;
        opts.captureCount = true;
        // captureExpr は有効な式 ID が必要。値 1.0 の式を追加して使う。
        opts.captureExpr = base.exprNum(7.0);
        SwapResult r = swapHotModule(hot, SwapKind::Prefix, 0, base, opts);
        check(r.error != SwapError::AbiMismatch,
              "captureCount program passes ABI check");
    }

    // --- describeHotModules の診断出力 ---
    {
        HotCode hot(4, {"a"});
        hot.loops.emplace_back();
        hot.loops[0].bodyHandle = 10;
        hot.loops[0].conditionHandle = 12;
        hot.loops[0].suffixHandle = 11;
        auto regionCode = std::make_shared<HotCode>(20,
                                                    std::vector<std::string>{"a"});
        hot.hybridRegions.push_back({"s", "e", regionCode});
        const std::string desc = describeHotModules(hot);
        check(desc.find("prefix=4") != std::string::npos, "describes prefix");
        check(desc.find("body0=10") != std::string::npos, "describes body");
        check(desc.find("cond0=12") != std::string::npos, "describes cond");
        check(desc.find("suffix0=11") != std::string::npos,
              "describes suffix");
        check(desc.find("region0=20") != std::string::npos,
              "describes region");
    }

    std::printf("wasm_block_swap: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails;
}
