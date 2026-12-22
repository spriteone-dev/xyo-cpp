// xyo-mir: numeric variable specialization to F64 fast paths + cast elimination.
// Rust `src/opt/specialize.rs` の移植。
#include "xyo_mir/opt.hpp"

#include <cmath>
#include <cstddef>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

using TyMap = std::unordered_map<ValueId, ValType>;
using MaskMap = std::unordered_map<ValueId, TypeMask>;

bool directOperandsAccept(const Op& op, ValueId target) {
    switch (op.kind) {
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
            return op.a != target && op.b != target;
        case OpKind::BoolNot:
        case OpKind::I64ToF64:
            return op.a != target;
        case OpKind::ListGetF64:
        case OpKind::ListReplaceF64:
            return op.index != target;
        case OpKind::ListZip:
        case OpKind::ListMapScalar:
            return op.len != target;
        case OpKind::CtrlIf:
            return op.cond != target;
        default:
            return true;
    }
}

bool checkRegionUses(const Region& region, const std::vector<ValType>* expected,
                     ValueId target) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlYieldValues:
            case OpKind::CtrlContinue: {
                if (expected) {
                    for (size_t i = 0; i < op.values.size(); ++i) {
                        if (op.values[i] == target &&
                            (i >= expected->size() || (*expected)[i] != ValType::F64)) {
                            return false;
                        }
                    }
                }
                break;
            }
            case OpKind::CtrlIf: {
                if (op.cond == target) return false;
                std::vector<ValType> exp;
                exp.reserve(node.results.size());
                for (const OpResult& r : node.results) exp.push_back(r.ty);
                if (!checkRegionUses(*op.thenRegion, &exp, target)) return false;
                if (op.elseRegion) {
                    if (!checkRegionUses(**op.elseRegion, &exp, target)) return false;
                }
                break;
            }
            case OpKind::CtrlRepeat: {
                const Region& body = *op.body;
                for (size_t i = 0; i < op.initArgs.size(); ++i) {
                    if (op.initArgs[i] == target &&
                        (i >= body.params.size() || body.params[i].ty != ValType::F64)) {
                        return false;
                    }
                }
                std::vector<ValType> pt;
                pt.reserve(body.params.size());
                for (const BlockParam& p : body.params) pt.push_back(p.ty);
                if (!checkRegionUses(body, &pt, target)) return false;
                break;
            }
            case OpKind::CtrlForEach: {
                const Region& body = *op.body;
                for (size_t i = 0; i < op.initArgs.size(); ++i) {
                    if (op.initArgs[i] == target &&
                        (i >= body.params.size() || body.params[i].ty != ValType::F64)) {
                        return false;
                    }
                }
                std::vector<ValType> pt;
                pt.reserve(body.params.size());
                for (const BlockParam& p : body.params) pt.push_back(p.ty);
                if (!checkRegionUses(body, &pt, target)) return false;
                break;
            }
            case OpKind::CtrlWhile: {
                const Region& condRegion = *op.condRegion;
                const Region& bodyRegion = *op.bodyRegion;
                for (size_t i = 0; i < op.initArgs.size(); ++i) {
                    if (op.initArgs[i] == target) {
                        const bool cOk =
                            i < condRegion.params.size() && condRegion.params[i].ty == ValType::F64;
                        const bool bOk =
                            i < bodyRegion.params.size() && bodyRegion.params[i].ty == ValType::F64;
                        if (!cOk || !bOk) return false;
                    }
                }
                const std::vector<ValType> boolExp{ValType::Bool};
                if (!checkRegionUses(condRegion, &boolExp, target)) return false;
                std::vector<ValType> pt;
                pt.reserve(bodyRegion.params.size());
                for (const BlockParam& p : bodyRegion.params) pt.push_back(p.ty);
                if (!checkRegionUses(bodyRegion, &pt, target)) return false;
                break;
            }
            case OpKind::CtrlForever: {
                const Region& body = *op.body;
                for (size_t i = 0; i < op.initArgs.size(); ++i) {
                    if (op.initArgs[i] == target &&
                        (i >= body.params.size() || body.params[i].ty != ValType::F64)) {
                        return false;
                    }
                }
                std::vector<ValType> pt;
                pt.reserve(body.params.size());
                for (const BlockParam& p : body.params) pt.push_back(p.ty);
                if (!checkRegionUses(body, &pt, target)) return false;
                break;
            }
            default:
                if (!directOperandsAccept(op, target)) return false;
                break;
        }
    }
    return true;
}

bool allUsesAcceptF64(const Region& root, ValueId target) {
    return checkRegionUses(root, nullptr, target);
}

void collectDefs(const Region& region, TyMap& ty, MaskMap& mask) {
    for (const BlockParam& p : region.params) {
        ty[p.id] = p.ty;
        mask[p.id] = p.mask;
    }
    for (const OpNode& node : region.ops) {
        for (const OpResult& r : node.results) {
            ty[r.id] = r.ty;
            mask[r.id] = r.mask;
        }
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                collectDefs(*op.thenRegion, ty, mask);
                if (op.elseRegion) collectDefs(**op.elseRegion, ty, mask);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectDefs(*op.body, ty, mask);
                break;
            case OpKind::CtrlWhile:
                collectDefs(*op.condRegion, ty, mask);
                collectDefs(*op.bodyRegion, ty, mask);
                break;
            default:
                break;
        }
    }
}

void collectVargetsInner(const Region& region, const std::unordered_set<VarId>& candidates,
                         const Region& root, std::unordered_set<ValueId>& out) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        if (op.kind == OpKind::VarGet && candidates.find(op.var) != candidates.end()) {
            if (!node.results.empty()) {
                const ValueId rid = node.results[0].id;
                if (allUsesAcceptF64(root, rid)) out.insert(rid);
            }
        }
        switch (op.kind) {
            case OpKind::CtrlIf:
                collectVargetsInner(*op.thenRegion, candidates, root, out);
                if (op.elseRegion) collectVargetsInner(**op.elseRegion, candidates, root, out);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectVargetsInner(*op.body, candidates, root, out);
                break;
            case OpKind::CtrlWhile:
                collectVargetsInner(*op.condRegion, candidates, root, out);
                collectVargetsInner(*op.bodyRegion, candidates, root, out);
                break;
            default:
                break;
        }
    }
}

size_t rewriteVargets(Region& region, const std::unordered_set<VarId>& candidates,
                      const std::unordered_set<ValueId>& convertible, TyMap& defTy) {
    size_t n = 0;
    for (OpNode& node : region.ops) {
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::VarGet: {
                if (!node.results.empty()) {
                    const ValueId id = node.results[0].id;
                    const VarId v = op.var;
                    if (candidates.find(v) != candidates.end() &&
                        convertible.find(id) != convertible.end()) {
                        node.op = Op::varGetF64(v);
                        node.results[0].ty = ValType::F64;
                        node.effects = node.op.defaultEffects();
                        defTy[id] = ValType::F64;
                        n += 1;
                    }
                }
                break;
            }
            case OpKind::CtrlIf:
                n += rewriteVargets(*op.thenRegion, candidates, convertible, defTy);
                if (op.elseRegion) {
                    n += rewriteVargets(**op.elseRegion, candidates, convertible, defTy);
                }
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                n += rewriteVargets(*op.body, candidates, convertible, defTy);
                break;
            case OpKind::CtrlWhile:
                n += rewriteVargets(*op.condRegion, candidates, convertible, defTy);
                n += rewriteVargets(*op.bodyRegion, candidates, convertible, defTy);
                break;
            default:
                break;
        }
    }
    return n;
}

void collectScInner(const Region& region, const Region& root, const TyMap& ty,
                    std::unordered_set<ValueId>& out) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        const bool isArith = op.kind == OpKind::ScAdd || op.kind == OpKind::ScSub ||
                             op.kind == OpKind::ScMul || op.kind == OpKind::ScDiv;
        const bool isCmp = op.kind == OpKind::ScEq || op.kind == OpKind::ScLt ||
                           op.kind == OpKind::ScGt;
        if ((isArith || isCmp) && !node.results.empty()) {
            auto ta = ty.find(op.a);
            auto tb = ty.find(op.b);
            if (ta != ty.end() && tb != ty.end() && ta->second == ValType::F64 &&
                tb->second == ValType::F64) {
                const ValueId id = node.results[0].id;
                if (isCmp || allUsesAcceptF64(root, id)) out.insert(id);
            }
        }
        switch (op.kind) {
            case OpKind::CtrlIf:
                collectScInner(*op.thenRegion, root, ty, out);
                if (op.elseRegion) collectScInner(**op.elseRegion, root, ty, out);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectScInner(*op.body, root, ty, out);
                break;
            case OpKind::CtrlWhile:
                collectScInner(*op.condRegion, root, ty, out);
                collectScInner(*op.bodyRegion, root, ty, out);
                break;
            default:
                break;
        }
    }
}

size_t rewriteScResults(Region& region, const std::unordered_set<ValueId>& targets) {
    size_t n = 0;
    for (OpNode& node : region.ops) {
        if (!node.results.empty() && targets.find(node.results[0].id) != targets.end()) {
            const ValueId a = node.op.a;
            const ValueId b = node.op.b;
            std::optional<Op> newOp;
            bool isCmp = false;
            switch (node.op.kind) {
                case OpKind::ScAdd: newOp = Op::f64Add(a, b); break;
                case OpKind::ScSub: newOp = Op::f64Sub(a, b); break;
                case OpKind::ScMul: newOp = Op::f64Mul(a, b); break;
                case OpKind::ScDiv: newOp = Op::f64Div(a, b); break;
                case OpKind::ScEq: newOp = Op::f64Eq(a, b); isCmp = true; break;
                case OpKind::ScLt: newOp = Op::f64Lt(a, b); isCmp = true; break;
                case OpKind::ScGt: newOp = Op::f64Gt(a, b); isCmp = true; break;
                default: break;
            }
            if (newOp) {
                node.op = *newOp;
                if (!isCmp) node.results[0].ty = ValType::F64;
                node.effects = node.op.defaultEffects();
                n += 1;
            }
        }
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                n += rewriteScResults(*op.thenRegion, targets);
                if (op.elseRegion) n += rewriteScResults(**op.elseRegion, targets);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                n += rewriteScResults(*op.body, targets);
                break;
            case OpKind::CtrlWhile:
                n += rewriteScResults(*op.condRegion, targets);
                n += rewriteScResults(*op.bodyRegion, targets);
                break;
            default:
                break;
        }
    }
    return n;
}

size_t rewriteVarsets(Region& region, const std::unordered_set<VarId>& candidates,
                      const TyMap& ty) {
    size_t n = 0;
    for (OpNode& node : region.ops) {
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::VarSet: {
                auto it = ty.find(op.value);
                if (candidates.find(op.var) != candidates.end() && it != ty.end() &&
                    it->second == ValType::F64) {
                    const ValueId v = op.value;
                    const VarId vv = op.var;
                    node.op = Op::varSetF64(vv, v);
                    node.effects = node.op.defaultEffects();
                    n += 1;
                }
                break;
            }
            case OpKind::CtrlIf:
                n += rewriteVarsets(*op.thenRegion, candidates, ty);
                if (op.elseRegion) n += rewriteVarsets(**op.elseRegion, candidates, ty);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                n += rewriteVarsets(*op.body, candidates, ty);
                break;
            case OpKind::CtrlWhile:
                n += rewriteVarsets(*op.condRegion, candidates, ty);
                n += rewriteVarsets(*op.bodyRegion, candidates, ty);
                break;
            default:
                break;
        }
    }
    return n;
}

using Remap = std::unordered_map<ValueId, ValueId>;

void collectCastRemaps(const Region& region, const TyMap& ty, const MaskMap& mask,
                       Remap& remap) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        if (op.kind == OpKind::CastToBool) {
            auto it = ty.find(op.a);
            if (it != ty.end() && it->second == ValType::Bool && !node.results.empty()) {
                remap[node.results[0].id] = op.a;
            }
        } else if (op.kind == OpKind::CastToNum) {
            auto it = ty.find(op.a);
            if (it != ty.end() && it->second == ValType::F64) {
                auto mt = mask.find(op.a);
                if (mt != mask.end() && mt->second.always(TypeMask::NUMBER) &&
                    !node.results.empty()) {
                    remap[node.results[0].id] = op.a;
                }
            }
        }
        switch (op.kind) {
            case OpKind::CtrlIf:
                collectCastRemaps(*op.thenRegion, ty, mask, remap);
                if (op.elseRegion) collectCastRemaps(**op.elseRegion, ty, mask, remap);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectCastRemaps(*op.body, ty, mask, remap);
                break;
            case OpKind::CtrlWhile:
                collectCastRemaps(*op.condRegion, ty, mask, remap);
                collectCastRemaps(*op.bodyRegion, ty, mask, remap);
                break;
            default:
                break;
        }
    }
}

void remapValue(ValueId& v, const Remap& remap) {
    auto it = remap.find(v);
    if (it != remap.end()) v = it->second;
}
void remapMany(std::vector<ValueId>& vals, const Remap& remap) {
    for (ValueId& v : vals) remapValue(v, remap);
}

void remapOp(Op& op, const Remap& remap) {
    if (remap.empty()) return;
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
            remapValue(op.a, remap);
            break;
        case OpKind::ListGet:
        case OpKind::ListGetF64:
        case OpKind::ListDelete:
            remapValue(op.index, remap);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            remapValue(op.item, remap);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue) remapValue(*op.returnValue, remap);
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
            remapValue(op.a, remap);
            remapValue(op.b, remap);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
            remapValue(op.index, remap);
            remapValue(op.value, remap);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
        case OpKind::ListPush:
            remapValue(op.value, remap);
            break;
        case OpKind::ListInsert:
            remapValue(op.index, remap);
            remapValue(op.value, remap);
            break;
        case OpKind::Host:
        case OpKind::ExtCall:
        case OpKind::CtrlCall:
        case OpKind::HostCall:
            remapMany(op.args, remap);
            break;
        case OpKind::ListZip:
            remapValue(op.len, remap);
            break;
        case OpKind::ListMapScalar:
            remapValue(op.scalar, remap);
            remapValue(op.len, remap);
            break;
        case OpKind::CtrlIf:
            remapValue(op.cond, remap);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
            remapValue(op.count, remap);
            remapMany(op.initArgs, remap);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            remapMany(op.initArgs, remap);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            remapMany(op.values, remap);
            break;
    }
}

void remapOperandsInRegion(Region& region, const Remap& remap) {
    for (OpNode& node : region.ops) {
        remapOp(node.op, remap);
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                remapOperandsInRegion(*op.thenRegion, remap);
                if (op.elseRegion) remapOperandsInRegion(**op.elseRegion, remap);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                remapOperandsInRegion(*op.body, remap);
                break;
            case OpKind::CtrlWhile:
                remapOperandsInRegion(*op.condRegion, remap);
                remapOperandsInRegion(*op.bodyRegion, remap);
                break;
            default:
                break;
        }
    }
}

size_t removeCastNodes(Region& region, const std::unordered_set<ValueId>& eliminated) {
    size_t removed = 0;
    for (OpNode& node : region.ops) {
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                removed += removeCastNodes(*op.thenRegion, eliminated);
                if (op.elseRegion) removed += removeCastNodes(**op.elseRegion, eliminated);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                removed += removeCastNodes(*op.body, eliminated);
                break;
            case OpKind::CtrlWhile:
                removed += removeCastNodes(*op.condRegion, eliminated);
                removed += removeCastNodes(*op.bodyRegion, eliminated);
                break;
            default:
                break;
        }
    }
    const size_t before = region.ops.size();
    std::vector<OpNode> kept;
    kept.reserve(region.ops.size());
    for (OpNode& node : region.ops) {
        bool dropIt = false;
        if (node.op.kind == OpKind::CastToBool || node.op.kind == OpKind::CastToNum) {
            if (!node.results.empty() &&
                eliminated.find(node.results[0].id) != eliminated.end()) {
                dropIt = true;
            }
        }
        if (!dropIt) kept.push_back(std::move(node));
    }
    region.ops = std::move(kept);
    removed += before - region.ops.size();
    return removed;
}

size_t eliminateRedundantCasts(Region& root) {
    TyMap ty;
    MaskMap mask;
    collectDefs(root, ty, mask);
    Remap remap;
    collectCastRemaps(root, ty, mask, remap);
    if (remap.empty()) return 0;
    std::vector<ValueId> keys;
    keys.reserve(remap.size());
    for (const auto& kv : remap) keys.push_back(kv.first);
    for (ValueId k : keys) {
        ValueId cur = remap[k];
        std::unordered_set<ValueId> seen;
        seen.insert(k);
        while (true) {
            auto it = remap.find(cur);
            if (it == remap.end()) break;
            const ValueId nxt = it->second;
            if (!seen.insert(cur).second) break;
            cur = nxt;
        }
        remap[k] = cur;
    }
    remapOperandsInRegion(root, remap);
    std::unordered_set<ValueId> eliminated;
    eliminated.reserve(remap.size());
    for (const auto& kv : remap) eliminated.insert(kv.first);
    return removeCastNodes(root, eliminated);
}

size_t specializeRoot(Region& root, const std::unordered_set<VarId>& candidates) {
    size_t count = 0;

    TyMap defTy;
    MaskMap defMask;
    collectDefs(root, defTy, defMask);
    std::unordered_set<ValueId> convertible;
    collectVargetsInner(root, candidates, root, convertible);
    if (!convertible.empty()) {
        count += rewriteVargets(root, candidates, convertible, defTy);
    }

    while (true) {
        TyMap ty;
        MaskMap mask;
        collectDefs(root, ty, mask);
        std::unordered_set<ValueId> toConvert;
        collectScInner(root, root, ty, toConvert);
        if (toConvert.empty()) break;
        count += rewriteScResults(root, toConvert);
    }

    {
        TyMap ty;
        MaskMap mask;
        collectDefs(root, ty, mask);
        count += rewriteVarsets(root, candidates, ty);
    }

    count += eliminateRedundantCasts(root);
    return count;
}

} // namespace

size_t runSpecialize(Module& module) {
    size_t total = 0;
    for (Target& target : module.targets) {
        std::unordered_set<VarId> candidates;
        for (const VarDecl& decl : target.variables) {
            if (decl.facts.typeMask.always(TypeMask::NUMBER_OR_NAN) &&
                std::isfinite(decl.initialNumber) && !decl.facts.isCloud &&
                !decl.facts.isMonitoredSlider) {
                candidates.insert(decl.id);
            }
        }
        for (Procedure& proc : target.procedures) {
            total += specializeRoot(proc.body, candidates);
        }
        for (Script& script : target.scripts) {
            total += specializeRoot(script.body, candidates);
        }
    }
    return total;
}

} // namespace xyo::mir::opt
