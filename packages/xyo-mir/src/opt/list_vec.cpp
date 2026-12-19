// xyo-mir: リストベクトル化と dense numeric 融合（Rust `src/opt/list_vec.rs` の移植）。
// - runFuseListNumeric: dense_numeric リストの ListGet + CastToNum を ListGetF64 へ融合。
// - runListVec: 要素別 CtrlForEach / affine CtrlRepeat を ListZip / ListMapScalar へ持ち上げ。
#include "xyo_mir/opt.hpp"

#include <cstdint>
#include <limits>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

// Loops whose bodies touch any of these effects can never be vectorized.
EffectMask forbiddenBodyEffects() {
    return EffectMask::MAY_YIELD | EffectMask::SPAWNS_OR_STOPS | EffectMask::WRITES_VAR |
           EffectMask::WRITES_HOST;
}

struct LiftPlan {
    bool isZip = false;
    ListId dst = 0;
    ListId lhs = 0;   // Zip
    ListId rhs = 0;   // Zip
    ListId src = 0;   // MapScalar
    ValueId scalar = 0;  // MapScalar
    std::optional<double> hoistedConst;  // MapScalar
    ListBinOp binOp = ListBinOp::Add;
    // True when `count` is F64 and needs an F64ToI64 conversion node.
    // False when `count` is already I64 and can be reused as `len` directly.
    bool needsLenConv = false;
};

struct BinOpInfo {
    ListBinOp binOp;
    ValueId a;
    ValueId b;
};

std::optional<BinOpInfo> mapBinop(const Op& op) {
    switch (op.kind) {
        case OpKind::F64Add: return BinOpInfo{ListBinOp::Add, op.a, op.b};
        case OpKind::F64Sub: return BinOpInfo{ListBinOp::Sub, op.a, op.b};
        case OpKind::F64Mul: return BinOpInfo{ListBinOp::Mul, op.a, op.b};
        case OpKind::F64Div: return BinOpInfo{ListBinOp::Div, op.a, op.b};
        default: return std::nullopt;
    }
}

uint32_t freshId(uint32_t& nextId) {
    const uint32_t id = nextId;
    if (nextId != std::numeric_limits<uint32_t>::max()) ++nextId;
    return id;
}

uint32_t saturatingAdd1(uint32_t v) {
    return v == std::numeric_limits<uint32_t>::max() ? v : v + 1;
}

/// Recursively reject bodies with scheduler/host/var-write effects or list
/// resizing ops. WRITES_LIST itself is allowed (the element store is the
/// point); only ListPush/ListDelete/ListDeleteAll (and ListInsert) are rejected.
bool bodyIsClean(const Region& region) {
    for (const OpNode& node : region.ops) {
        if (node.effects.intersects(forbiddenBodyEffects())) {
            return false;
        }
        switch (node.op.kind) {
            case OpKind::ListPush:
            case OpKind::ListInsert:
            case OpKind::ListDelete:
            case OpKind::ListDeleteAll:
            case OpKind::Yield:
            case OpKind::CtrlStop:
            case OpKind::CtrlCall:
            case OpKind::HostCall:
            case OpKind::Host:
            case OpKind::ExtCall:
            case OpKind::VarSet:
            case OpKind::VarSetF64:
                return false;
            case OpKind::CtrlIf: {
                if (!bodyIsClean(*node.op.thenRegion)) return false;
                if (node.op.elseRegion && !bodyIsClean(**node.op.elseRegion)) return false;
                break;
            }
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach: {
                if (!bodyIsClean(*node.op.body)) return false;
                break;
            }
            case OpKind::CtrlWhile: {
                if (!bodyIsClean(*node.op.condRegion) || !bodyIsClean(*node.op.bodyRegion)) {
                    return false;
                }
                break;
            }
            default:
                break;
        }
    }
    return true;
}

bool isEmptyTerminator(const Op& op) {
    return (op.kind == OpKind::CtrlContinue || op.kind == OpKind::CtrlYieldValues) &&
           op.values.empty();
}

bool isNonEmptyTerminator(const Op& op) {
    return (op.kind == OpKind::CtrlContinue || op.kind == OpKind::CtrlYieldValues) &&
           !op.values.empty();
}

// Strict shape check used by both patterns: every statement must be part of
// the recognized pattern.
bool stmtAllowedForLift(const OpNode& node, VarId var,
                        const std::unordered_set<ValueId>& vargetAny,
                        const std::unordered_set<ValueId>& f64Vals, bool allowConst,
                        bool allowVarSet) {
    const Op& op = node.op;
    switch (op.kind) {
        case OpKind::VarGetF64:
        case OpKind::VarGet:
            return op.var == var;
        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
            return vargetAny.count(op.a) != 0;
        case OpKind::F64ToI64:
            return f64Vals.count(op.a) != 0;
        case OpKind::ListGetF64:
        case OpKind::ListReplaceF64:
            return true;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
            return allowVarSet && op.var == var;
        case OpKind::ConstF64:
            return allowConst;
        default:
            return mapBinop(op).has_value();
    }
}

std::optional<ValType> envGet(const std::unordered_map<ValueId, ValType>& env, ValueId id) {
    const auto it = env.find(id);
    if (it == env.end()) return std::nullopt;
    return it->second;
}

/// Try to recognize a vectorizable CtrlForEach body.
///
/// `env` maps every SSA value defined before the loop (same region plus all
/// lexically outer scopes) to its ValType, used to type-check `count` and
/// loop-invariant scalars.
std::optional<LiftPlan> tryLift(VarId var, ValueId count, const Region& body,
                                bool loopResultsEmpty,
                                const std::unordered_map<ValueId, ValType>& env) {
    if (!body.params.empty() || !loopResultsEmpty) return std::nullopt;
    if (body.ops.empty()) return std::nullopt;
    if (!bodyIsClean(body)) return std::nullopt;

    // Strip an optional empty terminator; loops without one also verify when
    // there are no iter args, so accept both shapes.
    size_t stmtEnd = body.ops.size();
    if (isEmptyTerminator(body.ops.back().op)) {
        stmtEnd = body.ops.size() - 1;
    } else if (isNonEmptyTerminator(body.ops.back().op)) {
        // A non-empty terminator with iter args would already fail verification
        // for empty params; any other trailing op must be part of the pattern.
        return std::nullopt;
    }
    if (stmtEnd == 0) return std::nullopt;

    auto stmtAt = [&body](size_t i) -> const OpNode& { return body.ops[i]; };

    // Index derivation: values produced from the loop variable.
    // f64Vals holds F64-typed values derived from `var`;
    // idxVals holds I64 indices derived via F64ToI64.
    std::unordered_set<ValueId> f64Vals;
    std::unordered_set<ValueId> idxVals;
    // Map every result id defined in the body to its defining op index.
    std::unordered_map<ValueId, size_t> defOp;
    for (size_t i = 0; i < stmtEnd; ++i) {
        for (const OpResult& r : stmtAt(i).results) {
            // Duplicate defs are invalid IR; stay conservative.
            if (!defOp.emplace(r.id, i).second) return std::nullopt;
        }
    }
    // First pass: loop-var reads (support both typed and boxed reads).
    // VarGet(var) (Any) followed by CastToNum* also yields an F64.
    std::unordered_set<ValueId> vargetAny;
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if (node.op.kind == OpKind::VarGetF64 && node.op.var == var) {
            for (const OpResult& r : node.results) f64Vals.insert(r.id);
        } else if (node.op.kind == OpKind::VarGet && node.op.var == var) {
            for (const OpResult& r : node.results) vargetAny.insert(r.id);
        }
    }
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if ((node.op.kind == OpKind::CastToNum || node.op.kind == OpKind::CastToNumOrNan) &&
            vargetAny.count(node.op.a) != 0) {
            for (const OpResult& r : node.results) f64Vals.insert(r.id);
        }
    }
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if (node.op.kind == OpKind::F64ToI64 && f64Vals.count(node.op.a) != 0) {
            for (const OpResult& r : node.results) idxVals.insert(r.id);
        }
    }
    if (idxVals.empty()) return std::nullopt;

    // Collect loads, stores, and F64 binary ops.
    std::vector<std::pair<ValueId, uint32_t>> loads;
    std::vector<std::tuple<ListId, ValueId, ValueId>> stores;
    std::vector<std::tuple<ValueId, ListBinOp, ValueId, ValueId>> binops;
    std::unordered_map<ValueId, double> scalarConstDefs;
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if (node.op.kind == OpKind::ListGetF64) {
            if (node.results.size() != 1 || node.results[0].ty != ValType::F64) {
                return std::nullopt;
            }
            loads.emplace_back(node.results[0].id, node.op.list);
        } else if (node.op.kind == OpKind::ListReplaceF64) {
            stores.emplace_back(node.op.list, node.op.index, node.op.value);
        } else if (const std::optional<BinOpInfo> bop = mapBinop(node.op)) {
            if (node.results.size() != 1 || node.results[0].ty != ValType::F64) {
                return std::nullopt;
            }
            binops.emplace_back(node.results[0].id, bop->binOp, bop->a, bop->b);
        } else if (node.op.kind == OpKind::ConstF64) {
            if (node.results.size() == 1) {
                scalarConstDefs[node.results[0].id] = node.op.f64Value;
            }
        }
    }

    // Every load/store index must be derived from the loop variable.
    for (size_t i = 0; i < stmtEnd; ++i) {
        const Op& op = stmtAt(i).op;
        if (op.kind == OpKind::ListGetF64 || op.kind == OpKind::ListReplaceF64) {
            if (idxVals.count(op.index) == 0) return std::nullopt;
        }
    }

    if (stores.size() != 1 || binops.size() != 1) return std::nullopt;
    const ListId dst = std::get<0>(stores[0]);
    const ValueId storedVal = std::get<2>(stores[0]);
    const ValueId binopRes = std::get<0>(binops[0]);
    const ListBinOp binop = std::get<1>(binops[0]);
    const ValueId binA = std::get<2>(binops[0]);
    const ValueId binB = std::get<3>(binops[0]);
    if (storedVal != binopRes) return std::nullopt;

    // `count` determines `len`: reuse directly when already I64, else convert.
    bool needsLenConv = false;
    switch (envGet(env, count).value_or(ValType::Any)) {
        case ValType::I64:
            needsLenConv = false;
            break;
        case ValType::F64:
            needsLenConv = true;
            break;
        default:
            return std::nullopt;
    }
    if (!envGet(env, count).has_value()) return std::nullopt;

    // Strict shape check: every statement must be part of the pattern.
    std::unordered_map<ValueId, uint32_t> loadList;
    for (const auto& ld : loads) loadList[ld.first] = ld.second;

    if (loads.size() == 2) {
        // ---- Pattern A: elementwise binary list op ----
        // Map operands back to lists in operand order so Sub/Div keep their
        // direction regardless of load order in the body.
        const auto lhsIt = loadList.find(binA);
        const auto rhsIt = loadList.find(binB);
        if (lhsIt == loadList.end() || rhsIt == loadList.end()) return std::nullopt;
        for (size_t i = 0; i < stmtEnd; ++i) {
            if (!stmtAllowedForLift(stmtAt(i), var, vargetAny, f64Vals, false, false)) {
                return std::nullopt;
            }
        }
        LiftPlan plan;
        plan.isZip = true;
        plan.dst = dst;
        plan.lhs = lhsIt->second;
        plan.rhs = rhsIt->second;
        plan.binOp = binop;
        plan.needsLenConv = needsLenConv;
        return plan;
    }
    if (loads.size() == 1) {
        // ---- Pattern B: list-scalar map op ----
        const ValueId loaded = loads[0].first;
        const ListId src = loads[0].second;
        ValueId scalar = 0;
        if (binA == loaded) {
            scalar = binB;
        } else if (binB == loaded) {
            scalar = binA;
        } else {
            return std::nullopt;
        }
        // ListMapScalar computes `src[i] <op> scalar`: the scalar must be the
        // right operand, except for commutative Add/Mul where either side is
        // equivalent.
        const bool scalarOnLeft = binA != loaded;
        if ((binop == ListBinOp::Sub || binop == ListBinOp::Div) && scalarOnLeft) {
            return std::nullopt;
        }
        // The scalar must be loop-invariant: either a constant defined inside
        // the body (hoisted) or an F64 value defined before the loop.
        std::optional<double> hoistedConst;
        const auto constIt = scalarConstDefs.find(scalar);
        if (constIt != scalarConstDefs.end()) {
            hoistedConst = constIt->second;
        } else {
            if (defOp.count(scalar) != 0) {
                // Non-constant value computed inside the loop: variant.
                return std::nullopt;
            }
            if (envGet(env, scalar) != std::optional<ValType>(ValType::F64)) {
                return std::nullopt;
            }
        }
        // Scalar must not be one of the loop-index temporaries or the load.
        if (f64Vals.count(scalar) != 0 || idxVals.count(scalar) != 0 ||
            loadList.count(scalar) != 0) {
            return std::nullopt;
        }
        for (size_t i = 0; i < stmtEnd; ++i) {
            if (!stmtAllowedForLift(stmtAt(i), var, vargetAny, f64Vals, true, false)) {
                return std::nullopt;
            }
        }
        // If the scalar const is defined inside the body it must be the scalar
        // operand itself; no other constants are allowed (strictness keeps the
        // transform side-effect free w.r.t. dropped defs).
        for (const auto& kv : scalarConstDefs) {
            const std::optional<ValueId> expected =
                hoistedConst.has_value() ? std::optional<ValueId>(scalar) : std::nullopt;
            if (std::optional<ValueId>(kv.first) != expected) return std::nullopt;
        }
        LiftPlan plan;
        plan.isZip = false;
        plan.dst = dst;
        plan.src = src;
        plan.scalar = scalar;
        plan.hoistedConst = hoistedConst;
        plan.binOp = binop;
        plan.needsLenConv = needsLenConv;
        return plan;
    }

    return std::nullopt;
}

/// Try to recognize a vectorizable CtrlRepeat with an affine induction variable `i`.
///
/// Shape:
///   %one = ConstF64(1.0)
///   VarSetF64 { var: i, value: %one }   (or VarSet)
///   CtrlRepeat { count, init_args: [], body }
/// where body reads `i` via VarGetF64(i) -> F64ToI64 for ListGetF64 /
/// ListReplaceF64 indices and updates `i` exactly once via
/// `i = i + 1.0` (F64Add(cur_i, ConstF64(1.0)) -> VarSetF64).
/// `initOne` is the ValueId holding 1.0 from the preceding VarSet.
/// `outerConsts` holds ConstF64 values defined before the loop (same region
/// prefix plus all lexically outer scopes).
std::optional<LiftPlan> tryLiftRepeat(VarId var, ValueId count, const Region& body,
                                      bool loopResultsEmpty, ValueId initOne,
                                      const std::unordered_map<ValueId, ValType>& env,
                                      const std::unordered_map<ValueId, double>& outerConsts) {
    if (!body.params.empty() || !loopResultsEmpty) return std::nullopt;
    if (body.ops.empty()) return std::nullopt;

    size_t stmtEnd = body.ops.size();
    if (isEmptyTerminator(body.ops.back().op)) {
        stmtEnd = body.ops.size() - 1;
    } else if (isNonEmptyTerminator(body.ops.back().op)) {
        return std::nullopt;
    }
    if (stmtEnd == 0) return std::nullopt;

    auto stmtAt = [&body](size_t i) -> const OpNode& { return body.ops[i]; };

    // Reject nested control / yields / calls / resizes up front. The affine
    // pattern must be flat; nested regions must be trivially absent.
    for (size_t i = 0; i < stmtEnd; ++i) {
        const Op& op = stmtAt(i).op;
        switch (op.kind) {
            case OpKind::CtrlIf:
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForEach:
            case OpKind::CtrlWhile:
            case OpKind::CtrlForever:
            case OpKind::Yield:
            case OpKind::CtrlStop:
            case OpKind::CtrlCall:
            case OpKind::HostCall:
            case OpKind::Host:
            case OpKind::ExtCall:
            case OpKind::ListPush:
            case OpKind::ListInsert:
            case OpKind::ListDelete:
            case OpKind::ListDeleteAll:
            case OpKind::CtrlContinue:
            case OpKind::CtrlYieldValues:
            case OpKind::ListGet:
            case OpKind::ListReplace:
                return std::nullopt;
            case OpKind::VarSet:
            case OpKind::VarSetF64:
                if (op.var != var) return std::nullopt;
                break;
            case OpKind::VarGet:
            case OpKind::VarGetF64:
                if (op.var != var) return std::nullopt;
                break;
            default:
                break;
        }
    }

    std::unordered_map<ValueId, size_t> defOp;
    for (size_t i = 0; i < stmtEnd; ++i) {
        for (const OpResult& r : stmtAt(i).results) {
            if (!defOp.emplace(r.id, i).second) return std::nullopt;
        }
    }

    // Loop-var reads.
    std::unordered_set<ValueId> f64Vals;
    std::unordered_set<ValueId> vargetAny;
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if (node.op.kind == OpKind::VarGetF64 && node.op.var == var) {
            for (const OpResult& r : node.results) f64Vals.insert(r.id);
        } else if (node.op.kind == OpKind::VarGet && node.op.var == var) {
            for (const OpResult& r : node.results) vargetAny.insert(r.id);
        }
    }
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if ((node.op.kind == OpKind::CastToNum || node.op.kind == OpKind::CastToNumOrNan) &&
            vargetAny.count(node.op.a) != 0) {
            for (const OpResult& r : node.results) f64Vals.insert(r.id);
        }
    }
    std::unordered_set<ValueId> idxVals;
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if (node.op.kind == OpKind::F64ToI64 && f64Vals.count(node.op.a) != 0) {
            for (const OpResult& r : node.results) idxVals.insert(r.id);
        }
    }
    if (idxVals.empty()) return std::nullopt;

    // Collect loads, stores, binop candidates, consts.
    std::vector<std::pair<ValueId, uint32_t>> loads;
    std::vector<std::tuple<ListId, ValueId, ValueId>> stores;
    std::vector<std::tuple<ValueId, ListBinOp, ValueId, ValueId>> binopCands;
    std::unordered_map<ValueId, double> constDefs;
    // Exactly one increment VarSet expected.
    std::vector<ValueId> incrSets;
    for (size_t i = 0; i < stmtEnd; ++i) {
        const OpNode& node = stmtAt(i);
        if (node.op.kind == OpKind::ListGetF64) {
            if (node.results.size() != 1 || node.results[0].ty != ValType::F64) {
                return std::nullopt;
            }
            loads.emplace_back(node.results[0].id, node.op.list);
        } else if (node.op.kind == OpKind::ListReplaceF64) {
            stores.emplace_back(node.op.list, node.op.index, node.op.value);
        } else if ((node.op.kind == OpKind::VarSet || node.op.kind == OpKind::VarSetF64) &&
                   node.op.var == var) {
            incrSets.push_back(node.op.value);
        } else if (const std::optional<BinOpInfo> bop = mapBinop(node.op)) {
            if (node.results.size() != 1 || node.results[0].ty != ValType::F64) {
                return std::nullopt;
            }
            binopCands.emplace_back(node.results[0].id, bop->binOp, bop->a, bop->b);
        } else if (node.op.kind == OpKind::ConstF64) {
            if (node.results.size() == 1) {
                constDefs[node.results[0].id] = node.op.f64Value;
            }
        }
    }

    if (incrSets.size() != 1) return std::nullopt;
    const ValueId incrVal = incrSets[0];
    const auto incrDefIt = defOp.find(incrVal);
    if (incrDefIt == defOp.end()) return std::nullopt;
    const Op& incrDefOp = stmtAt(incrDefIt->second).op;
    if (incrDefOp.kind != OpKind::F64Add) return std::nullopt;
    const ValueId incrA = incrDefOp.a;
    const ValueId incrB = incrDefOp.b;
    // One side must be the loop var, the other must be 1.0.
    ValueId oneSide = 0;
    if (f64Vals.count(incrA) != 0) {
        oneSide = incrB;
    } else if (f64Vals.count(incrB) != 0) {
        oneSide = incrA;
    } else {
        return std::nullopt;
    }
    const bool oneIsInit = oneSide == initOne;
    bool oneIsBodyConst = false;
    if (const auto it = constDefs.find(oneSide); it != constDefs.end()) {
        oneIsBodyConst = it->second == 1.0;
    }
    bool oneIsOuterConst = false;
    if (const auto it = outerConsts.find(oneSide); it != outerConsts.end()) {
        oneIsOuterConst = it->second == 1.0;
    }
    if (!(oneIsInit || oneIsBodyConst || oneIsOuterConst)) return std::nullopt;
    // Remove the increment add from binop candidates.
    std::vector<std::tuple<ValueId, ListBinOp, ValueId, ValueId>> binops;
    for (const auto& cand : binopCands) {
        if (std::get<0>(cand) == incrVal) continue;
        binops.push_back(cand);
    }

    for (size_t i = 0; i < stmtEnd; ++i) {
        const Op& op = stmtAt(i).op;
        if (op.kind == OpKind::ListGetF64 || op.kind == OpKind::ListReplaceF64) {
            if (idxVals.count(op.index) == 0) return std::nullopt;
        }
    }

    if (stores.size() != 1 || binops.size() != 1) return std::nullopt;
    const ListId dst = std::get<0>(stores[0]);
    const ValueId storedVal = std::get<2>(stores[0]);
    const ValueId binopRes = std::get<0>(binops[0]);
    const ListBinOp binop = std::get<1>(binops[0]);
    const ValueId binA = std::get<2>(binops[0]);
    const ValueId binB = std::get<3>(binops[0]);
    if (storedVal != binopRes) return std::nullopt;

    bool needsLenConv = false;
    if (!envGet(env, count).has_value()) return std::nullopt;
    switch (*envGet(env, count)) {
        case ValType::I64:
            needsLenConv = false;
            break;
        case ValType::F64:
            needsLenConv = true;
            break;
        default:
            return std::nullopt;
    }

    std::unordered_map<ValueId, uint32_t> loadList;
    for (const auto& ld : loads) loadList[ld.first] = ld.second;

    if (loads.size() == 2) {
        const auto lhsIt = loadList.find(binA);
        const auto rhsIt = loadList.find(binB);
        if (lhsIt == loadList.end() || rhsIt == loadList.end()) return std::nullopt;
        for (size_t i = 0; i < stmtEnd; ++i) {
            if (!stmtAllowedForLift(stmtAt(i), var, vargetAny, f64Vals, true, true)) {
                return std::nullopt;
            }
        }
        // Only consts allowed are the increment's 1.0 (if defined in body).
        for (const auto& kv : constDefs) {
            if (kv.first == oneSide && kv.second == 1.0) continue;
            return std::nullopt;
        }
        LiftPlan plan;
        plan.isZip = true;
        plan.dst = dst;
        plan.lhs = lhsIt->second;
        plan.rhs = rhsIt->second;
        plan.binOp = binop;
        plan.needsLenConv = needsLenConv;
        return plan;
    }
    if (loads.size() == 1) {
        const ValueId loaded = loads[0].first;
        const ListId src = loads[0].second;
        ValueId scalar = 0;
        if (binA == loaded) {
            scalar = binB;
        } else if (binB == loaded) {
            scalar = binA;
        } else {
            return std::nullopt;
        }
        const bool scalarOnLeft = binA != loaded;
        if ((binop == ListBinOp::Sub || binop == ListBinOp::Div) && scalarOnLeft) {
            return std::nullopt;
        }
        // Scalar must not be the increment value or index temporaries.
        if (scalar == incrVal || f64Vals.count(scalar) != 0 || idxVals.count(scalar) != 0) {
            return std::nullopt;
        }
        // If scalar is the increment's 1.0 const reused as compute scalar,
        // that's only valid when it is genuinely loop-invariant (it is, 1.0 is
        // constant) — but keep strictness: allow it as hoisted const.
        std::optional<double> hoistedConst;
        const auto constIt = constDefs.find(scalar);
        if (constIt != constDefs.end()) {
            hoistedConst = constIt->second;
        } else {
            if (defOp.count(scalar) != 0) return std::nullopt;
            if (envGet(env, scalar) != std::optional<ValType>(ValType::F64)) {
                return std::nullopt;
            }
        }
        if (loadList.count(scalar) != 0) return std::nullopt;
        for (size_t i = 0; i < stmtEnd; ++i) {
            if (!stmtAllowedForLift(stmtAt(i), var, vargetAny, f64Vals, true, true)) {
                return std::nullopt;
            }
        }
        for (const auto& kv : constDefs) {
            const bool isScalar = hoistedConst.has_value() && kv.first == scalar;
            const bool isOne = kv.first == oneSide;
            if (!(isScalar || isOne)) return std::nullopt;
        }
        LiftPlan plan;
        plan.isZip = false;
        plan.dst = dst;
        plan.src = src;
        plan.scalar = scalar;
        plan.hoistedConst = hoistedConst;
        plan.binOp = binop;
        plan.needsLenConv = needsLenConv;
        return plan;
    }

    return std::nullopt;
}

void maxDefinedInRegion(const Region& region, uint32_t& max) {
    for (const BlockParam& p : region.params) {
        if (p.id > max) max = p.id;
    }
    for (const OpNode& node : region.ops) {
        for (const OpResult& r : node.results) {
            if (r.id > max) max = r.id;
        }
        switch (node.op.kind) {
            case OpKind::CtrlIf:
                maxDefinedInRegion(*node.op.thenRegion, max);
                if (node.op.elseRegion) maxDefinedInRegion(**node.op.elseRegion, max);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                maxDefinedInRegion(*node.op.body, max);
                break;
            case OpKind::CtrlWhile:
                maxDefinedInRegion(*node.op.condRegion, max);
                maxDefinedInRegion(*node.op.bodyRegion, max);
                break;
            default:
                break;
        }
    }
}

std::vector<OpNode> emitLiftReplacement(LiftPlan plan, ValueId count,
                                        std::unordered_map<ValueId, ValType>& env,
                                        std::unordered_map<ValueId, double>& constVals,
                                        uint32_t& nextId) {
    std::vector<OpNode> replacement;
    ValueId lenId = count;
    if (plan.needsLenConv) {
        const ValueId id = freshId(nextId);
        replacement.push_back(
            OpNode::single(Op::f64ToI64(count), id, ValType::I64, TypeMask::NUMBER_INT));
        env[id] = ValType::I64;
        lenId = id;
    }
    if (plan.isZip) {
        replacement.push_back(
            OpNode::makeVoid(Op::listZip(plan.dst, plan.lhs, plan.rhs, plan.binOp, lenId)));
    } else {
        ValueId scalarId = plan.scalar;
        if (plan.hoistedConst.has_value()) {
            const double c = *plan.hoistedConst;
            const ValueId id = freshId(nextId);
            replacement.push_back(
                OpNode::single(Op::constF64(c), id, ValType::F64, TypeMask::fromF64(c)));
            env[id] = ValType::F64;
            constVals[id] = c;
            scalarId = id;
        }
        replacement.push_back(OpNode::makeVoid(
            Op::listMapScalar(plan.dst, plan.src, scalarId, plan.binOp, lenId)));
    }
    return replacement;
}

void spliceReplace(std::vector<OpNode>& ops, size_t pos, std::vector<OpNode> replacement) {
    ops.erase(ops.begin() + static_cast<std::ptrdiff_t>(pos));
    ops.insert(ops.begin() + static_cast<std::ptrdiff_t>(pos), replacement.begin(),
               replacement.end());
}

void processRegion(Region& region, std::unordered_map<ValueId, ValType>& env,
                   std::unordered_map<ValueId, double>& constVals, uint32_t& nextId,
                   size_t& lifted) {
    for (const BlockParam& p : region.params) {
        env[p.id] = p.ty;
    }
    size_t i = 0;
    while (i < region.ops.size()) {
        // Attempt lift for empty-carry CtrlForEach.
        std::optional<LiftPlan> plan;
        ValueId forEachCount = 0;
        {
            const Op& op = region.ops[i].op;
            if (op.kind == OpKind::CtrlForEach && op.initArgs.empty()) {
                const bool empty = region.ops[i].results.empty();
                plan = tryLift(op.var, op.count, *op.body, empty, env);
                if (plan.has_value()) forEachCount = op.count;
            }
        }
        if (plan.has_value()) {
            std::vector<OpNode> replacement =
                emitLiftReplacement(*plan, forEachCount, env, constVals, nextId);
            const size_t nNew = replacement.size();
            spliceReplace(region.ops, i, std::move(replacement));
            lifted += 1;
            i += nNew;
            continue;
        }

        // Attempt affine-induction lift for CtrlRepeat preceded by `i = 1.0`.
        // Shape: VarSet[F64] { var: i, value: %one } with %one == 1.0,
        // immediately followed by CtrlRepeat { count, init_args: [], body }.
        struct RepeatPlan {
            LiftPlan plan;
            ValueId count = 0;
            VarId var = 0;
            bool initIsF64 = false;
            ValueId oneId = 0;
        };
        std::optional<RepeatPlan> repeatPlan;
        {
            const Op& op = region.ops[i].op;
            if (op.kind == OpKind::CtrlRepeat && op.initArgs.empty() && i > 0 &&
                region.ops[i].results.empty()) {
                const Op& prev = region.ops[i - 1].op;
                if (prev.kind == OpKind::VarSet || prev.kind == OpKind::VarSetF64) {
                    const bool isF64 = prev.kind == OpKind::VarSetF64;
                    const auto it = constVals.find(prev.value);
                    if (it != constVals.end() && it->second == 1.0) {
                        if (std::optional<LiftPlan> p = tryLiftRepeat(
                                prev.var, op.count, *op.body, true, prev.value, env, constVals)) {
                            RepeatPlan rp;
                            rp.plan = *p;
                            rp.count = op.count;
                            rp.var = prev.var;
                            rp.initIsF64 = isF64;
                            rp.oneId = prev.value;
                            repeatPlan = rp;
                        }
                    }
                }
            }
        }
        if (repeatPlan.has_value()) {
            const std::optional<ValType> countTy = envGet(env, repeatPlan->count);
            std::vector<OpNode> replacement = emitLiftReplacement(
                repeatPlan->plan, repeatPlan->count, env, constVals, nextId);
            // Epilogue preserving `i = 1.0 + count` semantics.
            const ValueId count = repeatPlan->count;
            const VarId var = repeatPlan->var;
            const ValueId oneId = repeatPlan->oneId;
            const bool initIsF64 = repeatPlan->initIsF64;
            auto pushVarSet = [&replacement, var, initIsF64](ValueId finalId) {
                if (initIsF64) {
                    replacement.push_back(OpNode::makeVoid(Op::varSetF64(var, finalId)));
                } else {
                    replacement.push_back(OpNode::makeVoid(Op::varSet(var, finalId)));
                }
            };
            if (countTy == std::optional<ValType>(ValType::F64)) {
                const ValueId finalId = freshId(nextId);
                replacement.push_back(OpNode::single(Op::f64Add(count, oneId), finalId,
                                                     ValType::F64, TypeMask::NUMBER_REAL));
                env[finalId] = ValType::F64;
                pushVarSet(finalId);
            } else if (countTy == std::optional<ValType>(ValType::I64)) {
                const ValueId tmpId = freshId(nextId);
                replacement.push_back(OpNode::single(Op::i64ToF64(count), tmpId, ValType::F64,
                                                     TypeMask::NUMBER_REAL));
                env[tmpId] = ValType::F64;
                const ValueId finalId = freshId(nextId);
                replacement.push_back(OpNode::single(Op::f64Add(tmpId, oneId), finalId,
                                                     ValType::F64, TypeMask::NUMBER_REAL));
                env[finalId] = ValType::F64;
                pushVarSet(finalId);
            }
            const size_t nNew = replacement.size();
            spliceReplace(region.ops, i, std::move(replacement));
            lifted += 1;
            i += nNew;
            continue;
        }

        // Recurse into nested regions (child defs never escape).
        {
            Op& op = region.ops[i].op;
            switch (op.kind) {
                case OpKind::CtrlIf: {
                    std::unordered_map<ValueId, ValType> child = env;
                    std::unordered_map<ValueId, double> childConsts = constVals;
                    processRegion(*op.thenRegion, child, childConsts, nextId, lifted);
                    if (op.elseRegion) {
                        std::unordered_map<ValueId, ValType> child2 = env;
                        std::unordered_map<ValueId, double> childConsts2 = constVals;
                        processRegion(**op.elseRegion, child2, childConsts2, nextId, lifted);
                    }
                    break;
                }
                case OpKind::CtrlRepeat:
                case OpKind::CtrlForever:
                case OpKind::CtrlForEach: {
                    std::unordered_map<ValueId, ValType> child = env;
                    std::unordered_map<ValueId, double> childConsts = constVals;
                    processRegion(*op.body, child, childConsts, nextId, lifted);
                    break;
                }
                case OpKind::CtrlWhile: {
                    std::unordered_map<ValueId, ValType> child = env;
                    std::unordered_map<ValueId, double> childConsts = constVals;
                    processRegion(*op.condRegion, child, childConsts, nextId, lifted);
                    std::unordered_map<ValueId, ValType> child2 = env;
                    std::unordered_map<ValueId, double> childConsts2 = constVals;
                    processRegion(*op.bodyRegion, child2, childConsts2, nextId, lifted);
                    break;
                }
                default:
                    break;
            }
        }
        // Record defs (and constant values) for subsequent induction checks.
        const OpKind opKind = region.ops[i].op.kind;
        const double f64Value = region.ops[i].op.f64Value;
        std::vector<std::pair<ValueId, ValType>> results;
        for (const OpResult& r : region.ops[i].results) results.emplace_back(r.id, r.ty);
        for (const auto& kv : results) {
            env[kv.first] = kv.second;
        }
        if (opKind == OpKind::ConstF64 && region.ops[i].results.size() == 1) {
            constVals[region.ops[i].results[0].id] = f64Value;
        }
        i += 1;
    }
}

template <typename F>
void forEachOperand(const Op& op, F&& f) {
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
        case OpKind::Yield:
        case OpKind::CtrlStop:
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
            f(op.a);
            break;
        case OpKind::ListGet:
        case OpKind::ListGetF64:
        case OpKind::ListDelete:
            f(op.index);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            f(op.item);
            break;
        case OpKind::ListPush:
        case OpKind::VarSet:
        case OpKind::VarSetF64:
            f(op.value);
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
            f(op.a);
            f(op.b);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
        case OpKind::ListInsert:
            f(op.index);
            f(op.value);
            break;
        case OpKind::ListZip:
            f(op.len);
            break;
        case OpKind::ListMapScalar:
            f(op.scalar);
            f(op.len);
            break;
        case OpKind::CtrlIf:
            f(op.cond);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
            f(op.count);
            for (ValueId v : op.initArgs) f(v);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            for (ValueId v : op.initArgs) f(v);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            for (ValueId v : op.values) f(v);
            break;
        case OpKind::CtrlCall:
        case OpKind::Host:
        case OpKind::ExtCall:
        case OpKind::HostCall:
            for (ValueId v : op.args) f(v);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue.has_value()) f(*op.returnValue);
            break;
    }
}

void collectTypesRecursive(const Region& region, std::unordered_map<ValueId, ValType>& env) {
    for (const BlockParam& p : region.params) {
        env[p.id] = p.ty;
    }
    for (const OpNode& node : region.ops) {
        for (const OpResult& r : node.results) {
            env[r.id] = r.ty;
        }
        switch (node.op.kind) {
            case OpKind::CtrlIf:
                collectTypesRecursive(*node.op.thenRegion, env);
                if (node.op.elseRegion) collectTypesRecursive(**node.op.elseRegion, env);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectTypesRecursive(*node.op.body, env);
                break;
            case OpKind::CtrlWhile:
                collectTypesRecursive(*node.op.condRegion, env);
                collectTypesRecursive(*node.op.bodyRegion, env);
                break;
            default:
                break;
        }
    }
}

void collectUsesRecursive(const Region& region, std::unordered_map<ValueId, size_t>& uses) {
    for (const OpNode& node : region.ops) {
        forEachOperand(node.op, [&uses](ValueId v) { uses[v] += 1; });
        switch (node.op.kind) {
            case OpKind::CtrlIf:
                collectUsesRecursive(*node.op.thenRegion, uses);
                if (node.op.elseRegion) collectUsesRecursive(**node.op.elseRegion, uses);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectUsesRecursive(*node.op.body, uses);
                break;
            case OpKind::CtrlWhile:
                collectUsesRecursive(*node.op.condRegion, uses);
                collectUsesRecursive(*node.op.bodyRegion, uses);
                break;
            default:
                break;
        }
    }
}

void fuseRegion(Region& region, const std::unordered_set<ListId>& dense,
                const std::unordered_map<ValueId, ValType>& env,
                const std::unordered_map<ValueId, size_t>& globalUses, size_t& fused) {
    size_t i = 0;
    while (i < region.ops.size()) {
        // Recurse first so nested pairs fuse even if the outer scan removes
        // siblings.
        {
            Op& op = region.ops[i].op;
            switch (op.kind) {
                case OpKind::CtrlIf:
                    fuseRegion(*op.thenRegion, dense, env, globalUses, fused);
                    if (op.elseRegion) {
                        fuseRegion(**op.elseRegion, dense, env, globalUses, fused);
                    }
                    break;
                case OpKind::CtrlRepeat:
                case OpKind::CtrlForever:
                case OpKind::CtrlForEach:
                    fuseRegion(*op.body, dense, env, globalUses, fused);
                    break;
                case OpKind::CtrlWhile:
                    fuseRegion(*op.condRegion, dense, env, globalUses, fused);
                    fuseRegion(*op.bodyRegion, dense, env, globalUses, fused);
                    break;
                default:
                    break;
            }
        }
        std::optional<ListId> candList;
        ValueId candIndex = 0;
        ValueId getId = 0;
        {
            const Op& op = region.ops[i].op;
            if (op.kind == OpKind::ListGet && dense.count(op.list) != 0 &&
                envGet(env, op.index) == std::optional<ValType>(ValType::I64) &&
                region.ops[i].results.size() == 1) {
                candList = op.list;
                candIndex = op.index;
                getId = region.ops[i].results[0].id;
            }
        }
        if (candList.has_value()) {
            size_t useCount = 0;
            if (const auto it = globalUses.find(getId); it != globalUses.end()) {
                useCount = it->second;
            }
            if (useCount == 1) {
                // Find the single CastToNum user in the same region.
                std::optional<size_t> castPos;
                for (size_t j = 0; j < region.ops.size(); ++j) {
                    if (j == i) continue;
                    const OpNode& node = region.ops[j];
                    if (node.op.kind == OpKind::CastToNum && node.op.a == getId &&
                        node.results.size() == 1 && node.results[0].ty == ValType::F64) {
                        castPos = j;
                        break;
                    }
                }
                if (castPos.has_value()) {
                    const size_t j = *castPos;
                    std::vector<OpResult> castResults = region.ops[j].results;
                    const std::optional<SourceRef> castSource = region.ops[j].source;
                    Op newOp = Op::listGetF64(*candList, candIndex);
                    const EffectMask newEffects = newOp.defaultEffects();
                    region.ops[j] = OpNode(std::move(newOp), std::move(castResults),
                                           newEffects, castSource);
                    region.ops.erase(region.ops.begin() + static_cast<std::ptrdiff_t>(i));
                    fused += 1;
                    // Do not advance `i`; the shifted element needs a scan.
                    continue;
                }
            }
        }
        i += 1;
    }
}

}  // namespace

/// Semantic list vectorization.
///
/// Lifts elementwise CtrlForEach loops over lists into ListZip /
/// ListMapScalar vector ops. Also lifts CtrlRepeat loops driven by an
/// affine induction variable (`i = 1.0; repeat N { ...; i = i + 1.0 }`).
/// Returns the number of lifted loops and records the "list_vec" feature
/// when at least one loop is lifted.
size_t runListVec(Module& module) {
    size_t lifted = 0;
    for (Target& target : module.targets) {
        for (Procedure& proc : target.procedures) {
            uint32_t max = 0;
            for (const BlockParam& p : proc.params) {
                if (p.id > max) max = p.id;
            }
            maxDefinedInRegion(proc.body, max);
            uint32_t nextId = saturatingAdd1(max);
            std::unordered_map<ValueId, ValType> env;
            for (const BlockParam& p : proc.params) {
                env[p.id] = p.ty;
            }
            std::unordered_map<ValueId, double> constVals;
            processRegion(proc.body, env, constVals, nextId, lifted);
        }
        for (Script& script : target.scripts) {
            uint32_t max = 0;
            maxDefinedInRegion(script.body, max);
            uint32_t nextId = saturatingAdd1(max);
            std::unordered_map<ValueId, ValType> env;
            std::unordered_map<ValueId, double> constVals;
            processRegion(script.body, env, constVals, nextId, lifted);
        }
    }
    if (lifted > 0) {
        module.addFeature("list_vec");
    }
    return lifted;
}

/// Fuse ListGet + CastToNum into ListGetF64 for dense numeric lists.
///
/// For lists whose ListDecl.facts.denseNumeric == true, rewrites
/// Op::ListGet { list, index } (where index: I64) followed by
/// Op::CastToNum(get_res) into Op::ListGetF64 { list, index } reusing the
/// CastToNum result id, deleting the ListGet when it has no other uses.
/// Returns the number of fused pairs.
size_t runFuseListNumeric(Module& module) {
    size_t fused = 0;
    for (Target& target : module.targets) {
        std::unordered_set<ListId> dense;
        for (const ListDecl& l : target.lists) {
            if (l.facts.denseNumeric) dense.insert(l.id);
        }
        if (dense.empty()) continue;
        for (Procedure& proc : target.procedures) {
            std::unordered_map<ValueId, ValType> env;
            for (const BlockParam& p : proc.params) {
                env[p.id] = p.ty;
            }
            collectTypesRecursive(proc.body, env);
            std::unordered_map<ValueId, size_t> uses;
            collectUsesRecursive(proc.body, uses);
            fuseRegion(proc.body, dense, env, uses, fused);
        }
        for (Script& script : target.scripts) {
            std::unordered_map<ValueId, ValType> env;
            collectTypesRecursive(script.body, env);
            std::unordered_map<ValueId, size_t> uses;
            collectUsesRecursive(script.body, uses);
            fuseRegion(script.body, dense, env, uses, fused);
        }
    }
    return fused;
}

}  // namespace xyo::mir::opt
