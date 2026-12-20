// Binary64 version of numeric warp loops. Keep hot scalars in XMM registers
// through branches and nested latches. No reassociation, contraction, helper
// calls, or suspension is permitted inside a trial.
#pragma once
#include "native_numeric_nest.hpp"
#include "../../core/cast.hpp"
#include "../math_pair.hpp"

namespace xyo::native::real {
using namespace nest;
extern "C" {
XYO_JIT_HELPER_ABI double xyo_math_sin(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_cos(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_tan(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_asin(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_acos(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_atan(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_ln(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_log(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_exp(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_pow10(::xyo::JitCtx*, double);
XYO_JIT_HELPER_ABI double xyo_math_sin_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_cos_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_tan_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_asin_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_acos_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_atan_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_ln_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_log_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_exp_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_pow10_nc(double);
XYO_JIT_HELPER_ABI XyoMathPair xyo_math_sincos_nc(double);
XYO_JIT_HELPER_ABI double xyo_math_sincos_atan_nc(double, double);
}
struct Trial {
    State control; // shared clock, deadline and tick offsets
    double values[MaxRealVars];
    uint64_t tags[MaxRealVars];
    uint64_t sizes[MaxRealLists];
    const double* elements[MaxRealLists];
    Value* raw[MaxRealLists]; // original inputs or private output copies, never both
    uint8_t dirty[MaxRealLists], tagged[MaxRealLists];
    // Only live across a helper call inside one expression (never values
    // carried between loop iterations). Callee-saved GPRs need no spill.
    double residentSpill[MaxRealVars];
    double tempSpill[5];
    uint64_t gprSpill[6]; // rsi, rcx, r8, r9, r10, r11
    double constants[8];  // hot literal doubles, initialized per invocation
};
static_assert(offsetof(Trial, control) == 0);
using Leaf = uint64_t (*)(Trial*);

// Keep -0 as a double. Only admit strings that round-trip, excluding empty
// text, whitespace and Scratch's special list-index spellings.
inline bool number(Value v, double& d) {
    if (v.isNumber()) {
        d = v.asNumberUnchecked();
        return std::isfinite(d);
    }
    if (!v.isString() || !v.asStrPtr())
        return false;
    const auto text = v.asStrPtr()->view();
    if (text.size() == 1 && text[0] >= u'0' && text[0] <= u'9') {
        d = text[0] - u'0';
        return true;
    }
    d = cast::toNumberOrNaN(v);
    return std::isfinite(d) && jsnum::toString16(d) == text;
}
inline uint64_t attempt(JitCtx* ctx, const uint64_t* p, uint64_t phase) {
    if (!ctx->isWarp || !ctx->sampledWarpClockUs || !ctx->sampledWarpDeadlineUs || !ctx->varSlotData ||
        p[1] > MaxRealVars || p[2] > MaxRealLists)
        return 0;
    Trial s{};
    s.control.clock = ctx->sampledWarpClockUs;
    s.control.deadline = ctx->sampledWarpDeadlineUs;
    s.control.ticks = phase & 63;
    auto** slots = ctx->varSlotData;
    Variable* vars[MaxRealVars];
    for (unsigned i = 0; i < p[1]; ++i) {
        auto* v = vars[i] = slots[p[4 + i]];
        if (!v || v->isCloud || v->list || !number(v->value, s.values[i]))
            return 0;
        for (unsigned j = 0; j < i; ++j)
            if (v == vars[j])
                return 0;
        s.tags[i] = v->value.isString() ? v->value.bits : 0;
    }
    // Only storage is reused. Refresh every input and the full contents of
    // each output, including cells skipped by branches, on every entry.
    SList* lists[MaxRealLists];
    struct Buffer {
        double data[MaxLength];
        Value out[MaxLength];
    };
    static thread_local std::unique_ptr<Buffer[]> scratch;
    if (p[2] && (xyo_list_storage_mode == 7 || ir::listContentEpochEnabled()))
        return 0;
    if (p[2] && !scratch)
        scratch.reset(new Buffer[MaxRealLists]);
    for (size_t i = 0; i < p[2]; ++i) {
        auto* v = slots[p[4 + p[1] + 2 * i]];
        auto* l = lists[i] = v && !v->isCloud ? v->list : nullptr;
        if (!l || l->extra || !l->items || !l->len || l->len > MaxLength)
            return 0;
        for (size_t j = 0; j < i; ++j)
            if (lists[j] == l || lists[j]->items == l->items)
                return 0;
        s.sizes[i] = l->len;
        if (p[3] & (1u << i)) {
            s.raw[i] = scratch[i].out;
            std::memcpy(s.raw[i], l->items, l->len * sizeof(Value));
        } else {
            s.raw[i] = l->items;
            s.elements[i] = scratch[i].data;
            for (unsigned j = 0; j < l->len; ++j)
                if (!number(l->items[j], scratch[i].data[j]))
                    return 0;
        }
    }
    const auto end = reinterpret_cast<Leaf>(p[0])(&s);
    if (!end)
        return 0;
    for (size_t i = 0; i < p[2]; ++i) {
        if (!s.dirty[i])
            continue;
        auto* l = lists[i];
        std::memcpy(l->items, s.raw[i], l->len * sizeof(Value));
        l->monitorDirty = true;
        if (s.tagged[i])
            l->numericOnly = false;
    }
    for (unsigned i = 0; i < p[1]; ++i)
        if ((p[3] >> 8) & (1u << i))
            vars[i]->value = s.tags[i] ? Value{s.tags[i]} : Value::num(s.values[i]);
    return end - (phase & 63);
}

struct Compiler : nest::Compiler {
    static constexpr Xmm temp = Xmm::xmm5;
    static constexpr Reg list = Reg::rsi, length = Reg::rcx;
    static constexpr Reg base = Reg::rbx;
    static constexpr Reg counters[] = {Reg::r12, Reg::r14, Reg::r8,
                                       Reg::r9,  Reg::r10, Reg::r11};
    static_assert(std::size(counters) == MaxDepth);
    Xmm resident[MaxRealVars]{}; // xmm0 is the non-resident sentinel
    // Helper loops cannot keep variables in caller-saved XMM registers;
    // unused callee-saved GPRs hold the hottest variables across calls.
    bool gprResident[MaxRealVars]{};
    Reg gprReg[MaxRealVars]{};
    bool hasListReplace = false;
    bool hasNestedRepeat = false;
    std::vector<bool> tagDeferred;
    static constexpr unsigned kConstPool = 8;
    std::vector<uint64_t> constPool;
    bool directRoot = false;
    int directRootVar = -1;
    Xmm rootDest = Xmm::xmm0;
    bool useAvx = false;
    // Last condition's x*x/y*y squares, kept in XMM4/XMM5 for the loop body.
    // Slot -1 means empty; entries are invalidated by any write to the
    // variable or any expression temporary that aliases the register.
    int squareSlot[2] = {-1, -1};
    unsigned weight[MaxRealVars]{};
    unsigned activeCounters = 0;
    // For straight numeric loop bodies without tag-copy assignments, a
    // variable's final tag is statically known: all assignments execute in
    // the final iteration (or are guaranteed on every path) and produce
    // numeric tags. Their in-loop tag stores and tag-zeroing are deferred to
    // one store at loop exit.
    std::vector<bool> finalNumeric;
    void poll() {
        auto ok = e.newLabel();
        e.addImm(ticks, 1);
        e.testImm(ticks, 63);
        e.jcc(Cond::ne, ok);
        e.cmpImm(ticks, TrialLimit);
        e.jcc(Cond::ge, fail);
        e.movMR(tmp, base, int32_t(offsetof(State, clock)));
        e.movMR(tag, base, int32_t(offsetof(State, deadline)));
        e.movMR(tmp, tmp, 0);
        e.movMR(tag, tag, 0);
        e.cmpRR(tmp, tag);
        e.jcc(Cond::g, fail);
        e.bind(ok);
    }
    // Structural equality for pure expression trees. Kept tiny: using an
    // SSA value twice does not imply its op appears once in the tree after
    // duplicate expressions from repeated values.
    static bool hasHelper(Op* op, int depth = 0) {
        if (!op || depth > 32) return false;
        if (op->name == "xyo.mathop" && op->attrInt("op") >= 4) return true;
        for (const auto& v : op->operands)
            if (hasHelper(v.op, depth + 1)) return true;
        return false;
    }
    static bool sameExpr(Op* a, Op* b, int depth = 0) {
        if (a == b) return true;
        if (!a || !b || depth > 8 || a->name != b->name) return false;
        const auto& n = a->name;
        if (n == "xyo.getvar" || n == "xyo.list.ptr")
            return key(*a) == key(*b);
        if (n == "xyo.const")
            return a->hasAttr("bits") && b->hasAttr("bits") &&
                   a->attrInt("bits") == b->attrInt("bits");
        if (n == "xyo.mathop")
            return a->hasAttr("op") && b->hasAttr("op") &&
                   a->attrInt("op") == b->attrInt("op") &&
                   a->operands.size() == 1 && b->operands.size() == 1 &&
                   sameExpr(a->operands[0].op, b->operands[0].op, depth + 1);
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" || n == "xyo.div") {
            if (a->operands.size() != 2 || b->operands.size() != 2) return false;
            return sameExpr(a->operands[0].op, b->operands[0].op, depth + 1) &&
                   sameExpr(a->operands[1].op, b->operands[1].op, depth + 1);
        }
        return false;
    }
    // Evaluate sin(a) and cos(a) for the same expression a in one helper
    // call. The two outputs arrive in xmm0/xmm1 and are combined here.
    void callSincosPair(unsigned k, bool subtract) {
        for (unsigned j = 0; j < k; ++j)
            e.movsdStore(base, int32_t(offsetof(Trial, tempSpill) + 8 * j), Xmm(j));
        for (unsigned i = 0; i < vars.size(); ++i)
            if (resident[i] != Xmm::xmm0)
                e.movsdStore(base, int32_t(offsetof(Trial, residentSpill) + 8 * i),
                             resident[i]);
        if (!lists.empty()) {
            e.movRM(base, int32_t(offsetof(Trial, gprSpill)), Reg::rsi);
            e.movRM(base, int32_t(offsetof(Trial, gprSpill) + 8), Reg::rcx);
        }
        for (unsigned d = 2; d < MaxDepth; ++d)
            if (activeCounters & (1u << d))
                e.movRM(base, int32_t(offsetof(Trial, gprSpill) + 8 * d), counters[d]);
        if (k != 0) e.movsdRR(Xmm::xmm0, Xmm(k));
        e.movImm64(Reg::rax, reinterpret_cast<int64_t>(&xyo_math_sincos_nc));
        e.call(Reg::rax);
        if (subtract) e.subsd(Xmm::xmm0, Xmm::xmm1);
        else e.addsd(Xmm::xmm0, Xmm::xmm1);
        if (!lists.empty()) {
            e.movMR(Reg::rsi, base, int32_t(offsetof(Trial, gprSpill)));
            e.movMR(Reg::rcx, base, int32_t(offsetof(Trial, gprSpill) + 8));
        }
        for (unsigned d = 2; d < MaxDepth; ++d)
            if (activeCounters & (1u << d))
                e.movMR(counters[d], base, int32_t(offsetof(Trial, gprSpill) + 8 * d));
        if (k != 0) e.movsdRR(Xmm(k), Xmm::xmm0);
        for (unsigned j = 0; j < k; ++j)
            e.movsdLoad(Xmm(j), base, int32_t(offsetof(Trial, tempSpill) + 8 * j));
        for (unsigned i = 0; i < vars.size(); ++i)
            if (resident[i] != Xmm::xmm0)
                e.movsdLoad(resident[i], base,
                            int32_t(offsetof(Trial, residentSpill) + 8 * i));
    }
    // sin(x) + cos(x) + atan(y) in one helper invocation: the XMM pair is
    // computed together and added to atan in the same order as the separate
    // call sites, saving one call and the intervening spill/reload.
    void callSinCosAtan(unsigned k) {
        for (unsigned j = 0; j < k; ++j)
            e.movsdStore(base, int32_t(offsetof(Trial, tempSpill) + 8 * j), Xmm(j));
        for (unsigned i = 0; i < vars.size(); ++i)
            if (resident[i] != Xmm::xmm0)
                e.movsdStore(base, int32_t(offsetof(Trial, residentSpill) + 8 * i),
                             resident[i]);
        if (!lists.empty()) {
            e.movRM(base, int32_t(offsetof(Trial, gprSpill)), Reg::rsi);
            e.movRM(base, int32_t(offsetof(Trial, gprSpill) + 8), Reg::rcx);
        }
        for (unsigned d = 2; d < MaxDepth; ++d)
            if (activeCounters & (1u << d))
                e.movRM(base, int32_t(offsetof(Trial, gprSpill) + 8 * d), counters[d]);
        if (k != 0) {
            e.movsdRR(Xmm::xmm0, Xmm(k));
            e.movsdRR(Xmm::xmm1, Xmm(k + 1));
        }
        e.movImm64(Reg::rax,
                   reinterpret_cast<int64_t>(&xyo_math_sincos_atan_nc));
        e.call(Reg::rax);
        if (k != 0) e.movsdRR(Xmm(k), Xmm::xmm0);
        if (!lists.empty()) {
            e.movMR(Reg::rsi, base, int32_t(offsetof(Trial, gprSpill)));
            e.movMR(Reg::rcx, base, int32_t(offsetof(Trial, gprSpill) + 8));
        }
        for (unsigned d = 2; d < MaxDepth; ++d)
            if (activeCounters & (1u << d))
                e.movMR(counters[d], base, int32_t(offsetof(Trial, gprSpill) + 8 * d));
        for (unsigned j = 0; j < k; ++j)
            e.movsdLoad(Xmm(j), base, int32_t(offsetof(Trial, tempSpill) + 8 * j));
        for (unsigned i = 0; i < vars.size(); ++i)
            if (resident[i] != Xmm::xmm0)
                e.movsdLoad(resident[i], base,
                            int32_t(offsetof(Trial, residentSpill) + 8 * i));
    }
    // The compiler has no general register allocator across calls. All
    // live expression temporaries and resident variables are in XMM, so
    // spill the few that are live here and restore them after the helper.
    // rbx (base), r12-r15 are callee-saved; rsi/rcx hold list storage and
    // r8-r11 can hold nested repeat counters.
    void callMathHelper(void* target, unsigned k) {
        for (unsigned j = 0; j < k; ++j)
            e.movsdStore(base, int32_t(offsetof(Trial, tempSpill) + 8 * j), Xmm(j));
        for (unsigned i = 0; i < vars.size(); ++i)
            if (resident[i] != Xmm::xmm0)
                e.movsdStore(base, int32_t(offsetof(Trial, residentSpill) + 8 * i),
                             resident[i]);
        if (!lists.empty()) {
            e.movRM(base, int32_t(offsetof(Trial, gprSpill)), Reg::rsi);
            e.movRM(base, int32_t(offsetof(Trial, gprSpill) + 8), Reg::rcx);
        }
        for (unsigned d = 2; d < MaxDepth; ++d)
            if (activeCounters & (1u << d))
                e.movRM(base, int32_t(offsetof(Trial, gprSpill) + 8 * d), counters[d]);
        if (k != 0) e.movsdRR(Xmm::xmm0, Xmm(k));
        e.movImm64(Reg::rax, reinterpret_cast<int64_t>(target));
        e.call(Reg::rax);
        if (!lists.empty()) {
            e.movMR(Reg::rsi, base, int32_t(offsetof(Trial, gprSpill)));
            e.movMR(Reg::rcx, base, int32_t(offsetof(Trial, gprSpill) + 8));
        }
        for (unsigned d = 2; d < MaxDepth; ++d)
            if (activeCounters & (1u << d))
                e.movMR(counters[d], base, int32_t(offsetof(Trial, gprSpill) + 8 * d));
        if (k != 0) e.movsdRR(Xmm(k), Xmm::xmm0);
        for (unsigned j = 0; j < k; ++j)
            e.movsdLoad(Xmm(j), base, int32_t(offsetof(Trial, tempSpill) + 8 * j));
        for (unsigned i = 0; i < vars.size(); ++i)
            if (resident[i] != Xmm::xmm0)
                e.movsdLoad(resident[i], base,
                            int32_t(offsetof(Trial, residentSpill) + 8 * i));
    }
    static int valueOffset(unsigned i) { return offsetof(Trial, values) + 8 * i; }
    static int tagOffset(unsigned i) { return offsetof(Trial, tags) + 8 * i; }
    static bool constant(Op* op, double& d) {
        return op->hasAttr("bits") && number(Value{uint64_t(op->attrInt("bits"))}, d);
    }
    static int constantOffset(unsigned i) {
        return int(offsetof(Trial, constants) + 8 * i);
    }
    int constSlot(uint64_t bits) const {
        for (size_t i = 0; i < constPool.size(); ++i)
            if (constPool[i] == bits) return int(i);
        return -1;
    }
    static void collectExprConstants(
        Op* op, std::vector<std::pair<uint64_t, unsigned>>& counts) {
        if (!op) return;
        if (op->name == "xyo.const") {
            double d = 0.0;
            if (constant(op, d)) {
                const uint64_t bits = std::bit_cast<uint64_t>(d);
                if (bits != 0) {
                    for (auto& e : counts)
                        if (e.first == bits) { ++e.second; return; }
                    counts.push_back({bits, 1});
                }
            }
            return;
        }
        for (const auto& v : op->operands)
            collectExprConstants(v.op, counts);
    }
    void scanConstants(
        Block& b, std::vector<std::pair<uint64_t, unsigned>>& counts) {
        for (Op* op : b.ops) {
            for (const auto& v : op->operands)
                collectExprConstants(v.op, counts);
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) scanConstants(*rb, counts);
        }
    }
    void buildConstantPool(Block& b) {
        constPool.clear();
        std::vector<std::pair<uint64_t, unsigned>> counts;
        scanConstants(b, counts);
        std::sort(counts.begin(), counts.end(),
                  [](const auto& a, const auto& b) {
                      return a.second > b.second;
                  });
        for (size_t i = 0; i < counts.size() && i < kConstPool; ++i)
            constPool.push_back(counts[i].first);
    }
    void frequency(Block& b, unsigned scale) {
        for (auto* op : b.ops) {
            if (op->name == "xyo.getvar" || op->name == "xyo.setvar")
                weight[slot(vars, *op)] += scale;
            const bool loop = op->name == "xyo.repeat" || op->name == "xyo.while";
            for (auto& r : op->regions)
                frequency(*r->entry(), loop ? scale * 8 : scale);
        }
    }
    void scanFixedRegs(Block& b) {
        for (Op* op : b.ops) {
            if (op->name == "xyo.list.replace") hasListReplace = true;
            if (op->name == "xyo.repeat") hasNestedRepeat = true;
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) scanFixedRegs(*rb);
        }
    }
    void allocate(Block& b) {
        // A helper call clobbers every XMM. Unused callee-saved GPRs survive
        // those calls, so keep the hottest variables there; the rest stay in
        // their Trial slots rather than being spilled around every call.
        if (hasMathHelper) {
            frequency(b, 1);
            std::vector<Reg> free;
            if (!hasListReplace) free.push_back(Reg::r15);
            if (!hasNestedRepeat) free.push_back(Reg::r14);
            for (Reg r : free) {
                const unsigned i =
                    std::max_element(weight, weight + MaxRealVars) - weight;
                if (!weight[i]) break;
                weight[i] = 0;
                gprResident[i] = true;
                gprReg[i] = r;
                e.movMR(r, base, valueOffset(i));
            }
            return;
        }
        frequency(b, 1);
        for (unsigned j = 6; j <= 15; ++j) {
            const unsigned i = std::max_element(weight, weight + MaxRealVars) - weight;
            if (!weight[i])
                break;
            weight[i] = 0;
            resident[i] = Xmm(j);
            e.movsdLoad(resident[i], base, valueOffset(i));
        }
    }
    // tmp receives the checked zero-based index. The first list is pinned;
    // indirect accesses can use a different base and length at every level.
    void indexOf(unsigned l, Xmm x) {
        e.cvttsd2si(tmp, x);
        e.subImm(tmp, 1);
        if (l)
            e.movMR(tag, base, offsetof(Trial, sizes) + 8 * l);
        e.cmpRR(tmp, l ? tag : length);
        e.jcc(Cond::ae, fail);
    }
    void clearSquareCache() { squareSlot[0] = squareSlot[1] = -1; }
    void invalidateSquareSlot(unsigned i) {
        if (squareSlot[0] == int(i)) squareSlot[0] = -1;
        if (squareSlot[1] == int(i)) squareSlot[1] = -1;
    }
    void invalidateSquareReg(Xmm r) {
        if (r == Xmm::xmm4) squareSlot[0] = -1;
        else if (r == Xmm::xmm5) squareSlot[1] = -1;
    }
    bool isSquareOfVar(Op* op, int& slot) const {
        if (!op || op->name != "xyo.mul" || op->operands.size() != 2)
            return false;
        Op* a = arg(*op);
        Op* b = arg(*op, 1);
        if (!a || !b || a->name != "xyo.getvar" ||
            b->name != "xyo.getvar") return false;
        const int ia = findVarSlot(vars, *a);
        const int ib = findVarSlot(vars, *b);
        if (ia < 0 || ia != ib) return false;
        slot = ia;
        return true;
    }
    bool squareCacheFor(Op* op, Xmm& out) const {
        int slot = -1;
        if (!isSquareOfVar(op, slot)) return false;
        if (squareSlot[0] == slot) { out = Xmm::xmm4; return true; }
        if (squareSlot[1] == slot) { out = Xmm::xmm5; return true; }
        return false;
    }
    bool operandReg(Op* op, Xmm& out) {
        return leafReg(op, out) || squareCacheFor(op, out);
    }
    static bool avxEnabled() {
        const char* v = std::getenv("XYO_REGION_AVX");
        if (v && v[0] == '0') return false;
        return __builtin_cpu_supports("avx");
    }
    // An XMM-resident leaf can be used directly as a VEX operand without
    // copying it into the expression's scratch register.
    bool leafReg(Op* op, Xmm& out) {
        if (!op || op->name != "xyo.getvar") return false;
        const unsigned i = slot(vars, *op);
        if (gprResident[i] || resident[i] == Xmm::xmm0) return false;
        out = resident[i];
        return true;
    }
    bool constPoolMem(Op* op, int& offset) {
        if (!op || op->name != "xyo.const") return false;
        double d;
        if (!constant(op, d)) return false;
        const uint64_t bits = std::bit_cast<uint64_t>(d);
        if (bits == 0) return false;
        const int cs = constSlot(bits);
        if (cs < 0) return false;
        offset = constantOffset(unsigned(cs));
        return true;
    }
    // All supported arithmetic propagates NaN. A NaN anywhere in a tree
    // reaches the root (or fails index bounds); reject there before a later
    // Scratch operation could convert it to zero. No reassociation or FMA.
    bool expression(Op* op, unsigned k, bool rawCopy = false) {
        if (!op || k >= 5 || ++cost > 1500)
            return false;
        const auto& n = op->name;
        const Xmm x = (k == 0 && directRoot) ? rootDest : Xmm(k);
        const Xmm y = Xmm(k + 1);
        if (useAvx) invalidateSquareReg(x);
        if (n == "xyo.getvar") {
            unsigned i = slot(vars, *op);
            if (gprResident[i])
                e.movqToXmm(x, gprReg[i]);
            else if (resident[i] != Xmm::xmm0)
                e.movapdRR(x, resident[i]);
            else
                e.movsdLoad(x, base, valueOffset(i));
        } else if (n == "xyo.const") {
            double d;
            if (!constant(op, d))
                return false;
            const uint64_t bits = std::bit_cast<uint64_t>(d);
            if (bits == 0)
                e.xorpdZero(x);
            else if (const int cs = constSlot(bits); cs >= 0)
                e.movsdLoad(x, base, constantOffset(unsigned(cs)));
            else {
                e.movImm64(tmp, std::bit_cast<int64_t>(d));
                e.movqToXmm(x, tmp);
            }
        } else if (n == "xyo.list.item") {
            if (!expression(arg(*op, 1), k))
                return false;
            // Truncation equals floor for all valid positive Scratch indices.
            // Invalid conversions produce INT64_MIN, rejected unsigned.
            const unsigned l = slot(lists, *arg(*op));
            indexOf(l, x);
            if (l)
                e.movMR(tag, base, offsetof(Trial, elements) + 8 * l);
            e.movMRIdx(tag, l ? tag : list, tmp, 0);
            e.movqToXmm(x, tag);
            if (rawCopy) {
                e.movMR(tag, base, offsetof(Trial, raw) + 8 * l);
                e.movMRIdx(tag, tag, tmp, 0);
            }
        } else if (n == "xyo.mathop") {
            const int64_t fn = op->attrInt("op");
            if (fn < 0 || fn > 13) return false;
            if (fn == 3 && useAvx) {
                Xmm lr;
                if (leafReg(arg(*op), lr)) {
                    e.vSqrtsd(x, lr, lr);
                } else {
                    if (!expression(arg(*op), k)) return false;
                    e.sqrtsd(x, x);
                }
            } else {
                if (!expression(arg(*op), k)) return false;
                switch (fn) {
                case 0:
                    if (useAvx) invalidateSquareReg(temp);
                    e.movImm64(tmp, INT64_MAX);
                    e.movqToXmm(temp, tmp);
                    e.andpd(x, temp);
                    break;
                case 1:
                case 2:
                    e.roundsd(x, x, fn);
                    break;
                case 3:
                    e.sqrtsd(x, x);
                    break;
                default: {
                    static void* const kHelpers[14] = {
                        nullptr, nullptr, nullptr, nullptr,
                        (void*)&xyo_math_sin_nc, (void*)&xyo_math_cos_nc,
                        (void*)&xyo_math_tan_nc, (void*)&xyo_math_asin_nc,
                        (void*)&xyo_math_acos_nc, (void*)&xyo_math_atan_nc,
                        (void*)&xyo_math_ln_nc, (void*)&xyo_math_log_nc,
                        (void*)&xyo_math_exp_nc, (void*)&xyo_math_pow10_nc};
                    callMathHelper(kHelpers[fn], k);
                    break;
                }
                }
            }
        } else {
            if (useAvx && (n == "xyo.add" || n == "xyo.sub" ||
                           n == "xyo.mul" || n == "xyo.div")) {
                Op* a = arg(*op);
                Op* b = arg(*op, 1);
                int sa = -1, sb = -1;
                if (n == "xyo.add" && k == 0 &&
                    isSquareOfVar(a, sa) && isSquareOfVar(b, sb)) {
                    Xmm va, vb;
                    if (leafReg(arg(*a), va) && leafReg(arg(*b), vb)) {
                        invalidateSquareReg(Xmm::xmm4);
                        invalidateSquareReg(Xmm::xmm5);
                        e.vMulsd(Xmm::xmm4, va, va);
                        if (sa == sb) {
                            squareSlot[0] = sa;
                            e.vAddsd(x, Xmm::xmm4, Xmm::xmm4);
                        } else {
                            e.vMulsd(Xmm::xmm5, vb, vb);
                            squareSlot[0] = sa;
                            squareSlot[1] = sb;
                            e.vAddsd(x, Xmm::xmm4, Xmm::xmm5);
                        }
                        return true;
                    }
                }
                if (directRoot && k == 0 && directRootVar >= 0 &&
                    !containsVar(a, unsigned(directRootVar)) &&
                    containsVar(b, unsigned(directRootVar))) {
                    auto simpleLeaf = [](Op* o) {
                        return o && (o->name == "xyo.getvar" ||
                                     o->name == "xyo.const");
                    };
                    const bool simpleLeft =
                        simpleLeaf(a) ||
                        ((a->name == "xyo.add" || a->name == "xyo.sub" ||
                          a->name == "xyo.mul" || a->name == "xyo.div") &&
                         simpleLeaf(arg(*a)) && simpleLeaf(arg(*a, 1)));
                    if ((n == "xyo.add" || n == "xyo.mul") &&
                        simpleLeft && k + 1 < 4 &&
                        b->name == "xyo.getvar" &&
                        findVarSlot(vars, *b) == directRootVar) {
                        // The right operand is the destination variable
                        // itself. Keep it in place, evaluate the independent
                        // left side into a temporary, then combine. Both
                        // operations are commutative; the operand order of
                        // the final instruction is still left then right.
                        const bool saved = directRoot;
                        directRoot = false;
                        const bool okL = expression(a, k + 1);
                        directRoot = saved;
                        if (!okL) return false;
                        if (n == "xyo.mul")
                            e.vMulsd(x, Xmm(k + 1), x);
                        else
                            e.vAddsd(x, Xmm(k + 1), x);
                        return true;
                    }
                    const bool saved = directRoot;
                    directRoot = false;
                    const bool okR = expression(b, 0);
                    directRoot = saved;
                    if (!okR) return false;
                    if (!expression(a, 0)) return false;
                    if (n == "xyo.add")
                        e.vAddsd(x, x, Xmm::xmm0);
                    else if (n == "xyo.sub")
                        e.vSubsd(x, x, Xmm::xmm0);
                    else if (n == "xyo.mul")
                        e.vMulsd(x, x, Xmm::xmm0);
                    else
                        e.vDivsd(x, x, Xmm::xmm0);
                    return true;
                }
                // Commutative add/mul with a constant on the left can use
                // the constant-pool memory operand directly when the right
                // side is already an XMM leaf or cached square.
                int leftConstOff = -1;
                if ((n == "xyo.add" || n == "xyo.mul") &&
                    constPoolMem(a, leftConstOff)) {
                    Xmm rightReg;
                    if (operandReg(b, rightReg)) {
                        if (n == "xyo.add")
                            e.vAddsdMem(x, rightReg, base, leftConstOff);
                        else
                            e.vMulsdMem(x, rightReg, base, leftConstOff);
                        return true;
                    }
                }
                Xmm leftReg;
                bool leftResolved = leafReg(a, leftReg);
                int rightConstOff = -1;
                const bool rightMem = constPoolMem(b, rightConstOff);
                if (!leftResolved) {
                    // A cached square may live in XMM4/XMM5, which a
                    // right-side expression could clobber. Only reuse it when
                    // the right operand itself needs no expression evaluation.
                    Xmm probe;
                    if (squareCacheFor(a, leftReg) &&
                        (rightMem || operandReg(b, probe))) {
                        leftResolved = true;
                    }
                }
                if (!leftResolved) {
                    if (!expression(a, k)) return false;
                    leftReg = x;
                }
                Xmm rightReg;
                const bool rightResolved =
                    !rightMem && operandReg(b, rightReg);
                const Xmm l = leftReg;
                Xmm right = y;
                if (!rightMem && !rightResolved) {
                    if (!expression(b, k + 1)) return false;
                    right = y;
                } else if (!rightMem) {
                    right = rightReg;
                }
                int rightOff = rightConstOff;
                if (rightMem) {
                    if (n == "xyo.add")
                        e.vAddsdMem(x, l, base, rightOff);
                    else if (n == "xyo.sub")
                        e.vSubsdMem(x, l, base, rightOff);
                    else if (n == "xyo.mul")
                        e.vMulsdMem(x, l, base, rightOff);
                    else
                        e.vDivsdMem(x, l, base, rightOff);
                } else {
                    if (n == "xyo.add")
                        e.vAddsd(x, l, right);
                    else if (n == "xyo.sub")
                        e.vSubsd(x, l, right);
                    else if (n == "xyo.mul")
                        e.vMulsd(x, l, right);
                    else
                        e.vDivsd(x, l, right);
                }
                return true;
            }
            if (n == "xyo.add") {
                Op* a = arg(*op);
                Op* b = arg(*op, 1);
                auto isAtan = [](Op* o) {
                    return o && o->name == "xyo.mathop" &&
                           o->operands.size() == 1 && o->hasAttr("op") &&
                           o->attrInt("op") == 9;
                };
                Op* atanOp = isAtan(a) ? a : (isAtan(b) ? b : nullptr);
                Op* pair = atanOp == a ? b : a;
                if (atanOp && pair && pair->name == "xyo.add" &&
                    pair->operands.size() == 2) {
                    Op* pl = arg(*pair, 0);
                    Op* pr = arg(*pair, 1);
                    if (pl && pr && pl->name == "xyo.mathop" &&
                        pr->name == "xyo.mathop" && pl->operands.size() == 1 &&
                        pr->operands.size() == 1 && pl->hasAttr("op") &&
                        pr->hasAttr("op")) {
                        const int64_t fl = pl->attrInt("op");
                        const int64_t fr = pr->attrInt("op");
                        const bool sinCos = (fl == 4 && fr == 5) ||
                                            (fl == 5 && fr == 4);
                        Op* shared = pl->operands[0].op;
                        Op* atanArg = atanOp->operands[0].op;
                        if (sinCos && shared && pr->operands[0].op &&
                            atanArg && sameExpr(shared, pr->operands[0].op)) {
                            if (!expression(shared, k) ||
                                !expression(atanArg, k + 1))
                                return false;
                            callSinCosAtan(k);
                            return true;
                        }
                    }
                }
            }
            if (n == "xyo.add" || n == "xyo.sub") {
                Op* left = arg(*op);
                Op* right = arg(*op, 1);
                if (left && right && left->name == "xyo.mathop" &&
                    right->name == "xyo.mathop" && left->operands.size() == 1 &&
                    right->operands.size() == 1 &&
                    left->hasAttr("op") && right->hasAttr("op")) {
                    const int64_t fl = left->attrInt("op"), fr = right->attrInt("op");
                    const bool sinCos = fl == 4 && fr == 5;
                    const bool cosSin = fl == 5 && fr == 4;
                    if ((n == "xyo.add" && (sinCos || cosSin)) ||
                        (n == "xyo.sub" && sinCos)) {
                        Op* shared = left->operands[0].op;
                        if (shared && right->operands[0].op &&
                            sameExpr(shared, right->operands[0].op)) {
                            if (!expression(shared, k)) return false;
                            callSincosPair(k, n == "xyo.sub");
                            return true;
                        }
                    }
                }
            }
            if ((n == "xyo.add" || n == "xyo.mul") &&
                hasHelper(arg(*op, 1)) && !hasHelper(arg(*op))) {
                // Both operations are commutative in binary64 for every
                // non-NaN result; evaluating the helper-bearing side first
                // keeps one fewer live XMM across those helper calls.
                if (!expression(arg(*op, 1), k) || !expression(arg(*op), k + 1))
                    return false;
            } else if (!expression(arg(*op), k) || !expression(arg(*op, 1), k + 1)) {
                return false;
            }
            if (n == "xyo.add")
                e.addsd(x, y);
            else if (n == "xyo.sub")
                e.subsd(x, y);
            else if (n == "xyo.mul")
                e.mulsd(x, y);
            else if (n == "xyo.div")
                e.divsd(x, y);
            else
                return false;
        }
        return true;
    }
    // A zero override means box the low lane unchanged (including -0).
    // A list item can instead provide its source bits, even for a number.
    bool value(Op* rhs, bool checkNan = true, bool needTag = true) {
        if (!expression(rhs, 0, true))
            return false;
        if (rhs->name == "xyo.list.item")
            return true;
        if (rhs->name == "xyo.getvar") {
            if (needTag)
                e.movMR(tag, base, tagOffset(slot(vars, *rhs)));
        } else if (rhs->name == "xyo.const") {
            if (needTag) {
                const Value v{uint64_t(rhs->attrInt("bits"))};
                e.movImm(tag, v.isString() ? int64_t(v.bits) : 0);
            }
        } else {
            // NaN taint never disappears under the supported arithmetic
            // and math helpers; it is checked once per modified variable at
            // the loop exit, or immediately at a list/control boundary.
            if (checkNan) {
                e.ucomisd(Xmm::xmm0, Xmm::xmm0);
                e.jcc(Cond::p, fail);
            }
            if (needTag)
                e.xorRR(tag, tag);
        }
        return true;
    }
    bool replace(Op& op) {
        const unsigned l = slot(lists, *arg(op));
        if (!expression(arg(op, 1), 0))
            return false;
        indexOf(l, Xmm::xmm0);
        e.movRR(Reg::r15, tmp);
        if (!value(arg(op, 2)))
            return false;
        e.movqFromXmm(tmp, Xmm::xmm0);
        e.testRR(tag, tag);
        e.cmovcc(Cond::ne, tmp, tag);
        e.movMR(tag, base, offsetof(Trial, raw) + 8 * l);
        e.movRMIdx(tag, Reg::r15, 0, tmp);
        e.movImm(tag, 1);
        e.movRM8(base, offsetof(Trial, dirty) + l, tag);
        // Sticky, like SList::replace: a later numeric write does not
        // restore numericOnly after a string has been published.
        auto number = e.newLabel();
        e.movImm64(Reg::r15, val::kNan);
        e.cmpRR(tmp, Reg::r15);
        e.jcc(Cond::le, number);
        e.movRM8(base, offsetof(Trial, tagged) + l, tag);
        e.bind(number);
        return true;
    }
    bool containsVar(Op* op, unsigned i) const {
        if (!op) return false;
        if (op->name == "xyo.getvar") return findVarSlot(vars, *op) == int(i);
        for (const auto& v : op->operands)
            if (containsVar(v.op, i)) return true;
        return false;
    }
    int countVarReads(Op* op, unsigned i) const {
        if (!op) return 0;
        if (op->name == "xyo.getvar") return findVarSlot(vars, *op) == int(i) ? 1 : 0;
        int n = 0;
        for (const auto& v : op->operands) n += countVarReads(v.op, i);
        return n;
    }
    bool leftmostLeafIsVar(Op* op, unsigned i) const {
        while (op) {
            if (op->name == "xyo.getvar")
                return findVarSlot(vars, *op) == int(i);
            if (op->name != "xyo.add" && op->name != "xyo.sub" &&
                op->name != "xyo.mul" && op->name != "xyo.div" &&
                op->name != "xyo.mathop")
                return false;
            if (op->operands.empty()) return false;
            op = op->operands[0].op;
        }
        return false;
    }
    // Decide whether an expression can be evaluated directly into the
    // destination resident XMM register. Reads of the destination are safe
    // as long as they happen before that register is overwritten by a
    // subexpression; right operands after a writing left operand must not
    // read the destination.
    bool directSafeOp(Op* op, unsigned i, bool& writesDest) const {
        if (!op) return false;
        const auto& n = op->name;
        if (n == "xyo.getvar") {
            if (findVarSlot(vars, *op) == int(i)) {
                writesDest = false;
                return true;
            }
            writesDest = true;
            return true;
        }
        if (n == "xyo.const") {
            writesDest = true;
            return true;
        }
        if (n == "xyo.list.item") {
            Op* index = arg(*op, 1);
            if (!index) return false;
            bool w = false;
            if (!directSafeOp(index, i, w)) return false;
            writesDest = true;
            return true;
        }
        if (n == "xyo.mathop") {
            if (op->operands.empty()) return false;
            bool w = false;
            if (!directSafeOp(op->operands[0].op, i, w)) return false;
            writesDest = true;
            return true;
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.div") {
            if (op->operands.size() != 2) return false;
            Op* left = op->operands[0].op;
            Op* right = op->operands[1].op;
            bool lw = false;
            if (!directSafeOp(left, i, lw)) return false;
            if (lw && containsVar(right, i)) return false;
            writesDest = true;
            return true;
        }
        return false;
    }
    bool directAvxSafe(Op* op, unsigned i) const {
        if (!op) return false;
        const auto& n = op->name;
        if (n == "xyo.getvar" || n == "xyo.const") return true;
        if (n == "xyo.list.item") {
            Op* index = arg(*op, 1);
            return index && directAvxSafe(index, i);
        }
        if (n == "xyo.mathop") {
            return !op->operands.empty() &&
                   directAvxSafe(op->operands[0].op, i);
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.div") {
            if (op->operands.size() != 2) return false;
            Op* left = op->operands[0].op;
            Op* right = op->operands[1].op;
            if (!containsVar(left, i)) {
                // If the right side reads the destination it is evaluated
                // first into XMM0; otherwise the left writes the destination
                // before the (read-only-of-destination) right side runs.
                return true;
            }
            if (containsVar(right, i)) return false;
            return directAvxSafe(left, i);
        }
        return false;
    }
    bool directAssignSafe(Op* rhs, unsigned i) const {
        if (!rhs) return false;
        const auto& n = rhs->name;
        if (n == "xyo.getvar" || n == "xyo.list.item" || n == "xyo.const")
            return false;
        if (useAvx) return directAvxSafe(rhs, i);
        bool w = false;
        return directSafeOp(rhs, i, w);
    }
    bool assign(Op& op) {
        const unsigned i = slot(vars, op);
        const bool deferTag = i < tagDeferred.size() && tagDeferred[i];
        Op* rhs = arg(op);
        if (rhs && rhs->name == "xyo.getvar" && deferTag &&
            i < vars.size() && resident[i] != Xmm::xmm0 && !gprResident[i]) {
            const unsigned src = slot(vars, *rhs);
            if (!gprResident[src] && resident[src] != Xmm::xmm0) {
                e.movapdRR(resident[i], resident[src]);
                invalidateSquareSlot(i);
                return true;
            }
        }
        if (i < vars.size() && resident[i] != Xmm::xmm0 && !gprResident[i] &&
            directAssignSafe(rhs, i)) {
            directRoot = true;
            directRootVar = int(i);
            rootDest = resident[i];
            const bool ok = expression(rhs, 0, true);
            directRoot = false;
            directRootVar = -1;
            rootDest = Xmm::xmm0;
            if (!ok) return false;
            if (!deferTag)
                e.movImm32Mem(base, tagOffset(i), 0);
            invalidateSquareSlot(i);
            return true;
        }
        if (!value(arg(op), false, !deferTag))
            return false;
        if (!deferTag)
            e.movRM(base, tagOffset(i), tag);
        if (gprResident[i])
            e.movqFromXmm(gprReg[i], Xmm::xmm0);
        else if (resident[i] != Xmm::xmm0)
            e.movapdRR(resident[i], Xmm::xmm0);
        else
            e.movsdStore(base, valueOffset(i), Xmm::xmm0);
        invalidateSquareSlot(i);
        return true;
    }
    bool isNumericTagRhs(Op* rhs, const std::vector<bool>& facts) const {
        if (!rhs) return false;
        if (rhs->name == "xyo.getvar") {
            const int j = findVarSlot(vars, *rhs);
            return j >= 0 && size_t(j) < facts.size() && facts[size_t(j)];
        }
        if (rhs->name == "xyo.list.item") return false;
        if (rhs->name == "xyo.const") {
            if (!rhs->hasAttr("bits")) return false;
            const Value v{uint64_t(rhs->attrInt("bits"))};
            if (!v.isString()) return true;
            // A canonical numeric string is observationally equivalent to
            // its number in Scratch (join/compare/coerce all canonicalize).
            double d = 0.0;
            return number(v, d);
        }
        return true;
    }
    static int findVarSlot(
        const std::vector<std::pair<std::string, std::string>>& keys,
        const Op& op) {
        const auto k = key(op);
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == k) return int(i);
        return -1;
    }
    void removeDeferredSources(Block& b, bool& changed) {
        for (Op* op : b.ops) {
            if (op->name == "xyo.setvar") {
                Op* rhs = arg(*op);
                if (rhs && rhs->name == "xyo.getvar") {
                    const int src = findVarSlot(vars, *rhs);
                    const int dst = findVarSlot(vars, *op);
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
                    const int src = findVarSlot(vars, *v);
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
            if (i < finalNumeric.size() && finalNumeric[i] &&
                i < 32 && (modifiedVars & (1u << i)))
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
                const int i = findVarSlot(vars, *op);
                if (i >= 0)
                    facts[size_t(i)] = isNumericTagRhs(arg(*op), facts);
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
                // Zero iterations keep the incoming facts; an executed body
                // can only add guarantees. Intersecting both is sound.
                std::vector<bool> after = facts;
                if (op->regions.size() > 1 && op->region(1))
                    propagateNumericFacts(*op->region(1)->entry(), after);
                for (size_t i = 0; i < facts.size(); ++i)
                    facts[i] = facts[i] && after[i];
            }
        }
    }
    bool test(Op* op, bool when, Label dest) {
        if (!op || ++cost > 1500)
            return false;
        const auto& n = op->name;
        if (n == "xyo.bnot")
            return test(arg(*op), !when, dest);
        if (n == "xyo.band" || n == "xyo.bor") {
            const bool stop = n == "xyo.bor";
            auto skip = e.newLabel();
            if (!test(arg(*op), stop, stop == when ? dest : skip) || !test(arg(*op, 1), when, dest))
                return false;
            e.bind(skip);
            // On these fallthrough edges the second child was not always
            // evaluated, so any cached square is not available on all paths.
            if ((n == "xyo.band" && when) || (n == "xyo.bor" && !when))
                clearSquareCache();
            return true;
        }
        Op* lhs = arg(*op);
        Op* rhs = arg(*op, 1);
        Xmm lreg;
        int roff = -1;
        const bool rmem = constPoolMem(rhs, roff);
        bool lresolved = leafReg(lhs, lreg);
        if (!lresolved) {
            Xmm probe;
            if (squareCacheFor(lhs, lreg) &&
                (rmem || operandReg(rhs, probe))) {
                lresolved = true;
            }
        }
        if (!lresolved) {
            if (!expression(lhs, 0)) return false;
            lreg = Xmm::xmm0;
        }
        Xmm rreg;
        const bool rresolved = !rmem && operandReg(rhs, rreg);
        if (rmem) {
            e.ucomisdMem(lreg, base, roff);
        } else if (rresolved) {
            e.ucomisd(lreg, rreg);
        } else {
            if (!expression(rhs, 1)) return false;
            e.ucomisd(lreg, Xmm::xmm1);
        }
        e.jcc(Cond::p, fail);
        if (n == "xyo.eq")
            e.jcc(when ? Cond::e : Cond::ne, dest);
        else if (n == "xyo.lt")
            e.jcc(when ? Cond::b : Cond::ae, dest);
        else if (n == "xyo.gt")
            e.jcc(when ? Cond::a : Cond::be, dest);
        else
            return false;
        return true;
    }
    bool statements(Block& b, unsigned depth) {
        for (auto* op : b.ops) {
            const auto& n = op->name;
            if (n == "xyo.setvar") {
                if (!assign(*op))
                    return false;
            } else if (n == "xyo.list.replace") {
                if (!replace(*op))
                    return false;
            } else if (n == "xyo.if") {
                auto other = e.newLabel(), done = e.newLabel();
                clearSquareCache();
                if (!test(arg(*op), false, other) || !statements(*op->region(0)->entry(), depth + 1))
                    return false;
                clearSquareCache();
                e.jmp(done);
                e.bind(other);
                clearSquareCache();
                if (!statements(*op->region(1)->entry(), depth + 1))
                    return false;
                clearSquareCache();
                e.bind(done);
            } else if (n == "xyo.while") {
                auto head = e.newLabel(), done = e.newLabel();
                e.bind(head);
                clearSquareCache();
                if (!test(arg(*op->region(0)->entry()->lastOp()), false, done) ||
                    !statements(*op->region(1)->entry(), depth + 1))
                    return false;
                clearSquareCache();
                e.jmp(head);
                e.bind(done);
            } else if (n == "xyo.repeat") {
                clearSquareCache();
                if (!counted(*op, depth + 1))
                    return false;
                clearSquareCache();
            } else if (n == "xyo.loop_yield")
                poll();
            else if (op->resultTypes.empty() && n != "xyo.yield")
                return false;
        }
        return true;
    }
    bool counted(Op& loop, unsigned depth) {
        int64_t count;
        if (!literal(arg(loop), count) || count <= 0 || count > 65536 || depth >= MaxDepth)
            return false;
        const Reg reg = counters[depth];
        e.movImm(reg, count);
        auto head = e.newLabel();
        e.bind(head);
        const unsigned saved = activeCounters;
        activeCounters |= 1u << depth;
        if (!statements(*loop.region(0)->entry(), depth)) {
            activeCounters = saved;
            return false;
        }
        activeCounters = saved;
        e.subImm(reg, 1);
        e.jcc(Cond::ne, head);
        return true;
    }
    bool compile(Op& loop) {
        int64_t count;
        if (!literal(arg(loop), count) || count < 8 || count > 65536 || loop.operands.size() != 1 ||
            !loop.resultTypes.empty() || loop.regions.size() != 1 || !loop.attrInt("warp"))
            return false;
        realLiteral = [](Op* op) {
            double d;
            return constant(op, d);
        };
        auto& body = *loop.region(0)->entry();
        if (!scan(body, 0, true) || !realOps || (changed & readMask) ||
            count * minimumTicks(body) >= TrialLimit)
            return false;
        modifiedVars = writes(body);
        if (!modifiedVars && !changed)
            return false;
        finalNumeric.assign(vars.size(), false);
        propagateNumericFacts(body, finalNumeric);
        computeTagDeferred(body);
        scanFixedRegs(body);
        buildConstantPool(body);
        useAvx = !hasMathHelper && avxEnabled();
        clearSquareCache();
        for (Reg r : {Reg::rbx, Reg::r12, Reg::r13, Reg::r14, Reg::r15})
            e.push(r);
        e.movRR(Reg::rbx, Reg::rdi);
        for (size_t i = 0; i < constPool.size(); ++i) {
            e.movImm64(Reg::rax, std::bit_cast<int64_t>(constPool[i]));
            e.movqToXmm(Xmm::xmm0, Reg::rax);
            e.movsdStore(base, constantOffset(unsigned(i)), Xmm::xmm0);
        }
        e.movMR(ticks, base, offsetof(State, ticks));
        if (!lists.empty()) {
            e.movMR(list, base, offsetof(Trial, elements));
            e.movMR(length, base, offsetof(Trial, sizes));
        }
        allocate(body);
        if (!counted(loop, 0))
            return false;
        for (unsigned i = 0; i < vars.size(); ++i) {
            if (!(modifiedVars & (1u << i))) continue;
            if (gprResident[i])
                e.movRM(base, valueOffset(i), gprReg[i]);
            else if (resident[i] != Xmm::xmm0)
                e.movsdStore(base, valueOffset(i), resident[i]);
        }
        for (unsigned i = 0; i < vars.size(); ++i) {
            if (i >= tagDeferred.size() || !tagDeferred[i]) continue;
            e.movImm32Mem(base, tagOffset(i), 0);
        }
        // Assignment RHS roots are allowed to produce NaN during a trial;
        // any such taint in a final modified scalar rejects the whole trial.
        // Control-flow tests and list writes already reject NaN themselves.
        for (unsigned i = 0; i < vars.size(); ++i) {
            if (!(modifiedVars & (1u << i))) continue;
            e.movsdLoad(Xmm::xmm0, base, valueOffset(i));
            e.ucomisd(Xmm::xmm0, Xmm::xmm0);
            e.jcc(Cond::p, fail);
        }
        auto done = e.newLabel();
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
    if (const char* s = std::getenv("XYO_NATIVE_FLOAT_REGION"); s && s[0] == '0')
        return;
    if (const char* s = std::getenv("XYO_JIT_WARP_CLOCK"); s && s[0] == '0')
        return;
    if (std::getenv("XYO_RT_GC_SOFT_BUDGET_MB") || !__builtin_cpu_supports("sse4.1"))
        return;
    for (auto& fn : m.functions())
        if (fn.warp())
            iregion::visit<Compiler>(m, *fn.body, mem);
}
} // namespace xyo::native::real
