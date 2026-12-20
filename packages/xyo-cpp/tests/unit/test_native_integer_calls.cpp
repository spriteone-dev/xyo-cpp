#if defined(XYO_JIT) && defined(__x86_64__) && !defined(_WIN32)
#include <cstdio>
#include "jit/native/native_integer_calls.hpp"

// Check the kernel boundary directly. A differential test alone could pass
// by always taking the generic call, including at the exact depth limit.
int test_native_integer_calls_main() {
    using namespace xyo;
    namespace calls = native::icall;
    int failures = 0;
    auto check = [&](bool ok, const char* why) {
        if (ok) return;
        ++failures;
        std::printf("FAIL integer call: %s\n", why);
    };
    for (bool tail : {false, true}) {
        mlir::Module m;
        auto* fn = m.createFunction("walk", {mlir::Type::ctx(), mlir::Type::i64()},
                                    {{"warp", mlir::Attr::integer(1)}});
        mlir::Builder b(m);
        b.setBlock(fn->body);
        auto n = b.create("xyo.arg", {}, {mlir::Type::value()},
                          {{"index", mlir::Attr::integer(0)}})->result();
        auto change = [&](const char* id, mlir::Value amount) {
            b.setVar(id, id, b.add(b.getVar(id, id), amount));
        };
        change("visits", b.cstNum(1));
        auto* branch = b.create("xyo.if", {b.gt(n, b.cstNum(0))}, {});
        b.setBlock(branch->addRegion()->addBlock());
        auto* self = b.create("xyo.call", {b.sub(n, b.cstNum(1))}, {}, {{"callee", mlir::Attr::str("walk")}});
        b.createTerminator("xyo.yield", {});
        b.setBlock(branch->addRegion()->addBlock());
        if (tail) change("sum", b.cstNum(1));
        b.createTerminator("xyo.yield", {});
        b.setBlock(fn->body);
        if (!tail) change("sum", n);
        b.createTerminator("func.return", {});
        auto* caller = m.createFunction("caller", {mlir::Type::ctx()});
        b.setBlock(caller->body);
        auto* call = b.create("xyo.call", {b.cstNum(3)}, {}, {{"callee", mlir::Attr::str("walk")}});
        b.createTerminator("func.return", {});
        check(mlir::verify(m), "valid test module");
        native::ExecMem mem;
        calls::run(m, mem);
        check(!self->hasAttr("integerCall"), "no subtree retries");
        if (const char* s = std::getenv("XYO_NATIVE_INTEGER_CALLS"); s && *s == '0') {
            check(!call->hasAttr("integerCall"), "disabled by configuration");
            continue;
        }
        if (!call->hasAttr("integerCall") || call->attrInt("scalars") != 2) {
            check(false, "missing external entry");
            continue;
        }
        mem.finalize();
        Variable visits, sum;
        Variable* slots[]{&visits, &sum};
        JitCtx ctx{};
        ctx.varSlotData = slots;
        uint64_t plan[]{uint64_t(call->attrInt("integerCall")), 1, 2, 0, 1};
        if (call->attrStr("scalarId0") != "visits") std::swap(plan[3], plan[4]);
        auto run = [&](double arg) { return calls::attempt(&ctx, Value::num(arg).bits, 0, plan); };
        const int boundary = tail ? calls::maxVisits - 1 : calls::maxDepth;
        visits.value = Value::num(3);
        sum.value = Value::num(7);
        auto reject = [&](double arg, const char* why) {
            auto v = visits.value.bits, s = sum.value.bits;
            check(!run(arg) && v == visits.value.bits && s == sum.value.bits, why);
        };
        reject(-0.0, "negative zero");
        reject(1.25, "fraction");
        reject(boundary + 1, "late limit rollback");
        sum.isCloud = true;
        reject(5, "cloud");
        sum.isCloud = false;
        slots[1] = &visits;
        reject(5, "alias");
        slots[1] = &sum;
        check(run(boundary) == 1 && visits.value.bits == Value::num(4 + boundary).bits &&
              sum.value.bits == Value::num(7 + (tail ? 1 : boundary * (boundary + 1) / 2)).bits,
              "exact bound succeeds");
        visits.value = Value::num(INT32_MAX - 4);
        reject(8, "overflow after partial traversal");
        visits.value = Value::num(0);
        sum.value = Value::num(1);
        check(run(5) && visits.value.bits == Value::num(6).bits &&
              sum.value.bits == Value::num(tail ? 2 : 16).bits, "fresh frame state after rollback");
    }
    std::printf("integer calls: %d failures\n", failures);
    return failures;
}
#endif
