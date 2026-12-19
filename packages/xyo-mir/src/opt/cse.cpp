// xyo-mir: 共通部分式除去（Rust `src/opt/cse.rs` の移植）。
// Region ごとに重複した純粋な単一結果 op を除き、後続の使用（ネストした
// Region 内を含む）を最初の定義へ付け替える。Region を持つ op と terminator
// は除去しないが、その被演算子と本体は書き換える。
#include "xyo_mir/opt.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

bool isRegionOp(const Op& op) {
    switch (op.kind) {
        case OpKind::CtrlIf:
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            return true;
        default:
            return false;
    }
}

bool isTerminator(const Op& op) {
    switch (op.kind) {
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
        case OpKind::CtrlReturn:
        case OpKind::CtrlStop:
            return true;
        default:
            return false;
    }
}

using AliasMap = std::unordered_map<ValueId, ValueId>;

ValueId resolveId(ValueId id, const AliasMap& aliases) {
    for (;;) {
        auto it = aliases.find(id);
        if (it == aliases.end() || it->second == id) return id;
        id = it->second;
    }
}

void remapId(ValueId& id, const AliasMap& aliases) { id = resolveId(id, aliases); }

void remapIds(std::vector<ValueId>& ids, const AliasMap& aliases) {
    for (ValueId& id : ids) remapId(id, aliases);
}

// Rust `remap_op`: この op の直接被演算子のみ（ネストした Region は含まない）。
void remapOp(Op& op, const AliasMap& aliases) {
    switch (op.kind) {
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
        case OpKind::ListGetF64:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::BoolNot:
            remapId(op.a, aliases);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue) remapId(*op.returnValue, aliases);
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
            remapId(op.a, aliases);
            remapId(op.b, aliases);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
            remapId(op.value, aliases);
            break;
        case OpKind::ListGet:
        case OpKind::ListDelete:
            remapId(op.index, aliases);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            remapId(op.item, aliases);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
        case OpKind::ListInsert:
            remapId(op.index, aliases);
            remapId(op.value, aliases);
            break;
        case OpKind::ListPush:
            remapId(op.value, aliases);
            break;
        case OpKind::Host:
        case OpKind::ExtCall:
            remapIds(op.args, aliases);
            break;
        case OpKind::ListZip:
            remapId(op.len, aliases);
            break;
        case OpKind::ListMapScalar:
            remapId(op.len, aliases);
            remapId(op.scalar, aliases);
            break;
        case OpKind::CtrlIf:
            remapId(op.cond, aliases);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
            remapId(op.count, aliases);
            remapIds(op.initArgs, aliases);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            remapIds(op.initArgs, aliases);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            remapIds(op.values, aliases);
            break;
        case OpKind::CtrlCall:
        case OpKind::HostCall:
            remapIds(op.args, aliases);
            break;
        default:
            break;
    }
}

void appendU64(std::string& out, uint64_t v) {
    char buf[8];
    std::memcpy(buf, &v, sizeof(buf));
    out.append(buf, sizeof(buf));
}
void appendU32(std::string& out, uint32_t v) {
    char buf[4];
    std::memcpy(buf, &v, sizeof(buf));
    out.append(buf, sizeof(buf));
}
void appendI64(std::string& out, int64_t v) { appendU64(out, static_cast<uint64_t>(v)); }
void appendF64(std::string& out, double v) {
    uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    appendU64(out, bits);
}
void appendChar(std::string& out, unsigned char c) { out.push_back(static_cast<char>(c)); }
void appendIdVec(std::string& out, const std::vector<ValueId>& ids) {
    appendU64(out, ids.size());
    for (ValueId id : ids) appendU32(out, id);
}

// Rust の `format!("{:?}", op)` 相当の構造キー（関連ペイロードのみ）。
std::string opKey(const Op& op) {
    std::string k;
    appendU32(k, static_cast<uint32_t>(op.kind));
    switch (op.kind) {
        case OpKind::ConstF64: appendF64(k, op.f64Value); break;
        case OpKind::ConstI64: appendI64(k, op.i64Value); break;
        case OpKind::ConstBool: appendChar(k, op.boolValue ? 1 : 0); break;
        case OpKind::ConstStr: appendU32(k, op.strValue); break;
        case OpKind::VarGet:
        case OpKind::VarGetF64:
            appendU32(k, op.var);
            break;
        case OpKind::ListLen:
        case OpKind::ListContents:
        case OpKind::ListDeleteAll:
            appendU32(k, op.list);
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
            appendU32(k, op.a);
            break;
        case OpKind::ListGetF64:
            appendU32(k, op.list);
            appendU32(k, op.index);
            break;
        case OpKind::CtrlReturn:
            appendChar(k, op.returnValue.has_value() ? 1 : 0);
            if (op.returnValue) appendU32(k, *op.returnValue);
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
            appendU32(k, op.a);
            appendU32(k, op.b);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
            appendU32(k, op.var);
            appendU32(k, op.value);
            break;
        case OpKind::ListGet:
        case OpKind::ListDelete:
            appendU32(k, op.list);
            appendU32(k, op.index);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            appendU32(k, op.list);
            appendU32(k, op.item);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
        case OpKind::ListInsert:
            appendU32(k, op.list);
            appendU32(k, op.index);
            appendU32(k, op.value);
            break;
        case OpKind::ListPush:
            appendU32(k, op.list);
            appendU32(k, op.value);
            break;
        case OpKind::ListZip:
            appendU32(k, op.dst);
            appendU32(k, op.lhs);
            appendU32(k, op.rhs);
            appendU32(k, static_cast<uint32_t>(op.listBinOp));
            appendU32(k, op.len);
            break;
        case OpKind::ListMapScalar:
            appendU32(k, op.dst);
            appendU32(k, op.src);
            appendU32(k, op.scalar);
            appendU32(k, static_cast<uint32_t>(op.listBinOp));
            appendU32(k, op.len);
            break;
        case OpKind::Host:
            appendU32(k, static_cast<uint32_t>(op.hostOp));
            appendIdVec(k, op.args);
            break;
        case OpKind::ExtCall:
            appendU32(k, op.opcode);
            appendIdVec(k, op.args);
            appendU64(k, op.fields.size());
            for (const auto& f : op.fields) {
                appendU32(k, f.first);
                appendU32(k, f.second);
            }
            break;
        case OpKind::HostCall:
            appendU32(k, op.nameId);
            appendIdVec(k, op.args);
            break;
        case OpKind::CtrlIf:
            appendU32(k, op.cond);
            break;
        case OpKind::CtrlRepeat:
            appendU32(k, op.count);
            appendIdVec(k, op.initArgs);
            break;
        case OpKind::CtrlForEach:
            appendU32(k, op.var);
            appendU32(k, op.count);
            appendIdVec(k, op.initArgs);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            appendIdVec(k, op.initArgs);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            appendIdVec(k, op.values);
            break;
        case OpKind::CtrlCall:
            appendU32(k, op.procId);
            appendIdVec(k, op.args);
            break;
        case OpKind::CtrlStop:
            appendU32(k, static_cast<uint32_t>(op.stopKind));
            break;
        case OpKind::Yield:
            appendU32(k, static_cast<uint32_t>(op.yieldKind.kind));
            appendU32(k, static_cast<uint32_t>(op.yieldKind.poll));
            break;
    }
    return k;
}

void cseRegion(Region& region, const AliasMap& inherited, size_t& count) {
    AliasMap active = inherited;
    std::unordered_map<std::string, ValueId> seen;
    std::vector<bool> remove(region.ops.size(), false);

    for (size_t idx = 0; idx < region.ops.size(); ++idx) {
        OpNode& node = region.ops[idx];
        remapOp(node.op, active);
        const bool pure = node.effects.isPure();
        if (pure && node.results.size() == 1 && !isRegionOp(node.op) && !isTerminator(node.op)) {
            std::string key = opKey(node.op);
            auto it = seen.find(key);
            if (it != seen.end()) {
                active[node.results[0].id] = it->second;
                remove[idx] = true;
                count += 1;
                continue;
            }
            seen.emplace(std::move(key), node.results[0].id);
        }
    }

    std::vector<OpNode> kept;
    kept.reserve(region.ops.size());
    for (size_t idx = 0; idx < region.ops.size(); ++idx) {
        if (!remove[idx]) kept.push_back(std::move(region.ops[idx]));
    }
    region.ops = std::move(kept);
    for (OpNode& node : region.ops) remapOp(node.op, active);

    for (OpNode& node : region.ops) {
        switch (node.op.kind) {
            case OpKind::CtrlIf:
                cseRegion(*node.op.thenRegion, active, count);
                if (node.op.elseRegion) cseRegion(**node.op.elseRegion, active, count);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForEach:
            case OpKind::CtrlForever:
                cseRegion(*node.op.body, active, count);
                break;
            case OpKind::CtrlWhile:
                cseRegion(*node.op.condRegion, active, count);
                cseRegion(*node.op.bodyRegion, active, count);
                break;
            default:
                break;
        }
    }
}

} // namespace

size_t runCse(Module& module) {
    size_t count = 0;
    const AliasMap empty;
    for (Target& target : module.targets) {
        for (Procedure& proc : target.procedures) cseRegion(proc.body, empty, count);
        for (Script& script : target.scripts) cseRegion(script.body, empty, count);
    }
    return count;
}

} // namespace xyo::mir::opt
