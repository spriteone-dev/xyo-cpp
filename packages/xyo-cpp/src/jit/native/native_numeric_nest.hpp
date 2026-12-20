// Integer versioning of nested, counted warp loops. The version is a leaf
// function over a fresh unboxed snapshot, not a cache of previous outputs.
// Values copied without arithmetic must retain their Scratch string tags.
#pragma once
#include <cmath>
#include "native_integer_region.hpp"
#include "native_stream.hpp"
#include "../saikyo_bridge.hpp"
#include "../../core/cast.hpp"
#include "../../core/jsnum.hpp"

namespace xyo::native::nest {
using Op = mlir::Op;
using Block = mlir::Block;
using Key = iregion::Compiler::Key;
using Label = Emitter::Label;
constexpr unsigned MaxVars = 8, MaxLists = 3, MaxDepth = 6, MaxRealVars = 32, MaxRealLists = 6;
constexpr int MaxLength = 2048;
constexpr int TrialLimit = 1 << 18;
struct Cells {
    int64_t num[MaxLength];
    uint64_t str[MaxLength]; // zero for numbers, boxed string otherwise
};
struct State {
    int64_t num[MaxVars];
    uint64_t str[MaxVars];
    uint64_t sizes[MaxLists], count[MaxDepth], ticks;
    uint8_t dirty[MaxLists], tagged[MaxLists];
    Cells* data[MaxLists];
    const Value* stream;
    double total;
    const std::atomic<int64_t>*clock, *deadline;
};
using Kernel = uint64_t (*)(State*);

inline Value box(int64_t n, uint64_t str) { return str ? Value{str} : Value::num(double(n)); }
struct Decoder {
    uint64_t strings[4]{};
    int64_t decoded[4]{};
    unsigned next = 0;
    bool read(Value v, int64_t& num, uint64_t& str) {
        if (v.isNumber()) {
            const double d = v.asNumberUnchecked();
            if (!(d >= INT32_MIN && d <= INT32_MAX) || (d == 0 && std::signbit(d)))
                return false;
            str = 0;
            num = int64_t(d);
            return double(num) == d;
        }
        if (!v.isString())
            return false;
        str = v.bits;
        for (int i = 0; i < 4; ++i)
            if (strings[i] == str) {
                num = decoded[i];
                return true;
            }
        if (!mlir::intLiteralBits(str, &num))
            return false;
        strings[next] = str;
        decoded[next] = num;
        next = (next + 1) & 3;
        return true;
    }
};
// Descriptor: kernel, scalar count, list count, mutation bits (lists 0..2, vars 8..15),
// then all scalar slots followed by (list slot, minimum size) pairs.
inline uint64_t attempt(JitCtx* ctx, const uint64_t* p, uint64_t phase) {
    if (!ctx->isWarp || !ctx->sampledWarpClockUs || !ctx->sampledWarpDeadlineUs || !ctx->varSlotData ||
        p[1] > MaxVars || p[2] > MaxLists || xyo_list_storage_mode == 7 || ir::listContentEpochEnabled())
        return 0;
    // Bits 16..17 encode the optional one-based streaming sum slot. Only
    // that read-only path may borrow a list without making a private copy.
    const uint64_t streamSum = p[3] >> 16;
    if (streamSum && (p[1] != 2 || p[2] != 1 || streamSum > 2 || (p[3] & 0xffff) != 0x300))
        return 0;
    State s{};
    s.clock = ctx->sampledWarpClockUs;
    s.deadline = ctx->sampledWarpDeadlineUs;
    s.ticks = phase & 63;
    Decoder decode;
    Variable* vars[MaxVars]{};
    SList* lists[MaxLists]{};
    auto** slots = ctx->varSlotData;
    for (size_t i = 0; i < p[1]; ++i) {
        auto* v = vars[i] = slots[p[4 + i]];
        if (!v || v->isCloud || v->list) return 0;
        if (streamSum == i + 1 && v->value.isNumber()) {
            s.total = v->value.asNumberUnchecked();
        } else {
            if (!decode.read(v->value, s.num[i], s.str[i])) return 0;
            if (streamSum == i + 1) s.total = double(s.num[i]);
        }
        for (size_t j = 0; j < i; ++j)
            if (v == vars[j])
                return 0;
    }
    // No roots live across a call or handoff. Refill every active entry;
    // the generated leaf cannot allocate, enter another script or suspend.
    static thread_local std::unique_ptr<Cells[]> scratch;
    if (p[2] && !streamSum && !scratch)
        scratch.reset(new Cells[MaxLists]);
    for (size_t i = 0; i < p[2]; ++i) {
        auto* v = slots[p[4 + p[1] + 2 * i]];
        auto* l = lists[i] = v ? v->list : nullptr;
        if (!l || l->extra || !l->items || !l->len || l->len < p[5 + p[1] + 2 * i])
            return 0;
        if (streamSum) {
            s.stream = l->items;
            s.sizes[i] = l->len;
            continue;
        }
        if (l->len > MaxLength) return 0;
        for (size_t j = 0; j < i; ++j)
            if (lists[j] == l || lists[j]->items == l->items)
                return 0;
        s.sizes[i] = l->len;
        s.data[i] = &scratch[i];
        const int64_t max = p[3] & (1u << i) ? INT32_MAX : INT16_MAX;
        for (unsigned j = 0; j < l->len; ++j) {
            auto& n = scratch[i].num[j];
            if (!decode.read(l->items[j], n, scratch[i].str[j]) || n < 0 || n > max)
                return 0;
        }
    }
    auto end = reinterpret_cast<Kernel>(p[0])(&s);
    if (!end)
        return 0;
    for (size_t i = 0; i < p[2]; ++i)
        if (s.dirty[i]) {
            for (unsigned j = 0; j < lists[i]->len; ++j)
                lists[i]->items[j] = box(s.data[i]->num[j], s.data[i]->str[j]);
            if (s.tagged[i])
                lists[i]->numericOnly = false;
            lists[i]->monitorDirty = true;
        }
    for (size_t i = 0; i < p[1]; ++i)
        if (p[3] & (1u << (8 + i)))
            vars[i]->value = streamSum == i + 1 ? Value::num(s.total) : box(s.num[i], s.str[i]);
    return end - (phase & 63);
}

struct Range {
    int64_t lo = INT32_MIN, hi = INT32_MAX;
    bool even = false;
};
using Ranges = std::array<Range, MaxVars>;
struct Compiler {
    static constexpr Reg base = Reg::rdi, tag = Reg::rax, tmp = Reg::rdx, ticks = Reg::r13;
    static constexpr Reg locals[] = {Reg::r8, Reg::r9, Reg::r10, Reg::r11, Reg::r14};
    static constexpr Reg stack[] = {Reg::rcx, Reg::rsi, Reg::rbx, Reg::r12, Reg::r15};
    Emitter e;
    Label fail = e.newLabel();
    std::vector<Key> vars, lists;
    unsigned changed = 0, minSize[MaxRealLists]{}, nodes = 0, loops = 0, reads = 0, readMask = 0;
    unsigned cost = 0, proofs = 0, residues = 0, reductions = 0, divisibility = 0, modifiedVars = 0;
    unsigned quotients = 0, exactShifts = 0, streamSum = 0;
    bool hasWhile = false, hasModulo = false, hasRoundedDivision = false;
    // The binary64 emitter shares effect checking, but supplies its own
    // literal domain. Never admit floating operations in the integer emitter.
    bool (*realLiteral)(Op*) = nullptr;
    bool hasMathHelper = false;
    unsigned realOps = 0;
    // Root setvar expression can write directly into the variable's local
    // register instead of a scratch stack register; reads of the old value
    // are ordered before the first overwrite by directExprSafe().
    bool directDestValid = false;
    Reg directDest{};
    int directDestSlot = -1;
    Reg slotReg(unsigned k) const {
        return (k == 0 && directDestValid) ? directDest : stack[k];
    }
    static Key key(const Op& op) { return iregion::Compiler::key(op); }
    static Op* arg(const Op& op, size_t n = 0) { return iregion::Compiler::arg(op, n); }
    static unsigned slot(std::vector<Key>& keys, const Op& op) {
        const auto k = key(op);
        auto it = std::find(keys.begin(), keys.end(), k);
        if (it != keys.end())
            return it - keys.begin();
        keys.push_back(k);
        return keys.size() - 1;
    }
    static bool literal(Op* op, int64_t& n) {
        if (!op || op->name != "xyo.const" || !op->hasAttr("bits"))
            return false;
        Decoder d;
        uint64_t str;
        return d.read(Value{uint64_t(op->attrInt("bits"))}, n, str);
    }
    // Validate effects before lowering deferred expression trees. An SSA
    // read must not move past a store, branch or latch. A dead list lookup
    // cannot consume RNG: numeric inputs and canonical numeric strings
    // exclude the special list-index spellings, also in the binary64 version.
    bool scan(Block& b, unsigned depth, bool latch, bool condition = false) {
        if (depth >= MaxDepth || !b.args.empty() || b.ops.empty())
            return false;
        if (latch && !iregion::Compiler::hasLatch(b))
            return false;
        std::vector<Op*> available;
        for (auto* op : b.ops) {
            if (++nodes > 320)
                return false;
            for (auto v : op->operands)
                if (!v.op || std::find(available.begin(), available.end(), v.op) == available.end())
                    return false;
            const auto& n = op->name;
            if (condition && n == "xyo.condition")
                return op->operands.size() == 1 && op == b.lastOp();
            if (condition && op->resultTypes.empty())
                return false;
            if (n == "xyo.getvar" || n == "xyo.setvar") {
                if (slot(vars, *op) >= (realLiteral ? MaxRealVars : MaxVars))
                    return false;
            } else if (n == "xyo.list.ptr") {
                if (slot(lists, *op) >= (realLiteral ? MaxRealLists : MaxLists))
                    return false;
            } else if (n == "xyo.list.replace" || n == "xyo.list.item") {
                if (!arg(*op) || arg(*op)->name != "xyo.list.ptr")
                    return false;
                const auto mask = 1u << slot(lists, *arg(*op));
                if (n == "xyo.list.replace")
                    changed |= mask;
                else {
                    readMask |= mask;
                    ++reads;
                }
            } else if (n == "xyo.const") {
                int64_t k;
                if (realLiteral ? !realLiteral(op) : !literal(op, k))
                    return false;
            } else if (realLiteral && (n == "xyo.div" || n == "xyo.mathop")) {
                if (n == "xyo.mathop" &&
                    (!op->hasAttr("op") || op->attrInt("op") < 0 || op->attrInt("op") > 13))
                    return false;
                if (n == "xyo.mathop" && op->attrInt("op") >= 4) hasMathHelper = true;
                ++realOps;
            } else if (!realLiteral && (n == "xyo.mathop" || n == "xyo.round" || n == "xyo.div")) {
                if (n == "xyo.mathop" &&
                    (!op->hasAttr("op") || op->attrInt("op") < 0 || op->attrInt("op") > 2))
                    return false;
                if (n != "xyo.div" && arg(*op) && arg(*op)->name == "xyo.div" &&
                    (n == "xyo.round" || op->attrInt("op") != 0))
                    hasRoundedDivision = true;
            } else if (n == "xyo.mod") {
                hasModulo = true;
            } else if (n == "xyo.while") {
                if (!op->resultTypes.empty() || !op->operands.empty() || op->regions.size() != 2 ||
                    !op->attrInt("warp") || !scan(*op->region(0)->entry(), depth + 1, false, true) ||
                    !scan(*op->region(1)->entry(), depth + 1, true))
                    return false;
                hasWhile = true;
                ++loops;
            } else if (n == "xyo.repeat" || n == "xyo.if") {
                bool repeat = n == "xyo.repeat";
                if (!op->resultTypes.empty() || op->operands.size() != 1 ||
                    op->regions.size() != (repeat ? 1u : 2u) || (repeat && !op->attrInt("warp")))
                    return false;
                if (repeat)
                    ++loops;
                for (auto& r : op->regions)
                    if (!scan(*r->entry(), depth + 1, repeat))
                        return false;
            } else if (n == "xyo.loop_yield") {
                if (!latch || !op->attrInt("warp") || op != b.ops[b.ops.size() - 2])
                    return false;
            } else if (n == "xyo.yield")
                return op == b.lastOp() && op->operands.empty();
            else if (n != "xyo.add" && n != "xyo.sub" && n != "xyo.mul" && n != "xyo.mod" &&
                     n != "xyo.eq" && n != "xyo.gt" && n != "xyo.lt" && n != "xyo.bnot" &&
                     n != "xyo.band" && n != "xyo.bor" && n != "xyo.boolval")
                return false;
            if (op->resultTypes.empty())
                available.clear();
            else
                available.push_back(op);
        }
        return false;
    }
    // Within a straight line of unrolled lanes, a scalar's last constant
    // definition can satisfy both numeric and tagged reads. Publish it to
    // the private snapshot before control flow joins or a loop backedge.
    struct Constant { int64_t value; uint64_t str; };
    std::optional<Constant> pending[MaxVars];
    std::vector<bool> finalNumeric;
    std::vector<bool> tagDeferred;
    bool isNumericTagRhs(Op* rhs, const std::vector<bool>& facts) const {
        if (!rhs) return false;
        if (rhs->name == "xyo.getvar") {
            const int j = findVarSlot(*rhs);
            return j >= 0 && size_t(j) < facts.size() && facts[size_t(j)];
        }
        if (rhs->name == "xyo.list.item") return false;
        if (rhs->name == "xyo.const") {
            if (!rhs->hasAttr("bits")) return false;
            const Value v{uint64_t(rhs->attrInt("bits"))};
            if (!v.isString()) return true;
            SStr* s = v.asStrPtr();
            if (!s) return false;
            const double d = cast::toNumberOrNaN(v);
            return std::isfinite(d) && jsnum::toString16(d) == s->view();
        }
        return true;
    }
    int findVarSlot(const Op& op) const {
        const auto k = key(op);
        for (size_t i = 0; i < vars.size(); ++i)
            if (vars[i] == k) return int(i);
        return -1;
    }
    void removeDeferredSources(Block& b, bool& changed) {
        for (Op* op : b.ops) {
            if (op->name == "xyo.setvar") {
                Op* rhs = arg(*op);
                if (rhs && rhs->name == "xyo.getvar") {
                    const int src = findVarSlot(*rhs);
                    const int dst = findVarSlot(*op);
                    if (src >= 0 && size_t(src) < tagDeferred.size() &&
                        tagDeferred[size_t(src)] &&
                        (dst < 0 || size_t(dst) >= tagDeferred.size() ||
                         !tagDeferred[size_t(dst)])) {
                        tagDeferred[size_t(src)] = false;
                        changed = true;
                    }
                }
            } else if (op->name == "xyo.list.replace") {
                Op* v = arg(*op, 2);
                if (v && v->name == "xyo.getvar") {
                    const int src = findVarSlot(*v);
                    if (src >= 0 && size_t(src) < tagDeferred.size() &&
                        tagDeferred[size_t(src)]) {
                        tagDeferred[size_t(src)] = false;
                        changed = true;
                    }
                }
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) removeDeferredSources(*rb, changed);
        }
    }
    void computeTagDeferred(Block& b) {
        tagDeferred.assign(vars.size(), false);
        for (size_t i = 0; i < vars.size(); ++i) {
            if (i < finalNumeric.size() && finalNumeric[i] && i < 32 &&
                (modifiedVars & (1u << i)))
                tagDeferred[i] = true;
        }
        bool changed = true;
        while (changed) {
            changed = false;
            removeDeferredSources(b, changed);
        }
    }
    void propagateNumericFacts(Block& b, std::vector<bool>& facts) {
        for (Op* op : b.ops) {
            if (op->name == "xyo.setvar") {
                const int i = findVarSlot(*op);
                if (i >= 0) facts[size_t(i)] = isNumericTagRhs(arg(*op), facts);
            } else if (op->name == "xyo.if") {
                std::vector<bool> a = facts, c = facts;
                if (op->regions.size() > 0 && op->region(0))
                    propagateNumericFacts(*op->region(0)->entry(), a);
                if (op->regions.size() > 1 && op->region(1))
                    propagateNumericFacts(*op->region(1)->entry(), c);
                for (size_t i = 0; i < facts.size(); ++i)
                    facts[i] = a[i] && c[i];
            } else if (op->name == "xyo.repeat") {
                int64_t count = 0;
                if (literal(arg(*op), count) && count > 0 &&
                    op->regions.size() > 0 && op->region(0))
                    propagateNumericFacts(*op->region(0)->entry(), facts);
            } else if (op->name == "xyo.while") {
                std::vector<bool> after = facts;
                if (op->regions.size() > 1 && op->region(1))
                    propagateNumericFacts(*op->region(1)->entry(), after);
                for (size_t i = 0; i < facts.size(); ++i)
                    facts[i] = facts[i] && after[i];
            }
        }
    }
    bool skipTag(unsigned i) const {
        return i < tagDeferred.size() && tagDeferred[i];
    }
    bool defer(unsigned i, Op* rhs, Ranges& env) {
        int64_t a, b;
        uint64_t str = 0;
        if (literal(rhs, a)) {
            const Value v{uint64_t(rhs->attrInt("bits"))};
            if (v.isString()) str = v.bits;
        } else if (rhs && (rhs->name == "xyo.add" || rhs->name == "xyo.sub") &&
                   singleton(arg(*rhs), env, a) && singleton(arg(*rhs, 1), env, b)) {
            a += rhs->name == "xyo.add" ? b : -b;
            if (a < INT32_MIN || a > INT32_MAX) return false;
        } else return false;
        pending[i] = Constant{a, str};
        env[i] = {a, a};
        return true;
    }
    void flushConstants() {
        for (unsigned i = 0; i < vars.size(); ++i) {
            if (!pending[i]) continue;
            e.movImm(tmp, pending[i]->value);
            put(i, tmp);
            if (!skipTag(i)) {
                e.movImm(tag, std::bit_cast<int64_t>(pending[i]->str));
                e.movRM(base, offsetof(State, str) + 8 * i, tag);
            }
            pending[i].reset();
        }
    }
    void get(unsigned i, Reg r) {
        if (pending[i])
            e.movImm(r, pending[i]->value);
        else if (i < std::size(locals))
            e.movRR(r, locals[i]);
        else
            e.movMR(r, base, offsetof(State, num) + 8 * i);
    }
    void put(unsigned i, Reg r) {
        if (i < std::size(locals))
            e.movRR(locals[i], r);
        else
            e.movRM(base, offsetof(State, num) + 8 * i, r);
    }
    void poll() {
        auto ok = e.newLabel();
        e.addImm(ticks, 1);
        e.testImm(ticks, 63);
        e.jcc(Cond::ne, ok);
        e.cmpImm(ticks, TrialLimit);
        e.jcc(Cond::ge, fail);
        e.movMR(tmp, base, offsetof(State, clock));
        e.movMR(tag, base, offsetof(State, deadline));
        e.movMR(tmp, tmp, 0);
        e.movMR(tag, tag, 0);
        e.cmpRR(tmp, tag);
        e.jcc(Cond::g, fail);
        e.bind(ok);
    }
    // Offset proof is against the actual list length at each entry. For a
    // dynamic access use the unsigned test to cover both ends of the array.
    void index(unsigned l, Reg r, Range a) {
        e.subImm(r, 1);
        if (a.lo > 0 && a.hi <= MaxLength)
            minSize[l] = std::max(minSize[l], unsigned(a.hi));
        else {
            e.movMR(tmp, base, offsetof(State, sizes) + 8 * l);
            e.cmpRR(r, tmp);
            e.jcc(Cond::ae, fail);
        }
    }
    // When there are fewer live variables than local registers, pin the
    // snapshot bases in the remaining ones. They cannot move in the leaf.
    Reg data(unsigned l) {
        const size_t i = vars.size() + l;
        if (i < std::size(locals))
            return locals[i];
        e.movMR(tmp, base, offsetof(State, data) + 8 * l);
        return tmp;
    }
    struct Address {
        Reg index;
        int32_t disp;
    };
    bool address(unsigned l, Op* op, unsigned k, const Ranges& env, Address& a) {
        // [list + iv*8 + (offset-1)*8]. The proof must include both the
        // Scratch one-based offset and the entire live-in interval of iv.
        int64_t offset = 0;
        auto* x = op;
        if (op && (op->name == "xyo.add" || op->name == "xyo.sub") && literal(arg(*op, 1), offset)) {
            if (op->name == "xyo.sub")
                offset = -offset;
            x = arg(*op);
        }
        if (x && x->name == "xyo.getvar") {
            unsigned i = slot(vars, *x);
            if (!pending[i] && i < std::size(locals) && env[i].lo + offset >= 1 && env[i].hi + offset <= MaxLength &&
                offset >= -MaxLength && offset <= MaxLength) {
                minSize[l] = std::max(minSize[l], unsigned(env[i].hi + offset));
                a = {locals[i], int32_t(8 * (offset - 1))};
                return true;
            }
        }
        Range idx;
        if (!expr(op, k, env, idx))
            return false;
        const Reg r = slotReg(k);
        index(l, r, idx);
        a = {r, 0};
        return true;
    }
    // A modular product may exceed the i32 box without rounding in binary64.
    // Keep it wide until the remainder. If the certificate is unavailable
    // the ordinary guarded expression path still checks every intermediate.
    bool residue(Op& op, Reg r, const Ranges& env, Range& out) {
#if defined(XYO_SAIKYO) && XYO_SAIKYO
        if (const char* s = std::getenv("XYO_SAIKYO"); s && *s == '0')
            return false;
        int64_t d, scale = 1, bias = 0;
        if (!literal(arg(op, 1), d) || d <= 0)
            return false;
        auto* x = arg(op);
        if (x && x->name == "xyo.add") {
            if (!literal(arg(*x, 1), bias))
                return false;
            x = arg(*x);
        }
        if (x && x->name == "xyo.mul") {
            if (!literal(arg(*x, 1), scale))
                return false;
            x = arg(*x);
        }
        if (!x || x->name != "xyo.getvar")
            return false;
        unsigned i = slot(vars, *x);
        const auto in = env[i];
        // The ordinary lowering already emits at most two subtractions.
        if (scale == 1 && in.hi + bias < 3 * d)
            return false;
        auto p = jit::saikyo::proveResidue({std::max<int64_t>(0, in.lo), in.hi}, {scale, scale},
                                           {bias, bias}, d);
        if (!p)
            return false;
        get(i, r);
        if (in.lo < 0) {
            e.testRR(r, r);
            e.jcc(Cond::s, fail);
        }
        if (scale != 1) {
            e.movImm(tmp, scale);
            e.imulRR(r, tmp);
        }
        if (bias)
            e.addImm(r, int32_t(bias));
        if (!p->reciprocal) {
            e.andImm(r, int32_t(d - 1));
        } else {
            // rax:rdx is scratch; the original dividend stays in r.
            e.movImm64(tag, std::bit_cast<int64_t>(p->reciprocal));
            e.mulReg(r);
            e.shrImm(tmp, p->shift);
            if (d <= INT32_MAX)
                e.imulImm(tmp, tmp, int32_t(d));
            else {
                e.movImm(tag, d);
                e.imulRR(tmp, tag);
            }
            e.subRR(r, tmp);
        }
        out = {p->residue.lo, p->residue.hi};
        ++residues;
        return true;
#else
        return false;
#endif
    }
    // Lower a rounded quotient as a single op, not as a truncated division
    // followed by rounding. Bare division needs an exact divisibility guard.
    bool quotient(Op& op, unsigned k, const Ranges& env, Range& out) {
        const bool exact = op.name == "xyo.div";
        auto* div = exact ? &op : arg(op);
        int64_t d;
        if (!div || div->name != "xyo.div" || !literal(arg(*div, 1), d) || d <= 0)
            return false;
        Range n;
        if (!expr(arg(*div), k, env, n))
            return false;
        const Reg r = slotReg(k);
        if (exact) {
            // A scaled integer divided by 2^p is exactly representable; the
            // low bits must all be zero to retain the integer representation.
            if (!hasModulo || !hasWhile || !std::has_single_bit(uint64_t(d)))
                return false;
            if (!(n.even && d == 2)) {
                e.testImm(r, int32_t(d - 1));
                e.jcc(Cond::ne, fail);
            }
            e.sarImm(r, std::countr_zero(uint64_t(d)));
            out = {n.lo / d, n.hi / d};
            ++exactShifts;
            return true;
        }
#if defined(XYO_SAIKYO) && XYO_SAIKYO
        if (const char* s = std::getenv("XYO_SAIKYO"); s && *s == '0')
            return false;
        using Mode = jit::saikyo::Rounding;
        const auto mode = op.name == "xyo.round" ? Mode::Nearest :
                          op.attrInt("op") == 1 ? Mode::Floor : Mode::Ceil;
        const auto p = jit::saikyo::proveQuotient({std::max<int64_t>(0, n.lo), n.hi}, d, mode);
        if (!p)
            return false;
        if (n.lo < 0) {
            e.testRR(r, r);
            e.jcc(Cond::s, fail);
        }
        if (p->bias) e.addImm(r, int32_t(p->bias));
        if (p->reciprocal) {
            e.movImm64(tag, std::bit_cast<int64_t>(p->reciprocal));
            e.mulReg(r);
            e.movRR(r, tmp);
        }
        if (p->shift) e.shrImm(r, p->shift);
        out = {p->quotient.lo, p->quotient.hi};
        ++quotients;
        return true;
#else
        return false;
#endif
    }
    bool containsVar(Op* op, unsigned i) const {
        if (!op) return false;
        if (op->name == "xyo.getvar")
            return findVarSlot(*op) == int(i);
        for (const auto& v : op->operands)
            if (containsVar(v.op, i)) return true;
        return false;
    }
    bool directExprSafe(Op* op, unsigned i) const {
        if (!op) return false;
        const auto& n = op->name;
        if (n == "xyo.getvar" || n == "xyo.const") return true;
        if (n == "xyo.mathop") {
            if (op->operands.empty() || !op->hasAttr("op") ||
                op->attrInt("op") != 0)
                return false;
            return directExprSafe(op->operands[0].op, i);
        }
        if (n == "xyo.div") {
            Op* num = arg(*op);
            return num && directExprSafe(num, i);
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul") {
            Op* left = arg(*op);
            Op* right = arg(*op, 1);
            if (!left || !right) return false;
            const bool leftReadOnlyDest =
                left->name == "xyo.getvar" &&
                findVarSlot(*left) == int(i);
            if (!leftReadOnlyDest && containsVar(right, i)) return false;
            return directExprSafe(left, i);
        }
        return false;
    }
    bool expr(Op* op, unsigned k, const Ranges& env, Range& out, bool copy = false) {
        if (!op || k >= std::size(stack) || ++cost > 1500)
            return false;
        Reg r = slotReg(k);
        const auto& n = op->name;
        if (n == "xyo.getvar") {
            unsigned i = slot(vars, *op);
            get(i, r);
            out = env[i];
            if (copy) {
                if (pending[i]) e.movImm(tag, std::bit_cast<int64_t>(pending[i]->str));
                else e.movMR(tag, base, offsetof(State, str) + 8 * i);
            }
            return true;
        }
        if (n == "xyo.const") {
            int64_t v;
            if (!literal(op, v))
                return false;
            out = {v, v};
            e.movImm(r, v);
            if (copy) {
                Value c{uint64_t(op->attrInt("bits"))};
                e.movImm(tag, c.isString() ? c.bits : 0);
            }
            return true;
        }
        if (n == "xyo.list.item") {
            unsigned l = slot(lists, *arg(*op));
            Address a;
            if (!address(l, arg(*op, 1), k, env, a))
                return false;
            const Reg ptr = data(l);
            if (copy)
                e.movMRIdx(tag, ptr, a.index, int32_t(offsetof(Cells, str)) + a.disp);
            e.movMRIdx(r, ptr, a.index, a.disp);
            out = {0, changed & (1u << l) ? INT32_MAX : INT16_MAX};
            return true;
        }
        if (n == "xyo.mathop" && op->attrInt("op") == 0) {
            Range a;
            if (!expr(arg(*op), k, env, a)) return false;
            if (a.hi < 0) {
                e.neg(r);
            } else if (a.lo < 0) {
                e.movRR(tmp, r);
                e.neg(tmp);
                e.cmovcc(Cond::ns, r, tmp);
            }
            if (a.lo == INT32_MIN) {
                e.cmpImm(r, INT32_MAX);
                e.jcc(Cond::a, fail);
            }
            out = {std::max<int64_t>({a.lo, -a.hi, 0}),
                   std::min<int64_t>(INT32_MAX, std::max(-a.lo, a.hi))};
            if (copy) e.xorRR(tag, tag);
            return out.lo <= out.hi;
        }
        if (n == "xyo.mathop" || n == "xyo.round" || n == "xyo.div") {
            if (!quotient(*op, k, env, out)) return false;
            if (copy) e.xorRR(tag, tag);
            return true;
        }
        if (n == "xyo.mod" && residue(*op, r, env, out)) {
            if (copy)
                e.xorRR(tag, tag);
            return true;
        }
        if (k + 1 >= std::size(stack))
            return false;
        Reg b = stack[k + 1];
        Range x, y;
        if (!expr(arg(*op), k, env, x))
            return false;
        int64_t imm = 0;
        bool immediate = (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul") &&
                         arg(*op, 1) && singleton(arg(*op, 1), env, imm) &&
                         imm >= INT32_MIN && imm <= INT32_MAX;
        if (immediate)
            y = {imm, imm};
        else if (!expr(arg(*op, 1), k + 1, env, y))
            return false;
        bool checked32 = false;
        if (n == "xyo.add") {
            out = {x.lo + y.lo, x.hi + y.hi};
            if (out.lo < INT32_MIN || out.hi > INT32_MAX) {
                if (immediate) {
                    if (imm) e.addImm32(r, int32_t(imm));
                } else {
                    e.addRR32(r, b);
                }
                if (!immediate || imm) {
                    e.jcc(Cond::o, fail);
                    e.movsxd(r, r);
                    checked32 = true;
                }
            } else if (immediate) {
                if (imm)
                    e.addImm(r, int32_t(imm));
            } else
                e.addRR(r, b);
        } else if (n == "xyo.sub") {
            out = {x.lo - y.hi, x.hi - y.lo};
            if (out.lo < INT32_MIN || out.hi > INT32_MAX) {
                if (immediate) {
                    if (imm) e.subImm32(r, int32_t(imm));
                } else {
                    e.subRR32(r, b);
                }
                if (!immediate || imm) {
                    e.jcc(Cond::o, fail);
                    e.movsxd(r, r);
                    checked32 = true;
                }
            } else if (immediate) {
                if (imm)
                    e.subImm(r, int32_t(imm));
            } else
                e.subRR(r, b);
        } else if (n == "xyo.mul") {
            // Preserve Scratch's signed zero: a negative value times zero is
            // -0, which this integer kernel cannot represent. A negative
            // operand is safe when the other range excludes zero; both
            // operands are exact i32, so the product fits signed i64.
            if (x.lo < 0 && y.lo <= 0 && y.hi >= 0) {
                e.testRR(r, r);
                e.jcc(Cond::s, fail);
            }
            if (y.lo < 0 && x.lo <= 0 && x.hi >= 0) {
                e.testRR(b, b);
                e.jcc(Cond::s, fail);
            }
            const int64_t p1 = x.lo * y.lo;
            const int64_t p2 = x.lo * y.hi;
            const int64_t p3 = x.hi * y.lo;
            const int64_t p4 = x.hi * y.hi;
            out = {std::min({p1, p2, p3, p4}), std::max({p1, p2, p3, p4})};
            if (out.lo < INT32_MIN || out.hi > INT32_MAX) {
                if (immediate)
                    e.imulImm32(r, r, int32_t(imm));
                else
                    e.imulRR32(r, b);
                e.jcc(Cond::o, fail);
                e.movsxd(r, r);
                checked32 = true;
            } else if (immediate)
                e.imulImm(r, r, int32_t(imm));
            else
                e.imulRR(r, b);
        } else if (n == "xyo.mod") {
            if (y.lo <= 0) {
                e.testRR(b, b);
                e.jcc(Cond::le, fail);
            }
            if (y.hi <= 0)
                return false;
            if (x.lo < 0) {
                e.testRR(r, r);
                e.jcc(Cond::s, fail);
            }
            if (y.lo == y.hi && x.hi < 3 * y.lo) {
                int64_t certain = std::max<int64_t>(0, x.lo) / y.lo;
                if (certain)
                    e.subImm(r, int32_t(certain * y.lo));
                for (int64_t j = certain; j < x.hi / y.lo; ++j) {
                    e.lea(tmp, r, -int32_t(y.lo));
                    e.cmpRR(r, b);
                    e.cmovcc(Cond::ge, r, tmp);
                }
            } else {
                e.movRR(tag, r);
                e.xorRR(tmp, tmp);
                e.divReg(b);
                e.movRR(r, tmp);
            }
            out = {0, y.hi - 1};
        } else
            return false;
        if (out.lo < INT32_MIN || out.hi > INT32_MAX) {
            if (!checked32) {
                e.movsxd(tmp, r);
                e.cmpRR(tmp, r);
                e.jcc(Cond::ne, fail);
            }
            out.lo = std::max<int64_t>(out.lo, INT32_MIN);
            out.hi = std::min<int64_t>(out.hi, INT32_MAX);
            if (out.lo > out.hi)
                return false;
        }
        if (copy)
            e.xorRR(tag, tag);
        return true;
    }
    // For an equality test there is no reason to materialize the remainder.
    // The range at this exact use (not the head, nor just the first trip)
    // must prove a safe index for every possible divisor.
    bool divisible(Op& op, const Ranges& env, bool when, Label dest) {
#if defined(XYO_SAIKYO) && XYO_SAIKYO
        auto *mod = arg(op), *zero = arg(op, 1);
        if (zero && zero->name == "xyo.mod") std::swap(mod, zero);
        int64_t z;
        if (!mod || mod->name != "xyo.mod" || !literal(zero, z) || z != 0) return false;
        auto *n = arg(*mod), *d = arg(*mod, 1);
        if (!n || !d || n->name != "xyo.getvar" || d->name != "xyo.getvar") return false;
        const unsigned i = slot(vars, *n), j = slot(vars, *d);
        const Range x = env[i], y = env[j];
        if (y.lo < 1 || y.lo == y.hi) return false;
        if (const char* s = std::getenv("XYO_SAIKYO"); s && *s == '0') return false;
        auto* table = jit::saikyo::proveDivisibility({std::max<int64_t>(0, x.lo), x.hi}, {y.lo, y.hi});
        if (!table) return false;
        Reg r = stack[0], index = stack[1];
        get(i, r);
        if (x.lo < 0) {
            e.testRR(r, r);
            e.jcc(Cond::s, fail);
        }
        if (j < std::size(locals)) index = locals[j];
        else get(j, index);
        e.movImm64(tag, reinterpret_cast<int64_t>(table));
        e.movMRIdx(tmp, tag, index, 0);
        e.imulRR(r, tmp);
        e.subImm(tmp, 1);
        e.cmpRR(r, tmp);
        e.jcc(when ? Cond::be : Cond::a, dest);
        ++divisibility;
        return true;
#else
        return false;
#endif
    }
    bool branch(Op* op, const Ranges& env, bool when, Label dest) {
        if (!op || ++cost > 1500)
            return false;
        const auto& n = op->name;
        if (n == "xyo.eq" && divisible(*op, env, when, dest))
            return true;
        if (n == "xyo.bnot")
            return branch(arg(*op), env, !when, dest);
        if (n == "xyo.eq") {
            auto tryParity = [&](Op* modOp, Op* zero) {
                if (!modOp || modOp->name != "xyo.mod" || !zero) return false;
                int64_t z = 0, d = 0;
                if (!literal(zero, z) || z != 0) return false;
                if (!literal(arg(*modOp, 1), d) || d != 2) return false;
                Op* nvar = arg(*modOp);
                if (!nvar || nvar->name != "xyo.getvar") return false;
                const int i = findVarSlot(*nvar);
                if (i < 0 || size_t(i) >= std::size(locals) ||
                    pending[size_t(i)])
                    return false;
                e.testImm(locals[size_t(i)], 1);
                e.jcc(when ? Cond::e : Cond::ne, dest);
                return true;
            };
            if (tryParity(arg(*op), arg(*op, 1)) ||
                tryParity(arg(*op, 1), arg(*op)))
                return true;
        }
        if (n == "xyo.bor" || n == "xyo.band") {
            bool shortCircuit = n == "xyo.bor";
            auto skip = e.newLabel();
            if (!branch(arg(*op), env, shortCircuit, shortCircuit == when ? dest : skip) ||
                !branch(arg(*op, 1), env, when, dest))
                return false;
            e.bind(skip);
            return true;
        }
        Range x, y;
        Op* lhs = arg(*op);
        Reg lhsReg = stack[0];
        if (lhs && lhs->name == "xyo.getvar") {
            const int i = findVarSlot(*lhs);
            if (i >= 0 && size_t(i) < std::size(locals) && !pending[size_t(i)])
                lhsReg = locals[size_t(i)];
            else if (!expr(lhs, 0, env, x))
                return false;
            else
                lhsReg = stack[0];
            if (lhsReg != stack[0] && env[size_t(i)].lo == env[size_t(i)].hi)
                x = env[size_t(i)];
            else if (lhsReg != stack[0])
                x = env[size_t(i)];
        } else if (!expr(lhs, 0, env, x))
            return false;
        int64_t imm = 0;
        const bool immediate = arg(*op, 1) && singleton(arg(*op, 1), env, imm) &&
                               imm >= INT32_MIN && imm <= INT32_MAX;
        if (immediate) {
            y = {imm, imm};
            e.cmpImm(lhsReg, int32_t(imm));
        } else {
            if (!expr(arg(*op, 1), 1, env, y))
                return false;
            e.cmpRR(lhsReg, stack[1]);
        }
        if (n == "xyo.eq")
            e.jcc(when ? Cond::e : Cond::ne, dest);
        else if (n == "xyo.gt")
            e.jcc(when ? Cond::g : Cond::le, dest);
        else if (n == "xyo.lt")
            e.jcc(when ? Cond::l : Cond::ge, dest);
        else
            return false;
        return true;
    }
    unsigned writes(Block& b) {
        unsigned mask = 0;
        for (auto* op : b.ops) {
            if (op->name == "xyo.setvar")
                mask |= 1u << slot(vars, *op);
            for (auto& r : op->regions)
                mask |= writes(*r->entry());
        }
        return mask;
    }
    static void forget(Ranges& env, unsigned mask) {
        for (unsigned i = 0; i < MaxVars; ++i)
            if (mask & (1u << i))
                env[i] = {};
    }
    // Find a necessary guard, never a sufficient one. For example, false
    // (A || B) implies false A. Taking false (A && B) would be unsound.
    static Op* requiredUpper(Op* op, bool truth = true) {
        while (op) {
            const auto& n = op->name;
            if (n == "xyo.bnot")
                truth = !truth;
            else if (n != (truth ? "xyo.band" : "xyo.bor"))
                return !truth && n == "xyo.gt" ? op : nullptr;
            op = arg(*op);
        }
        return nullptr;
    }
    // Project only variables with a single direct write and no other write
    // anywhere in the loop. The rest of the state may depend on list data.
    void induction(Block& body, Range trips, const Ranges& entry, Ranges& inside,
                   Op* condition = nullptr, Ranges* head = nullptr) {
#if defined(XYO_SAIKYO) && XYO_SAIKYO
        if (const char* s = std::getenv("XYO_SAIKYO"); s && *s == '0')
            return;
        using Test = jit::saikyo::InductionTest;
        Test test = Test::Trips;
        Op* tested = nullptr;
        if (condition) {
            auto* guard = requiredUpper(condition);
            if (!guard || !arg(*guard) || !arg(*guard, 1))
                return;
            tested = arg(*guard);
            test = Test::AtMost;
            if (tested->name == "xyo.mul") {
                auto* x = arg(*tested);
                auto* y = arg(*tested, 1);
                if (!x || !y || x->name != "xyo.getvar" || y->name != "xyo.getvar" ||
                    key(*x) != key(*y))
                    return;
                tested = x;
                test = Test::SquareAtMost;
            }
            if (tested->name != "xyo.getvar")
                return;
            auto* rhs = arg(*guard, 1);
            int64_t lit;
            if (literal(rhs, lit))
                trips = {lit, lit};
            else if (rhs->name == "xyo.getvar")
                trips = inside[slot(vars, *rhs)];
            else
                return;
        } else {
            if (trips.hi <= 0)
                return;
            trips.lo = std::max<int64_t>(trips.lo, 0);
        }
        unsigned seen = 0, multiple = 0;
        for (auto* op : body.ops) {
            if (op->name == "xyo.setvar") {
                unsigned m = 1u << slot(vars, *op);
                multiple |= m & seen;
                seen |= m;
            }
            for (auto& r : op->regions)
                multiple |= writes(*r->entry());
        }
        for (auto* op : body.ops)
            if (op->name == "xyo.setvar") {
                unsigned i = slot(vars, *op);
                auto* add = arg(*op);
                if ((multiple & (1u << i)) || !add || add->name != "xyo.add" ||
                    (tested && key(*op) != key(*tested)))
                    continue;
                auto* x = arg(*add);
                auto* y = arg(*add, 1);
                if (!x || !y || x->name != "xyo.getvar" || key(*x) != key(*op))
                    continue;
                Range step;
                int64_t v;
                if (literal(y, v))
                    step = {v, v};
                else if (y->name == "xyo.getvar") {
                    const unsigned j = slot(vars, *y);
                    if ((seen | multiple) & (1u << j))
                        continue;
                    step = entry[j];
                } else
                    continue;
                const auto proof = jit::saikyo::proveInduction(
                    {entry[i].lo, entry[i].hi}, {step.lo, step.hi}, {trips.lo, trips.hi}, test);
                if (!proof || !proof->body || proof->head.lo < INT32_MIN || proof->head.hi > INT32_MAX)
                    continue;
                inside[i] = {proof->body->lo, proof->body->hi};
                if (head)
                    (*head)[i] = {proof->head.lo, proof->head.hi};
                ++proofs;
            }
#endif
    }
    // Short counted loops can expose a different constant counter in each
    // lane. Fold comparisons of exact scalar values only, never list reads.
    bool singleton(Op* op, const Ranges& env, int64_t& value) {
        if (!op || op->name != "xyo.getvar")
            return literal(op, value);
        const auto range = env[slot(vars, *op)];
        value = range.lo;
        return range.lo == range.hi;
    }
    std::optional<bool> knownCondition(Op* op, const Ranges& env, unsigned budget = 6) {
        if (!op || !budget)
            return {};
        const auto& n = op->name;
        if (n == "xyo.bnot" || n == "xyo.bor" || n == "xyo.band") {
            auto x = knownCondition(arg(*op), env, budget - 1);
            if (!x)
                return {};
            if (n == "xyo.bnot")
                return !*x;
            if (*x == (n == "xyo.bor"))
                return *x;
            return knownCondition(arg(*op, 1), env, budget - 1);
        }
        int64_t x, y;
        if (!singleton(arg(*op), env, x) || !singleton(arg(*op, 1), env, y))
            return {};
        if (n == "xyo.eq")
            return x == y;
        if (n == "xyo.gt")
            return x > y;
        if (n == "xyo.lt")
            return x < y;
        return {};
    }
    struct Stream {
        Op* index;
        unsigned list;
        int64_t delta;
        unsigned extent;
    };
    struct Reduction {
        unsigned sum, iv;
        int64_t advance;
        Range sumOut, ivOut;
        Stream inputs[2];
    };
    // Prove a constant difference between consecutive one-based indices.
    // Check the source expression's *intermediates* as well as the address;
    // an algebraically cancelling, but rounded, expression is not affine.
    bool linear(Op* op, const Ranges& env, unsigned iv, unsigned sum, int64_t step, Range& span,
                int64_t& delta, unsigned& budget) {
        if (!op || !budget)
            return false;
        --budget;
        int64_t c;
        if (literal(op, c)) {
            span = {c, c};
            delta = 0;
        } else if (op->name == "xyo.getvar") {
            const unsigned i = slot(vars, *op);
            if (i == sum)
                return false;
            span = env[i];
            delta = i == iv ? step : 0;
        } else {
            const auto& n = op->name;
            if (n != "xyo.add" && n != "xyo.sub" && n != "xyo.mul")
                return false;
            Range a, b;
            int64_t da, db;
            if (!linear(arg(*op), env, iv, sum, step, a, da, budget) ||
                !linear(arg(*op, 1), env, iv, sum, step, b, db, budget))
                return false;
            if (n == "xyo.add") {
                span = {a.lo + b.lo, a.hi + b.hi};
                delta = da + db;
            } else if (n == "xyo.sub") {
                span = {a.lo - b.hi, a.hi - b.lo};
                delta = da - db;
            } else {
                if (a.lo < 0 || b.lo < 0 || (da && db))
                    return false;
                if ((da && b.lo != b.hi) || (db && a.lo != a.hi))
                    return false;
                span = {a.lo * b.lo, a.hi * b.hi};
                delta = da * b.lo + db * a.lo;
            }
        }
        return span.lo >= INT32_MIN && span.hi <= INT32_MAX && delta >= INT32_MIN && delta <= INT32_MAX;
    }
    // A reduction can consume two distinct streams, the same stream twice,
    // or an invariant element. Never reuse data between loop invocations.
    std::optional<Reduction> planReduction(Block& body, Range trips, const Ranges& entry) {
#if defined(XYO_SAIKYO) && XYO_SAIKYO
        if (trips.lo != trips.hi || trips.lo < 5 || trips.hi > 65536)
            return {};
        if (const char* flag = std::getenv("XYO_SAIKYO"); flag && *flag == '0')
            return {};
        Op *acc = nullptr, *inc = nullptr;
        for (auto* op : body.ops) {
            if (op->name == "xyo.setvar") {
                if (!acc)
                    acc = op;
                else if (!inc)
                    inc = op;
                else
                    return {};
            } else if (op->resultTypes.empty() && op->name != "xyo.loop_yield" &&
                       op->name != "xyo.yield")
                return {};
        }
        if (!inc || key(*acc) == key(*inc))
            return {};
        for (auto* set : {acc, inc}) {
            auto* update = arg(*set);
            if (!update || update->name != "xyo.add" || !arg(*update) ||
                arg(*update)->name != "xyo.getvar" || key(*arg(*update)) != key(*set))
                return {};
        }
        auto* mul = arg(*arg(*acc), 1);
        int64_t step;
        if (!mul || mul->name != "xyo.mul" || !literal(arg(*arg(*inc), 1), step))
            return {};
        Reduction r{};
        r.sum = slot(vars, *acc);
        r.iv = slot(vars, *inc);
        const auto initial = entry[r.iv], sum = entry[r.sum];
        using namespace jit::saikyo;
        const auto counter = proveInduction({initial.lo, initial.hi}, {step, step},
                                            {trips.lo, trips.hi}, InductionTest::Trips);
        if (!counter || !counter->body || counter->head.lo < INT32_MIN || counter->head.hi > INT32_MAX)
            return {};
        auto inside = entry;
        inside[r.iv] = {counter->body->lo, counter->body->hi};
        r.ivOut = {counter->exit.lo, counter->exit.hi};
        r.advance = step * trips.lo;
        for (unsigned j = 0; j < 2; ++j) {
            auto* read = arg(*mul, j);
            if (!read || read->name != "xyo.list.item")
                return {};
            auto& s = r.inputs[j];
            s.list = slot(lists, *arg(*read));
            if (changed & (1u << s.list))
                return {}; // read-only inputs were checked against INT16_MAX
            s.index = arg(*read, 1);
            Range span;
            unsigned budget = 32;
            if (!linear(s.index, inside, r.iv, r.sum, step, span, s.delta, budget) || span.lo < 1 ||
                span.hi > MaxLength || s.delta < -MaxLength || s.delta > MaxLength)
                return {};
            s.extent = unsigned(span.hi);
        }
        const auto out =
            proveProductSum({sum.lo, sum.hi}, {0, INT16_MAX}, {0, INT16_MAX}, {trips.lo, trips.hi});
        if (!out)
            return {};
        r.sumOut = {out->lo, std::min<int64_t>(INT32_MAX, out->hi)};
        return r;
#else
        return {};
#endif
    }
    bool emitReduction(const Reduction& r, int64_t count, Ranges& env, unsigned depth) {
        // The second index calculation may use the entire expression stack.
        const int spill = offsetof(State, count) + 8 * depth;
        for (unsigned j = 0; j < 2; ++j) {
            const auto& s = r.inputs[j];
            minSize[s.list] = std::max(minSize[s.list], s.extent);
            Range first;
            if (!expr(s.index, 0, env, first))
                return false;
            e.shlImm(stack[0], 3);
            e.addRR(stack[0], data(s.list));
            if (j == 0)
                e.movRM(base, spill, stack[0]);
        }
        const Reg p = Reg::r15, q = Reg::r12, n = Reg::rbx, acc = Reg::rsi, v = Reg::rcx;
        e.movRR(q, stack[0]);
        e.movMR(p, base, spill);
        get(r.sum, acc);
        e.movImm(n, count);
        auto head = e.newLabel();
        e.bind(head);
        e.movMR(v, p, -8);
        e.movMR(tmp, q, -8);
        e.imulRR(v, tmp);
        e.addRR(acc, v);
        if (r.inputs[0].delta)
            e.addImm(p, int32_t(8 * r.inputs[0].delta));
        if (r.inputs[1].delta)
            e.addImm(q, int32_t(8 * r.inputs[1].delta));
        poll();
        e.subImm(n, 1);
        e.jcc(Cond::ne, head);
        // Every prefix is exact in binary64. Narrow to the host's scalar
        // domain only on exit; a miss discards the entire speculative state.
        e.cmpImm(acc, INT32_MAX);
        e.jcc(Cond::g, fail);
        put(r.sum, acc);
        get(r.iv, v);
        e.movImm(tmp, r.advance);
        e.addRR(v, tmp);
        put(r.iv, v);
        for (unsigned i : {r.sum, r.iv})
            e.movImm32Mem(base, offsetof(State, str) + 8 * i, 0);
        env[r.iv] = r.ivOut;
        env[r.sum] = r.sumOut;
        ++reductions;
        return true;
    }
    // Propagate simple equality-to-zero modulo facts into both if arms.
    // Evaluating x % d (positive d) rejects negative x, so successful arms
    // also know x >= 0. For d=2 the true arm is even and the false arm odd.
    void applyBranchFacts(Op* cond, Ranges& trueEnv, Ranges& falseEnv) const {
        bool invert = false;
        while (cond && cond->name == "xyo.bnot") {
            invert = !invert;
            cond = arg(*cond);
        }
        if (!cond || cond->name != "xyo.eq") return;
        auto trySide = [&](Op* modOp, Op* zero) {
            if (!modOp || modOp->name != "xyo.mod" || !zero) return false;
            int64_t z = 0, d = 0;
            if (!literal(zero, z) || z != 0) return false;
            if (!literal(arg(*modOp, 1), d) || d <= 0) return false;
            Op* n = arg(*modOp);
            if (!n || n->name != "xyo.getvar") return false;
            const int i = findVarSlot(*n);
            if (i < 0) return false;
            if (d == 2) {
                // The parity branch tests the low bit directly, so it also
                // accepts negative integers; only the even/odd fact is known.
                if (!invert) {
                    trueEnv[size_t(i)].even = true;
                    falseEnv[size_t(i)].even = false;
                } else {
                    trueEnv[size_t(i)].even = false;
                    falseEnv[size_t(i)].even = true;
                }
            } else {
                // Evaluating x % d (d > 0, d != 2) rejects x < 0.
                trueEnv[size_t(i)].lo =
                    std::max<int64_t>(trueEnv[size_t(i)].lo, 0);
                falseEnv[size_t(i)].lo =
                    std::max<int64_t>(falseEnv[size_t(i)].lo, 0);
            }
            return true;
        };
        if (!trySide(arg(*cond), arg(*cond, 1)))
            trySide(arg(*cond, 1), arg(*cond));
    }
    bool block(Block& body, Ranges& env, unsigned depth) {
        for (auto* op : body.ops) {
            const auto& n = op->name;
            if (n == "xyo.setvar") {
                unsigned i = slot(vars, *op);
                Op* rhs = arg(*op);
                if (defer(i, rhs, env)) continue;
                if (rhs && (rhs->name == "xyo.add" || rhs->name == "xyo.sub") &&
                    i < std::size(locals) && !pending[i] && arg(*rhs, 0) &&
                    arg(*rhs, 0)->name == "xyo.getvar" &&
                    slot(vars, *arg(*rhs, 0)) == i) {
                    int64_t imm = 0;
                    if (singleton(arg(*rhs, 1), env, imm) &&
                        imm >= INT32_MIN && imm <= INT32_MAX) {
                        const int64_t delta = rhs->name == "xyo.add" ? imm : -imm;
                        if (delta >= INT32_MIN && delta <= INT32_MAX) {
                            if (env[i].lo + delta >= INT32_MIN &&
                                env[i].hi + delta <= INT32_MAX) {
                                if (delta != 0)
                                    e.addImm(locals[i], int32_t(delta));
                                env[i].lo += delta;
                                env[i].hi += delta;
                            } else {
                                if (delta != 0)
                                    e.addImm32(locals[i], int32_t(delta));
                                e.jcc(Cond::o, fail);
                                e.movsxd(locals[i], locals[i]);
                                env[i].lo = std::max<int64_t>(
                                    INT32_MIN, env[i].lo + delta);
                                env[i].hi = std::min<int64_t>(
                                    INT32_MAX, env[i].hi + delta);
                                if (env[i].lo > env[i].hi)
                                    return false;
                            }
                            if (!skipTag(i))
                                e.movImm32Mem(base, offsetof(State, str) + 8 * i, 0);
                            continue;
                        }
                    }
                }
                Range v;
                const bool skip = skipTag(i);
                Op* rhsRoot = arg(*op);
                bool direct = i < std::size(locals) && !pending[i] && rhsRoot &&
                    (rhsRoot->name == "xyo.add" || rhsRoot->name == "xyo.sub" ||
                     rhsRoot->name == "xyo.mul" || rhsRoot->name == "xyo.div" ||
                     rhsRoot->name == "xyo.mathop") &&
                    directExprSafe(rhsRoot, i);
                if (direct) {
                    directDestValid = true;
                    directDest = locals[i];
                    directDestSlot = int(i);
                    const bool ok = expr(rhsRoot, 0, env, v, !skip);
                    directDestValid = false;
                    directDestSlot = -1;
                    if (!ok) return false;
                    pending[i].reset();
                    env[i] = v;
                } else {
                    if (!expr(arg(*op), 0, env, v, !skip))
                        return false;
                    pending[i].reset();
                    put(i, stack[0]);
                    env[i] = v;
                }
                if (!skipTag(i))
                    e.movRM(base, offsetof(State, str) + 8 * i, tag);
            } else if (n == "xyo.list.replace") {
                unsigned l = slot(lists, *arg(*op));
                Range v;
                Address a;
                if (!address(l, arg(*op, 1), 0, env, a))
                    return false;
                if (!expr(arg(*op, 2), 1, env, v, true))
                    return false;
                if (v.lo < 0) {
                    e.testRR(stack[1], stack[1]);
                    e.jcc(Cond::s, fail);
                }
                const Reg ptr = data(l);
                e.movRMIdx(ptr, a.index, a.disp, stack[1]);
                e.movRMIdx(ptr, a.index, int32_t(offsetof(Cells, str)) + a.disp, tag);
                e.movImm(tmp, 1);
                e.movRM8(base, offsetof(State, dirty) + l, tmp);
                const auto& rhs = arg(*op, 2)->name;
                if (rhs == "xyo.getvar" || rhs == "xyo.list.item" || rhs == "xyo.const") {
                    auto noTag = e.newLabel();
                    e.testRR(tag, tag);
                    e.jcc(Cond::e, noTag);
                    e.movRM8(base, offsetof(State, tagged) + l, tmp);
                    e.bind(noTag);
                }
            } else if (n == "xyo.if") {
                auto other = e.newLabel(), done = e.newLabel();
                auto& a = *op->region(0)->entry();
                auto& b = *op->region(1)->entry();
                if (auto known = knownCondition(arg(*op), env)) {
                    if (!block(*known ? a : b, env, depth + 1))
                        return false;
                    continue;
                }
                flushConstants();
                auto alt = env;
                if (!branch(arg(*op), env, false, other))
                    return false;
                applyBranchFacts(arg(*op), env, alt);
                if (!block(a, env, depth + 1))
                    return false;
                flushConstants();
                e.jmp(done);
                e.bind(other);
                if (!block(b, alt, depth + 1))
                    return false;
                flushConstants();
                e.bind(done);
                for (unsigned i = 0; i < vars.size(); ++i) {
                    env[i].lo = std::min(env[i].lo, alt[i].lo);
                    env[i].hi = std::max(env[i].hi, alt[i].hi);
                    env[i].even = env[i].even && alt[i].even;
                }
            } else if (n == "xyo.while") {
                auto* cond = arg(*op->region(0)->entry()->lastOp());
                auto& inner = *op->region(1)->entry();
                auto initial = env;
                forget(env, writes(inner));
                auto tests = env, taken = env;
                induction(inner, {}, initial, taken, cond, &tests);
                flushConstants();
                auto head = e.newLabel(), done = e.newLabel();
                e.bind(head);
                if (!branch(cond, tests, false, done) || !block(inner, taken, depth + 1))
                    return false;
                flushConstants();
                e.jmp(head);
                e.bind(done);
            } else if (n == "xyo.repeat") {
                Range count;
                if (!expr(arg(*op), 0, env, count))
                    return false;
                auto& inner = *op->region(0)->entry();
                // Carry the post-state into the next lane without changing
                // the watchdog checks or the order of list stores.
                if (count.lo == count.hi && count.lo > 0 && count.lo <= 4 && inner.ops.size() <= 64 &&
                    cost < 700) {
                    for (int j = 0; j < count.lo; ++j)
                        if (!block(inner, env, depth + 1))
                            return false;
                    continue;
                }
                flushConstants();
                if (auto reduction = planReduction(inner, count, env)) {
                    if (!emitReduction(*reduction, count.lo, env, depth))
                        return false;
                    continue;
                }
                auto initial = env;
                forget(env, writes(inner));
                auto inside = env;
                induction(inner, count, initial, inside);
                auto head = e.newLabel(), done = e.newLabel();
                int off = offsetof(State, count) + 8 * depth;
                e.testRR(stack[0], stack[0]);
                e.jcc(Cond::le, done);
                e.movRM(base, off, stack[0]);
                e.bind(head);
                if (!block(inner, inside, depth + 1))
                    return false;
                flushConstants();
                e.subMemoryImm(base, off, 1);
                e.jcc(Cond::ne, head);
                e.bind(done);
            } else if (n == "xyo.loop_yield")
                poll();
        }
        return true;
    }
    // Lower bound on latch executions in a successful trial. A trial which
    // must hit the cap would throw away all work and hide eligible inner
    // loops from the visitor. Saturation also bounds proof arithmetic for
    // deeply nested i32 trip counts. Runtime checks remain authoritative.
    static int64_t minimumTicks(Block& b) {
        int64_t total = 0;
        for (auto* op : b.ops) {
            int64_t count;
            if (op->name == "xyo.loop_yield")
                ++total;
            else if (op->name == "xyo.repeat" && literal(arg(*op), count) && count > 0)
                total += count * minimumTicks(*op->region(0)->entry());
            else if (op->name == "xyo.if")
                total += std::min(minimumTicks(*op->region(0)->entry()),
                                  minimumTicks(*op->region(1)->entry()));
            if (total >= TrialLimit)
                return TrialLimit;
        }
        return total;
    }
    bool compile(Op& loop) {
        int64_t count;
        if (!literal(arg(loop), count) || count < 2 || count > 65536 || loop.operands.size() != 1 ||
            !loop.resultTypes.empty() || !loop.attrInt("warp") || loop.regions.size() != 1)
            return false;
        auto& body = *loop.region(0)->entry();
        if (!scan(body, 0, true) || count * minimumTicks(body) >= TrialLimit)
            return false;
        if (!changed && !loops && reads == 1 && lists.size() == 1 && vars.size() == 2 && count >= 16)
            return stream::compile<State>(*this, body, count);
        // Scalar flat loops must actually lower a rounded quotient (checked
        // after emission); leave strided list updates to the dedicated pass.
        const bool scalar = lists.empty() && hasRoundedDivision && count >= 16;
        if (!scalar && (hasWhile ? !lists.empty() : (!changed || (!loops && (count < 16 || count > MaxLength)))))
            return false;
        modifiedVars = writes(body);
        if (!changed && !modifiedVars)
            return false;
        finalNumeric.assign(vars.size(), false);
        propagateNumericFacts(body, finalNumeric);
        computeTagDeferred(body);
        for (Reg r : {Reg::rbx, Reg::r12, Reg::r13, Reg::r14, Reg::r15})
            e.push(r);
        for (unsigned i = 0; i < std::min(std::size(locals), vars.size()); ++i)
            e.movMR(locals[i], base, offsetof(State, num) + 8 * i);
        for (unsigned i = 0; i < lists.size() && i + vars.size() < std::size(locals); ++i)
            e.movMR(locals[i + vars.size()], base, offsetof(State, data) + 8 * i);
        e.movMR(ticks, base, offsetof(State, ticks));
        Ranges env{};
        // A preceding constant assignment can seed a proof only with a
        // matching live-in guard. Do not move any store out of the loop.
        auto& ops = loop.parent->ops;
        auto pos = std::find(ops.begin(), ops.end(), &loop);
        while (pos != ops.begin()) {
            auto* prev = *--pos;
            if (prev->name == "xyo.const")
                continue;
            int64_t v;
            if (prev->name != "xyo.setvar" || !literal(arg(*prev), v))
                break;
            auto it = std::find(vars.begin(), vars.end(), key(*prev));
            if (it == vars.end())
                continue;
            unsigned i = it - vars.begin();
            if (env[i].lo == env[i].hi)
                continue;
            get(i, tmp);
            e.cmpImm(tmp, int32_t(v));
            e.jcc(Cond::ne, fail);
            env[i] = {v, v};
        }
        auto initial = env;
        forget(env, writes(body));
        induction(body, {count, count}, initial, env);
        e.movImm(tmp, count);
        const int off = offsetof(State, count) + 8 * (MaxDepth - 1);
        e.movRM(base, off, tmp);
        auto head = e.newLabel(), done = e.newLabel();
        e.bind(head);
        if (!block(body, env, 0) || (!hasWhile && (!loops || !reads) && !residues && !quotients))
            return false;
        flushConstants();
        e.movMR(tmp, base, off);
        e.subImm(tmp, 1);
        e.movRM(base, off, tmp);
        e.jcc(Cond::ne, head);
        for (unsigned i = 0; i < std::min(std::size(locals), vars.size()); ++i)
            e.movRM(base, offsetof(State, num) + 8 * i, locals[i]);
        // Commit zero tags on the success path before loading the return
        // value; rax is both tag and the return-tick register.
        for (unsigned i = 0; i < vars.size(); ++i) {
            if (!skipTag(i)) continue;
            e.movImm32Mem(base, offsetof(State, str) + 8 * i, 0);
        }
        e.movRR(Reg::rax, ticks);
        e.jmp(done);
        e.bind(fail);
        e.xorRR(Reg::rax, Reg::rax);
        e.bind(done);
        for (Reg r : {Reg::r15, Reg::r14, Reg::r13, Reg::r12, Reg::rbx})
            e.pop(r);
        e.ret();
        e.resolve();
        return true;
    }
};
inline void run(mlir::Module& m, ExecMem& mem) {
    if (const char* flag = std::getenv("XYO_NATIVE_NUMERIC_NEST"); flag && flag[0] == '0')
        return;
    if (const char* clock = std::getenv("XYO_JIT_WARP_CLOCK"); clock && clock[0] == '0')
        return;
    if (std::getenv("XYO_RT_GC_SOFT_BUDGET_MB"))
        return;
    for (auto& fn : m.functions())
        if (fn.warp())
            iregion::visit<Compiler>(m, *fn.body, mem);
}
} // namespace xyo::native::nest
