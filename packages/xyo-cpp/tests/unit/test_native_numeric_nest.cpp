#if defined(XYO_JIT) && defined(__x86_64__) && !defined(_WIN32)
#include <cstdio>
#include "jit/native/native_numeric_nest.hpp"
#include "jit/native/native_float_region.hpp"

int test_native_numeric_nest_main() {
    using namespace xyo;
    namespace nest = native::nest;
    int failures = 0;
    auto check = [&](bool ok, const char* msg) {
        if (!ok) {
            ++failures;
            std::printf("FAIL numeric nest: %s\n", msg);
        }
    };
    // Copy a rectangular array with a one-element cyclic shift in each
    // row. The dimensions and data are independent of the standard suites.
    mlir::Module m;
    const mlir::AttrMap warp{{"warp", mlir::Attr::integer(1)}};
    auto* fn = m.createFunction("shift", {}, warp);
    mlir::Builder b(m);
    b.setBlock(fn->body);
    auto var = [&](std::string id) { return b.getVar(id, id); };
    auto ptr = [&](std::string id) {
        return b
            .create("xyo.list.ptr", {}, {mlir::Type::ptr()},
                    {{"id", mlir::Attr::str(id)}, {"name", mlir::Attr::str(id)}})
            ->result();
    };
    auto repeat = [&](int count) {
        auto* loop = b.create("xyo.repeat", {b.cstNum(count)}, {}, warp);
        b.setBlock(loop->addRegion()->addBlock());
        return loop;
    };
    auto close = [&](mlir::Op* loop) {
        b.createTerminator("xyo.loop_yield", {}, warp);
        b.createTerminator("xyo.yield", {});
        b.setBlock(loop->parent);
    };
    b.setVar("r", "r", b.cstNum(0));
    auto* outer = repeat(7);
    b.setVar("c", "c", b.cstNum(0));
    auto* inner = repeat(11);
    auto row = [&] { return b.mul(var("r"), b.cstNum(11)); };
    auto col = b.create("xyo.mod", {b.add(var("c"), b.cstNum(1)), b.cstNum(11)}, {mlir::Type::value()})
                   ->result();
    auto from = b.add(b.add(row(), col), b.cstNum(1));
    auto v = b.create("xyo.list.item", {ptr("a"), from}, {mlir::Type::value()})->result();
    auto to = b.add(b.add(row(), var("c")), b.cstNum(1));
    b.create("xyo.list.replace", {ptr("b"), to, v}, {});
    b.setVar("c", "c", b.add(var("c"), b.cstNum(1)));
    close(inner);
    b.setVar("r", "r", b.add(var("r"), b.cstNum(1)));
    close(outer);
    b.createTerminator("func.return", {});
    native::ExecMem mem;
    native::iregion::visit<nest::Compiler>(m, *fn->body, mem);
    check(mlir::verify(m), "well formed region");
    mlir::Op* op = nullptr;
    for (auto* candidate : fn->body->ops)
        if (candidate->name == "xyo.int_region.try")
            op = candidate;
    if (!op) {
        std::printf("FAIL numeric nest: missing version\n");
        return failures + 1;
    }
    mem.finalize();
    Variable r, c, a, z;
    Variable* slots[]{&r, &c, &a, &z};
    uint64_t plan[]{
        uint64_t(op->attrInt("kernel")), 2, 2, uint64_t(op->attrInt("raw")), 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 2; ++i) {
        auto k = std::to_string(i);
        plan[4 + i] = op->attrStr("id" + k) == "r" ? 0 : 1;
        plan[6 + 2 * i] = op->attrStr("idL" + k) == "a" ? 2 : 3;
        plan[7 + 2 * i] = op->attrInt("min" + k);
    }
#ifdef XYO_SAIKYO
    if (const char* flag = std::getenv("XYO_SAIKYO"); !flag || *flag != '0')
        check(plan[7] == 77 && plan[9] == 77, "proved accessed intervals");
#endif
    JitCtx ctx{};
    ctx.varSlotData = slots;
    ctx.isWarp = 1;
    std::atomic<int64_t> clock{5}, deadline{5};
    ctx.sampledWarpClockUs = &clock;
    ctx.sampledWarpDeadlineUs = &deadline;
    SList src{}, dst{};
    Value input[77]{}, output[77]{};
    a.list = &src;
    z.list = &dst;
    src.items = input;
    dst.items = output;
    dst.numericOnly = true;
    src.len = dst.len = src.cap = dst.cap = 77;
    auto run = [&] { return nest::attempt(&ctx, plan, 13); };
    auto reject = [&] {
        check(!run() && !dst.monitorDirty && output[0].bits == 0 && r.value.bits == 0 &&
                  c.value.bits == 0,
              "rollback");
    };
    input[1] = Value::num(17);
    input[76] = Value::num(-0.0);
    reject();
    input[76] = Value::num(1.5);
    reject();
    input[76] = Value::num(0);
    src.len = 76;
    reject();
    src.len = 77;
    z.list = &src;
    reject();
    z.list = &dst;
    clock = 6;
    reject();
    clock = 5;
    ctx.isWarp = 0;
    reject();
    ctx.isWarp = 1;
    for (int round = 0; round < 13; ++round) {
        r.value = Value::num(0);
        for (int i = 0; i < 77; ++i)
            input[i] = Value::num((i * 59 + round * 23) % 521);
        if (round == 12)
            input[1] = Value::string(SStr::fromUtf8("23"));
        check(run() == 84 && dst.monitorDirty && r.value.bits == Value::num(7).bits &&
                  c.value.bits == Value::num(11).bits,
              "poll count and live-outs");
        for (int i = 0; i < 77; ++i)
            check(output[i].bits == input[i % 11 == 10 ? i - 10 : i + 1].bits, "exact cells");
    }
    check(!dst.numericOnly && output[0].isString(), "copied string tag");
#if defined(XYO_SAIKYO) && XYO_SAIKYO
    if (const char* flag = std::getenv("XYO_SAIKYO"); !flag || *flag != '0') {
        // Descending post-decrement with a large stride, nonzero offset,
        // a fractional initial sum and a read on the last accessible cell.
        auto* reduce = m.createFunction("reduce", {}, warp);
        b.setBlock(reduce->body);
        auto* loop = repeat(73);
        auto address = b.add(b.mul(var("r"), b.cstNum(97)), b.cstNum(11));
        auto wrap = b.create("xyo.mod", {address, b.cstNum(73)}, {mlir::Type::value()})->result();
        auto elem = b.create("xyo.list.item", {ptr("a"), b.add(wrap, b.cstNum(5))},
                             {mlir::Type::value()})->result();
        b.setVar("c", "c", b.add(var("c"), elem));
        b.setVar("r", "r", b.add(var("r"), b.cstNum(-2)));
        close(loop);
        b.createTerminator("func.return", {});
        native::ExecMem streamMem;
        native::iregion::visit<nest::Compiler>(m, *reduce->body, streamMem);
        auto* trial = reduce->body->ops[1];
        if (trial->name != "xyo.int_region.try" || !trial->attrInt("streamSum") ||
            trial->attrInt("min0") != 77) {
            check(false, "cyclic read version");
            return failures;
        }
        streamMem.finalize();
        uint64_t p[]{uint64_t(trial->attrInt("kernel")), 2, 1, uint64_t(trial->attrInt("raw")),
                     0, 0, 2, 77};
        p[4] = trial->attrStr("id0") == "r" ? 0 : 1;
        p[5] = 1 - p[4];
        src.monitorDirty = false;
        for (int phase = 0; phase < 64; ++phase) {
            int start = 144 + phase;
            double expected = -1.75;
            r.value = Value::num(start);
            c.value = Value::num(expected);
            for (int k = 0; k < 77; ++k)
                input[k] = Value::num(k == 0 ? 0.0 : (k - 31.0) / (k + phase));
            input[0] = Value::boolean(true); // not accessed
            for (int k = 0; k < 73; ++k)
                expected += input[((start - k*2)*97 + 11) % 73 + 4].asNumberUnchecked();
            check(nest::attempt(&ctx, p, phase) == 73 && !src.monitorDirty &&
                      c.value.bits == Value::num(expected).bits &&
                      r.value.bits == Value::num(start - 146).bits, "ordered sum, live-outs and polls");
            r.value = Value::num(start);
            c.value = Value::num(17.5);
            auto rollback = [&] {
                check(!nest::attempt(&ctx, p, phase) && c.value.bits == Value::num(17.5).bits &&
                          r.value.bits == Value::num(start).bits && !src.monitorDirty, "stream rollback");
            };
            src.len = 76;
            rollback();
            src.len = 77;
            clock = 6;
            rollback();
            clock = 5;
            for (auto bad : {Value::boolean(true), Value::emptyStr(), Value::nan()}) {
                input[((start - 144)*97 + 11) % 73 + 4] = bad;
                rollback();
            }
        }
        // Later tests reuse this input buffer as numeric data.
        for (int i = 0; i < 77; ++i) input[i] = Value::num(i);
        src.len = 77;
    }
#endif
    // More than the trial limit in total, but small independent inner
    // trials. Keep the enclosing loop resumable and version the middle one.
    auto* longFn = m.createFunction("long_copy", {}, warp);
    b.setBlock(longFn->body);
    auto* many = repeat(5000);
    auto* tile = repeat(8);
    auto* group = repeat(7);
    auto first = b.create("xyo.list.item", {ptr("a"), b.cstNum(1)}, {mlir::Type::value()})->result();
    b.create("xyo.list.replace", {ptr("b"), b.cstNum(2), first}, {});
    close(group);
    close(tile);
    close(many);
    b.createTerminator("func.return", {});
    native::ExecMem tileMem;
    native::iregion::visit<nest::Compiler>(m, *longFn->body, tileMem);
    auto versions = [](const mlir::Block& body) {
        return std::count_if(body.ops.begin(), body.ops.end(),
                             [](auto* o) { return o->name == "xyo.int_region.try"; });
    };
    check(versions(*longFn->body) == 0 && versions(*many->region(0)->entry()) == 1,
          "do not select an outer loop that must roll back");
    // An integer-only loop with a dynamic divisor and an independent
    // exit. Compare all live-outs, including the last failing test, against
    // a direct scalar reference. Modulo by zero must not reach a CPU div.
    auto* g = m.createFunction("walk", {}, warp);
    b.setBlock(g->body);
    auto* walk = repeat(19);
    b.setVar("i", "i", b.cstNum(1));
    auto* until = b.create("xyo.while", {}, {}, warp);
    b.setBlock(until->addRegion()->addBlock());
    auto above = b.create("xyo.gt", {b.mul(var("i"), var("i")), b.cstNum(900)}, {mlir::Type::boolean()})
                     ->result();
    auto hit = b.create("xyo.eq", {var("i"), var("cut")}, {mlir::Type::boolean()})->result();
    auto stop = b.create("xyo.bor", {above, hit}, {mlir::Type::boolean()})->result();
    auto more = b.create("xyo.bnot", {stop}, {mlir::Type::boolean()})->result();
    b.createTerminator("xyo.condition", {more});
    b.setBlock(until->addRegion()->addBlock());
    auto rem = b.create("xyo.mod", {var("i"), var("divisor")}, {mlir::Type::value()})->result();
    b.setVar("sum", "sum", b.add(var("sum"), rem));
    b.setVar("i", "i", b.add(var("i"), b.cstNum(2)));
    close(until);
    close(walk);
    b.createTerminator("func.return", {});
    native::ExecMem walkMem;
    native::iregion::visit<nest::Compiler>(m, *g->body, walkMem);
    mlir::Op* version = nullptr;
    for (auto* o : g->body->ops)
        if (o->name == "xyo.int_region.try")
            version = o;
    if (!version || version->attrInt("vars") != 4 || version->attrInt("lists") != 0) {
        std::printf("FAIL numeric nest: missing scalar version\n");
        return failures + 1;
    }
    walkMem.finalize();
    Variable i, cut, sum, divisor;
    Variable* scalarSlots[]{&i, &cut, &sum, &divisor};
    ctx.varSlotData = scalarSlots;
    uint64_t scalar[]{
        uint64_t(version->attrInt("kernel")), 4, 0, uint64_t(version->attrInt("raw")), 0, 0, 0, 0};
    for (int k = 0; k < 4; ++k) {
        auto id = version->attrStr("id" + std::to_string(k));
        scalar[4 + k] = id == "i" ? 0 : id == "cut" ? 1 : id == "sum" ? 2 : 3;
    }
    for (int k = 0; k < 36; ++k) {
        cut.value = Value::num(k);
        sum.value = Value::num(k + 3);
        divisor.value = Value::num(k + 1);
        int last = 1, expected = k + 3, polls = 19;
        for (int j = 0; j < 19; ++j) {
            for (last = 1; last * last <= 900 && last != k; last += 2) {
                expected += last % (k + 1);
                ++polls;
            }
        }
        check(nest::attempt(&ctx, scalar, 62) == uint64_t(polls) &&
                  sum.value.bits == Value::num(expected).bits && i.value.bits == Value::num(last).bits,
              "data-dependent exit, dynamic remainder and poll phase");
    }
    sum.value = Value::num(INT32_MAX);
    check(!nest::attempt(&ctx, scalar, 0) && sum.value.bits == Value::num(INT32_MAX).bits,
          "overflow rolls back");
    divisor.value = Value::num(0);
    check(!nest::attempt(&ctx, scalar, 0), "zero divisor falls back");
    // Exercise the actual leaf, not just the fallback that produces the same
    // CLI output. Fractional indices, copied string tags and -0 must survive.
    auto* frac = m.createFunction("scale_copy", {}, warp);
    b.setBlock(frac->body);
    auto* copies = repeat(77);
    auto sample = b.create("xyo.list.item", {ptr("src"), var("idx")}, {mlir::Type::value()})->result();
    b.setVar("sample", "sample", sample);
    b.create("xyo.list.replace", {ptr("dst"), var("idx"), var("sample")}, {});
    auto quotient = b.create("xyo.div", {var("sample"), var("scale")}, {mlir::Type::value()})->result();
    b.setVar("scaled", "scaled", quotient);
    b.setVar("idx", "idx", b.add(var("idx"), b.cstNum(1)));
    close(copies);
    b.createTerminator("func.return", {});
    native::ExecMem realMem;
    native::iregion::visit<native::real::Compiler>(m, *frac->body, realMem);
    mlir::Op* marker = nullptr;
    for (auto* o : frac->body->ops)
        if (o->name == "xyo.int_region.try" && o->attrInt("binary64"))
            marker = o;
    if (!marker || marker->attrInt("vars") != 4 || marker->attrInt("lists") != 2) {
        std::printf("FAIL numeric nest: missing real version\n");
        return failures + 1;
    }
    realMem.finalize();
    Variable idx, copy, scaled, scale;
    Variable* realSlots[]{&idx, &copy, &scaled, &scale, &a, &z};
    ctx.varSlotData = realSlots;
    uint64_t realPlan[12]{uint64_t(marker->attrInt("kernel")), 4, 2, uint64_t(marker->attrInt("raw"))};
    for (int k = 0; k < 4; ++k) {
        auto id = marker->attrStr("id" + std::to_string(k));
        realPlan[4 + k] = id == "idx" ? 0 : id == "sample" ? 1 : id == "scaled" ? 2 : 3;
    }
    for (int k = 0; k < 2; ++k)
        realPlan[8 + 2 * k] = marker->attrStr("idL" + std::to_string(k)) == "src" ? 4 : 5;
    auto execute = [&] { return native::real::attempt(&ctx, realPlan, 12); };
    idx.value = Value::num(1.75);
    copy.value = scaled.value = Value::num(2.25);
    scale.value = Value::num(2);
    dst.monitorDirty = false;
    dst.numericOnly = true;
    std::fill_n(output, 77, Value::num(0.25));
    input[1] = Value::string(SStr::fromUtf8("-3.25"));
    input[76] = Value::num(-0.0);
    auto unchanged = [&] {
        return !execute() && !dst.monitorDirty && dst.numericOnly &&
               idx.value.bits == Value::num(1.75).bits && copy.value.bits == scaled.value.bits &&
               scaled.value.bits == Value::num(2.25).bits &&
               std::all_of(output, output + 77,
                           [](Value v) { return v.bits == Value::num(0.25).bits; });
    };
    dst.len = 76;
    check(unchanged(), "late output bounds failure");
    dst.len = 77;
    clock = 6;
    check(unchanged(), "clock failure after staged list writes");
    clock = 5;
    scale.value = Value::num(0);
    check(unchanged(), "NaN after staged list writes");
    scale.value = Value::num(2);
    z.list = &src;
    check(unchanged(), "reject aliased buffers");
    z.list = &dst;
    check(execute() == 77 && dst.monitorDirty && !dst.numericOnly &&
              idx.value.bits == Value::num(78.75).bits && scaled.value.bits == Value::num(-0.0).bits &&
              copy.value.bits == input[76].bits,
          "real trial commits, exact phase and signed zero");
    for (unsigned k = 0; k < 77; ++k)
        check(output[k].bits == input[k].bits, "real raw copy");
    input[76] = input[1];
    idx.value = Value::num(1.25);
    check(execute() == 77 && copy.value.bits == input[1].bits &&
              scaled.value.bits == Value::num(-1.625).bits,
          "raw scalar string and arithmetic with new input");
    std::printf("numeric nest: %d failures\n", failures);
    return failures;
}
#endif
