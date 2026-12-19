// xyo-mir: forward TypeMask refinement.
// Rust `src/opt/type_flow.rs` の移植。
#include "xyo_mir/opt.hpp"

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

using Env = std::unordered_map<ValueId, TypeMask>;
using VarStores = std::unordered_map<VarId, TypeMask>;

std::optional<TypeMask> inferredMask(const Op& op, const Env& env) {
    switch (op.kind) {
        case OpKind::ConstF64:
            return TypeMask::fromF64(op.f64Value);
        case OpKind::ConstI64:
            if (op.i64Value == 0) return TypeMask::NUMBER_ZERO;
            if (op.i64Value > 0) return TypeMask::NUMBER_POS_INT;
            return TypeMask::NUMBER_NEG_INT;
        case OpKind::ConstBool:
            return TypeMask::BOOLEAN;
        case OpKind::ConstStr:
            return TypeMask::STRING;
        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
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
            return TypeMask::NUMBER_OR_NAN;
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::BoolNot:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
        case OpKind::CastToBool:
        case OpKind::ScStrContains:
        case OpKind::ListContains:
            return TypeMask::BOOLEAN;
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
            return TypeMask::NUMBER_INT;
        case OpKind::CastToNum:
            return TypeMask::NUMBER;
        case OpKind::CastToNumOrNan:
            return TypeMask::NUMBER_OR_NAN;
        case OpKind::CastToStr:
        case OpKind::ListContents:
            return TypeMask::STRING;
        case OpKind::ScStrLen:
        case OpKind::ListIndexOf:
            return TypeMask::NUMBER_WHOLE;
        case OpKind::ScRandom:
            return TypeMask::NUMBER_REAL;
        case OpKind::Host: {
            std::optional<std::pair<ValType, TypeMask>> rt = hostOpResultType(op.hostOp);
            if (rt) return rt->second;
            return std::nullopt;
        }
        case OpKind::CastBox: {
            auto it = env.find(op.a);
            if (it != env.end()) return it->second;
            return std::nullopt;
        }
        default:
            return std::nullopt;
    }
}

void processRegion(Region& region, Env& env, VarStores& varStores, size_t& count) {
    for (const BlockParam& p : region.params) {
        env.try_emplace(p.id, p.mask);
    }
    for (OpNode& node : region.ops) {
        if (std::optional<TypeMask> inf = inferredMask(node.op, env)) {
            for (OpResult& res : node.results) {
                if (res.mask == TypeMask::NONE) {
                    res.mask = *inf;
                    count += 1;
                } else {
                    const TypeMask narrowed = res.mask & *inf;
                    if (narrowed != res.mask && narrowed != TypeMask::NONE) {
                        res.mask = narrowed;
                        count += 1;
                    }
                }
            }
        }
        for (const OpResult& res : node.results) {
            env[res.id] = res.mask;
        }
        if (node.op.kind == OpKind::VarSet || node.op.kind == OpKind::VarSetF64) {
            TypeMask m = TypeMask::ANY;
            auto it = env.find(node.op.value);
            if (it != env.end()) m = it->second;
            auto jt = varStores.find(node.op.var);
            if (jt != varStores.end()) {
                jt->second |= m;
            } else {
                varStores.emplace(node.op.var, m);
            }
        }
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf: {
                Env child = env;
                processRegion(*op.thenRegion, child, varStores, count);
                if (op.elseRegion) {
                    Env child2 = env;
                    processRegion(**op.elseRegion, child2, varStores, count);
                }
                break;
            }
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever: {
                Env child = env;
                processRegion(*op.body, child, varStores, count);
                break;
            }
            case OpKind::CtrlForEach: {
                Env child = env;
                processRegion(*op.body, child, varStores, count);
                break;
            }
            case OpKind::CtrlWhile: {
                Env child = env;
                processRegion(*op.condRegion, child, varStores, count);
                Env child2 = env;
                processRegion(*op.bodyRegion, child2, varStores, count);
                break;
            }
            default:
                break;
        }
    }
}

void applyVarStores(Target& target, const VarStores& varStores, size_t& count) {
    for (const auto& [var, uni] : varStores) {
        if (uni == TypeMask::NONE) continue;
        for (VarDecl& decl : target.variables) {
            if (decl.id != var) continue;
            if (decl.facts.typeMask == TypeMask::NONE) {
                decl.facts.typeMask = uni;
                count += 1;
            } else {
                const TypeMask narrowed = decl.facts.typeMask & uni;
                if (narrowed != decl.facts.typeMask && narrowed != TypeMask::NONE) {
                    decl.facts.typeMask = narrowed;
                    count += 1;
                }
            }
            break;
        }
    }
}

} // namespace

size_t runTypeFlow(Module& module) {
    size_t count = 0;
    for (Target& target : module.targets) {
        for (Procedure& proc : target.procedures) {
            Env env;
            for (const BlockParam& p : proc.params) env[p.id] = p.mask;
            VarStores varStores;
            processRegion(proc.body, env, varStores, count);
            applyVarStores(target, varStores, count);
        }
        for (Script& script : target.scripts) {
            Env env;
            VarStores varStores;
            processRegion(script.body, env, varStores, count);
            applyVarStores(target, varStores, count);
        }
    }
    return count;
}

} // namespace xyo::mir::opt
