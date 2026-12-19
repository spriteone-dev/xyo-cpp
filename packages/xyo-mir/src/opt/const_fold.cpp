// xyo-mir: 定数畳み込み（Rust `src/opt/const_fold.rs` の移植）。
// 既知定数に対する純粋スカラー演算を `Const*` へ置換する（正確な Scratch 3.0
// セマンティクスを `xyo::mir::cast` 経由で使う）。定数条件の `CtrlIf` 簡素化と、
// 非正の定数カウントを持つ `CtrlRepeat` の除去も行う。
#include "xyo_mir/opt.hpp"

#include "xyo_mir/cast.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

struct ConstVal {
    enum class K { F64, I64, Bool, Str };
    K kind = K::F64;
    double f = 0.0;
    int64_t i = 0;
    bool b = false;
    StrId s = 0;

    static ConstVal f64(double v) { ConstVal c; c.kind = K::F64; c.f = v; return c; }
    static ConstVal i64(int64_t v) { ConstVal c; c.kind = K::I64; c.i = v; return c; }
    static ConstVal boolean(bool v) { ConstVal c; c.kind = K::Bool; c.b = v; return c; }
    static ConstVal str(StrId v) { ConstVal c; c.kind = K::Str; c.s = v; return c; }
};

using ConstMap = std::unordered_map<ValueId, ConstVal>;

std::optional<ConstVal> getConst(const ConstMap& consts, ValueId id) {
    auto it = consts.find(id);
    if (it == consts.end()) return std::nullopt;
    return it->second;
}

bool getF1(const ConstMap& consts, ValueId a, double& out) {
    auto c = getConst(consts, a);
    if (c && c->kind == ConstVal::K::F64) { out = c->f; return true; }
    return false;
}

bool getF2(const ConstMap& consts, ValueId a, ValueId b, double& x, double& y) {
    return getF1(consts, a, x) && getF1(consts, b, y);
}

bool getI2(const ConstMap& consts, ValueId a, ValueId b, int64_t& x, int64_t& y) {
    auto ca = getConst(consts, a);
    auto cb = getConst(consts, b);
    if (ca && cb && ca->kind == ConstVal::K::I64 && cb->kind == ConstVal::K::I64) {
        x = ca->i;
        y = cb->i;
        return true;
    }
    return false;
}

bool getB2(const ConstMap& consts, ValueId a, ValueId b, bool& x, bool& y) {
    auto ca = getConst(consts, a);
    auto cb = getConst(consts, b);
    if (ca && cb && ca->kind == ConstVal::K::Bool && cb->kind == ConstVal::K::Bool) {
        x = ca->b;
        y = cb->b;
        return true;
    }
    return false;
}

struct Step {
    enum class Kind { Replace, TakeBranch, Remove, Keep };
    Kind kind = Kind::Keep;
    Op op{};
    ConstVal val{};
    TypeMask mask{};
    bool taken = false;

    static Step keep() { return Step{}; }
    static Step remove() { Step s; s.kind = Kind::Remove; return s; }
    static Step takeBranch(bool t) { Step s; s.kind = Kind::TakeBranch; s.taken = t; return s; }
    static Step replace(Op o, ConstVal v, TypeMask m) {
        Step s; s.kind = Kind::Replace; s.op = std::move(o); s.val = v; s.mask = m; return s;
    }
};

Step mkF64(double v) {
    return Step::replace(Op::constF64(v), ConstVal::f64(v), TypeMask::fromF64(v));
}
Step mkI64(int64_t v) {
    return Step::replace(Op::constI64(v), ConstVal::i64(v), TypeMask::NUMBER_INT);
}
Step mkBool(bool v) {
    return Step::replace(Op::constBool(v), ConstVal::boolean(v), TypeMask::BOOLEAN);
}

double scratchRound(double x) {
    if (!std::isfinite(x)) return x;
    return std::floor(x + 0.5);
}

double toDegrees(double rad) {
    const double pi = std::acos(-1.0);
    return rad * (180.0 / pi);
}

// Rust `as i64` の飽和トランケーション。
int64_t saturatingF64ToI64(double x) {
    if (std::isnan(x)) return 0;
    if (x >= static_cast<double>(std::numeric_limits<int64_t>::max()))
        return std::numeric_limits<int64_t>::max();
    if (x <= static_cast<double>(std::numeric_limits<int64_t>::min()))
        return std::numeric_limits<int64_t>::min();
    return static_cast<int64_t>(x);
}

int64_t wrapAdd(int64_t x, int64_t y) {
    return static_cast<int64_t>(static_cast<uint64_t>(x) + static_cast<uint64_t>(y));
}
int64_t wrapSub(int64_t x, int64_t y) {
    return static_cast<int64_t>(static_cast<uint64_t>(x) - static_cast<uint64_t>(y));
}
int64_t wrapMul(int64_t x, int64_t y) {
    return static_cast<int64_t>(static_cast<uint64_t>(x) * static_cast<uint64_t>(y));
}

bool containsCtrlContinue(const Region& region) {
    for (const OpNode& node : region.ops) {
        switch (node.op.kind) {
            case OpKind::CtrlContinue:
                return true;
            case OpKind::CtrlIf:
                if (containsCtrlContinue(*node.op.thenRegion)) return true;
                if (node.op.elseRegion && containsCtrlContinue(**node.op.elseRegion)) return true;
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForEach:
            case OpKind::CtrlForever:
                if (containsCtrlContinue(*node.op.body)) return true;
                break;
            case OpKind::CtrlWhile:
                if (containsCtrlContinue(*node.op.condRegion)) return true;
                if (containsCtrlContinue(*node.op.bodyRegion)) return true;
                break;
            default:
                break;
        }
    }
    return false;
}

void recordIfConst(const OpNode& node, ConstMap& consts) {
    if (node.results.empty()) return;
    ConstVal v;
    switch (node.op.kind) {
        case OpKind::ConstF64: v = ConstVal::f64(node.op.f64Value); break;
        case OpKind::ConstI64: v = ConstVal::i64(node.op.i64Value); break;
        case OpKind::ConstBool: v = ConstVal::boolean(node.op.boolValue); break;
        case OpKind::ConstStr: v = ConstVal::str(node.op.strValue); break;
        default: return;
    }
    consts[node.results[0].id] = v;
}

Step plan(const OpNode& node, const ConstMap& consts, const std::vector<std::string>& strings) {
    double x = 0.0;
    double y = 0.0;
    int64_t ix = 0;
    int64_t iy = 0;
    bool bx = false;
    bool by = false;
    const Op& op = node.op;

    switch (op.kind) {
        case OpKind::F64Add: return getF2(consts, op.a, op.b, x, y) ? mkF64(x + y) : Step::keep();
        case OpKind::F64Sub: return getF2(consts, op.a, op.b, x, y) ? mkF64(x - y) : Step::keep();
        case OpKind::F64Mul: return getF2(consts, op.a, op.b, x, y) ? mkF64(x * y) : Step::keep();
        case OpKind::F64Div: return getF2(consts, op.a, op.b, x, y) ? mkF64(x / y) : Step::keep();
        case OpKind::F64Mod:
            return getF2(consts, op.a, op.b, x, y) ? mkF64(cast::scratchMod(x, y)) : Step::keep();
        case OpKind::F64Neg: return getF1(consts, op.a, x) ? mkF64(-x) : Step::keep();
        case OpKind::F64Abs: return getF1(consts, op.a, x) ? mkF64(std::fabs(x)) : Step::keep();
        case OpKind::F64Floor: return getF1(consts, op.a, x) ? mkF64(std::floor(x)) : Step::keep();
        case OpKind::F64Ceil: return getF1(consts, op.a, x) ? mkF64(std::ceil(x)) : Step::keep();
        case OpKind::F64Round: return getF1(consts, op.a, x) ? mkF64(scratchRound(x)) : Step::keep();
        case OpKind::F64Sqrt: return getF1(consts, op.a, x) ? mkF64(std::sqrt(x)) : Step::keep();
        case OpKind::F64Sin: return getF1(consts, op.a, x) ? mkF64(cast::scratchSin(x)) : Step::keep();
        case OpKind::F64Cos: return getF1(consts, op.a, x) ? mkF64(cast::scratchCos(x)) : Step::keep();
        case OpKind::F64Tan: return getF1(consts, op.a, x) ? mkF64(cast::scratchTan(x)) : Step::keep();
        case OpKind::F64Asin:
            return getF1(consts, op.a, x) ? mkF64(toDegrees(std::asin(x))) : Step::keep();
        case OpKind::F64Acos:
            return getF1(consts, op.a, x) ? mkF64(toDegrees(std::acos(x))) : Step::keep();
        case OpKind::F64Atan:
            return getF1(consts, op.a, x) ? mkF64(toDegrees(std::atan(x))) : Step::keep();
        case OpKind::F64Ln: return getF1(consts, op.a, x) ? mkF64(std::log(x)) : Step::keep();
        case OpKind::F64Log10: return getF1(consts, op.a, x) ? mkF64(std::log10(x)) : Step::keep();
        case OpKind::F64Exp: return getF1(consts, op.a, x) ? mkF64(std::exp(x)) : Step::keep();
        case OpKind::F64Pow10:
            return getF1(consts, op.a, x) ? mkF64(std::pow(10.0, x)) : Step::keep();
        case OpKind::F64Eq: return getF2(consts, op.a, op.b, x, y) ? mkBool(x == y) : Step::keep();
        case OpKind::F64Lt: return getF2(consts, op.a, op.b, x, y) ? mkBool(x < y) : Step::keep();
        case OpKind::F64Gt: return getF2(consts, op.a, op.b, x, y) ? mkBool(x > y) : Step::keep();
        case OpKind::I64Add: return getI2(consts, op.a, op.b, ix, iy) ? mkI64(wrapAdd(ix, iy)) : Step::keep();
        case OpKind::I64Sub: return getI2(consts, op.a, op.b, ix, iy) ? mkI64(wrapSub(ix, iy)) : Step::keep();
        case OpKind::I64Mul: return getI2(consts, op.a, op.b, ix, iy) ? mkI64(wrapMul(ix, iy)) : Step::keep();
        case OpKind::I64Eq: return getI2(consts, op.a, op.b, ix, iy) ? mkBool(ix == iy) : Step::keep();
        case OpKind::I64Lt: return getI2(consts, op.a, op.b, ix, iy) ? mkBool(ix < iy) : Step::keep();
        case OpKind::I64Gt: return getI2(consts, op.a, op.b, ix, iy) ? mkBool(ix > iy) : Step::keep();
        case OpKind::I64ToF64: {
            auto c = getConst(consts, op.a);
            if (c && c->kind == ConstVal::K::I64) return mkF64(static_cast<double>(c->i));
            return Step::keep();
        }
        case OpKind::F64ToI64: {
            auto c = getConst(consts, op.a);
            if (c && c->kind == ConstVal::K::F64) return mkI64(saturatingF64ToI64(c->f));
            return Step::keep();
        }
        case OpKind::BoolNot: {
            auto c = getConst(consts, op.a);
            if (c && c->kind == ConstVal::K::Bool) return mkBool(!c->b);
            return Step::keep();
        }
        case OpKind::BoolAnd:
            return getB2(consts, op.a, op.b, bx, by) ? mkBool(bx && by) : Step::keep();
        case OpKind::BoolOr:
            return getB2(consts, op.a, op.b, bx, by) ? mkBool(bx || by) : Step::keep();
        case OpKind::CastToNum: {
            auto c = getConst(consts, op.a);
            if (!c) return Step::keep();
            switch (c->kind) {
                case ConstVal::K::F64: return mkF64(c->f);
                case ConstVal::K::I64: return mkF64(static_cast<double>(c->i));
                case ConstVal::K::Bool: return mkF64(c->b ? 1.0 : 0.0);
                case ConstVal::K::Str:
                    if (static_cast<size_t>(c->s) < strings.size())
                        return mkF64(cast::toNumber(cast::ScratchVal::string(strings[c->s])));
                    return Step::keep();
            }
            return Step::keep();
        }
        case OpKind::CtrlIf: {
            if (!node.results.empty()) return Step::keep();
            auto c = getConst(consts, op.cond);
            if (!c || c->kind != ConstVal::K::Bool) return Step::keep();
            const bool taken = c->b;
            if (!op.thenRegion->params.empty()) return Step::keep();
            if (op.elseRegion && !(*op.elseRegion)->params.empty()) return Step::keep();
            const Region* branch = nullptr;
            if (taken) {
                branch = &*op.thenRegion;
            } else if (op.elseRegion) {
                branch = &**op.elseRegion;
            }
            if (branch && containsCtrlContinue(*branch)) return Step::keep();
            return Step::takeBranch(taken);
        }
        case OpKind::CtrlRepeat: {
            if (!node.results.empty()) return Step::keep();
            auto c = getConst(consts, op.count);
            if (!c) return Step::keep();
            double n = 0.0;
            switch (c->kind) {
                case ConstVal::K::F64: n = std::isnan(c->f) ? 0.0 : c->f; break;
                case ConstVal::K::I64: n = static_cast<double>(c->i); break;
                case ConstVal::K::Bool: n = c->b ? 1.0 : 0.0; break;
                case ConstVal::K::Str:
                    if (static_cast<size_t>(c->s) >= strings.size()) return Step::keep();
                    n = cast::toNumber(cast::ScratchVal::string(strings[c->s]));
                    break;
            }
            return n <= 0.0 ? Step::remove() : Step::keep();
        }
        default:
            return Step::keep();
    }
}

size_t foldRegion(Region& region, const std::vector<std::string>& strings, ConstMap& consts);

size_t foldChildRegions(Op& op, const std::vector<std::string>& strings, const ConstMap& consts) {
    switch (op.kind) {
        case OpKind::CtrlIf: {
            ConstMap copyThen = consts;
            size_t n = foldRegion(*op.thenRegion, strings, copyThen);
            if (op.elseRegion) {
                ConstMap copyElse = consts;
                n += foldRegion(**op.elseRegion, strings, copyElse);
            }
            return n;
        }
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
        case OpKind::CtrlForever: {
            ConstMap copy = consts;
            return foldRegion(*op.body, strings, copy);
        }
        case OpKind::CtrlWhile: {
            ConstMap copyCond = consts;
            size_t n = foldRegion(*op.condRegion, strings, copyCond);
            ConstMap copyBody = consts;
            n += foldRegion(*op.bodyRegion, strings, copyBody);
            return n;
        }
        default:
            return 0;
    }
}

size_t foldRegion(Region& region, const std::vector<std::string>& strings, ConstMap& consts) {
    for (const BlockParam& p : region.params) consts.erase(p.id);
    size_t folded = 0;
    size_t i = 0;
    while (i < region.ops.size()) {
        folded += foldChildRegions(region.ops[i].op, strings, consts);
        Step step = plan(region.ops[i], consts, strings);
        switch (step.kind) {
            case Step::Kind::Replace: {
                OpNode& node = region.ops[i];
                node.op = std::move(step.op);
                node.effects = EffectMask::PURE;
                if (!node.results.empty()) {
                    node.results[0].mask = step.mask;
                    consts[node.results[0].id] = step.val;
                }
                folded += 1;
                i += 1;
                break;
            }
            case Step::Kind::TakeBranch: {
                OpNode node = std::move(region.ops[i]);
                region.ops.erase(region.ops.begin() + static_cast<std::ptrdiff_t>(i));
                if (node.op.kind == OpKind::CtrlIf) {
                    Region branch;
                    if (step.taken) {
                        branch = *node.op.thenRegion;
                    } else if (node.op.elseRegion) {
                        branch = **node.op.elseRegion;
                    }
                    const size_t n = branch.ops.size();
                    for (size_t k = 0; k < n; ++k) {
                        region.ops.insert(region.ops.begin() +
                                              static_cast<std::ptrdiff_t>(i + k),
                                          branch.ops[k]);
                    }
                    for (size_t j = 0; j < n; ++j) recordIfConst(region.ops[i + j], consts);
                    folded += 1;
                    i += n;
                }
                break;
            }
            case Step::Kind::Remove:
                region.ops.erase(region.ops.begin() + static_cast<std::ptrdiff_t>(i));
                folded += 1;
                break;
            case Step::Kind::Keep:
                recordIfConst(region.ops[i], consts);
                i += 1;
                break;
        }
    }
    return folded;
}

} // namespace

size_t runConstFold(Module& module) {
    const std::vector<std::string> strings = module.strings;
    size_t total = 0;
    for (;;) {
        size_t changed = 0;
        for (Target& target : module.targets) {
            for (Procedure& proc : target.procedures) {
                ConstMap consts;
                changed += foldRegion(proc.body, strings, consts);
            }
            for (Script& script : target.scripts) {
                ConstMap consts;
                changed += foldRegion(script.body, strings, consts);
            }
        }
        total += changed;
        if (changed == 0) break;
    }
    return total;
}

} // namespace xyo::mir::opt
