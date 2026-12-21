// xyo-cpp: wasm JIT ブリッジの自己テスト（Phase C の土台検証）。
//
// 実ランタイム（wasm）の中で、
//   1. C++ のエンコーダで wasm モジュールを生成し
//   2. JS ブリッジで instantiate し
//   3. 生成コードにランタイムのメモリへ書かせ、ヘルパを呼び戻させる
// という全経路を 1 コマンドで確認する。
//
//   node <loader> wasm-selftest      （EMSCRIPTEN ビルド）
//   ネイティブでは 0 を返すだけ（テスト互換）。
#include "host_bridge.hpp"

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

#include "block_swap.hpp"
#include "hot_jit.hpp"
#include "module_cache.hpp"
#include "wasm_compile.hpp"
#include "wasm_emit.hpp"

#if defined(__EMSCRIPTEN__)

// Runtime helper dispatch lives in host_helpers.cpp.

#endif

extern "C" int xyo_wasm_selftest() {
#if !defined(__EMSCRIPTEN__)
    std::printf(
        "wasm_jit selftest: skipped (native build — run the Emscripten "
        "XYO_WASM_JIT build)\n");
    return 0;
#else
    using namespace xyo::wasm;

    // f(ctx): mem[ctx] = h(1, 7, 5)   → 12
    Module m;
    const uint32_t tf = m.type({ValType::I32}, {});
    const uint32_t th =
        m.type({ValType::I32, ValType::I32, ValType::I32}, {ValType::I32});
    m.importMemory("env", "memory", 256);
    m.importFunc("env", "h", th);
    const uint32_t f = m.addFunc(tf);
    m.exportFunc("f", f);
    Code& c = m.code(f);
    c.localGet(0);          // addr = ctx
    c.i32Const(1);          // id
    c.i32Const(7);          // a
    c.i32Const(5);          // b
    c.call(0);              // h(1, 7, 5) -> 12
    c.i32Store(2, 0);       // mem[ctx] = 12
    c.end();

    const std::vector<uint8_t> bytes = m.finish();
    int32_t cell = 0;
    const int handle =
        instantiate(bytes.data(), int(bytes.size()));
    if (handle < 0) {
        std::printf("wasm_jit selftest: instantiate failed\n");
        return 1;
    }
    invoke(handle, int(reinterpret_cast<intptr_t>(&cell)));
    const bool ok = cell == 12;
    std::printf(
        "wasm_jit selftest: bytes=%zu handle=%d cell=%d\n",
        bytes.size(), handle, int(cell));
    std::printf("wasm_jit selftest: %s\n", ok ? "PASS" : "FAIL");

    // --- 第 2 段: スクリプト→wasm コンパイラを実ランタイム内で回す ---
    // v0 = 0; repeat 1000 { v0 = v0 + 1 }; v1 = v0 * 2
    Program p;
    p.nSlots = 2;
    Stmt init;
    init.k = SK::SetVar;
    init.var = 0;
    init.expr = p.exprNum(0.0);
    Stmt body;
    body.k = SK::SetVar;
    body.var = 0;
    body.expr = p.exprBin(EK::Add, p.exprVar(0), p.exprNum(1.0));
    const uint32_t bodyId = p.stmt(std::move(body));
    Stmt rep;
    rep.k = SK::Repeat;
    rep.expr = p.exprNum(1000.0);
    rep.body.push_back(bodyId);
    Stmt dbl;
    dbl.k = SK::SetVar;
    dbl.var = 1;
    dbl.expr = p.exprBin(EK::Mul, p.exprVar(0), p.exprNum(2.0));
    p.main.push_back(p.stmt(std::move(init)));
    p.main.push_back(p.stmt(std::move(rep)));
    p.main.push_back(p.stmt(std::move(dbl)));

    const std::vector<uint8_t> code = compileProgram(p);
    int64_t slots[2] = {0, 0};
    const int h2 = instantiate(code.data(), int(code.size()));
    bool ok2 = false;
    if (h2 >= 0) {
        invoke(h2, int(reinterpret_cast<intptr_t>(slots)));
        double v0 = 0, v1 = 0;
        std::memcpy(&v0, &slots[0], 8);
        std::memcpy(&v1, &slots[1], 8);
        ok2 = (v0 == 1000.0 && v1 == 2000.0);
        std::printf(
            "wasm_jit selftest2: code=%zu handle=%d v0=%.1f v1=%.1f\n",
            code.size(), h2, v0, v1);
    } else {
        std::printf("wasm_jit selftest2: instantiate failed\n");
    }
    std::printf("wasm_jit selftest2: %s\n", ok2 ? "PASS" : "FAIL");

    // --- 第 3 段: ブロック差し替え API（swapHotModule）の実機検証 ---
    // 初期モジュール: v0 = 5。これを v0 = 42 を代入する置換モジュールへ
    // 差し替え、以降の呼び出しで新しい意味が反映されることを確認する。
    bool ok3 = false;
    {
        Program initial;
        initial.nSlots = 1;
        Stmt set;
        set.k = SK::SetVar;
        set.var = 0;
        set.expr = initial.exprNum(5.0);
        initial.main.push_back(initial.stmt(std::move(set)));
        const std::vector<uint8_t> initialBytes = compileProgram(initial);
        HotCode hot(-1, {"v"});
        if (!initialBytes.empty()) {
            hot.handle = instantiate(initialBytes.data(),
                                     int(initialBytes.size()));
        }
        if (hot.handle < 0) {
            std::printf("wasm_jit swaptest: initial instantiate failed\n");
        } else {
            // 置換プログラム: v0 = 42（スロットレイアウトは同一）。
            Program replacement;
            replacement.nSlots = 1;
            Stmt setNew;
            setNew.k = SK::SetVar;
            setNew.var = 0;
            setNew.expr = replacement.exprNum(42.0);
            replacement.main.push_back(replacement.stmt(std::move(setNew)));

            SwapResult swapped =
                swapHotModule(hot, SwapKind::Prefix, 0, replacement);
            if (!swapped.ok()) {
                std::printf("wasm_jit swaptest: swap failed: %s %s\n",
                            swapped.errorName(), swapped.detail.c_str());
            } else {
                int64_t slots3[1] = {0};
                invoke(hot.handle, int(reinterpret_cast<intptr_t>(slots3)));
                double v = 0;
                std::memcpy(&v, &slots3[0], 8);
                ok3 = v == 42.0 && swapped.newHandle == hot.handle &&
                      swapped.oldHandle >= 0 &&
                      swapped.newHandle != swapped.oldHandle;
                std::printf(
                    "wasm_jit swaptest: v=%.1f old=%d new=%d\n",
                    v, swapped.oldHandle, swapped.newHandle);
                // ABI 不一致は拒否されることも確認（スロット数違い）。
                Program wrong;
                wrong.nSlots = 7;
                Stmt noop;
                noop.k = SK::SetVar;
                noop.var = 0;
                noop.expr = wrong.exprNum(0.0);
                wrong.main.push_back(wrong.stmt(std::move(noop)));
                SwapResult rejected =
                    swapHotModule(hot, SwapKind::Prefix, 0, wrong);
                const bool rejectedOk =
                    !rejected.ok() &&
                    rejected.error == SwapError::AbiMismatch;
                ok3 = ok3 && rejectedOk;
                std::printf("wasm_jit swaptest: abi-mismatch reject %s\n",
                            rejectedOk ? "PASS" : "FAIL");
            }
        }
        std::printf("wasm_jit swaptest: %s\n", ok3 ? "PASS" : "FAIL");
    }


    // --- 第 4 段: インクリメンタルキャッシュの実機検証 ---
    // 同一内容のモジュールを 2 度 instantiate すると 2 度目はキャッシュ
    // ヒットし、同じハンドルが返る（JS 側の WebAssembly.Module 構築・
    // Binaryen 最適化は再実行されない）。同時に、同じ Program のコンパ
    // イル出力が決定的（バイト一致）であることも確かめる — これが内容
    // アドレス化の前提。
    bool ok4 = false;
    {
        Program incProg;
        incProg.nSlots = 1;
        Stmt setInc;
        setInc.k = SK::SetVar;
        setInc.var = 0;
        setInc.expr = incProg.exprNum(99.0);
        incProg.main.push_back(incProg.stmt(std::move(setInc)));
        const std::vector<uint8_t> incBytes1 = compileProgram(incProg);
        const std::vector<uint8_t> incBytes2 = compileProgram(incProg);
        const bool deterministic = incBytes1 == incBytes2;

        const ModuleCacheStats before = moduleCacheStats();
        const int ha = instantiate(incBytes1.data(), int(incBytes1.size()));
        const int hb = instantiate(incBytes1.data(), int(incBytes1.size()));
        const ModuleCacheStats after = moduleCacheStats();
        const bool dedup = ha >= 0 && ha == hb;
        const bool counted = after.hits >= before.hits + 1;
        // 実行も共有インスタンスで正しいことを確かめる。
        int64_t slots4[1] = {0};
        double v4 = 0;
        if (ha >= 0) {
            invoke(ha, int(reinterpret_cast<intptr_t>(slots4)));
            std::memcpy(&v4, &slots4[0], 8);
        }
        // 片方を release しても共有側は生きている（参照カウント）。
        bool sharedAlive = false;
        if (dedup) {
            release(hb);
            int64_t slots5[1] = {0};
            invoke(ha, int(reinterpret_cast<intptr_t>(slots5)));
            double v5 = 0;
            std::memcpy(&v5, &slots5[0], 8);
            sharedAlive = v5 == 99.0;
        }
        ok4 = deterministic && dedup && counted && v4 == 99.0 && sharedAlive;
        std::printf(
            "wasm_jit inctest: deterministic=%d dedup=%d hits=%llu v=%.1f sharedAlive=%d\n",
            int(deterministic), int(dedup),
            (unsigned long long)(after.hits - before.hits), v4,
            int(sharedAlive));
        std::printf("wasm_jit inctest: %s\n", ok4 ? "PASS" : "FAIL");
    }
    return (ok && ok2 && ok3 && ok4) ? 0 : 1;
#endif
}
