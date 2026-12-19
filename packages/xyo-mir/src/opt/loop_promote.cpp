// xyo-mir: スカラー変数を CtrlRepeat のループ運搬値へ昇格する最適化パス。
// Rust `src/opt/loop_promote.rs` の移植。
#include "xyo_mir/opt.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

struct PromotionPlan {
    std::vector<VarId> vars;
    std::vector<TypeMask> masks;
    std::vector<std::optional<SourceRef>> sources;
};

struct GetInfo {
    ValueId id = 0;
    TypeMask mask{};
    std::optional<SourceRef> source;
};

ValueId fresh(ValueId& next) {
    const ValueId id = next;
    next = static_cast<ValueId>(next + 1u);
    return id;
}

void walkRegionForMax(const Region& region, std::optional<ValueId>& max);
void walkOpForMax(const Op& op, std::optional<ValueId>& max) {
    switch (op.kind) {
        case OpKind::CtrlIf:
            walkRegionForMax(*op.thenRegion, max);
            if (op.elseRegion.has_value()) walkRegionForMax(**op.elseRegion, max);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            walkRegionForMax(*op.body, max);
            break;
        case OpKind::CtrlWhile:
            walkRegionForMax(*op.condRegion, max);
            walkRegionForMax(*op.bodyRegion, max);
            break;
        default:
            break;
    }
}

void walkRegionForMax(const Region& region, std::optional<ValueId>& max) {
    for (const BlockParam& param : region.params) {
        if (!max.has_value() || param.id > *max) max = param.id;
    }
    for (const OpNode& node : region.ops) {
        for (const OpResult& result : node.results) {
            if (!max.has_value() || result.id > *max) max = result.id;
        }
        walkOpForMax(node.op, max);
    }
}

std::optional<ValueId> maxValueId(const Module& module) {
    std::optional<ValueId> max;
    for (const Target& target : module.targets) {
        for (const Procedure& proc : target.procedures) walkRegionForMax(proc.body, max);
        for (const Script& script : target.scripts) walkRegionForMax(script.body, max);
    }
    return max;
}

bool walkBlockedOp(const Op& op);
bool regionBlocked(const Region& region) {
    for (const OpNode& node : region.ops) {
        if (node.effects.intersects(EffectMask::MAY_YIELD)) return true;
        if (node.op.kind == OpKind::ExtCall) return true;
        if (node.op.kind == OpKind::Host &&
            node.effects.intersects(EffectMask::MAY_YIELD | EffectMask::SPAWNS_OR_STOPS)) {
            return true;
        }
        if (walkBlockedOp(node.op)) return true;
    }
    return false;
}

bool walkBlockedOp(const Op& op) {
    switch (op.kind) {
        case OpKind::Yield:
        case OpKind::CtrlCall:
        case OpKind::HostCall:
        case OpKind::ExtCall:
        case OpKind::CtrlStop:
        case OpKind::CtrlReturn:
            return true;
        case OpKind::CtrlIf:
            if (regionBlocked(*op.thenRegion)) return true;
            if (op.elseRegion.has_value() && regionBlocked(**op.elseRegion)) return true;
            return false;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            return regionBlocked(*op.body);
        case OpKind::CtrlWhile:
            return regionBlocked(*op.condRegion) || regionBlocked(*op.bodyRegion);
        default:
            return false;
    }
}

bool subregionUsesVar(const Op& op, VarId var);
bool regionUsesVar(const Region& region, VarId var) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        if ((op.kind == OpKind::VarGet || op.kind == OpKind::VarGetF64) && op.var == var) {
            return true;
        }
        if ((op.kind == OpKind::VarSet || op.kind == OpKind::VarSetF64) && op.var == var) {
            return true;
        }
        if (subregionUsesVar(op, var)) return true;
    }
    return false;
}

bool subregionUsesVar(const Op& op, VarId var) {
    switch (op.kind) {
        case OpKind::CtrlIf:
            if (regionUsesVar(*op.thenRegion, var)) return true;
            if (op.elseRegion.has_value() && regionUsesVar(**op.elseRegion, var)) return true;
            return false;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            return regionUsesVar(*op.body, var);
        case OpKind::CtrlWhile:
            return regionUsesVar(*op.condRegion, var) || regionUsesVar(*op.bodyRegion, var);
        default:
            return false;
    }
}

std::optional<PromotionPlan> planPromotion(const OpNode& node) {
    if (node.op.kind != OpKind::CtrlRepeat) return std::nullopt;
    const Op& op = node.op;
    const Region& body = *op.body;
    if (!op.initArgs.empty() || !body.params.empty()) return std::nullopt;
    if (body.ops.empty()) return std::nullopt;
    {
        const Op& last = body.ops.back().op;
        const bool emptyTerminator =
            (last.kind == OpKind::CtrlContinue || last.kind == OpKind::CtrlYieldValues) &&
            last.values.empty();
        if (!emptyTerminator) return std::nullopt;
    }
    if (regionBlocked(body)) return std::nullopt;

    std::unordered_map<VarId, std::vector<GetInfo>> gets;
    std::unordered_map<VarId, size_t> sets;
    std::unordered_set<VarId> genericAccess;
    for (const OpNode& bodyNode : body.ops) {
        const Op& bop = bodyNode.op;
        if (bop.kind == OpKind::VarGetF64) {
            if (!bodyNode.results.empty()) {
                const OpResult& r = bodyNode.results.front();
                gets[bop.var].push_back(GetInfo{r.id, r.mask, bodyNode.source});
            }
        } else if (bop.kind == OpKind::VarSetF64) {
            ++sets[bop.var];
        } else if (bop.kind == OpKind::VarGet || bop.kind == OpKind::VarSet) {
            genericAccess.insert(bop.var);
        }
    }

    PromotionPlan plan;
    for (const auto& entry : gets) {
        const VarId var = entry.first;
        const std::vector<GetInfo>& occurrences = entry.second;
        const auto setIt = sets.find(var);
        if (setIt == sets.end() || setIt->second != 1) continue;
        if (genericAccess.find(var) != genericAccess.end()) continue;
        bool nested = false;
        for (const OpNode& n : body.ops) {
            if (subregionUsesVar(n.op, var)) {
                nested = true;
                break;
            }
        }
        if (nested) continue;
        plan.vars.push_back(var);
        plan.masks.push_back(occurrences.front().mask);
        plan.sources.push_back(occurrences.front().source);
    }
    if (plan.vars.empty()) return std::nullopt;

    std::vector<size_t> order(plan.vars.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(),
              [&plan](size_t x, size_t y) { return plan.vars[x] < plan.vars[y]; });
    PromotionPlan sorted;
    for (size_t k : order) {
        sorted.vars.push_back(plan.vars[k]);
        sorted.masks.push_back(plan.masks[k]);
        sorted.sources.push_back(plan.sources[k]);
    }
    return sorted;
}

void remapOperands(Op& op, const std::unordered_map<ValueId, ValueId>& sub) {
    if (sub.empty()) return;
    auto mapOne = [&sub](ValueId& v) {
        const auto it = sub.find(v);
        if (it != sub.end()) v = it->second;
    };
    auto mapMany = [&sub](std::vector<ValueId>& vals) {
        for (ValueId& v : vals) {
            const auto it = sub.find(v);
            if (it != sub.end()) v = it->second;
        }
    };
    switch (op.kind) {
        case OpKind::ConstF64:
        case OpKind::ConstI64:
        case OpKind::ConstBool:
        case OpKind::ConstStr:
        case OpKind::VarGet:
        case OpKind::VarGetF64:
        case OpKind::ListDeleteAll:
        case OpKind::ListContents:
        case OpKind::ListLen:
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
            mapOne(op.a);
            break;
        case OpKind::ListGet:
        case OpKind::ListGetF64:
        case OpKind::ListDelete:
            mapOne(op.index);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            mapOne(op.item);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue.has_value()) mapOne(*op.returnValue);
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
            mapOne(op.a);
            mapOne(op.b);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
            mapOne(op.index);
            mapOne(op.value);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
        case OpKind::ListPush:
            mapOne(op.value);
            break;
        case OpKind::ListInsert:
            mapOne(op.index);
            mapOne(op.value);
            break;
        case OpKind::Host:
        case OpKind::ExtCall:
            mapMany(op.args);
            break;
        case OpKind::ListZip:
            mapOne(op.len);
            break;
        case OpKind::ListMapScalar:
            mapOne(op.scalar);
            mapOne(op.len);
            break;
        case OpKind::CtrlIf:
            mapOne(op.cond);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
            mapOne(op.count);
            mapMany(op.initArgs);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            mapMany(op.initArgs);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            mapMany(op.values);
            break;
        case OpKind::CtrlCall:
        case OpKind::HostCall:
            mapMany(op.args);
            break;
    }
}

size_t promoteInRegion(Region& region, ValueId& next);
size_t promoteInOp(Op& op, ValueId& next) {
    switch (op.kind) {
        case OpKind::CtrlIf: {
            size_t n = promoteInRegion(*op.thenRegion, next);
            if (op.elseRegion.has_value()) n += promoteInRegion(**op.elseRegion, next);
            return n;
        }
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            return promoteInRegion(*op.body, next);
        case OpKind::CtrlWhile: {
            size_t n = promoteInRegion(*op.condRegion, next);
            n += promoteInRegion(*op.bodyRegion, next);
            return n;
        }
        default:
            return 0;
    }
}

std::optional<size_t> tryPromoteLoopAt(Region& region, size_t idx, ValueId& next) {
    const std::optional<PromotionPlan> planOpt = planPromotion(region.ops[idx]);
    if (!planOpt.has_value()) return std::nullopt;
    const PromotionPlan& plan = *planOpt;
    const size_t vars = plan.vars.size();

    std::vector<ValueId> hoistIds;
    std::vector<ValueId> paramIds;
    std::vector<ValueId> resultIds;
    hoistIds.reserve(vars);
    paramIds.reserve(vars);
    resultIds.reserve(vars);
    for (size_t i = 0; i < vars; ++i) {
        hoistIds.push_back(fresh(next));
        paramIds.push_back(fresh(next));
        resultIds.push_back(fresh(next));
    }

    OpNode node = std::move(region.ops[idx]);
    region.ops.erase(region.ops.begin() + static_cast<std::ptrdiff_t>(idx));
    if (node.op.kind != OpKind::CtrlRepeat) {
        region.ops.insert(region.ops.begin() + static_cast<std::ptrdiff_t>(idx), std::move(node));
        return std::nullopt;
    }

    {
        Region& body = *node.op.body;
        node.op.initArgs = hoistIds;

        std::unordered_map<VarId, ValueId> carried;
        for (size_t i = 0; i < vars; ++i) carried[plan.vars[i]] = paramIds[i];
        std::unordered_map<ValueId, ValueId> sub;
        std::vector<OpNode> newOps;
        newOps.reserve(body.ops.size());
        std::vector<OpNode> oldOps;
        oldOps.swap(body.ops);
        for (OpNode& bodyNode : oldOps) {
            const auto carriedIt = carried.find(bodyNode.op.var);
            const bool isCarriedGet =
                bodyNode.op.kind == OpKind::VarGetF64 && carriedIt != carried.end();
            const bool isCarriedSet =
                bodyNode.op.kind == OpKind::VarSetF64 && carriedIt != carried.end();
            if (isCarriedGet) {
                if (!bodyNode.results.empty()) {
                    sub[bodyNode.results.front().id] = carriedIt->second;
                }
            } else if (isCarriedSet) {
                ValueId value = bodyNode.op.value;
                const auto it = sub.find(value);
                if (it != sub.end()) value = it->second;
                carried[bodyNode.op.var] = value;
            } else {
                remapOperands(bodyNode.op, sub);
                newOps.push_back(std::move(bodyNode));
            }
        }
        if (!newOps.empty()) {
            Op& lastOp = newOps.back().op;
            if (lastOp.kind == OpKind::CtrlContinue ||
                lastOp.kind == OpKind::CtrlYieldValues) {
                for (const VarId var : plan.vars) {
                    const ValueId v = carried[var];
                    const auto it = sub.find(v);
                    lastOp.values.push_back(it != sub.end() ? it->second : v);
                }
            }
        }
        body.ops = std::move(newOps);
        body.params.clear();
        body.params.reserve(vars);
        for (size_t i = 0; i < vars; ++i) {
            body.params.push_back(BlockParam{paramIds[i], ValType::F64, plan.masks[i]});
        }
    }

    node.results.clear();
    node.results.reserve(vars);
    for (size_t i = 0; i < vars; ++i) {
        node.results.push_back(OpResult{resultIds[i], ValType::F64, plan.masks[i]});
    }
    if (node.op.kind == OpKind::CtrlRepeat) {
        node.effects = regionEffects(*node.op.body);
    }

    std::vector<OpNode> splice;
    splice.reserve(vars + 1 + vars);
    for (size_t i = 0; i < vars; ++i) {
        OpNode load = OpNode::single(Op::varGetF64(plan.vars[i]), hoistIds[i],
                                     ValType::F64, plan.masks[i]);
        load.source = plan.sources[i];
        splice.push_back(std::move(load));
    }
    splice.push_back(std::move(node));
    for (size_t i = 0; i < vars; ++i) {
        splice.push_back(OpNode::makeVoid(Op::varSetF64(plan.vars[i], resultIds[i])));
    }
    region.ops.insert(region.ops.begin() + static_cast<std::ptrdiff_t>(idx),
                      std::make_move_iterator(splice.begin()),
                      std::make_move_iterator(splice.end()));
    return vars;
}

size_t promoteInRegion(Region& region, ValueId& next) {
    size_t promoted = 0;
    size_t i = 0;
    while (i < region.ops.size()) {
        const std::optional<size_t> vars = tryPromoteLoopAt(region, i, next);
        if (vars.has_value()) {
            const size_t loopIdx = i + *vars;
            if (region.ops[loopIdx].op.kind == OpKind::CtrlRepeat) {
                promoted += promoteInRegion(*region.ops[loopIdx].op.body, next);
            }
            promoted += *vars;
            i = loopIdx + 1 + *vars;
        } else {
            promoted += promoteInOp(region.ops[i].op, next);
            ++i;
        }
    }
    return promoted;
}

} // namespace

size_t runLoopPromote(Module& module) {
    const std::optional<ValueId> maxId = maxValueId(module);
    ValueId next = maxId.has_value() ? static_cast<ValueId>(*maxId + 1u) : 0;
    size_t promoted = 0;
    for (Target& target : module.targets) {
        for (Procedure& proc : target.procedures) {
            promoted += promoteInRegion(proc.body, next);
        }
        for (Script& script : target.scripts) {
            promoted += promoteInRegion(script.body, next);
        }
    }
    return promoted;
}

} // namespace xyo::mir::opt
