#if defined(XYO_JIT) && defined(__x86_64__) && !defined(_WIN32)
#include <cstdio>
#include "jit/native/native_fixed_point.hpp"

int test_native_fixed_point_main() {
    using namespace xyo;
    namespace fp = xyo::native::fixed;
    int failures = 0;
    auto check = [&](bool ok, const char* message) {
        if (!ok) {
            ++failures;
            std::printf("FAIL fixed point: %s\n", message);
        }
    };
    JitCtx ctx{};
    Variable scalar, array, counter;
    Variable* slots[] = {&scalar, &array, &counter};
    ctx.varSlotData = slots;
    SList list{};
    Value values[2]{Value::num(21), Value::num(7)};
    list.items = values;
    list.cap = list.len = 2;
    list.numericOnly = true;
    array.list = &list;
    const uint64_t plan[]{1, 1, 1, 0, 1, 2};
    auto start = [&] { fp::enter(&ctx, &ctx, plan); };
    auto needed = [&] { return fp::needed(&ctx, &ctx) != 0; };
    start();
    check(needed(), "first iteration always executes");
    scalar.value = Value::num(-0.0);
    check(needed(), "negative and positive zero differ");
    values[1] = Value::num(19);
    check(needed(), "in-place list mutation");
    counter.value = Value::num(32);
    check(!needed(), "same state and disjoint counter");
    check(fp::needed(&ctx, &list), "unrelated frame");
    native::fixedPointFrame = nullptr; // as at both sides of xyo_yield
    check(needed(), "handoff invalidates the proof");
    start();
    check(needed(), "re-entry starts afresh");
    list.len = 1;
    check(needed(), "changed list length");
    list.numericOnly = false;
    check(needed(), "numeric feedback change");
    start();
    check(needed(), "first random iteration");
    auto& rng = Rng::global();
    const auto state = rng.state(), inc = rng.increment();
    rng.nextDouble();
    check(needed() && needed(), "implicit random index is an effect");
    rng.restore(state, inc);
    slots[2] = &scalar;
    start();
    check(needed() && needed(), "different identifiers with the same binding");
    slots[2] = &counter;
    start();
    check(needed(), "before collection");
    Gc::get().collect();
    check(needed() && needed(), "cannot prove pointer equality across GC");
    std::atomic<int64_t> clock{1}, deadline{2};
    ctx.sampledWarpClockUs = &clock;
    ctx.sampledWarpDeadlineUs = &deadline;
    start();
    check(fp::check(&ctx, &ctx, 0) == 1, "sample poll phase");
    ctx.yieldCheckN += 5;
    check(fp::check(&ctx, &ctx, 33) == (32u << 1), "count prefix excluding outer latch");
    check(ctx.yieldCheckN == 10, "nested procedure poll phase");
    clock = 3;
    check(fp::check(&ctx, &ctx, 66) == 1, "due while stable must run original prefix");
    start();
    check(fp::check(&ctx, &ctx, 0) == 1 && fp::check(&ctx, &ctx, 33) == 1,
          "due before first reuse must not skip poll at 64");
    list.len = 10000;
    start();
    check(needed() && needed(), "snapshot bound checked before reading items");
    for (const std::string effect : {"xyo.random", "xyo.days2000", "xyo.compat",
                                     "xyo.broadcast", "xyo.wait", "xyo.unknown"}) {
        mlir::Module m;
        fp::Scan scan{m};
        check(!scan.inside(*m.create(effect), 0), "effect not eligible");
        check(!scan.inside(*m.create("xyo.loop_yield"), 0), "voluntary yield");
    }
    for (const bool alias : {false, true}) {
        mlir::Module m;
        auto* fn = m.createFunction("test", {}, {{"warp", mlir::Attr::integer(1)}});
        mlir::Builder b(m);
        b.setBlock(fn->body);
        auto makeLoop = [&] {
            auto* op = b.create("xyo.repeat", {b.cstNum(100)}, {},
                                {{"warp", mlir::Attr::integer(1)}});
            b.setBlock(op->addRegion()->addBlock());
            return op;
        };
        auto done = [&] {
            b.createTerminator("xyo.loop_yield", {}, {{"warp", mlir::Attr::integer(1)}});
            b.createTerminator("xyo.yield", {});
        };
        auto* outer = makeLoop();
        auto* inner = makeLoop();
        auto* len = b.create("xyo.strlen", {b.getVar("s", "s")}, {mlir::Type::value()});
        b.setVar("out", "out", len->result());
        done();
        b.setBlock(inner->parent);
        b.setVar(alias ? "s" : "n", alias ? "s" : "n", b.cstNum(8));
        done();
        b.setBlock(fn->body);
        b.createTerminator("func.return", {});
        mlir::Op* init = nullptr;
        check(fp::guard(m, *outer, init) != alias, "suffix must not modify inputs");
        if (init) fn->body->ops.insert(fn->body->ops.begin(), init);
        check(mlir::verify(m), "well-formed IR after wrapping");
    }
    native::fixedPointFrame = nullptr;
    std::printf("fixed point: %d failures\n", failures);
    return failures;
}
#endif
