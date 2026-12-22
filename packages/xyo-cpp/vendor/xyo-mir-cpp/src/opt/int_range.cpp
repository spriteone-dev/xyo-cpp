// xyo-mir: integer promotion & interval analysis.
// Rust `src/opt/int_range.rs` の移植。
#include "xyo_mir/opt.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

using Interval = std::pair<int64_t, int64_t>;
using Env = std::unordered_map<ValueId, Interval>;
using VarRanges = std::unordered_map<VarId, Interval>;

constexpr int64_t kI64Min = std::numeric_limits<int64_t>::min();
constexpr int64_t kI64Max = std::numeric_limits<int64_t>::max();

std::optional<int64_t> asExactInt(double v) {
    if (!std::isfinite(v) || std::trunc(v) != v) return std::nullopt;
    if (v < static_cast<double>(kI64Min) || v > static_cast<double>(kI64Max)) {
        return std::nullopt;
    }
    // v == 2^63 (double(INT64_MAX)) passes the check above; Rust's `as`
    // saturates to INT64_MAX, avoid UB of the C++ cast in that case.
    if (v >= 9223372036854775808.0) return kI64Max;
    return static_cast<int64_t>(v);
}

int64_t clamp128(__int128 v) {
    if (v > kI64Max) return kI64Max;
    if (v < kI64Min) return kI64Min;
    return static_cast<int64_t>(v);
}
int64_t satAdd(int64_t a, int64_t b) { return clamp128(static_cast<__int128>(a) + b); }
int64_t satSub(int64_t a, int64_t b) { return clamp128(static_cast<__int128>(a) - b); }
int64_t satMul(int64_t a, int64_t b) { return clamp128(static_cast<__int128>(a) * b); }

Interval addIv(const Interval& a, const Interval& b) {
    return {satAdd(a.first, b.first), satAdd(a.second, b.second)};
}
Interval subIv(const Interval& a, const Interval& b) {
    return {satSub(a.first, b.second), satSub(a.second, b.first)};
}
Interval mulIv(const Interval& a, const Interval& b) {
    const int64_t p0 = satMul(a.first, b.first);
    const int64_t p1 = satMul(a.first, b.second);
    const int64_t p2 = satMul(a.second, b.first);
    const int64_t p3 = satMul(a.second, b.second);
    return {std::min(std::min(p0, p1), std::min(p2, p3)),
            std::max(std::max(p0, p1), std::max(p2, p3))};
}

std::optional<Interval> envGet(const Env& env, ValueId id) {
    auto it = env.find(id);
    if (it == env.end()) return std::nullopt;
    return it->second;
}

std::optional<Interval> inferOp(const Op& op, const Env& env, const VarRanges& varRanges) {
    switch (op.kind) {
        case OpKind::ConstF64: {
            std::optional<int64_t> i = asExactInt(op.f64Value);
            if (!i) return std::nullopt;
            return Interval{*i, *i};
        }
        case OpKind::ConstI64:
            return Interval{op.i64Value, op.i64Value};
        case OpKind::I64Add:
        case OpKind::F64Add: {
            std::optional<Interval> x = envGet(env, op.a);
            std::optional<Interval> y = envGet(env, op.b);
            if (!x || !y) return std::nullopt;
            return addIv(*x, *y);
        }
        case OpKind::I64Sub:
        case OpKind::F64Sub: {
            std::optional<Interval> x = envGet(env, op.a);
            std::optional<Interval> y = envGet(env, op.b);
            if (!x || !y) return std::nullopt;
            return subIv(*x, *y);
        }
        case OpKind::I64Mul:
        case OpKind::F64Mul: {
            std::optional<Interval> x = envGet(env, op.a);
            std::optional<Interval> y = envGet(env, op.b);
            if (!x || !y) return std::nullopt;
            return mulIv(*x, *y);
        }
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::F64Floor:
        case OpKind::F64Ceil:
        case OpKind::F64Round:
            return envGet(env, op.a);
        case OpKind::ListLen:
            return Interval{0, kI64Max};
        case OpKind::VarGetF64: {
            auto it = varRanges.find(op.var);
            if (it == varRanges.end()) return std::nullopt;
            return it->second;
        }
        default:
            return std::nullopt;
    }
}

void walkInfer(const Region& region, Env& env, const VarRanges& varRanges) {
    for (const OpNode& node : region.ops) {
        if (std::optional<Interval> iv = inferOp(node.op, env, varRanges)) {
            for (const OpResult& res : node.results) env[res.id] = *iv;
        }
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf: {
                Env child = env;
                walkInfer(*op.thenRegion, child, varRanges);
                if (op.elseRegion) {
                    Env child2 = env;
                    walkInfer(**op.elseRegion, child2, varRanges);
                }
                break;
            }
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach: {
                Env child = env;
                walkInfer(*op.body, child, varRanges);
                break;
            }
            case OpKind::CtrlWhile: {
                Env child = env;
                walkInfer(*op.condRegion, child, varRanges);
                Env child2 = env;
                walkInfer(*op.bodyRegion, child2, varRanges);
                break;
            }
            default:
                break;
        }
    }
}

void collectVarStores(const Region& region,
                      std::vector<std::pair<VarId, ValueId>>& out) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        if (op.kind == OpKind::VarSet || op.kind == OpKind::VarSetF64) {
            out.emplace_back(op.var, op.value);
        }
        switch (op.kind) {
            case OpKind::CtrlIf:
                collectVarStores(*op.thenRegion, out);
                if (op.elseRegion) collectVarStores(**op.elseRegion, out);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectVarStores(*op.body, out);
                break;
            case OpKind::CtrlWhile:
                collectVarStores(*op.condRegion, out);
                collectVarStores(*op.bodyRegion, out);
                break;
            default:
                break;
        }
    }
}

void collectListStores(const Region& region,
                       std::vector<std::pair<ListId, ValueId>>& out) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::ListReplace:
            case OpKind::ListReplaceF64:
            case OpKind::ListPush:
            case OpKind::ListInsert:
                out.emplace_back(op.list, op.value);
                break;
            default:
                break;
        }
        switch (op.kind) {
            case OpKind::CtrlIf:
                collectListStores(*op.thenRegion, out);
                if (op.elseRegion) collectListStores(**op.elseRegion, out);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectListStores(*op.body, out);
                break;
            case OpKind::CtrlWhile:
                collectListStores(*op.condRegion, out);
                collectListStores(*op.bodyRegion, out);
                break;
            default:
                break;
        }
    }
}

struct BodyEnvs {
    std::vector<Env> procEnvs;
    std::vector<Env> scriptEnvs;
};

BodyEnvs computeEnvs(const std::vector<Procedure>& procs,
                     const std::vector<Script>& scripts, const VarRanges& varRanges) {
    BodyEnvs out;
    out.procEnvs.reserve(procs.size());
    out.scriptEnvs.reserve(scripts.size());
    for (const Procedure& proc : procs) {
        Env env;
        walkInfer(proc.body, env, varRanges);
        out.procEnvs.push_back(std::move(env));
    }
    for (const Script& script : scripts) {
        Env env;
        walkInfer(script.body, env, varRanges);
        out.scriptEnvs.push_back(std::move(env));
    }
    return out;
}

using Remap = std::unordered_map<ValueId, ValueId>;

void remapOne(ValueId& v, const Remap& map) {
    auto it = map.find(v);
    if (it != map.end()) v = it->second;
}
void remapMany(std::vector<ValueId>& vals, const Remap& map) {
    for (ValueId& v : vals) remapOne(v, map);
}

void remapOp(Op& op, const Remap& map) {
    switch (op.kind) {
        case OpKind::ConstF64:
        case OpKind::ConstI64:
        case OpKind::ConstBool:
        case OpKind::ConstStr:
        case OpKind::VarGet:
        case OpKind::VarGetF64:
        case OpKind::ListLen:
        case OpKind::ListContents:
        case OpKind::ListDeleteAll:
        case OpKind::CtrlStop:
        case OpKind::Yield:
            break;
        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
        case OpKind::CastToBool:
        case OpKind::CastToStr:
        case OpKind::CastBox:
        case OpKind::ScStrLen:
        case OpKind::F64Neg:
        case OpKind::F64Abs:
        case OpKind::F64Floor:
        case OpKind::F64Ceil:
        case OpKind::F64Round:
        case OpKind::F64Sqrt:
        case OpKind::F64Sin:
        case OpKind::F64Cos:
        case OpKind::F64Tan:
        case OpKind::F64Asin:
        case OpKind::F64Acos:
        case OpKind::F64Atan:
        case OpKind::F64Ln:
        case OpKind::F64Log10:
        case OpKind::F64Exp:
        case OpKind::F64Pow10:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::BoolNot:
            remapOne(op.a, map);
            break;
        case OpKind::ListDelete:
        case OpKind::ListGet:
        case OpKind::ListGetF64:
            remapOne(op.index, map);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            remapOne(op.item, map);
            break;
        case OpKind::ScAdd:
        case OpKind::ScSub:
        case OpKind::ScMul:
        case OpKind::ScDiv:
        case OpKind::ScMod:
        case OpKind::ScEq:
        case OpKind::ScLt:
        case OpKind::ScGt:
        case OpKind::ScJoin:
        case OpKind::ScLetterOf:
        case OpKind::ScStrContains:
        case OpKind::ScRandom:
        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
            remapOne(op.a, map);
            remapOne(op.b, map);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
        case OpKind::ListPush:
            remapOne(op.value, map);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
        case OpKind::ListInsert:
            remapOne(op.index, map);
            remapOne(op.value, map);
            break;
        case OpKind::Host:
        case OpKind::ExtCall:
        case OpKind::CtrlCall:
        case OpKind::HostCall:
            remapMany(op.args, map);
            break;
        case OpKind::ListZip:
            remapOne(op.len, map);
            break;
        case OpKind::ListMapScalar:
            remapOne(op.scalar, map);
            remapOne(op.len, map);
            break;
        case OpKind::CtrlIf:
            remapOne(op.cond, map);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
            remapOne(op.count, map);
            remapMany(op.initArgs, map);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            remapMany(op.initArgs, map);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            remapMany(op.values, map);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue) remapOne(*op.returnValue, map);
            break;
    }
}

void remapRegion(Region& region, const Remap& map) {
    if (map.empty()) return;
    for (OpNode& node : region.ops) {
        remapOp(node.op, map);
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                remapRegion(*op.thenRegion, map);
                if (op.elseRegion) remapRegion(**op.elseRegion, map);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                remapRegion(*op.body, map);
                break;
            case OpKind::CtrlWhile:
                remapRegion(*op.condRegion, map);
                remapRegion(*op.bodyRegion, map);
                break;
            default:
                break;
        }
    }
}

void collectRedundant(const Region& region, Env& env, const VarRanges& varRanges,
                      Remap& out) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        if (op.kind == OpKind::F64Floor || op.kind == OpKind::F64Ceil ||
            op.kind == OpKind::F64Round) {
            if (env.find(op.a) != env.end() && node.results.size() == 1) {
                out[node.results[0].id] = op.a;
            }
        }
        if (std::optional<Interval> iv = inferOp(op, env, varRanges)) {
            for (const OpResult& res : node.results) env[res.id] = *iv;
        }
        switch (op.kind) {
            case OpKind::CtrlIf: {
                Env child = env;
                collectRedundant(*op.thenRegion, child, varRanges, out);
                if (op.elseRegion) {
                    Env child2 = env;
                    collectRedundant(**op.elseRegion, child2, varRanges, out);
                }
                break;
            }
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach: {
                Env child = env;
                collectRedundant(*op.body, child, varRanges, out);
                break;
            }
            case OpKind::CtrlWhile: {
                Env child = env;
                collectRedundant(*op.condRegion, child, varRanges, out);
                Env child2 = env;
                collectRedundant(*op.bodyRegion, child2, varRanges, out);
                break;
            }
            default:
                break;
        }
    }
}

size_t removeRedundant(Region& region, const std::unordered_set<ValueId>& redundant) {
    size_t removed = 0;
    std::vector<OpNode> kept;
    kept.reserve(region.ops.size());
    for (OpNode& node : region.ops) {
        const bool isRound =
            node.op.kind == OpKind::F64Floor || node.op.kind == OpKind::F64Ceil ||
            node.op.kind == OpKind::F64Round;
        const bool dropIt = isRound && node.results.size() == 1 &&
                            redundant.find(node.results[0].id) != redundant.end();
        if (dropIt) {
            removed += 1;
        } else {
            kept.push_back(std::move(node));
        }
    }
    region.ops = std::move(kept);
    for (OpNode& node : region.ops) {
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                removed += removeRedundant(*op.thenRegion, redundant);
                if (op.elseRegion) removed += removeRedundant(**op.elseRegion, redundant);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                removed += removeRedundant(*op.body, redundant);
                break;
            case OpKind::CtrlWhile:
                removed += removeRedundant(*op.condRegion, redundant);
                removed += removeRedundant(*op.bodyRegion, redundant);
                break;
            default:
                break;
        }
    }
    return removed;
}

} // namespace

size_t runIntRange(Module& module) {
    size_t count = 0;
    for (Target& target : module.targets) {
        VarRanges varRanges;
        for (const VarDecl& decl : target.variables) {
            if (decl.facts.intRange) {
                varRanges[decl.id] = {decl.facts.intRange->min, decl.facts.intRange->max};
            }
        }

        BodyEnvs pass1 = computeEnvs(target.procedures, target.scripts, varRanges);

        std::vector<std::vector<std::pair<VarId, ValueId>>> varStoreLists;
        for (const Procedure& proc : target.procedures) {
            std::vector<std::pair<VarId, ValueId>> s;
            collectVarStores(proc.body, s);
            varStoreLists.push_back(std::move(s));
        }
        for (const Script& script : target.scripts) {
            std::vector<std::pair<VarId, ValueId>> s;
            collectVarStores(script.body, s);
            varStoreLists.push_back(std::move(s));
        }
        std::vector<const Env*> allEnvs;
        for (const Env& e : pass1.procEnvs) allEnvs.push_back(&e);
        for (const Env& e : pass1.scriptEnvs) allEnvs.push_back(&e);

        std::vector<std::pair<VarId, Interval>> provenVars;
        for (const VarDecl& decl : target.variables) {
            if (decl.facts.isCloud || decl.facts.isMonitoredSlider) continue;
            std::optional<int64_t> initOpt = asExactInt(decl.initialNumber);
            if (!initOpt) continue;
            int64_t lo = *initOpt;
            int64_t hi = *initOpt;
            bool ok = true;
            for (size_t bi = 0; bi < varStoreLists.size() && ok; ++bi) {
                const Env& env = *allEnvs[bi];
                for (const auto& [var, value] : varStoreLists[bi]) {
                    if (var != decl.id) continue;
                    std::optional<Interval> got = envGet(env, value);
                    if (got) {
                        lo = std::min(lo, got->first);
                        hi = std::max(hi, got->second);
                    } else {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) continue;
            provenVars.emplace_back(decl.id, Interval{lo, hi});
        }
        for (const auto& [var, iv] : provenVars) {
            for (VarDecl& decl : target.variables) {
                if (decl.id != var) continue;
                const std::optional<IntRange> want = IntRange(iv.first, iv.second);
                const bool changedRange = decl.facts.intRange != want;
                if (changedRange) {
                    decl.facts.intRange = want;
                    count += 1;
                }
                const TypeMask narrowed = decl.facts.typeMask == TypeMask::NONE
                                              ? TypeMask::NUMBER_INT
                                              : (decl.facts.typeMask & TypeMask::NUMBER_INT);
                if (narrowed != TypeMask::NONE && narrowed != decl.facts.typeMask) {
                    decl.facts.typeMask = narrowed;
                    if (!changedRange) count += 1;
                } else if (changedRange && decl.facts.typeMask == TypeMask::NONE) {
                    decl.facts.typeMask = TypeMask::NUMBER_INT;
                }
                varRanges[var] = iv;
                break;
            }
        }

        BodyEnvs pass2 = computeEnvs(target.procedures, target.scripts, varRanges);
        std::vector<const Env*> allEnvs2;
        for (const Env& e : pass2.procEnvs) allEnvs2.push_back(&e);
        for (const Env& e : pass2.scriptEnvs) allEnvs2.push_back(&e);

        std::vector<std::vector<std::pair<ListId, ValueId>>> listStoreLists;
        for (const Procedure& proc : target.procedures) {
            std::vector<std::pair<ListId, ValueId>> s;
            collectListStores(proc.body, s);
            listStoreLists.push_back(std::move(s));
        }
        for (const Script& script : target.scripts) {
            std::vector<std::pair<ListId, ValueId>> s;
            collectListStores(script.body, s);
            listStoreLists.push_back(std::move(s));
        }

        std::vector<std::pair<ListId, Interval>> provenLists;
        for (const ListDecl& decl : target.lists) {
            std::vector<int64_t> inits;
            bool ok = true;
            for (double f : decl.initialNumbers) {
                std::optional<int64_t> i = asExactInt(f);
                if (i) {
                    inits.push_back(*i);
                } else {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            int64_t lo = 0;
            int64_t hi = 0;
            if (!inits.empty()) {
                lo = *std::min_element(inits.begin(), inits.end());
                hi = *std::max_element(inits.begin(), inits.end());
            }
            for (size_t bi = 0; bi < listStoreLists.size() && ok; ++bi) {
                const Env& env = *allEnvs2[bi];
                for (const auto& [list, value] : listStoreLists[bi]) {
                    if (list != decl.id) continue;
                    std::optional<Interval> got = envGet(env, value);
                    if (got) {
                        lo = std::min(lo, got->first);
                        hi = std::max(hi, got->second);
                    } else {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) continue;
            lo = std::min(lo, static_cast<int64_t>(0));
            hi = std::max(hi, static_cast<int64_t>(0));
            provenLists.emplace_back(decl.id, Interval{lo, hi});
        }
        for (const auto& [list, iv] : provenLists) {
            for (ListDecl& decl : target.lists) {
                if (decl.id != list) continue;
                const std::optional<IntRange> want = IntRange(iv.first, iv.second);
                const bool changed = decl.facts.elemIntRange != want || !decl.facts.denseNumeric;
                if (changed) {
                    decl.facts.elemIntRange = want;
                    decl.facts.denseNumeric = true;
                    count += 1;
                }
                break;
            }
        }

        const size_t nProcs = target.procedures.size();
        const size_t nBodies = nProcs + target.scripts.size();
        for (size_t bi = 0; bi < nBodies; ++bi) {
            Remap redundant;
            if (bi < nProcs) {
                Env env;
                collectRedundant(target.procedures[bi].body, env, varRanges, redundant);
            } else {
                Env env;
                collectRedundant(target.scripts[bi - nProcs].body, env, varRanges, redundant);
            }
            if (redundant.empty()) continue;
            std::unordered_set<ValueId> dead;
            dead.reserve(redundant.size());
            for (const auto& kv : redundant) dead.insert(kv.first);
            if (bi < nProcs) {
                remapRegion(target.procedures[bi].body, redundant);
                count += removeRedundant(target.procedures[bi].body, dead);
            } else {
                const size_t si = bi - nProcs;
                remapRegion(target.scripts[si].body, redundant);
                count += removeRedundant(target.scripts[si].body, dead);
            }
        }
    }
    return count;
}

} // namespace xyo::mir::opt
