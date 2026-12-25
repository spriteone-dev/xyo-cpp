// xyo-cpp: LLVM 非依存の direct-lowering JIT バックエンド。
// xyo dialect（自前 SSA IR）を、ネイティブでは x86-64 機械語、Emscripten
// では WebAssembly バイナリへ直接 lowering する。LLVM 経路には一切触れず、
// 環境変数 XYO_JIT_BACKEND=native でのみ選択。
#include "../backend.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <vector>

#include "../../engine/runtime.hpp"
#include "../../engine/thread.hpp"
#include "../../model/blocks.hpp"
#include "../../model/target.hpp"
#include "../../mlir/frontend.hpp"
#include "../../mlir/ir.hpp"
#include "../../mlir/scratch_build.hpp"
#include "../../core/gc.hpp"
#include "../../core/value.hpp"
#include "../jit.hpp"
#include "../aot_emit.hpp"  // JitPinned
#include "exec_mem.hpp"
#include "lower_native.hpp"
#if defined(__x86_64__) && !defined(_WIN32)
#include "native_fixed_point.hpp"
#include "native_numeric_nest.hpp"
#include "native_float_region.hpp"
#include "native_integer_calls.hpp"
#endif
#include "lower_native_wasm.hpp"
#include "aot_native.hpp"
#include "../../wasm/host_bridge.hpp"
#include "../../wasm/hot_jit.hpp"
#include "../../wasm/binaryen_backend.hpp"
#include "../../wasm/binaryen_c_api.hpp"
#include "../../ir/cfg_lower_wasm.hpp"
#include "../../ir/scratch_numeric_kernel.hpp"
#include "../../ir/execution_abi.hpp"

namespace xyo {
namespace {

class NativeBackend final : public JitBackend {
public:
    NativeBackend() {
        // コンパイルで pin した文字列リテラルを GC から守る（LLVM
        // バックエンドと同じ契約）。
        Gc::get().addRootProvider(this, [this](Gc& g) {
            for (SStr* s : pinned.strings) g.markPtr(s);
        });
    }
    ~NativeBackend() override { Gc::get().removeRootProvider(this); }

    bool ok() const override { return true; }

    std::unique_ptr<CompiledScript> compile(
        Thread& thread, Runtime& runtime, const Block* top, uint64_t serial,
        const ir::ScratchCompilationUnit&) override {
        mlir::ensureRuntimeEvalHooks();
        if (!thread.target || !top) return {};
        Blocks* blocks = thread.blockContainer;
        if (!blocks) return {};
        // ブロック数カウント実行は既存 LLVM codegen が専用カウンタを
        // emit するため扱わない。
        if (runtime.blockCountEnabled) return {};
        if (const char* guard = std::getenv("XYO_RT_GUARD_NATIVE_VAR_SLOTS");
            guard && guard[0] == '1')
            return {};

        const std::string& topId = thread.topBlock;
        const std::string entryName = "xyo_native_" + std::to_string(serial);

        const auto compileStart = std::chrono::steady_clock::now();
        const auto elapsedMs = [](auto from, auto to) {
            return std::chrono::duration<double, std::milli>(to - from).count();
        };
        mlir::Module m;
        m.singleSpawn = top->opcode == "event_whenflagclicked";
        m.scriptRootId = topId;
        // Native compiles synchronously at spawn. Both type proofs walk the
        // entire project (and live lists) for each new script. During lazy
        // playback leave those optional facts unknown; local MIR passes and
        // the normal guarded value paths still apply. Keep explicit eager
        // auto mode, headless execution and browser compilation unchanged.
#if defined(__EMSCRIPTEN__)
        constexpr bool localOnly = false;
        // Emscripten native HotCode is transactional: generated warp slices
        // either complete without interleaving or roll back before commit.
        m.atomicLoopBackend = true;
#else
        const auto lazy = jitLazyMode();
        const bool localOnly = runtime.renderer &&
            (lazy == JitLazyMode::On ||
             (lazy == JitLazyMode::Auto && jitMode() == JitMode::HotSpot));
#endif
        // coroMode=true だと builder が循環呼出しに rec 属性を付ける。
        // この backend はコルーチン化できないため rec 付き呼出しは
        // lowering が unsupported として落とし、スクリプト全体が
        // interpreter parity を保つ fiber/interp 経路へフォールバック
        // する（非 warp 再帰は Scratch セマンティクス上 yield する必要
        // があり、直接ネイティブ呼出しでは再現できない）。coro 以外の
        // IR 形状には coroMode が影響しない（rec 付与のみ）。
        mlir::BuildOptions buildOpts;
        buildOpts.coroMode = true;
        buildOpts.target = thread.target;
        const mlir::StringPinner pin = [&](const xyo::Value& lit) -> uint64_t {
            if (lit.isString()) {
                SStr* s = lit.asStrPtr();
                if (s) {
                    pinned.strings.push_back(s);
                    return lit.bits;
                }
            }
            return lit.bits;
        };
        // 手続き（xyo.call）は未対応。procNames は渡すが、呼出しを含む
        // IR は lowering が unsupported op として失敗させる。
        std::map<std::string, std::string> procNames;
        const mlir::BuildOutcome built = mlir::buildScriptFromBlocks(
            m, *blocks, topId, entryName, pin, &procNames, &buildOpts);
        if (!built.ok) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native] build-fail %s: %s\n",
                             topId.c_str(), built.reason.c_str());
            return {};
        }
        // どちらも IR 構築には影響しない。構築できないスクリプトや変数に
        // 触れないスクリプトで解析を省けるよう、構築後に行う。
        if (!localOnly) {
            mlir::computeIntEligibilityForBackend(runtime, thread.target, blocks, m);
            mlir::computeNumericTypesForBackend(runtime, thread.target, blocks, m);
        }
        std::vector<mlir::Diagnostic> errors;
        if (!mlir::verify(m, &errors)) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1') {
                std::fprintf(stderr, "[native] verify-fail %s: %s\n",
                             topId.c_str(),
                             errors.empty() ? "?" : errors.front().message.c_str());
                if (const char* dump = std::getenv("XYO_NATIVE_DUMP");
                    dump && dump[0] == '1')
                    std::fprintf(stderr, "%s\n", m.print().c_str());
            }
            return {};
        }
#if defined(__EMSCRIPTEN__)
        // 最適化前の構造化 IR でも一度 lowering を試し、結果は保持する。
        // これにより pipeline が WASM 未対応の形を作った場合でも、従来の
        // scalar/warp repeat  subset は interpreter fallback へ落とさずに
        // 実行できる。文字列リテラルは build 時に backend pinned 済み。
        native::NativeWasmLowered unoptimizedWasmLowered =
            native::lowerNativeWasm(m, entryName);
#endif

        if (std::getenv("XYO_NATIVE_DUMP_PRE"))
            std::fprintf(stderr, "%s\n", m.print().c_str());
        const auto afterBuild = std::chrono::steady_clock::now();
        mlir::PassStats stats;
        // 小さな純粋手続き（sha256 の ROTR/SHR/AND 系）を呼出し側へ
        // inline してから標準 pipeline を回す。xyo.call は
        // promoteNumericLoopVars の適格条件（promotableLeaf）を壊すため、
        // 手続き呼出しを含むホットループは昇格されない。先に inline で
        // 手続き境界を消せば昇格が効き、両方の最適化が活きる。
        // inline+昇格を統合しても sha256 は改善しなかった（27-28ms 横ばい。
        // lowering の mem traffic 削減だけでは regalloc 不在の差を埋められ
        // ない）。一方 1201938491 の RISC-V エミュレータでは 20F の
        // ゲスト命令数が約 +6.8% 改善したため、native backend では既定で
        // 有効にする（XYO_NATIVE_INLINE=0 で無効化、上限は
        // XYO_MLIR_INLINE_MAX / XYO_MLIR_INLINE_FMAX）。
        static const bool inlineOn = [] {
            const char* e = std::getenv("XYO_NATIVE_INLINE");
            return !(e && e[0] == '0');
        }();
        if (inlineOn) mlir::inlineSmallProcedures(m);
        // Region selection hides scalar stores and the original loop body.
        // Evaluate closed loops while those dependencies are still explicit.
        const char* noFold = std::getenv("XYO_MLIR_NOCONSTLOOP");
        if (!noFold || noFold[0] != '1')
            stats.folded += mlir::dialect::foldNumericWarpLoops(m);
        // Region kernels share the generated script's W^X allocation/lifetime.
        auto mem = std::make_unique<native::ExecMem>();
#if defined(__x86_64__) && !defined(_WIN32)
        native::fixed::run(m);
        native::nest::run(m, *mem);
        native::iregion::run(m, *mem);
        native::real::run(m, *mem);
#endif
        mlir::runStandardPipeline(m, &stats);
        if (!mlir::verify(m, &errors)) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native] verify2-fail %s: %s\n",
                             topId.c_str(),
                             errors.empty() ? "?" : errors.front().message.c_str());
            if (std::getenv("XYO_NATIVE_DUMP_INVALID"))
                std::fprintf(stderr, "%s\n", m.print().c_str());
            return {};
        }
#if defined(__x86_64__) && !defined(_WIN32)
        native::icall::run(m, *mem);
#endif
        const auto afterPasses = std::chrono::steady_clock::now();
        if (const char* dump = std::getenv("XYO_NATIVE_DUMP");
            dump && dump[0] == '1')
            std::fprintf(stderr, "%s\n", m.print().c_str());
        for (void* s : m.pinnedStrings)
            pinned.strings.push_back(static_cast<SStr*>(s));

#if defined(__EMSCRIPTEN__)
        // Emscripten では x86-64 機械語を実行できないため、native backend
        // は同じ xyo dialect を WASM バイナリへ直接 lowering する。標準
        // pipeline 後の最適化 IR を優先し、未対応形だけなら事前に保持した
        // 未最適化 lowering へ戻る。どちらも unsupported op なら compile
        // failure で interpreter fallback（誤実行しない）。
        native::NativeWasmLowered optimizedWasmLowered =
            native::lowerNativeWasm(m, entryName);
        native::NativeWasmLowered wasmLowered =
            optimizedWasmLowered.ok ? std::move(optimizedWasmLowered)
                                    : std::move(unoptimizedWasmLowered);
        if (!wasmLowered.ok || wasmLowered.bytes.empty()) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native-wasm] fallback %s: %s\n",
                             topId.c_str(), wasmLowered.error.c_str());
            return {};
        }
        const int handle = wasm::instantiate(
            wasmLowered.bytes.data(),
            static_cast<int>(wasmLowered.bytes.size()),
            wasm::hasHostOptimizer(), wasm::InstantiateEntryKind::Hot);
        if (handle < 0) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native-wasm] instantiate failed %s\n",
                             topId.c_str());
            return {};
        }
        auto hot = std::make_shared<wasm::HotCode>(handle,
                                                   wasmLowered.slotIds);
        hot->writableSlots = std::move(wasmLowered.writableSlots);
        hot->listIds = std::move(wasmLowered.listIds);
        hot->usesStringHost = wasmLowered.usesStringHost;
        hot->usesDirectListAccess = wasmLowered.usesDirectListAccess;
        auto wasmCompiled = std::make_unique<CompiledScript>();
        wasmCompiled->wasm = std::move(hot);
        wasmCompiled->mayYield = false;
        wasmCompiled->cooperativeOnly = true;
        wasmCompiled->mainThread = true;  // JS VM is not safe on workers.
        wasmCompiled->shortSync = false;
        wasmCompiled->lazy = false;
        wasmCompiled->mlirFrontend = true;
        if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
            dbg && dbg[0] == '1')
            std::fprintf(stderr, "[native-wasm] compiled %s bytes=%zu opt=%d\n",
                         topId.c_str(), wasmLowered.bytes.size(),
                         optimizedWasmLowered.ok ? 1 : 0);
        return wasmCompiled;
#endif

        // 生成コード用の実行メモリ。スクリプトキャッシュはエンジン寿命
        // まで生きるので、このバックエンドが append-only で保持する。
        native::NativeLowered lowered = native::lowerNative(m, entryName, *mem);
        if (const char* dbg = std::getenv("XYO_NATIVE_TIMING");
            dbg && dbg[0] == '1') {
            const auto done = std::chrono::steady_clock::now();
            std::fprintf(stderr,
                "[native-timing] %s build=%.1f passes=%.1f lower=%.1f total=%.1f ms\n",
                topId.c_str(), elapsedMs(compileStart, afterBuild),
                elapsedMs(afterBuild, afterPasses),
                elapsedMs(afterPasses, done),
                elapsedMs(compileStart, done));
        }
        if (!lowered.ok || !lowered.entry) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native] fallback %s: %s\n",
                             topId.c_str(), lowered.error.c_str());
            return {};
        }
        mem->finalize();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            mems_.push_back(std::move(mem));
        }

        auto cs = std::make_unique<CompiledScript>();
        cs->entry = reinterpret_cast<ScriptFn>(lowered.entry);
        if (lowered.coro && lowered.coroResume && lowered.coroDone &&
            lowered.coroDestroy) {
            // Native stackless coroutine: same scheduler contract as the
            // LLVM switched-resume path (coroHandle/coroFrame/coroFrameSize,
            // coroResume/coroDone/coroDestroy, source revision + binding
            // stamp validation and conservative GC scan of the heap frame).
            cs->coroResume = reinterpret_cast<CompiledScript::CoroResume>(
                lowered.coroResume);
            cs->coroDone = reinterpret_cast<CompiledScript::CoroDone>(
                lowered.coroDone);
            cs->coroDestroy = reinterpret_cast<CompiledScript::CoroResume>(
                lowered.coroDestroy);
            cs->coroSourceBlocks = blocks;
            cs->coroSourceRevision = blocks->revision();
            cs->mayYield = true;
        } else {
            cs->mayYield = lowered.mayYield;
        }
        // この lowering が生成する yield は全て協調的（warp budget 検査
        // または xyo_yield — どちらも fiber 不在では安全に no-op）。
        // 意味論 yield（非 warp ループの毎反復 yield・wait 等）を含む
        // スクリプトは fiber 上で実際に切り替える必要がある — Mega の
        // fiberless 同期バッチへは参加させない。
        cs->cooperativeOnly = !lowered.voluntaryYield;
        cs->mainThread = false;
        cs->shortSync = false;
        cs->lazy = false;
        cs->mlirFrontend = true;
        if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
            dbg && dbg[0] == '1')
            std::fprintf(stderr, "[native] compiled %s (mayYield=%d coro=%d) analysis=%s\n",
                         topId.c_str(), int(cs->mayYield),
                         int(cs->coroResume != nullptr), localOnly ? "local" : "global");
        return cs;
    }

    std::shared_ptr<wasm::HotCode> compileProcedure(
        Thread& thread, Runtime& runtime, Blocks& blocks,
        const std::string& proccode, uint64_t serial) override {
        mlir::ensureRuntimeEvalHooks();
#if !defined(__EMSCRIPTEN__)
        (void)thread; (void)runtime; (void)blocks; (void)proccode; (void)serial;
        return {};
#else
        if (!thread.target || runtime.blockCountEnabled) return {};
        mlir::Module m;
        // Same transactional guarantee for generated warp procedures.
        m.atomicLoopBackend = true;
        mlir::computeIntEligibilityForBackend(runtime, thread.target, &blocks, m);
        mlir::BuildOptions buildOpts;
        buildOpts.coroMode = true;
        buildOpts.target = thread.target;
        const mlir::StringPinner pin = [&](const xyo::Value& lit) -> uint64_t {
            if (lit.isString()) {
                SStr* s = lit.asStrPtr();
                if (s) {
                    pinned.strings.push_back(s);
                    return lit.bits;
                }
            }
            return lit.bits;
        };
        const std::string entryName =
            "xyo_native_proc_" + std::to_string(serial);
        const mlir::BuildOutcome built = mlir::buildProcedureFromBlocks(
            m, blocks, proccode, entryName, pin, &buildOpts);
        if (!built.ok || !built.procedureWarp) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native-wasm-proc] build-fail %s: %s\n",
                             proccode.c_str(), built.reason.c_str());
            return {};
        }
        mlir::computeNumericTypesForBackend(runtime, thread.target, &blocks, m);
        std::vector<mlir::Diagnostic> errors;
        if (!mlir::verify(m, &errors)) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native-wasm-proc] verify-fail %s: %s\n",
                             proccode.c_str(),
                             errors.empty() ? "?" : errors.front().message.c_str());
            return {};
        }
        native::NativeWasmLowered unoptimized =
            native::lowerNativeWasm(m, entryName);
        mlir::PassStats stats;
        mlir::runStandardPipeline(m, &stats);
        if (!mlir::verify(m, &errors)) return {};
        for (void* s : m.pinnedStrings)
            pinned.strings.push_back(static_cast<SStr*>(s));
        native::NativeWasmLowered optimized =
            native::lowerNativeWasm(m, entryName);
        if (!optimized.ok) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native-wasm-proc] optimized-fallback %s: %s\n",
                             proccode.c_str(), optimized.error.c_str());
        }
        native::NativeWasmLowered lowered =
            optimized.ok ? std::move(optimized) : std::move(unoptimized);
        if (!lowered.ok || lowered.bytes.empty()) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr, "[native-wasm-proc] fallback %s: %s\n",
                             proccode.c_str(), lowered.error.c_str());
            return {};
        }
        const int handle = wasm::instantiate(
            lowered.bytes.data(), static_cast<int>(lowered.bytes.size()),
            wasm::hasHostOptimizer(), wasm::InstantiateEntryKind::Hot);
        if (handle < 0) {
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1')
                std::fprintf(stderr,
                             "[native-wasm-proc] instantiate failed %s\n",
                             proccode.c_str());
            return {};
        }
        auto hot = std::make_shared<wasm::HotCode>(handle, lowered.slotIds);
        hot->writableSlots = std::move(lowered.writableSlots);
        hot->listIds = std::move(lowered.listIds);
        hot->usesStringHost = lowered.usesStringHost;
        hot->usesDirectListAccess = lowered.usesDirectListAccess;
        hot->procedureArgCount = lowered.procedureArgCount;
        hot->procedureReporter = lowered.procedureReporter;
        if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
            dbg && dbg[0] == '1')
            std::fprintf(stderr,
                         "[native-wasm-proc] compiled %s bytes=%zu args=%u opt=%d\n",
                         proccode.c_str(), lowered.bytes.size(),
                         lowered.procedureArgCount, optimized.ok ? 1 : 0);
        return hot;
#endif
    }

    // Shared resumable numeric CFG used by the experimental scheduler path.
    // The wasm backend already implements this exact typed CFG contract;
    // native WASM uses the same implementation rather than translating x86
    // coroutine machine code.
    std::shared_ptr<NumericJitCode> compileNumeric(
        std::shared_ptr<const ir::ScratchNumericKernel> kernel,
        uint64_t) override {
#if !defined(__EMSCRIPTEN__)
        (void)kernel;
        return {};
#else
        if (!kernel || !kernel->executable.resumable ||
            !kernel->executable.externalValueSlots ||
            kernel->executable.yieldBoundaries.empty() ||
            kernel->executable.yieldBoundaries.size() > 16 ||
            !ir::verifyExecutable(kernel->executable)) return {};

        wasm::Module module;
        module.importMemory("env", "memory", 1);
        const uint32_t nowType = module.type(
            {}, {wasm::ValType::F64});
        const uint32_t nowImport = module.importFunc("env", "now", nowType);
        const uint32_t type = module.type(
            {wasm::ValType::I32, wasm::ValType::I32},
            {wasm::ValType::I64});
        const uint32_t internal = module.addFunc(type);
        const uint32_t publicType = module.type(
            {wasm::ValType::I32, wasm::ValType::I32},
            {wasm::ValType::I32});
        const uint32_t function = module.addFunc(publicType);
        module.exportFunc("f", function);
        module.exportFunc("fn", internal);
        auto& body = module.code(internal);
        ir::WasmCfgBackend compiler(body, 2);
        compiler.setDays2000Import(nowImport);
        if (!ir::lowerExecutable(kernel->executable, compiler)) return {};
        body.end();
        // Keep the JS boundary numeric. A direct i64 export crosses the JS
        // API as a freshly materialized BigInt on every scheduler checkpoint;
        // statuses are only 0/1/2, so the public wrapper truncates to i32.
        auto& wrapper = module.code(function);
        wrapper.localGet(0);
        wrapper.localGet(1);
        wrapper.call(internal);
        wrapper.i32WrapI64();
        wrapper.end();
        std::vector<uint8_t> bytes = module.finish();

        const auto selection = wasm::selectHotWasmBackend(
            std::getenv("XYO_WASM_HOT_EMITTER"),
            wasm::hasBinaryenCAPI(), wasm::hasHostOptimizer());
        if (!selection.valid()) return {};
        auto emitted = wasm::optimizeWasmWithBackend(
            std::move(bytes), selection.emitter, 1);
        if (!emitted.error.empty() || emitted.bytes.empty() ||
            emitted.bytes.size() > 4 * 1024 * 1024) return {};
        const int handle = wasm::instantiate(
            emitted.bytes.data(), static_cast<int>(emitted.bytes.size()),
            selection.hostOptimize, wasm::InstantiateEntryKind::Numeric);
        if (handle < 0) return {};
        auto lifetime = std::shared_ptr<int>(new int(handle), [](int* p) {
            wasm::release(*p);
            delete p;
        });
        auto result = std::make_shared<NumericJitCode>();
        result->kernel = std::move(kernel);
        if (const int tableIndex = wasm::numericTableIndex(handle); tableIndex >= 0)
            result->directGeneratedRun = reinterpret_cast<NumericJitCode::DirectGeneratedRun>(
                static_cast<uintptr_t>(tableIndex));
        result->run = [lifetime](uint64_t* slots, uint64_t* frame) {
            return wasm::invokeNumeric(*lifetime,
                static_cast<int>(reinterpret_cast<uintptr_t>(slots)),
                static_cast<int>(reinterpret_cast<uintptr_t>(frame)));
        };
        if (std::getenv("XYO_JIT_VERBOSE"))
            std::fprintf(stderr,
                "[native-wasm] compiled shared CFG bytes=%zu emitter=%s\n",
                emitted.bytes.size(),
                selection.usesBinaryen() ? "binaryen" : "builtin");
        return result;
#endif
    }

    bool addObjectFile(const void* object, size_t size) override {
        // XYONAT01 オブジェクトをパースして ExecMem へロードし、
        // relocation を適用する。loadAot は 1 度だけ呼ぶ。
        auto obj = std::make_unique<native::NativeAotObject>();
        if (!obj->load(object, size)) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        aotObjects_.push_back(std::move(obj));
        return true;
    }
    void* lookupSymbol(const std::string& name) override {
        std::lock_guard<std::mutex> lock(mutex_);
        // AOT オブジェクトは高々 1 つ。シンボルはその中で一意。
        for (const auto& o : aotObjects_)
            if (void* p = o->lookup(name)) return p;
        return nullptr;
    }

private:
    JitPinned pinned;
    // 生成コードの実行メモリ（エンジン寿命まで保持、解放しない）。
    std::vector<std::unique_ptr<native::ExecMem>> mems_;
    // ロード済み AOT オブジェクト（XYONAT01）。lookupSymbol の解決先。
    std::vector<std::unique_ptr<native::NativeAotObject>> aotObjects_;
    std::mutex mutex_;
};

} // namespace

std::unique_ptr<JitBackend> createNativeBackend() {
    return std::make_unique<NativeBackend>();
}

#ifdef XYO_JIT_BACKEND_NATIVE
// LLVM 非依存ビルド構成（CMake の XYO_JIT_BACKEND=native）では
// LLVM バックエンドが存在しないため、createJitBackend は常に
// native を返す（XYO_JIT_BACKEND 環境変数は不要）。
std::unique_ptr<JitBackend> createJitBackend(int, int* effectiveKind) {
    if (effectiveKind) *effectiveKind = 1;
    return createNativeBackend();
}
#endif

} // namespace xyo
