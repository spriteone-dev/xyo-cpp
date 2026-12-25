// xyo-cpp: LLVM 非依存 x86-64 lowering（src/jit/native/lower_native）の
// ユニットテスト。小さいモジュールを手で組み、生成コードを実行して
// 結果とレジスタ保存を検証する。
#include "scoped_env.hpp"
#include <cstdint>
#include "../platform/win_setenv_compat.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

#include "jit/native/lower_native.hpp"
#include "jit/native/exec_mem.hpp"
#include "jit/jit.hpp"
#include "mlir/ir.hpp"
#include "core/value.hpp"
#include "model/target.hpp"
#include "engine/thread.hpp"
#include "engine/runtime.hpp"
#include "load/sb3.hpp"
#include "core/cast.hpp"
#include "core/sstr.hpp"
#include "core/slist.hpp"

namespace {

int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

using namespace xyo;
using xyo::native::ExecMem;
using xyo::native::NativeLowered;
using xyo::native::lowerNative;

// callee-saved レジスタが生成コードによって保存されているか検査する
// ラッパ。rbx/rbp/r12-r15 に判別可能な値を入れて entry を呼び、戻り値
// として破壊の有無を返す。
typedef void (*ArgFn)(JitCtx*, int64_t) XYO_JIT_HELPER_ABI;
extern "C" XYO_JIT_HELPER_ABI uint64_t invokeAndCheckRegs(ScriptFn entry, JitCtx* ctx);
// Mach-O prefixes C symbols with '_' and does not support ELF .type.
#ifdef __APPLE__
#define CHECK_REGS_LABEL ".globl _invokeAndCheckRegs\n_invokeAndCheckRegs:\n"
#else
#define CHECK_REGS_LABEL ".globl invokeAndCheckRegs\ninvokeAndCheckRegs:\n"
#endif
#if defined(__x86_64__) || defined(_M_X64)
asm(".text\n" CHECK_REGS_LABEL R"(
    push %rbp
    mov %rsp, %rbp
    push %rbx
    push %r12
    push %r13
    push %r14
    push %r15
    mov $0x1122334455667701, %rbx
    mov $0x1122334455667702, %r12
    mov $0x1122334455667703, %r13
    mov $0x1122334455667704, %r14
    mov $0x1122334455667705, %r15
)"
#if defined(_WIN32) && !defined(XYO_JIT_SYSV_ABI)
R"(
    // Win64: entry(rcx=ctx), 32 bytes of shadow space plus alignment.
    mov %rcx, %rax
    mov %rdx, %rcx
    sub $40, %rsp
    call *%rax
    add $40, %rsp
)"
#else
R"(
    // rdi=entry rsi=ctx — SysV では entry(rdi=ctx) なので入れ替え
    mov %rsi, %rax
    mov %rdi, %rcx
    mov %rax, %rdi
    sub $8, %rsp
    call *%rcx
    add $8, %rsp
)"
#endif
R"(
    xor %rax, %rax
    mov $0x1122334455667701, %rcx
    cmp %rcx, %rbx
    je 1f
    mov $1, %rax
1:  mov $0x1122334455667702, %rcx
    cmp %rcx, %r12
    je 2f
    or $2, %rax
2:  mov $0x1122334455667703, %rcx
    cmp %rcx, %r13
    je 3f
    or $4, %rax
3:  mov $0x1122334455667704, %rcx
    cmp %rcx, %r14
    je 4f
    or $8, %rax
4:  mov $0x1122334455667705, %rcx
    cmp %rcx, %r15
    je 5f
    or $16, %rax
5:  pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbx
    pop %rbp
    ret
)");
#elif defined(__arm__) && !defined(__EMSCRIPTEN__)
asm(R"(
.text
.syntax unified
.arch armv7-a
.fpu vfpv3-d16
.arm
.globl invokeAndCheckRegs
invokeAndCheckRegs:
    push {r4-r11, lr}
    sub sp, sp, #4
    str r0, [sp]
    mov r0, r1
    movw r4, #0x4444
    movt r4, #0x4444
    movw r5, #0x5555
    movt r5, #0x5555
    movw r6, #0x6666
    movt r6, #0x6666
    movw r7, #0x7777
    movt r7, #0x7777
    movw r8, #0x8888
    movt r8, #0x8888
    movw r9, #0x9999
    movt r9, #0x9999
    movw r10, #0xaaaa
    movt r10, #0xaaaa
    movw r11, #0xbbbb
    movt r11, #0xbbbb
    ldr r12, [sp]
    blx r12
    mov r2, #0
    movw r3, #0x4444
    movt r3, #0x4444
    cmp r4, r3
    orrne r2, r2, #1
    movw r3, #0x5555
    movt r3, #0x5555
    cmp r5, r3
    orrne r2, r2, #2
    movw r3, #0x6666
    movt r3, #0x6666
    cmp r6, r3
    orrne r2, r2, #4
    movw r3, #0x7777
    movt r3, #0x7777
    cmp r7, r3
    orrne r2, r2, #8
    movw r3, #0x8888
    movt r3, #0x8888
    cmp r8, r3
    orrne r2, r2, #16
    movw r3, #0x9999
    movt r3, #0x9999
    cmp r9, r3
    orrne r2, r2, #32
    movw r3, #0xaaaa
    movt r3, #0xaaaa
    cmp r10, r3
    orrne r2, r2, #64
    movw r3, #0xbbbb
    movt r3, #0xbbbb
    cmp r11, r3
    orrne r2, r2, #128
    mov r0, r2
    mov r1, #0
    add sp, sp, #4
    pop {r4-r11, lr}
    bx lr
)");
#elif defined(__aarch64__) || defined(_M_ARM64)
asm(".text\n.p2align 2\n" CHECK_REGS_LABEL R"(
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    stp x19, x20, [sp, #-16]!
    stp x21, x22, [sp, #-16]!
    stp x23, x24, [sp, #-16]!
    stp x25, x26, [sp, #-16]!
    stp x27, x28, [sp, #-16]!
    mov x9, x0
    movz x19, #0x1919
    movz x20, #0x1920
    movz x21, #0x1921
    movz x22, #0x1922
    movz x23, #0x1923
    movz x24, #0x1924
    movz x25, #0x1925
    movz x26, #0x1926
    movz x27, #0x1927
    movz x28, #0x1928
    mov x0, x1
    blr x9
    mov x0, xzr
    movz x10, #0x1919
    cmp x19, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1920
    cmp x20, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1921
    cmp x21, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1922
    cmp x22, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1923
    cmp x23, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1924
    cmp x24, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1925
    cmp x25, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1926
    cmp x26, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1927
    cmp x27, x10
    cset w11, ne
    orr x0, x0, x11
    movz x10, #0x1928
    cmp x28, x10
    cset w11, ne
    orr x0, x0, x11
    ldp x27, x28, [sp], #16
    ldp x25, x26, [sp], #16
    ldp x23, x24, [sp], #16
    ldp x21, x22, [sp], #16
    ldp x19, x20, [sp], #16
    ldp x29, x30, [sp], #16
    ret
)");
#else
extern "C" XYO_JIT_HELPER_ABI uint64_t invokeAndCheckRegs(ScriptFn, JitCtx*) {
    return 0;
}
#endif
#undef CHECK_REGS_LABEL

struct Fixture {
    Runtime runtime;
    Target* target = nullptr;
    std::unique_ptr<Thread> threadOwner;
    Thread* thread = nullptr;
    JitCtx ctx;
    Fixture() {
        const auto loaded = loadSb3(runtime,
            "{\"targets\":[{\"isStage\":true,\"name\":\"Stage\","
            "\"variables\":{\"vx\":[\"x\",0],\"vy\":[\"y\",0]},\"lists\":{\"vl\":[\"L\",[0,0]]},"
            "\"broadcasts\":{},\"blocks\":{},\"comments\":{},"
            "\"currentCostume\":0,\"costumes\":[],\"sounds\":[],"
            "\"volume\":100,\"layerOrder\":0,\"tempo\":60,"
            "\"videoTransparency\":50,\"videoState\":\"on\","
            "\"textToSpeechLanguage\":null}],\"monitors\":[],"
            "\"extensions\":[],\"meta\":{}}", nullptr);
        if (loaded.ok)
            target = runtime.getTargetForStage();
        threadOwner = std::make_unique<Thread>("probe");
        thread = threadOwner.get();
        thread->target = target;
        thread->isCompiled = true;
        std::memset(&ctx, 0, sizeof(ctx));
        ctx.thread = thread;
        ctx.target = target;
        ctx.runtime = &runtime;
        thread->jitVarSlots.resize(4, nullptr);
        ctx.varSlotData = thread->jitVarSlots.data();
    }
};

// 実行が stackless coroutine なら、scheduler と同じく完了まで resume して
// ハンドルを破棄する（テストは scheduler を通さず entry を直接呼ぶため）。
void driveCoro(const NativeLowered& l, JitCtx& ctx) {
    if (!l.coro) return;
    CHECK(l.coroResume != nullptr && l.coroDone != nullptr &&
          l.coroDestroy != nullptr);
    using ResumeFn = CompiledScript::CoroResume;
    using DoneFn = CompiledScript::CoroDone;
    using DestroyFn = CompiledScript::CoroResume;
    auto resume = reinterpret_cast<ResumeFn>(l.coroResume);
    auto done = reinterpret_cast<DoneFn>(l.coroDone);
    auto destroy = reinterpret_cast<DestroyFn>(l.coroDestroy);
    void* h = ctx.coroHandle;
    CHECK(h != nullptr);
    if (!h) return;
    int guard = 0;
    while (!done(h) && guard++ < 64) resume(h);
    CHECK(done(h));
    destroy(h);
    CHECK(ctx.coroHandle == nullptr);
    CHECK(ctx.coroFrame == nullptr);
}

} // namespace

int test_lower_native_main() {
#if !defined(__x86_64__) && !defined(_M_X64) && !defined(__aarch64__) && !defined(_M_ARM64) && !defined(__arm__)
    std::printf("test_lower_native: skipped (x86-64/aarch64 only)\n");
    return 0;
#endif
    // モジュール: setvar(x, 1.5); setvar(x, add(getvar x, 2.5)) ; return
    mlir::Module m;
    auto* fn = m.createFunction("test_fn", {mlir::Type::ctx()});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    b.setVar("vx", "x", b.cstNum(1.5));
    mlir::Value cur = b.getVar("vx", "x");
    mlir::Value sum = b.add(cur, b.cstNum(2.5));
    b.setVar("vx", "x", sum);
    b.createTerminator("func.return", {});

    CHECK(mlir::verify(m));

    ExecMem mem;
    NativeLowered lowered = lowerNative(m, "test_fn", mem);
    if (!lowered.ok) {
        std::printf("FAIL lowerNative: %s\n", lowered.error.c_str());
        ++g_checks; ++g_fail;
        return g_fail;
    }
    mem.finalize();
    CHECK(lowered.entry != nullptr);
    {
        FILE* fp = std::fopen("/tmp/native_test_fn.bin", "wb");
        if (fp) { std::fwrite(lowered.entry, 1, 0x200, fp); std::fclose(fp); }
    }
    CHECK(!lowered.mayYield);

    Fixture fx;
    using Fn = ScriptFn;
    uint64_t regDamage = invokeAndCheckRegs(
        reinterpret_cast<Fn>(lowered.entry), &fx.ctx);
    CHECK(regDamage == 0);
    if (regDamage)
        std::printf("  reg damage mask: %llx\n",
                    (unsigned long long)regDamage);

    // 変数 x = 1.5 + 2.5 = 4.0 のはず。
    Variable* var = fx.thread->jitVarSlots[0];
    CHECK(var != nullptr);
    if (var) {
        CHECK(var->value.isNumber());
        if (var->value.isNumber())
            CHECK(cast::toNumber(var->value) == 4.0);
    }

    // Two comparisons must reuse the same letter, including helper results.
    {
        mlir::Module letters;
        mlir::Builder ir(letters);
        ir.setBlock(letters.createFunction("letter_test", {mlir::Type::ctx()})->body);
        auto str = [&](const char16_t* s) {
            return ir.cst(Value::string(SStr::create(s, 1)).bits);
        };
        auto source = ir.cst(Value::string(SStr::create(u"+-", 2)).bits);
        auto letter = ir.binary("xyo.letterof", ir.getVar("vx", "x"), source,
                                mlir::Type::value());
        auto plus = ir.eq(str(u"+"), letter);
        auto minus = ir.eq(letter, str(u"-"));
        ir.setVar("vx", "x", ir.unary("xyo.boolval", plus, mlir::Type::value()));
        ir.setVar("vy", "y", ir.unary("xyo.boolval", minus, mlir::Type::value()));
        ir.createTerminator("func.return", {});
        ExecMem code;
        auto cmp = lowerNative(letters, "letter_test", code);
        CHECK(cmp.ok);
        if (cmp.ok && var) {
            code.finalize();
            for (Value idx : {Value::num(1), Value::string(SStr::create(u"1", 1)),
                              Value::num(2), Value::num(3)}) {
                var->value = idx;
                reinterpret_cast<Fn>(cmp.entry)(&fx.ctx);
                CHECK(cast::toNumber(var->value) == (cast::toNumber(idx) == 1));
                auto* y = fx.thread->jitVarSlots[1];
                CHECK(y && cast::toNumber(y->value) == (cast::toNumber(idx) == 2));
            }
        }
    }

    // Early constant evaluation: an SSA read survives a later store. The
    // temporary y needs no initial value because each trip defines it first.
    mlir::ensureRuntimeEvalHooks();
    enum class Case { Closed, Dynamic, NonWarp, Clock, OverBudget };
    for (auto which : {Case::Closed, Case::Dynamic, Case::NonWarp,
                       Case::Clock, Case::OverBudget}) {
        mlir::Module mod;
        auto* top = mod.createFunction("early", {mlir::Type::ctx()})->body;
        mlir::Builder ir(mod);
        ir.setBlock(top);
        if (which != Case::Dynamic) ir.setVar("vx", "x", ir.cstNum(16));
        auto count = ir.cstNum(which == Case::OverBudget ? 1000000 : 2);
        auto* loop = ir.create("xyo.repeat", {count}, {},
            {{"warp", mlir::Attr::integer(which != Case::NonWarp)}});
        ir.setBlock(loop->addRegion()->addBlock());
        auto old = ir.getVar("vx", "x");
        ir.setVar("vx", "x", ir.cstNum(0));
        auto root = ir.unary("xyo.mathop", old, mlir::Type::value(),
                             {{"op", mlir::Attr::integer(3)}});
        ir.setVar("vy", "y", root);
        ir.setVar("vx", "x", ir.getVar("vy", "y"));
        if (which == Case::Clock) ir.create("xyo.timer", {}, {mlir::Type::value()});
        ir.createTerminator("xyo.loop_yield", {});
        ir.createTerminator("xyo.yield", {});
        ir.setBlock(top);
        ir.createTerminator("func.return", {});
        auto before = mod.print();
        auto n = mlir::dialect::foldNumericWarpLoops(mod);
        if (which != Case::Closed) {
            CHECK(n == 0);
            CHECK(mod.print() == before);
            continue;
        }
        CHECK(n == 1);
        CHECK(mlir::verify(mod));
        CHECK(mod.print().find("xyo.repeat") == std::string::npos);
        int stores = 0;
        for (auto* op : top->ops) {
            if (op->name != "xyo.setvar") continue;
            if (++stores == 1) continue;
            CHECK(op->attrStr("name") == (op->attrStr("id") == "vx" ? "x" : "y"));
            CHECK(uint64_t(op->operands[0].op->attrInt("bits")) == Value::num(2).bits);
        }
        CHECK(stores == 3);
    }

    // ---- repeat ループ: x=0; repeat(5){ change x by 3 } → 15 ----
    // 明示的に stackless coroutine 経路を強制し、entry への初回呼出し後は
    // scheduler と同じく resume で完了まで駆動する。
    {
        ScopedTestEnv coroEnv("XYO_NATIVE_CORO", "1");
        mlir::Module m2;
        auto* fn2 = m2.createFunction("loop_fn", {mlir::Type::ctx()});
        mlir::Builder b2(m2);
        b2.setBlock(fn2->body);
        b2.setVar("vx", "x", b2.cstNum(0));
        mlir::Value count = b2.cstNum(5);
        mlir::Op* loop = b2.create("xyo.repeat", {count}, {});
        mlir::Region* region = loop->addRegion();
        mlir::Block* body = region->addBlock();
        {
            mlir::Builder nb(m2);
            nb.setBlock(body);
            nb.setVar("vx", "x", nb.add(nb.getVar("vx", "x"), nb.cstNum(3)));
            nb.createTerminator("xyo.loop_yield", {});
            nb.createTerminator("xyo.yield", {});
        }
        b2.createTerminator("func.return", {});
        CHECK(mlir::verify(m2));
        mlir::PassStats stats;
        mlir::runStandardPipeline(m2, &stats);
        CHECK(mlir::verify(m2));

        ExecMem mem2;
        NativeLowered l2 = lowerNative(m2, "loop_fn", mem2);
        if (!l2.ok) {
            std::printf("FAIL lowerNative repeat: %s\n", l2.error.c_str());
            ++g_checks; ++g_fail;
        } else {
            mem2.finalize();
            CHECK(l2.coro);
            Fixture fx2;
            uint64_t dmg = invokeAndCheckRegs(
                reinterpret_cast<Fn>(l2.entry), &fx2.ctx);
            CHECK(dmg == 0);
            driveCoro(l2, fx2.ctx);
            Variable* var2 = fx2.thread->jitVarSlots[0];
            CHECK(var2 != nullptr);
            if (var2 && var2->value.isNumber()) {
                if (cast::toNumber(var2->value) != 15.0) {
                    ++g_checks; ++g_fail;
                    std::printf("FAIL repeat result: got %g want 15\n",
                                cast::toNumber(var2->value));
                } else {
                    ++g_checks;
                }
            }
        }
    }

    // ---- Phase 2: yielding procedure call (entry -> spin_fn) with a
    // non-yielding helper procedure mixed in. spin_fn suspends in its loop;
    // the entry lazily manages spin_fn's child frame through the call-site
    // protocol (push/resume/release in JitCtx::coroFrames).
    {
        ScopedTestEnv coroEnv("XYO_NATIVE_CORO", "1");
        mlir::Module m3;
        // pure_fn(ctx): change x by 1; return
        auto* pure = m3.createFunction("pure_fn", {mlir::Type::ctx()});
        mlir::Builder bp(m3);
        bp.setBlock(pure->body);
        bp.setVar("vx", "x", bp.add(bp.getVar("vx", "x"), bp.cstNum(1)));
        bp.createTerminator("func.return", {});
        // spin_fn(ctx): repeat 5 { change x by 3; loop_yield; yield }; return
        auto* spin = m3.createFunction("spin_fn", {mlir::Type::ctx()});
        mlir::Builder bs(m3);
        bs.setBlock(spin->body);
        mlir::Op* loop = bs.create("xyo.repeat", {bs.cstNum(5)}, {});
        mlir::Region* region = loop->addRegion();
        mlir::Block* body = region->addBlock();
        {
            mlir::Builder nb(m3);
            nb.setBlock(body);
            nb.setVar("vx", "x", nb.add(nb.getVar("vx", "x"), nb.cstNum(3)));
            nb.createTerminator("xyo.loop_yield", {});
            nb.createTerminator("xyo.yield", {});
        }
        bs.createTerminator("func.return", {});
        // entry_fn(ctx): x=0; call pure_fn; call spin_fn; call spin_fn; return
        auto* entry = m3.createFunction("entry_fn", {mlir::Type::ctx()});
        mlir::Builder be(m3);
        be.setBlock(entry->body);
        be.setVar("vx", "x", be.cstNum(0));
        be.create("xyo.call", {}, {},
                  {{"callee", mlir::Attr::str("pure_fn")}});
        be.create("xyo.call", {}, {},
                  {{"callee", mlir::Attr::str("spin_fn")}});
        be.create("xyo.call", {}, {},
                  {{"callee", mlir::Attr::str("spin_fn")}});
        be.createTerminator("func.return", {});
        CHECK(mlir::verify(m3));
        mlir::PassStats stats;
        mlir::runStandardPipeline(m3, &stats);
        CHECK(mlir::verify(m3));

        ExecMem mem3;
        NativeLowered l3 = lowerNative(m3, "entry_fn", mem3);
        if (!l3.ok) {
            std::printf("FAIL lowerNative coro calls: %s\n",
                        l3.error.c_str());
            ++g_checks; ++g_fail;
        } else {
            mem3.finalize();
            CHECK(l3.coro);
            Fixture fx3;
            uint64_t dmg = invokeAndCheckRegs(
                reinterpret_cast<Fn>(l3.entry), &fx3.ctx);
            CHECK(dmg == 0);
            // spin_fn's first suspension lazily allocates its child handle
            // and registers it in coroFrames.
            CHECK(fx3.ctx.coroHandle != nullptr);
            driveCoro(l3, fx3.ctx);
            // Both child frames must have been released at their call sites.
            CHECK(fx3.ctx.coroFrames == nullptr);
            CHECK(fx3.ctx.coroDepth == 0);
            Variable* var3 = fx3.thread->jitVarSlots[0];
            CHECK(var3 != nullptr);
            if (var3 && var3->value.isNumber()) {
                if (cast::toNumber(var3->value) != 31.0) {
                    ++g_checks; ++g_fail;
                    std::printf("FAIL coro calls result: got %g want 31\n",
                                cast::toNumber(var3->value));
                } else {
                    ++g_checks;
                }
            }
        }
    }

    // Exercise both numeric paths with dynamic bits, including cold and warm strings.
    {
        mlir::Module mod;
        auto* f = mod.createFunction("numeric_paths", {mlir::Type::ctx(), mlir::Type::i64()});
        mlir::Builder nb(mod);
        nb.setBlock(f->body);
        auto arg = nb.create("xyo.arg", {}, {mlir::Type::value()},
                             {{"index", mlir::Attr::integer(0)}})->result(0);
        auto i = nb.create("xyo.to_int", {arg}, {mlir::Type::i32()})->result(0);
        nb.setVar("vx", "x", nb.create("xyo.from_int", {i}, {mlir::Type::value()})->result(0));
        nb.setVar("vy", "y", nb.create("xyo.from_num", {nb.toNum(arg)},
                                       {mlir::Type::value()})->result(0));
        nb.createTerminator("func.return", {});
        CHECK(mlir::verify(mod));
        ExecMem code;
        auto l = lowerNative(mod, "numeric_paths", code);
        CHECK(l.ok);
        if (l.ok) {
            code.finalize();
            Fixture fx;
            auto run = reinterpret_cast<ArgFn>(l.entry);
            for (Value v : {Value::num(-4.75), Value::num(-0.0), Value::nan(),
                            Value::boolean(true), Value::emptyStr(),
                            Value::string(sstrFromAscii("42.75")),
                            Value::string(sstrFromAscii("not numeric"))}) {
                for (int pass = 0; pass < 2; ++pass) {
                    run(&fx.ctx, static_cast<int64_t>(v.bits));
                    const double d = cast::toNumber(v);
                    auto* x = fx.thread->jitVarSlots[0];
                    auto* y = fx.thread->jitVarSlots[1];
                    CHECK(x && x->value.bits == Value::num(static_cast<int32_t>(d)).bits);
                    CHECK(y && y->value.bits == Value::num(d).bits);
                }
            }
        }
    }

    // A raw division can produce NaN. Boxing preserves it, but each .f
    // consumer sees +0. In particular multiplication by -2 must give -0.
    {
        mlir::Module mod;
        auto* f = mod.createFunction("heal_f64", {mlir::Type::ctx(), mlir::Type::i64()});
        mlir::Builder nb(mod);
        nb.setBlock(f->body);
        const auto fp = mlir::Type::f64();
        const auto boxed = mlir::Type::value();
        auto arg = nb.create("xyo.arg", {}, {boxed},
                             {{"index", mlir::Attr::integer(0)}})->result(0);
        auto q = nb.binary("xyo.div.f", nb.toNum(arg), nb.cstF64(0), fp);
        nb.setVar("vx", "x", nb.unary("xyo.box.f", q, boxed));
        auto product = nb.binary("xyo.mul.f", q, nb.cstF64(-2), fp);
        auto floor = nb.unary("xyo.mathop.f", product, fp,
                              {{"op", mlir::Attr::integer(1)}});
        nb.setVar("vy", "y", nb.unary("xyo.box.f", floor, boxed));
        nb.createTerminator("func.return", {});
        CHECK(mlir::verify(mod));
        ExecMem code;
        auto l = lowerNative(mod, "heal_f64", code);
        CHECK(l.ok);
        if (l.ok) {
            code.finalize();
            Fixture fx;
            auto run = reinterpret_cast<void (*)(JitCtx*, int64_t)>(l.entry);
            const double inf = std::numeric_limits<double>::infinity();
            for (double d : {-1.0, 1.0, -0.0, 0.0, -inf, inf}) {
                run(&fx.ctx, static_cast<int64_t>(Value::num(d).bits));
                auto* x = fx.thread->jitVarSlots[0];
                auto* y = fx.thread->jitVarSlots[1];
                const Value div = d == 0 ? Value::nan() : Value::num(d < 0 ? -inf : inf);
                CHECK(x && x->value.bits == div.bits);
                CHECK(y && y->value.bits == Value::num(-2 * cast::toNumber(div)).bits);
            }
        }
    }

    // A healed numeric shadow of a nonnumber may be 0. The comparison
    // must still distinguish it from an actual number, on either side.
    // In particular, "" < 0 is true but 0 < "" is false.
    for (bool argFirst : {false, true}) {
        mlir::Module mod;
        auto* f = mod.createFunction("guarded_cmp", {mlir::Type::ctx(), mlir::Type::i64()});
        mlir::Builder nb(mod);
        nb.setBlock(f->body);
        auto arg = nb.create("xyo.arg", {}, {mlir::Type::value()},
                             {{"index", mlir::Attr::integer(0)}})->result(0);
        auto d = nb.toNum(arg);
        auto zero = nb.cstNum(0);
        auto dz = nb.cstF64(0);
        auto eq = nb.create("xyo.cmp.guarded", {arg, zero, d, dz}, {mlir::Type::boolean()},
                            {{"pred", mlir::Attr::integer(4)}})->result(0);
        auto lt = nb.create("xyo.cmp.guarded",
                            {argFirst ? arg : zero, argFirst ? zero : arg,
                             argFirst ? d : dz, argFirst ? dz : d},
                            {mlir::Type::boolean()}, {{"pred", mlir::Attr::integer(0)}})->result(0);
        nb.setVar("vx", "x", nb.unary("xyo.boolval", eq, mlir::Type::value()));
        nb.setVar("vy", "y", nb.unary("xyo.boolval", lt, mlir::Type::value()));
        nb.createTerminator("func.return", {});
        CHECK(mlir::verify(mod));
        ExecMem code;
        auto l = lowerNative(mod, "guarded_cmp", code);
        CHECK(l.ok);
        if (l.ok) {
            code.finalize();
            Fixture fx;
            auto run = reinterpret_cast<void (*)(JitCtx*, int64_t)>(l.entry);
            const double inf = std::numeric_limits<double>::infinity();
            for (Value v : {Value::num(-0.0), Value::num(-inf), Value::num(inf),
                            Value::nan(), Value::boolean(true), Value::emptyStr(),
                            Value::string(sstrFromAscii("00")), Value::string(sstrFromAscii("z"))}) {
                run(&fx.ctx, static_cast<int64_t>(v.bits));
                auto* x = fx.thread->jitVarSlots[0];
                auto* y = fx.thread->jitVarSlots[1];
                CHECK(x && x->value == Value::boolean(cast::compare(v, Value::num(0)) == 0));
                const double cmp = argFirst ? cast::compare(v, Value::num(0))
                                            : cast::compare(Value::num(0), v);
                CHECK(y && y->value == Value::boolean(cmp < 0));
            }
        }
    }

    // 041: list.replace re-reads the unboxed index after evaluating the RHS.
    // Reusing its XMM register for the product writes L[2] instead of L[1].
    {
        mlir::Module mod;
        auto* f = mod.createFunction("list_index_lifetime", {mlir::Type::ctx()});
        mlir::Builder nb(mod);
        nb.setBlock(f->body);
        auto* loop = nb.create("xyo.repeat", {nb.cstNum(1)}, {});
        nb.setBlock(loop->addRegion()->addBlock());
        auto list = nb.create("xyo.list.ptr", {}, {mlir::Type::ptr()},
                              {{"id", mlir::Attr::str("vl")}, {"name", mlir::Attr::str("L")}})->result();
        auto one = nb.cstF64(1);
        auto two = nb.cstF64(2);
        auto idx = nb.create("xyo.sub.f", {two, one}, {mlir::Type::f64()})->result();
        auto boxed = nb.unary("xyo.box.f", idx, mlir::Type::value());
        nb.setVar("vx", "x", boxed); // Keep box.f materialized, as in the f64 loop.
        auto product = nb.create("xyo.mul.f", {two, one}, {mlir::Type::f64()})->result();
        auto sum = nb.create("xyo.add.f", {product, one}, {mlir::Type::f64()})->result();
        nb.create("xyo.list.replace", {list, boxed, nb.unary("xyo.box.f", sum, mlir::Type::value())}, {});
        nb.createTerminator("xyo.loop_yield", {});
        nb.createTerminator("xyo.yield", {});
        nb.setBlock(f->body);
        nb.createTerminator("func.return", {});
        CHECK(mlir::verify(mod));
        ExecMem code;
        auto l = lowerNative(mod, "list_index_lifetime", code);
        CHECK(l.ok);
        if (l.ok) {
            code.finalize();
            Fixture fx;
            reinterpret_cast<ScriptFn>(l.entry)(&fx.ctx);
            driveCoro(l, fx.ctx);
            auto* v = fx.target->lookupVariableById("vl");
            CHECK(v && v->list && v->list->len == 2);
            if (v && v->list && v->list->len == 2) {
                CHECK(v->list->get0(0) == Value::num(3));
                CHECK(v->list->get0(1) == Value::num(0));
            }
        }
    }

    // ---- regression: warp repeat carrying a hoisted xyo.arg ----
    // ループ本体が引数値を無条件代入するケース。phi スロットを prologue
    // の arg 値スロットへ併合すると入口 edge copy が引数を上書きする。
    {
        mlir::Module ma;
        auto* afn = ma.createFunction(
            "arg_warp_repeat", {mlir::Type::ctx(), mlir::Type::i64()});
        mlir::Builder ab(ma);
        ab.setBlock(afn->body);
        mlir::Value x0 = ab.getVar("vx", "x");
        mlir::Value d0 = ab.toNum(x0);
        mlir::Value cnt = ab.cstNum(4);
        mlir::Op* rep = ab.create("xyo.repeat", {cnt, x0, d0},
                                  {mlir::Type::value(), mlir::Type::f64()});
        mlir::Block* body = rep->addRegion()->addBlock();
        mlir::Value xb; xb.type = mlir::Type::value(); xb.block = body;
        xb.argIndex = 0; body->args.push_back(xb);
        mlir::Value xd; xd.type = mlir::Type::f64(); xd.block = body;
        xd.argIndex = 1; body->args.push_back(xd);
        mlir::Builder nb(ma);
        nb.setBlock(body);
        mlir::Op* arg = nb.create("xyo.arg", {}, {mlir::Type::value()},
                                  {{"index", mlir::Attr::integer(0)}});
        mlir::Op* argd = nb.create("xyo.to_num", {arg->result(0)},
                                   {mlir::Type::f64()});
        std::string vars = "vx";
        vars += '\x1f';
        vars += "x";
        mlir::Op* wy = nb.create(
            "xyo.warp_yield", {arg->result(0), argd->result(0)},
            {mlir::Type::value(), mlir::Type::f64()},
            {{"vars", mlir::Attr::str(vars)},
             {"kinds", mlir::Attr::str("b")},
             {"wmask", mlir::Attr::str("1")}});
        nb.createTerminator("xyo.yield", {wy->result(0), wy->result(1)});
        ab.setVar("vx", "x", rep->result(0));
        ab.createTerminator("func.return", {});
        CHECK(mlir::verify(ma));
        ExecMem memA;
        NativeLowered la = lowerNative(ma, "arg_warp_repeat", memA);
        CHECK(la.ok);
        if (la.ok) {
            memA.finalize();
            Fixture fxA;
            double three = 3.0;
            int64_t bits = 0;
            std::memcpy(&bits, &three, sizeof(bits));
            reinterpret_cast<ArgFn>(la.entry)(&fxA.ctx, bits);
            Variable* vx = nullptr;
            if (fxA.thread->jitVarSlots.size() > 0)
                vx = fxA.thread->jitVarSlots[0];
            CHECK(vx != nullptr);
            if (vx) CHECK(vx->value.isNumber() &&
                          cast::toNumber(vx->value) == 3.0);
        }
    }

    // ---- regression: read-only loop variable is never written back ----
    // ループ内で読むだけの x は運搬 phi になるが、yield 境界/脱出で
    // 古い値を実変数へ spill してはいけない（他スクリプトの更新を潰す）。
    {
        mlir::Module mp;
        auto* pfn = mp.createFunction("readonly_loop", {mlir::Type::ctx()});
        mlir::Builder pb(mp);
        pb.setBlock(pfn->body);
        mlir::Op* rep = pb.create("xyo.repeat", {pb.cstNum(4)}, {});
        mlir::Block* body = rep->addRegion()->addBlock();
        mlir::Builder nb(mp);
        nb.setBlock(body);
        mlir::Value gx = nb.getVar("vx", "x");
        nb.setVar("vy", "y", gx);
        nb.createTerminator("xyo.loop_yield", {});
        nb.createTerminator("xyo.yield", {});
        pb.createTerminator("func.return", {});
        CHECK(mlir::verify(mp));
        mlir::PassStats ps;
        mlir::runStandardPipeline(mp, &ps);
        CHECK(mlir::verify(mp));
        const std::string ir = mp.print();
        bool writesX = false;
        for (size_t pos = ir.find("\"xyo.setvar\"");
             pos != std::string::npos;
             pos = ir.find("\"xyo.setvar\"", pos + 1)) {
            const size_t eol = ir.find('\n', pos);
            const std::string line = ir.substr(pos, eol == std::string::npos
                                                       ? std::string::npos
                                                       : eol - pos);
            if (line.find("id = \"vx\"") != std::string::npos)
                writesX = true;
        }
        CHECK(!writesX);
    }

    std::printf("test_lower_native: %d checks, %d failures\n", g_checks,
                g_fail);
    return g_fail;
}
