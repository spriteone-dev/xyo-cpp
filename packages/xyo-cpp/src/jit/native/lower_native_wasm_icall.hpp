// Checked raw-integer specialization of small self-recursive warp commands.
// This is the WASM counterpart of native_integer_calls.hpp. The outer call is
// versioned; procedure arguments and scalar variables are converted once at
// depth zero. The private scalar slots hold raw integers while the kernel
// runs. The plan is accepted only when every successful activation is
// guaranteed to write those variables, so publishing tagged numbers is exact;
// originals are restored before any generic tagged fallback.
#pragma once

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../mlir/ir.hpp"
#include "../../wasm/wasm_emit.hpp"

namespace xyo::native::wasm_icall {

using mlir::Block;
using mlir::Op;

inline constexpr int32_t kMaxDepth = 1024;
inline constexpr size_t kMaxVars = 4;

struct Plan {
    mlir::Module::Function* fn = nullptr;
    uint32_t arity = 0;
    std::vector<std::string> variableIds;
    std::vector<uint32_t> variableSlots;
    uint32_t wasmIndex = UINT32_MAX;
};

inline bool integerBitsConstant(const Op& op, int64_t& out) {
    if (op.name != "xyo.const") return false;
    return mlir::intLiteralBits(static_cast<uint64_t>(op.attrInt("bits")), &out) &&
           out >= 0 && out <= INT32_MAX;
}

struct Validator {
    mlir::Module::Function& fn;
    const std::unordered_map<std::string, uint32_t>& slotIndex;
    Plan plan;
    unsigned nodes = 0;
    unsigned selfCalls = 0;

    static bool numericOp(const Op* op) {
        if (!op) return false;
        const std::string& n = op->name;
        return n == "xyo.const" || n == "xyo.arg" || n == "xyo.getvar" ||
               n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul";
    }
    static bool mathOp(const Op* op) {
        if (!op) return false;
        return op->name == "xyo.add" || op->name == "xyo.sub" ||
               op->name == "xyo.mul";
    }
    static bool boolOp(const Op* op) {
        if (!op) return false;
        return op->name == "xyo.eq" || op->name == "xyo.lt" ||
               op->name == "xyo.gt";
    }
    bool numericValue(const mlir::Value& v) const {
        return v.valid() && numericOp(v.op);
    }
    int variableIndex(const Op& op) {
        const std::string id(op.attrStr("id"));
        if (id.empty()) return -1;
        const auto it = slotIndex.find(id);
        if (it == slotIndex.end()) return -1;
        for (size_t i = 0; i < plan.variableIds.size(); ++i)
            if (plan.variableIds[i] == id) return static_cast<int>(i);
        if (plan.variableIds.size() >= kMaxVars) return -1;
        plan.variableIds.push_back(id);
        plan.variableSlots.push_back(it->second);
        return static_cast<int>(plan.variableIds.size() - 1);
    }
    bool expressionOp(Op& op) {
        const std::string& n = op.name;
        if (n == "xyo.const") {
            int64_t constant = 0;
            return integerBitsConstant(op, constant);
        }
        if (n == "xyo.arg")
            return op.attrInt("index", -1) >= 0 &&
                   static_cast<uint32_t>(op.attrInt("index")) < plan.arity;
        if (n == "xyo.getvar")
            return variableIndex(op) >= 0;
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul")
            return op.operands.size() == 2 && numericValue(op.operands[0]) &&
                   numericValue(op.operands[1]);
        if (n == "xyo.eq" || n == "xyo.lt" || n == "xyo.gt")
            return op.operands.size() == 2 && numericValue(op.operands[0]) &&
                   numericValue(op.operands[1]);
        return false;
    }
    bool block(Block& b, unsigned depth) {
        // The function body block carries the MIR formal parameters as block
        // arguments. Nested if/continuation blocks in this subset do not.
        if (depth > 8 || b.ops.empty() || (depth && !b.args.empty())) return false;
        for (size_t i = 0; i < b.ops.size(); ++i) {
            Op& op = *b.ops[i];
            const std::string& n = op.name;
            if (++nodes > 128) return false;
            if (n == "xyo.yield" || n == "func.return")
                return i + 1 == b.ops.size() && op.operands.empty() &&
                       (n == "xyo.yield" || depth == 0);
            if (expressionOp(op)) continue;
            if (n == "xyo.setvar") {
                // Only arithmetic writes may be published as numbers. A direct
                // copy of an argument, variable or constant can carry a
                // canonical integer string, whose type must remain a string.
                if (op.operands.size() != 1 || !numericValue(op.operands[0]) ||
                    !mathOp(op.operands[0].op) || variableIndex(op) < 0)
                    return false;
                continue;
            }
            if (n == "xyo.call") {
                if (op.attrStr("callee") != fn.name || op.attrInt("rec") != 0 ||
                    op.attrInt("ret") != 0 || !op.resultTypes.empty() ||
                    op.operands.size() != plan.arity)
                    return false;
                for (const mlir::Value& operand : op.operands)
                    if (!numericValue(operand)) return false;
                ++selfCalls;
                continue;
            }
            if (n == "xyo.if") {
                if (!op.resultTypes.empty() || op.operands.size() != 1 ||
                    !boolOp(op.operands[0].op) || op.regions.size() != 2)
                    return false;
                for (const auto& region : op.regions) {
                    if (!region || region->blocks.size() != 1 ||
                        !block(*region->entry(), depth + 1))
                        return false;
                }
                continue;
            }
            return false;
        }
        return false;
    }
};

// Successful recursive activations form a finite call tree. If every
// terminating path either writes the variable directly or performs a self
// call (whose successful subtree writes it by the same rule), publishing the
// raw value for that variable is exact without a runtime dirty bitmask.
inline bool blockGuaranteesWrite(Block& b, mlir::Module::Function& fn,
                                 const std::string& id, unsigned depth = 0) {
    if (depth > 8) return false;
    bool guaranteed = false;
    for (Op* ptr : b.ops) {
        Op& op = *ptr;
        if (op.name == "xyo.setvar" && op.attrStr("id") == id)
            guaranteed = true;
        else if (op.name == "xyo.call" && op.attrStr("callee") == fn.name)
            guaranteed = true;
        else if (op.name == "xyo.if" && !guaranteed) {
            bool both = true;
            for (const auto& region : op.regions) {
                if (!region || region->blocks.size() != 1 ||
                    !blockGuaranteesWrite(*region->entry(), fn, id, depth + 1))
                    both = false;
            }
            if (both) guaranteed = true;
        }
    }
    return guaranteed;
}

inline std::optional<Plan> analyze(
    mlir::Module::Function& fn,
    const std::unordered_map<std::string, uint32_t>& slotIndex) {
    if (!fn.body || !fn.warp() || !fn.op || fn.op->attrInt("ret") != 0 ||
        fn.argTypes.size() < 2 || fn.argTypes.size() > 3)
        return std::nullopt;
    Validator v{fn, slotIndex, {}};
    v.plan.fn = &fn;
    v.plan.arity = static_cast<uint32_t>(fn.argTypes.size() - 1);
    bool valid = v.block(*fn.body, 0);
    for (const std::string& id : v.plan.variableIds)
        if (!blockGuaranteesWrite(*fn.body, fn, id)) valid = false;
    if (!valid || !v.selfCalls || v.plan.variableIds.empty()) {
        if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
            dbg && dbg[0] == '1')
            std::fprintf(stderr,
                         "[native-wasm-icall] reject %s warp=%d nodes=%u self=%u vars=%zu\n",
                         fn.name.c_str(), fn.warp() ? 1 : 0, v.nodes,
                         v.selfCalls, v.plan.variableIds.size());
        return std::nullopt;
    }
    return v.plan;
}

class Compiler {
public:
    Compiler(Plan& plan, wasm::Code& code, uint32_t intImport,
           uint32_t fuelGlobal)
        : plan_(plan), c_(code), intImport_(intImport),
          fuelGlobal_(fuelGlobal) {
        depthParam_ = 1 + plan_.arity;
        // Parameters occupy local indices first: slots, args, depth.
        nextLocal_ = depthParam_ + 1;
        bitsTmp_ = alloc(wasm::ValType::I64);
        scratch_ = alloc(wasm::ValType::I64);
        statusTmp_ = alloc(wasm::ValType::I32);
        fuelTmp_ = alloc(wasm::ValType::I32);
        loadedFlag_ = alloc(wasm::ValType::I32);
        for (size_t i = 0; i < plan_.variableSlots.size(); ++i) {
            originalBits_.push_back(alloc(wasm::ValType::I64));
            validated_.push_back(alloc(wasm::ValType::I64));
        }
        for (uint32_t i = 0; i < plan_.arity; ++i)
            tailArgs_.push_back(alloc(wasm::ValType::I64));
    }

    bool emit() {
        c_.localGet(depthParam_);
        c_.i32Const(kMaxDepth);
        c_.i32GeU();
        c_.if_();
        emitFailure();
        c_.end();

        // Recursive activations share the module-wide warp fuel used by the
        // generic procedure ABI. In particular, depth zero must not reset it:
        // repeated kernel entries in one atomic wasm invocation have to remain
        // inside the same bounded work budget.
        // Only the outer activation accepts tagged values. It validates all
        // inputs before writing anything, then normalizes the private scalar
        // slots to raw integers for the duration of the recursive kernel.
        c_.localGet(depthParam_);
        c_.i32Eqz();
        c_.if_();
        for (uint32_t i = 0; i < plan_.arity; ++i)
            emitValidateParameter(1 + i);
        for (size_t i = 0; i < plan_.variableSlots.size(); ++i) {
            c_.localGet(0);
            c_.i64Load(3, plan_.variableSlots[i] * 8);
            c_.localSet(originalBits_[i]);
            c_.localGet(originalBits_[i]);
            c_.localSet(bitsTmp_);
            emitValidateBits(validated_[i]);
        }
        for (size_t i = 0; i < plan_.variableSlots.size(); ++i) {
            c_.localGet(0);
            c_.localGet(validated_[i]);
            c_.i64Store(3, plan_.variableSlots[i] * 8);
        }
        c_.i32Const(1);
        c_.localSet(loadedFlag_);
        c_.end();

        c_.loop();
        c_.globalGet(fuelGlobal_);
        c_.localTee(fuelTmp_);
        c_.i32Eqz();
        c_.if_();
        emitFailure();
        c_.end();
        c_.localGet(fuelTmp_);
        c_.i32Const(1);
        c_.i32Sub();
        c_.globalSet(fuelGlobal_);
        if (!emitBlock(*plan_.fn->body, 0, true)) return false;
        c_.end();

        // Only the outer activation publishes tagged Scratch numbers. Inner
        // activations keep the private slots in raw integer form.
        c_.localGet(depthParam_);
        c_.i32Eqz();
        c_.if_();
        for (size_t i = 0; i < plan_.variableSlots.size(); ++i) {
            c_.localGet(0);
            c_.localGet(0);
            c_.i64Load(3, plan_.variableSlots[i] * 8);
            c_.f64ConvertI64S();
            c_.i64ReinterpretF64();
            c_.i64Store(3, plan_.variableSlots[i] * 8);
        }
        c_.end();
        emitResult(1);
        c_.end();
        return !failed_;
    }

private:
    uint32_t alloc(wasm::ValType type) {
        c_.local(type);
        return nextLocal_++;
    }
    uint32_t localFor(Op* op, wasm::ValType type) {
        const auto it = locals_.find(op);
        if (it != locals_.end()) return it->second;
        const uint32_t local = alloc(type);
        locals_[op] = local;
        return local;
    }
    uint32_t existingLocal(Op* op) {
        const auto it = locals_.find(op);
        if (it == locals_.end()) {
            failed_ = true;
            return 0;
        }
        return it->second;
    }
    void emitResult(int32_t status) {
        c_.i32Const(status);
    }
    void restoreOriginalsForFallback() {
        c_.localGet(depthParam_);
        c_.i32Eqz();
        c_.if_();
        c_.localGet(loadedFlag_);
        c_.if_();
        for (size_t i = 0; i < plan_.variableSlots.size(); ++i) {
            c_.localGet(0);
            c_.localGet(originalBits_[i]);
            c_.i64Store(3, plan_.variableSlots[i] * 8);
        }
        c_.end();
        c_.end();
    }
    void emitFailure() {
        restoreOriginalsForFallback();
        emitResult(0);
        c_.return_();
    }
    // The host helper implements exactly the x86 integerCall input contract:
    // numeric integers and canonical integer strings, nonnegative int32,
    // excluding -0. It is called only at depth zero.
    void emitValidateBits(uint32_t targetLocal) {
        c_.localGet(bitsTmp_);
        c_.call(intImport_);
        c_.localSet(scratch_);
        c_.localGet(scratch_);
        c_.i64Const(0);
        c_.i64LtS();
        c_.if_();
        emitFailure();
        c_.end();
        c_.localGet(scratch_);
        c_.localSet(targetLocal);
    }
    void emitValidateParameter(uint32_t param) {
        c_.localGet(param);
        c_.localSet(bitsTmp_);
        emitValidateBits(param);
    }
    bool emitOperand(const mlir::Value& v) {
        if (!v.op) {
            failed_ = true;
            c_.i64Const(0);
            return false;
        }
        c_.localGet(existingLocal(v.op));
        return !failed_;
    }
    size_t variableIndex(const std::string& id) const {
        for (size_t i = 0; i < plan_.variableIds.size(); ++i)
            if (plan_.variableIds[i] == id) return i;
        return plan_.variableIds.size();
    }
    bool emitExpressionOp(Op& op) {
        const std::string& n = op.name;
        if (n == "xyo.const") {
            int64_t constant = 0;
            if (!integerBitsConstant(op, constant)) return false;
            c_.i64Const(constant);
            c_.localSet(localFor(&op, wasm::ValType::I64));
            return true;
        }
        if (n == "xyo.arg") {
            const uint32_t index = static_cast<uint32_t>(op.attrInt("index"));
            if (index >= plan_.arity) return false;
            c_.localGet(1 + index);
            c_.localSet(localFor(&op, wasm::ValType::I64));
            return true;
        }
        if (n == "xyo.getvar") {
            const size_t index = variableIndex(std::string(op.attrStr("id")));
            if (index >= plan_.variableIds.size()) return false;
            c_.localGet(0);
            c_.i64Load(3, plan_.variableSlots[index] * 8);
            c_.localSet(localFor(&op, wasm::ValType::I64));
            return true;
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul") {
            if (!emitOperand(op.operands[0])) return false;
            if (!emitOperand(op.operands[1])) return false;
            if (n == "xyo.add") c_.i64Add();
            else if (n == "xyo.sub") c_.i64Sub();
            else c_.i64Mul();
            c_.localSet(scratch_);
            c_.localGet(scratch_);
            c_.i64Const(INT32_MAX);
            c_.i64GtU();
            c_.if_();
            emitFailure();
            c_.end();
            c_.localGet(scratch_);
            c_.localSet(localFor(&op, wasm::ValType::I64));
            return true;
        }
        if (n == "xyo.eq" || n == "xyo.lt" || n == "xyo.gt") {
            if (!emitOperand(op.operands[0])) return false;
            if (!emitOperand(op.operands[1])) return false;
            if (n == "xyo.eq") c_.i64Eq();
            else if (n == "xyo.lt") c_.i64LtS();
            else c_.i64GtS();
            c_.localSet(localFor(&op, wasm::ValType::I32));
            return true;
        }
        return false;
    }
    bool emitCall(Op& op, unsigned depth, bool tail) {
        if (tail) {
            // A tail self-call can reuse this activation. Evaluate all actuals
            // before overwriting the parameter locals, then restart the loop.
            // Branching to a wasm loop label jumps to its header, where the
            // shared warp fuel is charged for the new activation.
            for (size_t i = 0; i < op.operands.size(); ++i) {
                if (!emitOperand(op.operands[i])) return false;
                c_.localSet(tailArgs_[i]);
            }
            for (size_t i = 0; i < op.operands.size(); ++i) {
                c_.localGet(tailArgs_[i]);
                c_.localSet(1 + i);
            }
            c_.br(depth);
            return true;
        }
        c_.localGet(0);
        for (const mlir::Value& operand : op.operands)
            if (!emitOperand(operand)) return false;
        c_.localGet(depthParam_);
        c_.i32Const(1);
        c_.i32Add();
        c_.call(plan_.wasmIndex);
        c_.localSet(statusTmp_);
        c_.localGet(statusTmp_);
        c_.i32Eqz();
        c_.if_();
        emitFailure();
        c_.end();
        return true;
    }
    bool emitBlock(Block& block, unsigned depth, bool tail) {
        if (depth > 8) return false;
        for (size_t i = 0; i < block.ops.size(); ++i) {
            Op& op = *block.ops[i];
            const std::string& n = op.name;
            const bool tailPosition = tail && i + 2 == block.ops.size();
            if (n == "xyo.yield" || n == "func.return")
                return i + 1 == block.ops.size();
            if (emitExpressionOp(op)) continue;
            if (failed_) return false;
            if (n == "xyo.setvar") {
                const size_t index = variableIndex(std::string(op.attrStr("id")));
                if (index >= plan_.variableIds.size()) return false;
                c_.localGet(0);
                if (!emitOperand(op.operands[0])) return false;
                c_.i64Store(3, plan_.variableSlots[index] * 8);
                continue;
            }
            if (n == "xyo.call") {
                if (!emitCall(op, depth, tailPosition)) return false;
                continue;
            }
            if (n == "xyo.if") {
                c_.localGet(existingLocal(op.operands[0].op));
                if (failed_) return false;
                c_.if_();
                if (!emitBlock(*op.region(0)->entry(), depth + 1, tailPosition)) return false;
                c_.else_();
                if (!emitBlock(*op.region(1)->entry(), depth + 1, tailPosition)) return false;
                c_.end();
                continue;
            }
            return false;
        }
        return false;
    }

    Plan& plan_;
    wasm::Code& c_;
    uint32_t intImport_ = UINT32_MAX;
    uint32_t fuelGlobal_ = UINT32_MAX;
    uint32_t nextLocal_ = 0;
    uint32_t depthParam_ = 0;
    uint32_t bitsTmp_ = 0;
    uint32_t scratch_ = 0;
    uint32_t statusTmp_ = 0;
    uint32_t fuelTmp_ = 0;
    uint32_t loadedFlag_ = 0;
    std::vector<uint32_t> originalBits_;
    std::vector<uint32_t> validated_;
    std::vector<uint32_t> tailArgs_;
    std::unordered_map<Op*, uint32_t> locals_;
    bool failed_ = false;
};

inline bool compile(Plan& plan, wasm::Code& code, uint32_t intImport,
                    uint32_t fuelGlobal) {
    Compiler compiler(plan, code, intImport, fuelGlobal);
    return compiler.emit();
}

} // namespace xyo::native::wasm_icall
