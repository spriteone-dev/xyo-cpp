// Dynamic fixed points of deterministic, expensive warp loop prefixes.
// This is a native JIT pass on unpromoted MIR. The normal loop condition,
// independent suffix and outer cooperative poll are always executed.
#pragma once

#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "native_warp_slice.hpp"
#include "../jit.hpp"
#include "../jit_rt_abi.hpp"
#include "../../mlir/ir.hpp"
#include "../../core/gc.hpp"
#include "../../core/rng.hpp"
#include "../../core/slist.hpp"
#include "../../model/variable.hpp"

namespace xyo::native::fixed {

// Descriptor words: scalar slot count, mutable list count, suffix store count,
// then the corresponding three arrays of slot numbers. Stored with the code.
// The per-worker scratch buffer holds only opaque bits. It is never dereferenced
// as an object or used to restore a value. On a real yield even a bit-identical
// snapshot is invalid (other scripts may change inputs, or GC may reuse bits).
struct History {
    const uint64_t* plan = nullptr;
    std::vector<uint64_t> bits;
    uint64_t rng = 0, epoch = 0;
    uint64_t last = 0, calleeLast = 0, step = 0, calleeStep = 0;
    unsigned samples = 0;
    bool stable = false;
};
inline thread_local History history;

inline XYO_JIT_HELPER_ABI void enter(JitCtx* ctx, const void* frame,
                                     const uint64_t* plan) {
    fixedPointFrame = nullptr;
    if (!ctx->varSlotData || ctx->coroHandle || xyo_list_storage_mode == 7 ||
        ir::listContentEpochEnabled()) return;
    const auto* slots = plan + 3;
    // Variable lookup can fall back from ID to name. Reject physical aliases
    // with the always-executed suffix, not just identical source IDs.
    for (size_t i = 0; i < plan[0] + plan[1]; ++i) {
        auto* var = ctx->varSlotData[slots[i]];
        if (!var || var->isCloud) return;
        for (size_t k = 0; k < plan[2]; ++k)
            if (var == ctx->varSlotData[slots[plan[0] + plan[1] + k]]) return;
    }
    history.plan = plan;
    history.samples = 0;
    history.stable = false;
    fixedPointFrame = frame;
}

// The guard samples *consecutive* prefix entries. Given state S, a normal
// execution yielding exactly S proves F(S) == S; an unchanged input alone
// would not suffice. No other code in the slice can modify these slots.
inline XYO_JIT_HELPER_ABI uint64_t needed(JitCtx* ctx, const void* frame) {
    if (!fixedPointFrame || fixedPointFrame != frame) return 1;
    auto& h = history;
    if (h.stable) return 0;
    auto bail = [] { fixedPointFrame = nullptr; return uint64_t{1}; };
    // Dynamic list indices can be "random"/"any" even without a random op.
    // The thread-local PCG has a full-period 64-bit state, and the accepted
    // operations cannot reseed or restore it.
    // A collection between samples could recycle an SStr address (ABA).
    const auto epoch = Gc::get().collectCount();
    if (h.samples && h.epoch != epoch) return bail();
    h.epoch = epoch;
    const auto randomState = Rng::global().state();
    if (h.samples && h.rng != randomState) return bail();
    h.rng = randomState;
    if (++h.samples > 4) return bail(); // do not keep copying changing state
    const auto* slots = h.plan + 3;
    const size_t n = h.plan[0], end = n + h.plan[1];
    size_t words = n;
    for (size_t i = n; i < end; ++i) {
        const auto* list = ctx->varSlotData[slots[i]]->list;
        if (!list || list->extra || list->len > 4096) return bail();
        words += 1 + list->len;
        if (words > 8192) return bail();
    }
    bool equal = h.samples > 1 && h.bits.size() == words;
    h.bits.resize(words);
    for (size_t i = 0; i < n; ++i) {
        const uint64_t bits = ctx->varSlotData[slots[i]]->value.bits;
        equal &= h.bits[i] == bits;
        h.bits[i] = bits;
    }
    size_t at = n;
    for (size_t i = n; i < end; ++i) {
        const auto* list = ctx->varSlotData[slots[i]]->list;
        const uint64_t meta = list->len | (uint64_t(list->numericOnly) << 32);
        equal &= h.bits[at] == meta;
        h.bits[at++] = meta;
        if (!list->len) continue;
        const size_t bytes = list->len * sizeof(uint64_t);
        static_assert(sizeof(Value) == sizeof(uint64_t));
        if (!equal || std::memcmp(h.bits.data() + at, list->items, bytes)) {
            equal = false;
            std::memcpy(h.bits.data() + at, list->items, bytes);
        }
        at += list->len;
    }
    h.stable = equal;
    return !equal;
}

// Low bit 1: run the original prefix. Otherwise the high bits are its
// measured poll count. There is exactly one unconditional outer latch and
// no calls in the suffix. Callees maintain their own counter in JitCtx.
inline uint64_t check(JitCtx* ctx, const void* frame, uint64_t phase) {
    if (!fixedPointFrame || fixedPointFrame != frame) return 1;
    auto& h = history;
    if (!h.stable) {
        const uint64_t last = h.last, calleeLast = h.calleeLast;
        h.last = phase;
        h.calleeLast = ctx->yieldCheckN;
        if (needed(ctx, frame)) return 1;
        h.step = phase - last - 1;
        h.calleeStep = ctx->yieldCheckN - calleeLast;
    }
    // Never skip a due handoff: let the ordinary prefix run, so that the
    // exact interrupted state (including all partial stores) is observable.
    if (!ctx->sampledWarpClockUs || !ctx->sampledWarpDeadlineUs ||
        ctx->sampledWarpClockUs->load(std::memory_order_relaxed) >
        ctx->sampledWarpDeadlineUs->load(std::memory_order_relaxed)) {
        fixedPointFrame = nullptr;
        return 1;
    }
    ctx->yieldCheckN += h.calleeStep;
    return h.step << 1;
}

using Slot = std::pair<std::string, std::string>;
struct Scan {
    mlir::Module& m;
    std::set<Slot> scalars, writes, tail;
    std::unordered_set<mlir::Block*> seen;
    bool interesting = false;
    unsigned loops = 0;

    static Slot key(const mlir::Op& op) {
        return {std::string(op.attrStr("id")), std::string(op.attrStr("name"))};
    }
    static bool simple(const std::string& name) {
        static const std::unordered_set<std::string> ok = {
            "xyo.const", "xyo.const.f64", "xyo.add", "xyo.sub", "xyo.mul",
            "xyo.div", "xyo.mod", "xyo.round", "xyo.mathop", "xyo.lt", "xyo.gt",
            "xyo.eq", "xyo.boolval", "xyo.truthy", "xyo.and", "xyo.or", "xyo.not",
            "xyo.band", "xyo.bor", "xyo.bnot", "xyo.to_num", "xyo.from_num",
            "xyo.getvar", "xyo.arg", "xyo.yield", "xyo.condition"
        };
        return ok.count(name) != 0;
    }
    bool outside(const mlir::Op& op) {
        // Test and suffix can read volatile state, but must not hand off or
        // change a prefix input/output. Only the original warp latch can yield.
        if (op.name == "xyo.setvar") {
            tail.insert(key(op));
            return true;
        }
        if (op.name == "xyo.loop_yield") return op.attrInt("warp") != 0;
        return simple(op.name) || op.name == "xyo.days2000" || op.name == "xyo.timer";
    }
    bool inside(mlir::Op& op, unsigned depth) {
        if (depth > 32) return false;
        const auto& name = op.name;
        if (name == "xyo.setvar" || name == "xyo.getvar") {
            scalars.insert(key(op));
            return true;
        }
        if (simple(name) || name == "func.return") return true;
        if (name == "xyo.loop_yield") return op.attrInt("warp") != 0;
        if (name == "xyo.call") {
            auto* fn = m.function(op.attrStr("callee"));
            if (!fn || !fn->warp() || fn->op->attrInt("ret") || !op.resultTypes.empty())
                return false;
            if (!seen.insert(fn->body).second) {
                interesting = true; // repeated procedure or recursion
                return true;
            }
            for (auto* item : fn->body->ops)
                if (!inside(*item, depth + 1)) return false;
            return true;
        }
        if (name == "xyo.repeat" || name == "xyo.while") {
            if (!op.attrInt("warp")) return false;
            ++loops;
        } else if (name == "xyo.list.ptr" || name == "xyo.list.item" ||
                   name == "xyo.list.itemnum" || name == "xyo.list.contains" ||
                   name == "xyo.list.length" || name == "xyo.letterof" ||
                   name == "xyo.strlen" || name == "xyo.strcontains") {
            interesting = true;
            return true;
        } else if (name == "xyo.list.add" || name == "xyo.list.deleteall" ||
                   name == "xyo.list.delete" || name == "xyo.list.replace" ||
                   name == "xyo.list.insert" || name == "xyo.list.fill") {
            if (op.operands.empty() || !op.operands[0].op ||
                op.operands[0].op->name != "xyo.list.ptr") return false;
            writes.insert(key(*op.operands[0].op));
            return true;
        } else if (name == "xyo.parfor.try") {
            // The parallel append alternative changes the same counter and
            // destinations as the sequential fallback. Require an unambiguous
            // sequence of (id, name) pairs and a pure per-lane expression.
            scalars.emplace(op.attrStr("counter"), op.attrStr("cname"));
            auto raw = op.attrStr("lists");
            while (!raw.empty()) {
                const auto split = raw.find('\x1e');
                if (!split || split == raw.npos) return false;
                const auto id = raw.substr(0, split);
                raw.remove_prefix(split + 1);
                const auto end = raw.find('\x1e');
                if (!end || raw.empty()) return false;
                writes.emplace(id, raw.substr(0, end));
                if (end == raw.npos) break;
                raw.remove_prefix(end + 1);
            }
            for (const auto* item : op.region(0)->entry()->ops) {
                if (item->name == "xyo.pfwrite" || item->name == "xyo.pfctr") continue;
                if (!simple(item->name) || item->name == "xyo.getvar") return false;
            }
            return true;
        } else if (name != "xyo.if") {
            return false; // unknown effects, reporters, compat, RNG, I/O, clock
        }
        for (auto& r : op.regions)
            for (auto* item : r->entry()->ops)
                if (!inside(*item, depth + 1)) return false;
        return true;
    }
};

// Run before SSA promotion. The effectful test is a memory barrier to the
// outer promoter; the inner loops are optimized by the usual pipeline.
inline bool guard(mlir::Module& m, mlir::Op& loop, mlir::Op*& init) {
    const bool testFirst = loop.name == "xyo.while";
    if ((!testFirst && loop.name != "xyo.repeat") || !loop.attrInt("warp"))
        return false;
    auto* body = loop.region(testFirst ? 1 : 0)->entry();
    auto& ops = body->ops;
    size_t stop = 0;
    for (size_t i = 0; i < ops.size(); ++i) {
        const auto& n = ops[i]->name;
        if (n == "xyo.repeat" || n == "xyo.while" || n == "xyo.call") stop = i + 1;
    }
    if (!stop || ops.size() < stop + 2 || ops[ops.size()-2]->name != "xyo.loop_yield")
        return false;
    Scan scan{m};
    if (testFirst)
        for (auto* item : loop.region(0)->entry()->ops)
            if (!scan.outside(*item)) return false;
    for (size_t i = stop; i < ops.size(); ++i) {
        if (!scan.outside(*ops[i])) return false;
        for (const auto& v : ops[i]->operands)
            if (v.op && std::find(ops.begin(), ops.begin() + stop, v.op) != ops.begin() + stop)
                return false; // no escaping prefix SSA results
    }
    for (size_t i = 0; i < stop; ++i)
        if (!scan.inside(*ops[i], 0)) return false;
    if (!scan.interesting || (!scan.loops && scan.seen.empty()) ||
        scan.scalars.size() > 128 || scan.writes.size() > 16 || scan.tail.size() > 16)
        return false;
    for (const auto& key : scan.tail) if (scan.scalars.count(key)) return false;
    mlir::AttrMap attrs;
    unsigned index = 0;
    for (auto* group : {&scan.scalars, &scan.writes, &scan.tail}) {
        for (auto& [id, name] : *group) {
            const auto suffix = std::to_string(index++);
            attrs["id" + suffix] = mlir::Attr::str(id);
            attrs["name" + suffix] = mlir::Attr::str(name);
        }
    }
    attrs["vars"] = mlir::Attr::integer(scan.scalars.size());
    attrs["lists"] = mlir::Attr::integer(scan.writes.size());
    attrs["tail"] = mlir::Attr::integer(scan.tail.size());
    init = m.create("xyo.fixed.enter", {}, {}, std::move(attrs));
    init->parent = loop.parent;
    auto* neededOp = m.create("xyo.fixed.needed", {}, {mlir::Type::boolean()});
    auto* cond = m.create("xyo.if", {neededOp->result()});
    cond->parent = neededOp->parent = body;
    auto* run = cond->addRegion()->addBlock();
    auto* skip = cond->addRegion()->addBlock();
    run->ops.assign(ops.begin(), ops.begin() + stop);
    for (auto* moved : run->ops) moved->parent = run;
    for (auto* b : {run, skip}) {
        auto* yield = m.create("xyo.yield");
        yield->parent = b;
        b->ops.push_back(yield);
    }
    ops.erase(ops.begin(), ops.begin() + stop);
    ops.insert(ops.begin(), {neededOp, cond});
    return true;
}

inline void run(mlir::Module& m) {
    // Experimental: fixed-point reuse is not a measure of loop throughput.
    if (const char* s = std::getenv("XYO_NATIVE_FIXED_POINT"); !s || *s != '1') return;
    if (const char* s = std::getenv("XYO_JIT_WARP_CLOCK"); s && *s == '0') return;
    if (std::getenv("XYO_RT_GC_SOFT_BUDGET_MB")) return;
    for (auto& fn : m.functions()) {
        if (!fn.warp()) continue;
        auto& ops = fn.body->ops;
        for (size_t i = 0; i < ops.size(); ++i) {
            mlir::Op* init = nullptr;
            if (guard(m, *ops[i], init)) {
                ops.insert(ops.begin() + i, init);
                ++i;
            }
        }
    }
}
} // namespace xyo::native::fixed
