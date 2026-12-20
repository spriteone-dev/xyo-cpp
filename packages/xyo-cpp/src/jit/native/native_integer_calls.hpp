// Checked, stackless version of small self-recursive warp commands. All
// branches, calls and updates execute in source order. Only the outer call
// site is versioned: failure never retries a subtree with partial results.
#pragma once
#include "native_integer_region.hpp"
#include <unordered_map>

namespace xyo::native::icall {
using Check = iregion::Compiler;
using Op = mlir::Op;
using Block = mlir::Block;
using Fn = mlir::Module::Function;
inline constexpr int maxDepth = 1024, maxVisits = 1 << 20;
struct State {
    int64_t vars[iregion::kVars], args[2];
    int64_t* frames;
};
using Kernel = uint64_t (*)(State*);

// plan: entry, arity, scalar count, scalar slots. Only arithmetic can
// publish a value; an unmodified canonical string must stay a string.
inline uint64_t attempt(JitCtx* ctx, uint64_t a, uint64_t b, const uint64_t* plan) {
    if (!ctx->varSlotData || plan[1] < 1 || plan[1] > 2 || plan[2] > iregion::kVars)
        return 0;
    State s{};
    auto read = [](uint64_t bits, int64_t& n) {
        return bits != Value::num(-0.0).bits && mlir::intLiteralBits(bits, &n) && n >= 0 && n <= INT32_MAX;
    };
    if (!read(a, s.args[0]) || (plan[1] == 2 && !read(b, s.args[1])))
        return 0;
    Variable* vars[iregion::kVars];
    for (size_t i = 0; i < plan[2]; ++i) {
        auto* v = vars[i] = ctx->varSlotData[plan[i + 3]];
        if (!v || v->isCloud || v->list || !read(v->value.bits, s.vars[i]))
            return 0;
        for (size_t j = 0; j < i; ++j)
            if (vars[j] == v)
                return 0;
    }
    // The generated code cannot call out, allocate, suspend or reenter.
    // Every frame is written before it is read. Keep no pointers into GC data.
    static thread_local std::unique_ptr<int64_t[]> frames;
    if (!frames)
        frames.reset(new int64_t[maxDepth * 3]);
    s.frames = frames.get();
    const auto dirty = reinterpret_cast<Kernel>(plan[0])(&s);
    if (!dirty)
        return 0;
    for (size_t i = 0; i < plan[2]; ++i)
        if (dirty & (1u << i))
            vars[i]->value = Value::num(double(s.vars[i]));
    return 1;
}

struct Compiler {
    using Label = Emitter::Label;
    static constexpr Reg base = Reg::rdi, x = Reg::rax, y = Reg::rcx, tmp = Reg::rbx;
    static constexpr Reg stack = Reg::r12, top = Reg::r13, dirty = Reg::r14, fuel = Reg::r15;
    static constexpr Reg args[] = {Reg::rsi, Reg::rdx};
    static constexpr auto& locals = Check::locals;
    Emitter e;
    Label entry = e.newLabel(), fail = e.newLabel();
    std::vector<Label> returns;
    std::vector<Check::Key> vars;
    const Fn& fn;
    unsigned arity, nodes = 0, calls = 0;
    explicit Compiler(const Fn& f) : fn(f), arity(f.argTypes.size() - 1) {}
    static Op* arg(const Op& op, unsigned i = 0) { return Check::arg(op, i); }
    static bool math(const std::string& n) {
        return n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul";
    }
    int slot(const Op& op) {
        const auto key = Check::key(op);
        auto it = std::find(vars.begin(), vars.end(), key);
        if (it != vars.end())
            return int(it - vars.begin());
        if (vars.size() == std::size(locals))
            return -1;
        vars.push_back(key);
        return int(vars.size() - 1);
    }
    bool atom(Op* op, Reg dst) {
        if (!op)
            return false;
        if (op->name == "xyo.arg") {
            auto i = uint64_t(op->attrInt("index", -1));
            if (i >= arity)
                return false;
            e.movRR(dst, args[i]);
        } else if (op->name == "xyo.getvar") {
            const int i = slot(*op);
            if (i < 0)
                return false;
            e.movRR(dst, locals[i]);
        } else {
            int32_t literal;
            if (!Check::constant(op, literal))
                return false;
            e.movImm(dst, literal);
        }
        return true;
    }
    bool expression(Op* op, Reg dst) {
        if (!op || !math(op->name))
            return atom(op, dst);
        if (!atom(arg(*op), dst))
            return false;
        int32_t k;
        if (op->name != "xyo.mul" && Check::constant(arg(*op, 1), k)) {
            if (op->name == "xyo.add")
                e.addImm(dst, k);
            else
                e.subImm(dst, k);
        } else {
            if (!atom(arg(*op, 1), tmp))
                return false;
            if (op->name == "xyo.add")
                e.addRR(dst, tmp);
            else if (op->name == "xyo.sub")
                e.subRR(dst, tmp);
            else
                e.imulRR(dst, tmp);
        }
        // Two nonnegative i32 inputs cannot overflow signed i64 or
        // generate -0. Negative and >i32 results both fail unsigned-above.
        e.cmpImm(dst, INT32_MAX);
        e.jcc(Cond::a, fail);
        return true;
    }
    bool branchFalse(Op* op, Label other) {
        if (!op || !expression(arg(*op), x))
            return false;
        int32_t k;
        if (Check::constant(arg(*op, 1), k))
            e.cmpImm(x, k);
        else {
            if (!expression(arg(*op, 1), y))
                return false;
            e.cmpRR(x, y);
        }
        if (op->name == "xyo.lt")
            e.jcc(Cond::ge, other);
        else if (op->name == "xyo.gt")
            e.jcc(Cond::le, other);
        else if (op->name == "xyo.eq")
            e.jcc(Cond::ne, other);
        else
            return false;
        return true;
    }
    bool invoke(Op& op, bool tail) {
        if (op.attrStr("callee") != fn.name || op.attrInt("rec") || op.attrInt("ret") ||
            !op.resultTypes.empty() || op.operands.size() != arity)
            return false;
        // Compute both actuals before overwriting either formal.
        if (!expression(arg(op), x) || (arity == 2 && !expression(arg(op, 1), y)))
            return false;
        ++calls;
        if (!tail) {
            e.cmpImm(top, maxDepth * (arity + 1));
            e.jcc(Cond::ae, fail);
            for (unsigned i = 0; i < arity; ++i)
                e.movRMIdx(stack, top, i * 8, args[i]);
            e.movImm(tmp, returns.size());
            e.movRMIdx(stack, top, arity * 8, tmp);
            e.addImm(top, arity + 1);
            returns.push_back(e.newLabel());
        }
        e.movRR(args[0], x);
        if (arity == 2)
            e.movRR(args[1], y);
        e.jmp(entry);
        if (!tail)
            e.bind(returns.back());
        return true;
    }
    bool block(Block& b, unsigned depth, bool tail) {
        if (depth > 8 || b.ops.empty() || (depth && !b.args.empty()))
            return false;
        std::vector<Op*> available;
        for (size_t j = 0; j < b.ops.size(); ++j) {
            auto& op = *b.ops[j];
            const auto& n = op.name;
            if (++nodes > 128 || (n != "xyo.if" && !op.regions.empty()))
                return false;
            // After CSE, constants and formals may dominate an entire branch.
            // Mutable reads and derived expressions must still be local and
            // must not cross another store, branch or self call.
            for (auto v : op.operands)
                if (!v.op || (v.op->name != "xyo.arg" && v.op->name != "xyo.const" &&
                              std::find(available.begin(), available.end(), v.op) == available.end()))
                    return false;
            const bool last = tail && j + 2 == b.ops.size();
            if (n == (depth ? "xyo.yield" : "func.return")) {
                return j + 1 == b.ops.size() && op.operands.empty();
            } else if (n == "xyo.setvar") {
                const int i = slot(op);
                if (i < 0 || !arg(op) || !math(arg(op)->name) || !expression(arg(op), x))
                    return false;
                e.movRR(locals[i], x);
                e.orImm(dirty, 1u << i);
            } else if (n == "xyo.call") {
                if (!invoke(op, last))
                    return false;
            } else if (n == "xyo.if") {
                auto other = e.newLabel(), done = e.newLabel();
                if (!op.resultTypes.empty() || op.regions.size() != 2 || !branchFalse(arg(op), other) ||
                    !block(*op.region(0)->entry(), depth + 1, last))
                    return false;
                e.jmp(done);
                e.bind(other);
                if (!block(*op.region(1)->entry(), depth + 1, last))
                    return false;
                e.bind(done);
            } else if (n == "xyo.arg" || n == "xyo.const" || n == "xyo.getvar" || math(n) ||
                       n == "xyo.eq" || n == "xyo.lt" || n == "xyo.gt" || n == "xyo.boolval") {
                available.push_back(&op);
                continue;
            } else
                return false;
            available.clear();
        }
        return false;
    }
    bool compile() {
        for (Reg r : {tmp, stack, top, dirty, fuel})
            e.push(r);
        e.movMR(stack, base, offsetof(State, frames));
        e.xorRR(top, top);
        e.movImm(dirty, 1u << std::size(locals)); // successful exit even with no writes
        e.movImm(fuel, maxVisits);
        for (unsigned i = 0; i < arity; ++i)
            e.movMR(args[i], base, offsetof(State, args) + 8 * i);
        for (unsigned i = 0; i < std::size(locals); ++i)
            e.movMR(locals[i], base, offsetof(State, vars) + 8 * i);
        e.bind(entry);
        e.subImm(fuel, 1);
        e.jcc(Cond::l, fail);
        if (!block(*fn.body, 0, true) || !calls || vars.empty())
            return false;
        auto success = e.newLabel(), done = e.newLabel();
        if (!returns.empty()) {
            e.testRR(top, top);
            e.jcc(Cond::e, success);
            e.subImm(top, arity + 1);
            for (unsigned i = 0; i < arity; ++i)
                e.movMRIdx(args[i], stack, top, 8 * i);
            if (returns.size() > 1) {
                e.movMRIdx(tmp, stack, top, arity * 8);
                for (size_t i = 0; i + 1 < returns.size(); ++i) {
                    e.cmpImm(tmp, i);
                    e.jcc(Cond::e, returns[i]);
                }
            }
            e.jmp(returns.back());
        }
        e.bind(success);
        for (size_t i = 0; i < vars.size(); ++i)
            e.movRM(base, offsetof(State, vars) + 8 * i, locals[i]);
        e.movRR(x, dirty);
        e.jmp(done);
        e.bind(fail);
        e.xorRR(x, x);
        e.bind(done);
        for (Reg r : {fuel, dirty, top, stack, tmp})
            e.pop(r);
        e.ret();
        e.resolve();
        return true;
    }
};

// Annotate only non-recursive entry edges *after* the MIR transformations.
// This leaves the original call's effect model, arguments and fallback intact.
inline void run(mlir::Module& m, ExecMem& mem) {
    if (const char* flag = std::getenv("XYO_NATIVE_INTEGER_CALLS"); flag && *flag == '0')
        return;
    std::unordered_map<std::string, std::vector<Op*>> sites;
    std::vector<Fn*> recursive;
    for (auto& fn : m.functions()) {
        bool self = false;
        auto walk = [&](auto& visit, Block& b) -> void {
            for (auto* op : b.ops) {
                if (op->name == "xyo.call" && !op->attrInt("rec") && !op->attrInt("ret") &&
                    op->resultTypes.empty() && !op->operands.empty() && op->operands.size() <= 2) {
                    auto name = op->attrStr("callee");
                    if (name == fn.name)
                        self = true;
                    else
                        sites[std::string(name)].push_back(op);
                }
                for (auto& r : op->regions)
                    for (auto& block : r->blocks)
                        visit(visit, *block);
            }
        };
        if (fn.body)
            walk(walk, *fn.body);
        if (self && fn.warp() && !fn.op->attrInt("ret") && fn.argTypes.size() >= 2 &&
            fn.argTypes.size() <= 3)
            recursive.push_back(&fn);
    }
    for (auto* fn : recursive) {
        auto it = sites.find(fn->name);
        if (it == sites.end())
            continue;
        auto c = std::make_unique<Compiler>(*fn);
        if (!c->compile())
            continue;
        const auto& code = c->e.code();
        auto* address = mem.alloc(code.size());
        if (!address)
            continue;
        std::memcpy(address, code.data(), code.size());
        for (auto* op : it->second) {
            if (op->operands.size() != c->arity)
                continue;
            op->attrs["integerCall"] = mlir::Attr::integer(reinterpret_cast<int64_t>(address));
            op->attrs["scalars"] = mlir::Attr::integer(c->vars.size());
            for (size_t i = 0; i < c->vars.size(); ++i) {
                op->attrs["scalarId" + std::to_string(i)] = mlir::Attr::str(c->vars[i].first);
                op->attrs["scalarName" + std::to_string(i)] = mlir::Attr::str(c->vars[i].second);
            }
        }
    }
}
} // namespace xyo::native::icall
