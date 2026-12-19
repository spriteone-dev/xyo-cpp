// xyo-mir: MIR verifier（Rust `src/ir/verifier.rs` の移植）。
#include "xyo_mir/verifier.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir {
namespace {

struct ScopeCtx {
    const Module* module = nullptr;
    std::size_t varCount = 0;
    std::size_t listCount = 0;
    bool allowYield = false;
    std::unordered_map<ValueId, ValType> defined;
    std::unordered_set<ValueId> allDefs;
    std::vector<VerifyError>* errors = nullptr;

    void addError(VerifyErrorKind kind, std::string message) {
        if (errors != nullptr) {
            errors->push_back(VerifyError{kind, std::move(message)});
        }
    }

    void define(ValueId id, ValType ty) {
        if (!allDefs.insert(id).second) {
            addError(VerifyErrorKind::DuplicateValue,
                     "duplicate SSA value definition %" + std::to_string(id));
        }
        defined[id] = ty;
    }

    std::optional<ValType> require(ValueId id) {
        auto it = defined.find(id);
        if (it == defined.end()) {
            addError(VerifyErrorKind::UndefinedValue,
                     "use of undefined SSA value %" + std::to_string(id));
            return std::nullopt;
        }
        return it->second;
    }

    void requireType(ValueId id, ValType expected) {
        std::optional<ValType> actual = require(id);
        if (!actual.has_value()) return;
        if (*actual != expected) {
            addError(VerifyErrorKind::TypeMismatch,
                     "type mismatch for %" + std::to_string(id) +
                         ": expected " + valTypeName(expected) + ", got " +
                         valTypeName(*actual));
        }
    }

    void checkVar(uint32_t var) {
        if (static_cast<std::size_t>(var) >= varCount) {
            addError(VerifyErrorKind::InvalidVar,
                     "invalid var id @" + std::to_string(var));
        }
    }

    void checkList(uint32_t list) {
        if (static_cast<std::size_t>(list) >= listCount) {
            addError(VerifyErrorKind::InvalidList,
                     "invalid list id @" + std::to_string(list));
        }
    }

    void checkStr(uint32_t s) {
        if (module == nullptr || static_cast<std::size_t>(s) >= module->strings.size()) {
            addError(VerifyErrorKind::InvalidString,
                     "invalid string id #" + std::to_string(s));
        }
    }

    void checkSingleResult(const OpNode& node, ValType expected) {
        if (node.results.size() != 1) {
            addError(VerifyErrorKind::ArityMismatch,
                     "expected 1 result (" + std::string(valTypeName(expected)) +
                         "), got " + std::to_string(node.results.size()));
            return;
        }
        const OpResult& r = node.results[0];
        if (r.ty != expected) {
            addError(VerifyErrorKind::TypeMismatch,
                     "type mismatch for %" + std::to_string(r.id) +
                         ": expected " + valTypeName(expected) + ", got " +
                         valTypeName(r.ty));
        }
    }
};

void verifyRegion(ScopeCtx& ctx, const Region& region,
                  const std::vector<ValType>* expectedTerminatorTypes);
void verifyOp(ScopeCtx& ctx, const OpNode& node);

void verifyInitArgs(ScopeCtx& ctx, const std::vector<ValueId>& initArgs,
                    const std::vector<BlockParam>& params) {
    if (initArgs.size() != params.size()) {
        ctx.addError(VerifyErrorKind::ArityMismatch,
                     "loop init_args (" + std::to_string(initArgs.size()) +
                         ") != region params (" + std::to_string(params.size()) + ")");
        return;
    }
    for (std::size_t i = 0; i < initArgs.size(); ++i) {
        ctx.requireType(initArgs[i], params[i].ty);
    }
}

void verifyLoopRegion(ScopeCtx& ctx, const std::vector<ValueId>& initArgs,
                      const Region& body, const std::vector<OpResult>& results) {
    verifyInitArgs(ctx, initArgs, body.params);
    if (results.size() != body.params.size()) {
        ctx.addError(VerifyErrorKind::ArityMismatch,
                     "loop results (" + std::to_string(results.size()) +
                         ") != iter_args (" + std::to_string(body.params.size()) + ")");
    } else {
        for (std::size_t i = 0; i < results.size(); ++i) {
            if (results[i].ty != body.params[i].ty) {
                ctx.addError(VerifyErrorKind::TypeMismatch,
                             "type mismatch for %" + std::to_string(results[i].id) +
                                 ": expected " + valTypeName(body.params[i].ty) +
                                 ", got " + valTypeName(results[i].ty));
            }
        }
    }
    std::vector<ValType> paramTypes;
    paramTypes.reserve(body.params.size());
    for (const BlockParam& p : body.params) paramTypes.push_back(p.ty);
    verifyRegion(ctx, body, &paramTypes);
}

void verifyRegion(ScopeCtx& ctx, const Region& region,
                  const std::vector<ValType>* expectedTerminatorTypes) {
    std::unordered_map<ValueId, ValType> savedDefined = ctx.defined;
    for (const BlockParam& p : region.params) {
        ctx.define(p.id, p.ty);
    }

    for (const OpNode& node : region.ops) {
        verifyOp(ctx, node);
    }

    if (expectedTerminatorTypes != nullptr) {
        const std::vector<ValType>& expected = *expectedTerminatorTypes;
        if (!region.ops.empty()) {
            const Op& lastOp = region.ops.back().op;
            if (lastOp.kind == OpKind::CtrlYieldValues ||
                lastOp.kind == OpKind::CtrlContinue) {
                const std::vector<ValueId>& vals = lastOp.values;
                if (vals.size() != expected.size()) {
                    ctx.addError(VerifyErrorKind::ArityMismatch,
                                 "terminator yielded " + std::to_string(vals.size()) +
                                     " values, expected " + std::to_string(expected.size()));
                }
                const std::size_t n = vals.size() < expected.size() ? vals.size() : expected.size();
                for (std::size_t i = 0; i < n; ++i) {
                    ctx.requireType(vals[i], expected[i]);
                }
            } else if (!expected.empty()) {
                ctx.addError(VerifyErrorKind::ArityMismatch,
                             "region missing terminator for " +
                                 std::to_string(expected.size()) + " expected values");
            }
        } else if (!expected.empty()) {
            ctx.addError(VerifyErrorKind::ArityMismatch,
                         "empty region cannot produce " + std::to_string(expected.size()) +
                             " values");
        }
    }

    ctx.defined = std::move(savedDefined);
}

void verifyOp(ScopeCtx& ctx, const OpNode& node) {
    const Op& op = node.op;

    switch (op.kind) {
        case OpKind::ConstF64:
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::ConstI64:
            ctx.checkSingleResult(node, ValType::I64);
            break;
        case OpKind::ConstBool:
            ctx.checkSingleResult(node, ValType::Bool);
            break;
        case OpKind::ConstStr:
            ctx.checkStr(op.strValue);
            ctx.checkSingleResult(node, ValType::Str);
            break;

        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
            ctx.require(op.a);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::CastToBool:
            ctx.require(op.a);
            ctx.checkSingleResult(node, ValType::Bool);
            break;
        case OpKind::CastToStr:
            ctx.require(op.a);
            ctx.checkSingleResult(node, ValType::Str);
            break;
        case OpKind::CastBox:
            ctx.require(op.a);
            ctx.checkSingleResult(node, ValType::Any);
            break;

        case OpKind::ScAdd:
        case OpKind::ScSub:
        case OpKind::ScMul:
        case OpKind::ScDiv:
        case OpKind::ScMod:
        case OpKind::ScJoin:
        case OpKind::ScLetterOf:
            ctx.require(op.a);
            ctx.require(op.b);
            ctx.checkSingleResult(node, ValType::Any);
            break;
        case OpKind::ScStrLen:
            ctx.require(op.a);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::ScRandom:
            ctx.require(op.a);
            ctx.require(op.b);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::ScEq:
        case OpKind::ScLt:
        case OpKind::ScGt:
        case OpKind::ScStrContains:
            ctx.require(op.a);
            ctx.require(op.b);
            ctx.checkSingleResult(node, ValType::Bool);
            break;

        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
            ctx.requireType(op.a, ValType::F64);
            ctx.requireType(op.b, ValType::F64);
            ctx.checkSingleResult(node, ValType::F64);
            break;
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
            ctx.requireType(op.a, ValType::F64);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
            ctx.requireType(op.a, ValType::F64);
            ctx.requireType(op.b, ValType::F64);
            ctx.checkSingleResult(node, ValType::Bool);
            break;

        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
            ctx.requireType(op.a, ValType::I64);
            ctx.requireType(op.b, ValType::I64);
            ctx.checkSingleResult(node, ValType::I64);
            break;
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
            ctx.requireType(op.a, ValType::I64);
            ctx.requireType(op.b, ValType::I64);
            ctx.checkSingleResult(node, ValType::Bool);
            break;
        case OpKind::I64ToF64:
            ctx.requireType(op.a, ValType::I64);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::F64ToI64:
            ctx.requireType(op.a, ValType::F64);
            ctx.checkSingleResult(node, ValType::I64);
            break;

        case OpKind::BoolNot:
            ctx.requireType(op.a, ValType::Bool);
            ctx.checkSingleResult(node, ValType::Bool);
            break;
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
            ctx.requireType(op.a, ValType::Bool);
            ctx.requireType(op.b, ValType::Bool);
            ctx.checkSingleResult(node, ValType::Bool);
            break;

        case OpKind::VarGet:
            ctx.checkVar(op.var);
            ctx.checkSingleResult(node, ValType::Any);
            break;
        case OpKind::VarSet:
            ctx.checkVar(op.var);
            ctx.require(op.value);
            break;
        case OpKind::VarGetF64:
            ctx.checkVar(op.var);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::VarSetF64:
            ctx.checkVar(op.var);
            ctx.requireType(op.value, ValType::F64);
            break;

        case OpKind::ListGet:
            ctx.checkList(op.list);
            ctx.require(op.index);
            ctx.checkSingleResult(node, ValType::Any);
            break;
        case OpKind::ListGetF64:
            ctx.checkList(op.list);
            ctx.requireType(op.index, ValType::I64);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::ListReplace:
            ctx.checkList(op.list);
            ctx.require(op.index);
            ctx.require(op.value);
            break;
        case OpKind::ListReplaceF64:
            ctx.checkList(op.list);
            ctx.requireType(op.index, ValType::I64);
            ctx.requireType(op.value, ValType::F64);
            break;
        case OpKind::ListPush:
            ctx.checkList(op.list);
            ctx.require(op.value);
            break;
        case OpKind::ListInsert:
            ctx.checkList(op.list);
            ctx.require(op.index);
            ctx.require(op.value);
            break;
        case OpKind::ListDelete:
            ctx.checkList(op.list);
            ctx.require(op.index);
            break;
        case OpKind::ListDeleteAll:
            ctx.checkList(op.list);
            break;
        case OpKind::ListLen:
            ctx.checkList(op.list);
            ctx.checkSingleResult(node, ValType::I64);
            break;
        case OpKind::ListIndexOf:
            ctx.checkList(op.list);
            ctx.require(op.item);
            ctx.checkSingleResult(node, ValType::F64);
            break;
        case OpKind::ListContains:
            ctx.checkList(op.list);
            ctx.require(op.item);
            ctx.checkSingleResult(node, ValType::Bool);
            break;
        case OpKind::ListContents:
            ctx.checkList(op.list);
            ctx.checkSingleResult(node, ValType::Str);
            break;
        case OpKind::ListZip:
            ctx.checkList(op.dst);
            ctx.checkList(op.lhs);
            ctx.checkList(op.rhs);
            ctx.requireType(op.len, ValType::I64);
            break;
        case OpKind::ListMapScalar:
            ctx.checkList(op.dst);
            ctx.checkList(op.src);
            ctx.requireType(op.scalar, ValType::F64);
            ctx.requireType(op.len, ValType::I64);
            break;

        case OpKind::CtrlIf: {
            ctx.requireType(op.cond, ValType::Bool);
            std::vector<ValType> resTypes;
            resTypes.reserve(node.results.size());
            for (const OpResult& r : node.results) resTypes.push_back(r.ty);
            verifyRegion(ctx, op.thenRegion.value(), &resTypes);
            if (op.elseRegion.has_value()) {
                verifyRegion(ctx, op.elseRegion->value(), &resTypes);
            } else if (!resTypes.empty()) {
                ctx.addError(VerifyErrorKind::ArityMismatch,
                             "ctrl.if with results requires else_region");
            }
            break;
        }
        case OpKind::CtrlRepeat:
            ctx.require(op.count);
            verifyLoopRegion(ctx, op.initArgs, op.body.value(), node.results);
            break;
        case OpKind::CtrlForEach:
            ctx.checkVar(op.var);
            ctx.require(op.count);
            verifyLoopRegion(ctx, op.initArgs, op.body.value(), node.results);
            break;
        case OpKind::CtrlWhile: {
            verifyInitArgs(ctx, op.initArgs, op.condRegion.value().params);
            const std::vector<ValType> condTypes{ValType::Bool};
            verifyRegion(ctx, op.condRegion.value(), &condTypes);
            verifyLoopRegion(ctx, op.initArgs, op.bodyRegion.value(), node.results);
            break;
        }
        case OpKind::CtrlForever: {
            verifyInitArgs(ctx, op.initArgs, op.body.value().params);
            std::vector<ValType> paramTypes;
            paramTypes.reserve(op.body.value().params.size());
            for (const BlockParam& p : op.body.value().params) paramTypes.push_back(p.ty);
            verifyRegion(ctx, op.body.value(), &paramTypes);
            break;
        }
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            for (ValueId v : op.values) ctx.require(v);
            break;
        case OpKind::CtrlCall:
            for (ValueId a : op.args) ctx.require(a);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue.has_value()) ctx.require(*op.returnValue);
            break;
        case OpKind::CtrlStop:
            break;
        case OpKind::Yield:
            if (!ctx.allowYield) {
                ctx.addError(VerifyErrorKind::UnexpectedYield,
                             "yield op found inside non-yielding script/procedure");
            }
            break;

        case OpKind::Host: {
            if (hostOpMayYield(op.hostOp) && !ctx.allowYield) {
                ctx.addError(VerifyErrorKind::UnexpectedYield,
                             "yield op found inside non-yielding script/procedure");
            }
            for (ValueId a : op.args) ctx.require(a);
            std::optional<std::pair<ValType, TypeMask>> expected = hostOpResultType(op.hostOp);
            if (expected.has_value()) {
                ctx.checkSingleResult(node, expected->first);
            }
            break;
        }
        case OpKind::ExtCall:
            ctx.checkStr(op.opcode);
            for (ValueId a : op.args) ctx.require(a);
            for (const auto& field : op.fields) {
                ctx.checkStr(field.first);
                ctx.checkStr(field.second);
            }
            break;
        case OpKind::HostCall:
            ctx.checkStr(op.nameId);
            for (ValueId a : op.args) ctx.require(a);
            break;
    }

    for (const OpResult& res : node.results) {
        ctx.define(res.id, res.ty);
    }
}

} // namespace

VerifyResult verifyModule(const Module& module) {
    VerifyResult result;

    if (module.schemaVersion != 2) {
        result.errors.push_back(VerifyError{
            VerifyErrorKind::UnsupportedVersion,
            "unsupported schema_version " + std::to_string(module.schemaVersion) +
                " (expected 2)"});
        return result;
    }

    for (const Target& target : module.targets) {
        for (const Procedure& procDecl : target.procedures) {
            if (static_cast<std::size_t>(procDecl.proccode) >= module.strings.size()) {
                result.errors.push_back(VerifyError{
                    VerifyErrorKind::InvalidString,
                    "invalid string id #" + std::to_string(procDecl.proccode)});
            }
            ScopeCtx ctx;
            ctx.module = &module;
            ctx.varCount = target.variables.size();
            ctx.listCount = target.lists.size();
            ctx.allowYield = procDecl.mayYield;
            ctx.errors = &result.errors;
            for (const BlockParam& p : procDecl.params) {
                ctx.define(p.id, p.ty);
            }
            verifyRegion(ctx, procDecl.body, nullptr);
        }
        for (const Script& script : target.scripts) {
            ScopeCtx ctx;
            ctx.module = &module;
            ctx.varCount = target.variables.size();
            ctx.listCount = target.lists.size();
            ctx.allowYield = script.mayYield;
            ctx.errors = &result.errors;
            verifyRegion(ctx, script.body, nullptr);
        }
    }

    return result;
}

} // namespace xyo::mir
