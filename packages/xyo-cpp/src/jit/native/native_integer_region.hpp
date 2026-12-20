// Guarded integer version of a warp repeat with conditional list updates.
// Compile the original expressions, not a recognized algorithm. All stores are
// speculative until normal exit. A tag, bounds, overflow or watchdog failure
// discards the trial and runs the ordinary resumable loop from its entry state.
#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <bit>
#include <memory>
#include "../../core/slist.hpp"
#include <vector>
#include "exec_mem.hpp"
#include "x86_emit.hpp"
#include "../jit.hpp"
#include "../saikyo_bridge.hpp"
#include "../../mlir/ir.hpp"
#include "../../model/variable.hpp"

namespace xyo::native::iregion {

inline constexpr size_t kVars = 4, kMaxList = 16384;
struct Trial {
    Value* items;
    uint64_t size, ticks, dirty;
    int64_t vars[kVars];
    uint64_t boxed[kVars];
    uint64_t cached, numeric; // single canonical numeric string cache

    const std::atomic<int64_t>* clock;
    const std::atomic<int64_t>* deadline;
};
using Kernel = uint64_t (*)(Trial*);

// plan: kernel, list slot, number of variables, raw-value mask, scalar slots.
// Only structural information is reused. Every attempt reads the current list
// and executes the actual comparisons, branches and writes.
inline uint64_t attempt(JitCtx* ctx, const uint64_t* plan, uint64_t phase) {
    if (!ctx->isWarp || !ctx->sampledWarpClockUs || !ctx->sampledWarpDeadlineUs ||
        !ctx->varSlotData || plan[2] > kVars) return 0;
    auto** slots = ctx->varSlotData;
    auto* dst = slots[plan[1]];
    auto* list = dst ? dst->list : nullptr;
    if (!list || list->extra || !list->len || list->len > kMaxList ||
        xyo_list_storage_mode == 7 || ir::listContentEpochEnabled()) return 0;
    Trial t{};
    t.size = list->len;
    t.clock = ctx->sampledWarpClockUs;
    t.deadline = ctx->sampledWarpDeadlineUs;
    t.ticks = phase & 63;
    for (size_t i = 0; i < plan[2]; ++i) {
        auto* var = slots[plan[4 + i]];
        if (!var || var == dst || var->isCloud) return 0;
        for (size_t j = 0; j < i; ++j)
            if (var == slots[plan[4 + j]]) return 0;
        const Value v = var->value;
        if (!mlir::intLiteralBits(v.bits, &t.vars[i]) || t.vars[i] < 0) return 0;
        t.boxed[i] = Value::num(double(t.vars[i])).bits;
        if ((plan[3] & (1u << i)) && v.bits != t.boxed[i]) return 0;
    }
    // An integer string can be compared as a double, but must stay a string
    // when read as a value. Use a one-entry inline cache on comparisons only.
    t.cached = t.numeric = 0;
    for (size_t i = 0; i < std::min<size_t>(t.size, 8); ++i) {
        const Value v = list->items[i];
        if (!v.isString()) continue;
        int64_t n;
        if (mlir::intLiteralBits(v.bits, &n)) {
            t.cached = v.bits;
            t.numeric = Value::num(double(n)).bits;
        }
        break;
    }
    // Kernel can neither call helpers nor yield. Refill all active cells;
    // no old pointer bits are ever observed on a later invocation.
    static thread_local std::vector<Value> shadow;
    if (shadow.size() < t.size) shadow.resize(t.size);
    t.items = shadow.data();
    std::memcpy(t.items, list->items, sizeof(Value) * t.size);
    const auto ticks = reinterpret_cast<Kernel>(plan[0])(&t);
    if (!ticks) return 0;
    if (t.dirty & (1u << kVars)) {
        std::memcpy(list->items, t.items, sizeof(Value) * t.size);
        list->monitorDirty = true; // all writes numeric
    }
    for (size_t i = 0; i < plan[2]; ++i)
        if (t.dirty & (1u << i))
            slots[plan[4 + i]]->value = Value::num(double(t.vars[i]));
    return ticks - (phase & 63);
}

// SysV leaf. Four non-negative i32 locals held in full-width registers;
// + and * cannot overflow i64. Every result must still fit the input domain.
// This also excludes signed-zero and rounding changes on multiplication.
struct Compiler {
    using Op = mlir::Op;
    using Key = std::pair<std::string, std::string>;
    using Label = Emitter::Label;
    static constexpr Reg locals[] = {Reg::r8, Reg::r9, Reg::r10, Reg::r11};
    static constexpr Reg state = Reg::rdi, items = Reg::rsi, remaining = Reg::rdx;
    static constexpr Reg a = Reg::rax, b = Reg::rcx, size = Reg::r12,
                         ticks = Reg::r13, dirty = Reg::r14;
    Emitter e;
    Label miss = e.newLabel();
    std::vector<Key> vars;
    Key list;
    unsigned raw = 0, written = 0, nodes = 0;
    bool hasList = false, reads = false, stores = false;

    static Key key(const Op& op) {
        return {std::string(op.attrStr("id")), std::string(op.attrStr("name"))};
    }
    int slot(const Op& op) {
        const auto name = key(op);
        auto it = std::find(vars.begin(), vars.end(), name);
        if (it != vars.end()) return int(it - vars.begin());
        if (vars.size() == kVars) return -1;
        vars.push_back(name);
        return int(vars.size() - 1);
    }
    static bool constant(const Op* op, int32_t& n) {
        int64_t v;
        if (!op || op->name != "xyo.const" || !op->hasAttr("bits") ||
            !mlir::intLiteralBits(op->attrInt("bits"), &v) || v < 0 || v > INT32_MAX)
            return false;
        n = int32_t(v);
        return true;
    }
    static Op* arg(const Op& op, size_t i) {
        return i < op.operands.size() ? op.operands[i].op : nullptr;
    }
    static constexpr int offset(int i) { return offsetof(Trial, vars) + 8 * i; }
    static constexpr int box(int i) { return offsetof(Trial, boxed) + 8 * i; }

    bool load(Op* op, Reg dst) {
        if (!op) return false;
        if (op->name == "xyo.getvar") {
            int i = slot(*op);
            if (i < 0) return false;
            e.movRR(dst, locals[i]);
        } else {
            int32_t k;
            if (!constant(op, k)) return false;
            e.movImm(dst, k);
        }
        return true;
    }
    // Project a unique, unconditional increment just before the latch.
    // Prove displacement relative to an arbitrary guarded start, rather
    // than speculating on the first live-in seen by this particular loop.
    const Op* increment = nullptr;
    int cursor = -1;
    int32_t stride = 0;
    void scanWindow(mlir::Block& body, int32_t count) {
#if defined(XYO_SAIKYO) && XYO_SAIKYO
        if (const char* flag = std::getenv("XYO_SAIKYO"); flag && *flag == '0') return;
        if (body.ops.size() < 3) return;
        auto* update = body.ops[body.ops.size() - 3];
        auto* expr = arg(*update, 0);
        if (update->name != "xyo.setvar" || !expr || expr->name != "xyo.add") return;
        auto* iv = arg(*expr, 0);
        if (!iv || iv->name != "xyo.getvar" || key(*iv) != key(*update) ||
            !constant(arg(*expr, 1), stride) || stride <= 0) return;
        bool used = false;
        auto valid = [&](auto& self, mlir::Block& b, int depth) -> bool {
            if (depth > 6) return false;
            for (auto* op : b.ops) {
                if (op->name == "xyo.setvar" && op != update && key(*op) == key(*iv)) return false;
                if (op->name == "xyo.list.item") {
                    auto* ix = arg(*op, 1);
                    if (ix && ix->name == "xyo.getvar" && key(*ix) == key(*iv)) used = true;
                }
                for (auto& r : op->regions) if (!self(self, *r->entry(), depth + 1)) return false;
            }
            return true;
        };
        if (!valid(valid, body, 0) || !used) return;
        const auto proof = jit::saikyo::proveInduction({0,0}, {stride,stride}, {count,count},
                                                        jit::saikyo::InductionTest::Trips);
        if (!proof || !proof->body || proof->body->lo < 0 || proof->body->hi >= int64_t(kMaxList) ||
            proof->head.hi > INT32_MAX - int64_t(kMaxList)) return;
        cursor = slot(*iv);
        if (cursor < 0) return;
        increment = update;
        e.testRR(locals[cursor], locals[cursor]);
        e.jcc(Cond::e, miss);
        e.lea(a, locals[cursor], int32_t(proof->body->hi));
        e.cmpRR(a, size);
        e.jcc(Cond::a, miss);
        e.orImm(dirty, 1u << cursor);
#endif
    }
    bool index(const Op& op, bool* direct = nullptr) {
        Op* ptr = arg(op, 0);
        if (!ptr || ptr->name != "xyo.list.ptr") return false;
        if (hasList && key(*ptr) != list) return false;
        list = key(*ptr);
        hasList = true;
        auto* ix = arg(op, 1);
        if (direct && increment && ix && ix->name == "xyo.getvar" && key(*ix) == vars[cursor]) {
            *direct = true;
            return true;
        }
        if (!load(ix, a)) return false;
        e.subImm(a, 1);
        e.cmpRR(a, size);
        e.jcc(Cond::ae, miss);
        return true;
    }
    bool write(const Op& op) {
        if (op.name == "xyo.list.replace") {
            Op* val = arg(op, 2);
            if (!index(op) || !val || val->name != "xyo.getvar") return false;
            const int i = slot(*val);
            if (i < 0) return false;
            raw |= 1u << i;
            e.movMR(b, state, box(i));
            e.movRMIdx(items, a, 0, b);
            e.orImm(dirty, 1u << kVars);
            stores = true;
            return true;
        }
        const int i = slot(op);
        Op* expr = arg(op, 0);
        if (i < 0 || !expr || (expr->name != "xyo.add" && expr->name != "xyo.mul"))
            return false;
        if (&op == increment) {
            e.addImm(locals[cursor], stride);
            written |= 1u << cursor;
            return true;
        }
        if (!load(arg(*expr, 0), a) || !load(arg(*expr, 1), b)) return false;
        if (expr->name == "xyo.add") e.addRR(a, b);
        else e.imulRR(a, b);
        e.cmpImm(a, INT32_MAX);
        e.jcc(Cond::g, miss);
        e.movRR(locals[i], a);
        e.orImm(dirty, 1u << i);
        written |= 1u << i;
        return true;
    }
    bool branchFalse(Op* op, Label target) {
        bool inverse = false;
        while (op && op->name == "xyo.bnot") {
            inverse = !inverse;
            op = arg(*op, 0);
        }
        if (!op || !arg(*op, 0) || !arg(*op, 1)) return false;
        auto* lhs = arg(*op, 0);
        auto* rhs = arg(*op, 1);
        if (op->name == "xyo.eq" && rhs->name == "xyo.list.item") std::swap(lhs, rhs);
        if (op->name == "xyo.eq" && lhs->name == "xyo.list.item") {
            bool direct = false;
            if (!index(*lhs, &direct) || rhs->name != "xyo.getvar") return false;
            const int i = slot(*rhs);
            if (i < 0) return false;
            raw |= 1u << i;
            reads = true;
            if (direct) e.movMRIdx(a, items, locals[cursor], -8);
            else e.movMRIdx(a, items, a, 0);
            // The right side is a guarded, finite double. Equal bits imply
            // Scratch equality. On a miss still handle -0, canonical strings
            // and unordered tags; never infer inequality from differing bits.
            if (inverse) {
                e.movMR(b, state, box(i));
                e.cmpRR(a, b);
                e.jcc(Cond::e, target);
            }
            e.movMR(b, state, offsetof(Trial, cached));
            e.cmpRR(a, b);
            e.movMR(b, state, offsetof(Trial, numeric));
            e.cmovcc(Cond::e, a, b);
            e.movqToXmm(Xmm::xmm0, a);
            e.movsdLoad(Xmm::xmm1, state, box(i));
            e.ucomisd(Xmm::xmm0, Xmm::xmm1);
            e.jcc(Cond::p, miss); // other tags and NaN use Scratch comparison
            e.jcc(inverse ? Cond::e : Cond::ne, target);
            return true;
        }
        if (!load(lhs, a) || !load(rhs, b)) return false;
        e.cmpRR(a, b);
        if (op->name == "xyo.lt") e.jcc(inverse ? Cond::l : Cond::ge, target);
        else if (op->name == "xyo.gt") e.jcc(inverse ? Cond::g : Cond::le, target);
        else if (op->name == "xyo.eq") e.jcc(inverse ? Cond::e : Cond::ne, target);
        else return false;
        return true;
    }
    // A multi-trip increment requires ticks already aligned to that width,
    // and width dividing 64, so the exact sampled edges stay unchanged.
    void poll(int width = 1) {
        Label next = e.newLabel();
        e.addImm(ticks, width);
        e.testImm(ticks, 63);
        e.jcc(Cond::ne, next);
        e.cmpImm(ticks, 1 << 18); // bounded speculation even with a frozen clock
        e.jcc(Cond::ge, miss);
        e.movMR(a, state, offsetof(Trial, clock));
        e.movMR(b, state, offsetof(Trial, deadline));
        e.movMR(a, a, 0);
        e.movMR(b, b, 0);
        e.cmpRR(a, b);
        e.jcc(Cond::g, miss);
        e.bind(next);
    }
    // Strength-reduce a monotone induction loop whose sole other effect is
    // list[iv] = invariant. Guard the whole interval once, rotate the test
    // to the latch and keep the original per-iteration watchdog phase.
    bool strided(mlir::Block& cond, mlir::Block& body, Label end) {
        if (!hasLatch(body) || !cond.args.empty() || !body.args.empty() ||
            body.lastOp()->name != "xyo.yield" || !body.lastOp()->operands.empty()) return false;
        auto* test = cond.lastOp();
        if (!test || test->name != "xyo.condition" || !arg(*test, 0)) return false;
        auto* pred = arg(*test, 0);
        if (pred->parent != &cond || pred->name != "xyo.bnot" || !arg(*pred, 0)) return false;
        pred = arg(*pred, 0);
        int32_t limit;
        if (pred->parent != &cond || pred->name != "xyo.gt" || !arg(*pred, 0) || arg(*pred, 0)->name != "xyo.getvar" ||
            !constant(arg(*pred, 1), limit)) return false;
        for (auto* op : cond.ops)
            if (op->name != "xyo.const" && op->name != "xyo.getvar" && op->name != "xyo.gt" &&
                op->name != "xyo.bnot" && op->name != "xyo.boolval" && op != test) return false;
        auto* induction = arg(*pred, 0);
        if (induction->parent != &cond) return false;
        Op *store = nullptr, *inc = nullptr;
        for (auto* op : body.ops) {
            if (op->name == "xyo.list.replace" && !store && !inc) store = op;
            else if (op->name == "xyo.setvar" && store && !inc) inc = op;
            else if (op->name == "xyo.loop_yield" && op->attrInt("warp") &&
                     op == body.ops[body.ops.size() - 2] && inc) continue;
            else if (op->name == "xyo.yield" && op == body.lastOp()) continue;
            else if (inc || (op->name != "xyo.const" && op->name != "xyo.getvar" &&
                     op->name != "xyo.add" && op->name != "xyo.list.ptr")) return false;
        }
        if (!inc || key(*inc) != key(*induction)) return false;
        auto var = [&](Op* op) { return op && op->name == "xyo.getvar" && op->parent == &body; };
        auto* ptr = arg(*store, 0);
        auto* add = arg(*inc, 0);
        auto* val = arg(*store, 2);
        if (!ptr || ptr->name != "xyo.list.ptr" || !hasList || key(*ptr) != list ||
            !var(arg(*store, 1)) || key(*arg(*store, 1)) != key(*inc) || !var(val) ||
            !add || add->parent != &body || add->name != "xyo.add" || !var(arg(*add, 0)) ||
            key(*arg(*add, 0)) != key(*inc) || !var(arg(*add, 1)) ||
            key(*arg(*add, 1)) == key(*inc)) return false;
        const int indexSlot = slot(*inc), src = slot(*val), stepSlot = slot(*arg(*add, 1));
        if (indexSlot < 0 || src < 0 || stepSlot < 0) return false;
        const Reg iv = locals[indexSlot], step = locals[stepSlot];
        raw |= 1u << src;
        written |= 1u << indexSlot;
        stores = true;
        e.cmpImm(iv, limit);
        e.jcc(Cond::g, end);
        e.testRR(iv, iv);
        e.jcc(Cond::e, miss);
        e.cmpImm(size, limit);
        e.jcc(Cond::l, miss);
        e.testRR(step, step);
        e.jcc(Cond::e, miss);
        e.cmpImm(step, INT32_MAX - limit);
        e.jcc(Cond::g, miss);
        e.orImm(dirty, (1u << indexSlot) | (1u << kVars));
        e.movMR(Reg::rbx, state, box(src));
        // Peel up to three stores until the next group ends on a multiple
        // of four ticks. No group can cross a clock sample or trial cap.
        // iv + 3*step fits i64 by the nonnegative i32 guards above.
        auto peel = e.newLabel(), aligned = e.newLabel(), group = e.newLabel(), tail = e.newLabel();
        auto emitStore = [&] {
            e.movRMIdx(items, iv, -8, Reg::rbx);
            e.addRR(iv, step);
        };
        e.bind(peel);
        e.testImm(ticks, 3);
        e.jcc(Cond::e, aligned);
        emitStore();
        poll();
        e.cmpImm(iv, limit);
        e.jcc(Cond::le, peel);
        e.jmp(end);
        e.bind(aligned);
        const auto last = Reg::r15;
        e.movImm(last, limit);
        for (int i = 0; i < 3; ++i) e.subRR(last, step);
        e.cmpRR(iv, last);
        e.jcc(Cond::g, tail);
        e.bind(group);
        for (int i = 0; i < 4; ++i) emitStore();
        poll(4);
        e.cmpRR(iv, last);
        e.jcc(Cond::le, group);
        e.cmpImm(iv, limit);
        e.jcc(Cond::g, end);
        e.bind(tail);
        emitStore();
        poll();
        e.cmpImm(iv, limit);
        e.jcc(Cond::le, tail);
        return true;
    }
    bool block(mlir::Block& body, unsigned depth, bool condition = false, Label exit = {}) {
        if (depth > 6 || !body.args.empty()) return false;
        // A deferred expression may not see a store between def and use.
        // Only literal constants can cross statement or region boundaries.
        std::vector<Op*> available;
        for (auto* op : body.ops) {
            if (++nodes > 128) return false;
            for (auto v : op->operands)
                if (!v.op || (v.op->name != "xyo.const" &&
                    std::find(available.begin(), available.end(), v.op) == available.end()))
                    return false;
            const auto& name = op->name;
            if (name == "xyo.getvar" || name == "xyo.list.ptr" || name == "xyo.const" ||
                name == "xyo.add" || name == "xyo.mul" || name == "xyo.boolval" ||
                name == "xyo.bnot" || name == "xyo.lt" || name == "xyo.gt" ||
                name == "xyo.eq" || name == "xyo.list.item") {
                // Even a dead list read may consume an implicit random index.
                if (name == "xyo.list.item") {
                    auto* idx = arg(*op, 1);
                    int32_t dummy;
                    if (!idx || (idx->name == "xyo.getvar" ? slot(*idx) < 0
                                                           : !constant(idx, dummy))) return false;
                }
                available.push_back(op);
                continue;
            }
            available.clear();
            if (condition) return name == "xyo.condition" && op == body.lastOp() &&
                                   branchFalse(arg(*op, 0), exit);
            if (name == "xyo.setvar" || name == "xyo.list.replace") {
                if (!write(*op)) return false;
            } else if (name == "xyo.if" || name == "xyo.while") {
                if (op->regions.size() != 2 || !op->resultTypes.empty()) return false;
                auto* first = op->region(0)->entry();
                auto* second = op->region(1)->entry();
                const auto end = e.newLabel();
                if (name == "xyo.while") {
                    if (!op->attrInt("warp") || !op->operands.empty()) return false;
                    if (!strided(*first, *second, end)) {
                        const auto head = e.newLabel();
                        e.bind(head);
                        if (!block(*first, depth + 1, true, end) ||
                            !block(*second, depth + 1) || !hasLatch(*second)) return false;
                        e.jmp(head);
                    }
                } else {
                    const auto other = e.newLabel();
                    if (!branchFalse(arg(*op, 0), other) || !block(*first, depth + 1)) return false;
                    e.jmp(end);
                    e.bind(other);
                    if (!block(*second, depth + 1)) return false;
                }
                e.bind(end);
            } else if (name == "xyo.loop_yield" && op->attrInt("warp")) poll();
            else return name == "xyo.yield" && op->operands.empty() && op == body.lastOp();
        }
        return false;
    }
    static bool hasLatch(const mlir::Block& body) {
        return body.ops.size() >= 2 && body.ops[body.ops.size() - 2]->name == "xyo.loop_yield";
    }
    bool compile(const Op& op) {
        int32_t count;
        if (op.name != "xyo.repeat" || !op.attrInt("warp") || op.operands.size() != 1 ||
            !constant(arg(op, 0), count) || count < 32 || count > 65536) return false;
        auto& body = *op.region(0)->entry();
        if (!hasLatch(body)) return false;
        for (Reg r : {Reg::rbx, size, ticks, dirty, Reg::r15}) e.push(r);
        e.movMR(items, state, offsetof(Trial, items));
        e.movMR(size, state, offsetof(Trial, size));
        e.movMR(ticks, state, offsetof(Trial, ticks));
        e.xorRR(dirty, dirty);
        e.movImm(remaining, count);
        for (size_t i = 0; i < kVars; ++i) e.movMR(locals[i], state, offset(i));
        scanWindow(body, count);
        auto head = e.newLabel();
        e.bind(head);
        if (!block(body, 0) || !reads || !stores || (raw & written)) return false;
        e.subImm(remaining, 1);
        e.jcc(Cond::ne, head);
        for (size_t i = 0; i < vars.size(); ++i) e.movRM(state, offset(i), locals[i]);
        e.movRM(state, offsetof(Trial, dirty), dirty);
        e.movRR(a, ticks);
        auto done = e.newLabel();
        e.jmp(done);
        e.bind(miss);
        e.xorRR(a, a);
        e.bind(done);
        for (Reg r : {Reg::r15, dirty, ticks, size, Reg::rbx}) e.pop(r);
        e.ret();
        e.resolve();
        return true;
    }
};

template<class Generator = Compiler>
inline void visit(mlir::Module& m, mlir::Block& b, ExecMem& mem) {
    for (size_t i = 0; i < b.ops.size(); ++i) {
        auto* loop = b.ops[i];
        if (loop->name != "xyo.repeat" && loop->name != "xyo.while" &&
            loop->name != "xyo.if") continue;
        // Emitter has a large symbolic table. Never multiply it by the
        // project-controlled nesting depth on a JIT worker stack.
        std::unique_ptr<Generator> compiler;
        if (loop->name == "xyo.repeat" && loop->attrInt("warp"))
            compiler = std::make_unique<Generator>();
        if (!compiler || !compiler->compile(*loop)) {
            compiler.reset();
            for (auto& region : loop->regions) visit<Generator>(m, *region->entry(), mem);
            continue;
        }
        const auto& c = *compiler;
        const auto& code = c.e.code();
        if (const char* prefix = std::getenv("XYO_REGION_DISASM"); prefix && *prefix) {
            static std::atomic<unsigned> sequence{0};
            const unsigned n = sequence.fetch_add(1);
            char name[4096];
            std::snprintf(name, sizeof(name), "%s.%u.bin", prefix, n);
            if (FILE* f = std::fopen(name, "wb")) {
                std::fwrite(code.data(), 1, code.size(), f);
                std::fclose(f);
            }
            std::snprintf(name, sizeof(name), "%s.%u.info", prefix, n);
            if (FILE* f = std::fopen(name, "w")) {
                std::fprintf(f, "bytes=%zu\n", code.size());
                for (const auto& v : c.vars)
                    std::fprintf(f, "var %s %s\n", v.first.c_str(), v.second.c_str());
                if constexpr (requires { c.lists; })
                    for (const auto& l : c.lists)
                        std::fprintf(f, "list %s %s\n", l.first.c_str(), l.second.c_str());
                std::fclose(f);
            }
        }
        auto* address = mem.alloc(code.size());
        if (!address) continue;
        std::memcpy(address, code.data(), code.size());
        mlir::AttrMap attrs{{"kernel", mlir::Attr::integer(reinterpret_cast<int64_t>(address))},
                            {"vars", mlir::Attr::integer(c.vars.size())}};
        if constexpr (requires { c.lists; }) {
            attrs["lists"] = mlir::Attr::integer(c.lists.size());
            attrs["inductions"] = mlir::Attr::integer(c.proofs);
            attrs["residues"] = mlir::Attr::integer(c.residues);
            attrs["reductions"] = mlir::Attr::integer(c.reductions);
            if (c.divisibility) attrs["divisibility"] = mlir::Attr::integer(c.divisibility);
            if (c.quotients) attrs["quotients"] = mlir::Attr::integer(c.quotients);
            if (c.exactShifts) attrs["exactShifts"] = mlir::Attr::integer(c.exactShifts);
            if (c.streamSum) attrs["streamSum"] = mlir::Attr::integer(c.streamSum);
            attrs["raw"] = mlir::Attr::integer(c.changed | (int64_t(c.modifiedVars) << 8) |
                                               (int64_t(c.streamSum) << 16));
            if (c.realLiteral) attrs["binary64"] = mlir::Attr::integer(1);
            for (size_t j = 0; j < c.lists.size(); ++j) {
                attrs["idL" + std::to_string(j)] = mlir::Attr::str(c.lists[j].first);
                attrs["nameL" + std::to_string(j)] = mlir::Attr::str(c.lists[j].second);
                attrs["min" + std::to_string(j)] = mlir::Attr::integer(c.minSize[j]);
            }
        } else {
            attrs["id"] = mlir::Attr::str(c.list.first);
            attrs["name"] = mlir::Attr::str(c.list.second);
            attrs["raw"] = mlir::Attr::integer(c.raw);
            if (c.increment) attrs["scanStride"] = mlir::Attr::integer(c.stride);
        }
        for (size_t j = 0; j < c.vars.size(); ++j) {
            attrs["id" + std::to_string(j)] = mlir::Attr::str(c.vars[j].first);
            attrs["name" + std::to_string(j)] = mlir::Attr::str(c.vars[j].second);
        }
        auto* test = m.create("xyo.int_region.try", {}, {mlir::Type::boolean()}, std::move(attrs));
        auto* cond = m.create("xyo.if", {test->result()});
        cond->parent = test->parent = &b;
        auto* hit = cond->addRegion()->addBlock();
        auto* slow = cond->addRegion()->addBlock();
        slow->ops.push_back(loop);
        loop->parent = slow;
        for (auto* dest : {hit, slow}) {
            auto* yield = m.create("xyo.yield");
            yield->parent = dest;
            dest->ops.push_back(yield);
        }
        b.ops[i] = test;
        b.ops.insert(b.ops.begin() + ++i, cond);
    }
}
inline void run(mlir::Module& m, ExecMem& mem) {
    const char* enable = std::getenv("XYO_NATIVE_INT_REGION");
    const char* clock = std::getenv("XYO_JIT_WARP_CLOCK");
    if ((enable && *enable == '0') || (clock && *clock == '0') ||
        std::getenv("XYO_RT_GC_SOFT_BUDGET_MB")) return;
    for (auto& fn : m.functions()) if (fn.warp()) visit(m, *fn.body, mem);
}
} // namespace xyo::native::iregion
