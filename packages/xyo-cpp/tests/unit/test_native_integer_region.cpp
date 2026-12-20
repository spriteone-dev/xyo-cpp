#if defined(XYO_JIT) && defined(__x86_64__) && !defined(_WIN32)
#include <cstdio>
#include "jit/native/native_integer_region.hpp"

int test_native_integer_region_main() {
    using namespace xyo;
    namespace ir = xyo::native::iregion;
    int failures = 0;
    auto check = [&](bool ok, const char* msg) {
        if (ok) return;
        ++failures;
        std::printf("FAIL integer region: %s\n", msg);
    };
    // A conditional, strided paint. The first iteration fills every third
    // cell. The outer repeat continues to scan; the other 63 trips have
    // either an untaken arm or a zero-trip while. No initial-state writes
    // are allowed to escape if any later load or poll fails.
    mlir::Module m;
    auto* fn = m.createFunction("paint", {}, {{"warp", mlir::Attr::integer(1)}});
    mlir::Builder b(m);
    b.setBlock(fn->body);
    const mlir::AttrMap warp{{"warp", mlir::Attr::integer(1)}};
    auto var = [&](std::string id) { return b.getVar(id, id); };
    auto ptr = [&] {
        return b.create("xyo.list.ptr", {}, {mlir::Type::ptr()},
            {{"id", mlir::Attr::str("A")}, {"name", mlir::Attr::str("paint")}})->result();
    };
    auto end = [&] { b.createTerminator("xyo.yield", {}); };
    auto* loop = b.create("xyo.repeat", {b.cstNum(64)}, {}, warp);
    auto* body = loop->addRegion()->addBlock();
    b.setBlock(body);
    auto item = b.create("xyo.list.item", {ptr(), var("i")}, {mlir::Type::value()})->result();
    auto pred = b.create("xyo.eq", {item, var("ink")}, {mlir::Type::boolean()})->result();
    auto* cond = b.create("xyo.if", {pred}, {});
    auto* then = cond->addRegion()->addBlock();
    b.setBlock(then);
    auto* fill = b.create("xyo.while", {}, {}, warp);
    b.setBlock(fill->addRegion()->addBlock());
    auto gt = b.create("xyo.gt", {var("j"), b.cstNum(64)}, {mlir::Type::boolean()})->result();
    auto cont = b.create("xyo.bnot", {gt}, {mlir::Type::boolean()})->result();
    b.createTerminator("xyo.condition", {cont});
    b.setBlock(fill->addRegion()->addBlock());
    b.create("xyo.list.replace", {ptr(), var("j"), var("ink")}, {});
    b.setVar("j", "j", b.add(var("j"), var("step")));
    b.createTerminator("xyo.loop_yield", {}, warp);
    end();
    b.setBlock(then);
    end();
    b.setBlock(cond->addRegion()->addBlock());
    end();
    b.setBlock(body);
    b.setVar("i", "i", b.add(var("i"), b.cstNum(1)));
    b.createTerminator("xyo.loop_yield", {}, warp);
    end();
    b.setBlock(fn->body);
    b.createTerminator("func.return", {});
    native::ExecMem mem;
    ir::visit(m, *fn->body, mem);
    check(mlir::verify(m), "well formed slow path");
    mlir::Op* marker = nullptr;
    for (auto* op : fn->body->ops) if (op->name == "xyo.int_region.try") marker = op;
    if (!marker || marker->name != "xyo.int_region.try") {
        std::printf("FAIL integer region: missing fast path\n");
        return failures + 1;
    }
#if defined(XYO_SAIKYO) && XYO_SAIKYO
    if (const char* flag = std::getenv("XYO_SAIKYO"); !flag || *flag != '0')
        check(marker->attrInt("scanStride") == 1, "displacement certified at entry");
#endif
    mem.finalize();
    Variable array, i, ink, j, step;
    Variable* slots[]{&array, &i, &ink, &j, &step};
    uint64_t plan[]{uint64_t(marker->attrInt("kernel")), 0, 4,
                    uint64_t(marker->attrInt("raw")), 0, 0, 0, 0};
    for (unsigned k = 0; k < 4; ++k) {
        auto id = marker->attrStr("id" + std::to_string(k));
        plan[4 + k] = id == "i" ? 1 : id == "ink" ? 2 : id == "j" ? 3 : 4;
    }
    JitCtx ctx{};
    ctx.varSlotData = slots;
    ctx.isWarp = 1;
    std::atomic<int64_t> now{1}, deadline{2};
    ctx.sampledWarpClockUs = &now;
    ctx.sampledWarpDeadlineUs = &deadline;
    SList list{};
    Value cells[64]{};
    list.items = cells;
    list.len = list.cap = 64;
    list.monitorDirty = false;
    array.list = &list;
    i.value = j.value = Value::num(1);
    cells[0] = ink.value = Value::num(17);
    step.value = Value::num(3);
    auto run = [&] { return ir::attempt(&ctx, plan, 5); };
    auto rollback = [&] {
        check(run() == 0 && !list.monitorDirty && cells[3].bits == 0 &&
              i.value.bits == Value::num(1).bits && j.value.bits == i.value.bits, "rollback");
    };
    i.value = Value::num(0);
    check(!run() && !list.monitorDirty && cells[3].bits == 0, "zero first index");
    i.value = Value::num(2);
    check(!run() && !list.monitorDirty && cells[3].bits == 0, "last index exceeds size");
    i.value = Value::num(1);
    cells[62] = Value::boolean(false);
    rollback();
    cells[62] = Value::num(0);
    now = 3;
    rollback();
    now = 2;
    list.len = 63;
    rollback();
    list.len = 64;
    step.value = Value::num(INT32_MAX);
    rollback();
    step.value = Value::num(3.25);
    rollback();
    step.value = Value::num(3);
    slots[3] = &i;
    rollback();
    slots[3] = &j;
    check(run() == 86, "exact poll count");
    check(list.monitorDirty && i.value.bits == Value::num(65).bits &&
          j.value.bits == Value::num(67).bits, "commit and live-outs");
    for (int k = 0; k < 64; ++k)
        check(cells[k].bits == Value::num(k % 3 == 0 ? 17 : 0).bits, "strided values");
    // Change every input; check the new fill value and untouched cells.
    i.value = j.value = Value::num(1);
    ink.value = cells[0] = Value::num(27);
    for (int k = 1; k < 64; ++k) cells[k] = Value::num(k + 50);
    now = 3;
    check(!run() && cells[3].bits == Value::num(53).bits, "due on next invocation");
    now = 1;
    check(run() == 86, "new values preserve phase");
    for (int k = 0; k < 64; ++k)
        check(cells[k].bits == Value::num(k % 3 == 0 ? 27 : k + 50).bits, "new fill value");
    i.value = j.value = Value::num(1);
    ink.value = Value::num(45);
    check(run() == 64 && j.value.bits == Value::num(1).bits, "changed predicate");
    // Exercise every phase at entry and every possible partial group size.
    // The branch fires at cell one, then the while never repeats: j exits
    // past the limit, including on later reads of newly painted cells.
    for (unsigned phase = 0; phase < 64; ++phase) {
        for (unsigned stride : {1u, 2u, 3u, 7u, 11u, 32u, 65u}) {
            auto reset = [&] {
                list.monitorDirty = false;
                for (int k = 0; k < 64; ++k) cells[k] = Value::num(0);
                cells[0] = ink.value = Value::num(71);
                i.value = j.value = Value::num(1);
                step.value = Value::num(stride);
            };
            reset();
            const auto n = 1 + 63 / stride;
            now = 1;
            check(ir::attempt(&ctx, plan, phase) == 64 + n, "grouped poll count");
            check(j.value.bits == Value::num(1 + n * stride).bits, "first failing test");
            for (unsigned k = 0; k < 64; ++k)
                check(cells[k].bits == Value::num(k % stride == 0 ? 71 : 0).bits, "grouped values");
            reset();
            now = 3;
            check(!ir::attempt(&ctx, plan, phase) && !list.monitorDirty &&
                  j.value.bits == Value::num(1).bits && i.value.bits == j.value.bits, "grouped deadline");
            for (int k = 1; k < 64; ++k) check(!cells[k].bits, "discard partial groups");
        }
    }
    std::printf("integer region: %d failures\n", failures);
    return failures;
}
#endif
