// xyo-cpp: engine/execute.js 移植 — _ops フラットインタプリタ。
//
// プリミティブが返すのは常に Value。非同期プリミティブは
// thread.status = STATUS_PROMISE_WAIT を自ら立てる（JS Promise 相当）。
// その場合実行を中断し、runtime.resolveThread() で再開する。
#include "../core/cast.hpp"
#include "../core/jsnum.hpp"
#include "../model/target.hpp"
#include "block_utility.hpp"
#include "numeric_thread.hpp"
#include "runtime.hpp"
#include "sequencer.hpp"
#include "../ir/source_effect_runtime_trace.hpp"
#include "../ir/source_interpreter_mutations.hpp"
#include "../jit/jit.hpp"
#include "../rt/runtime_helpers.hpp"
#include "../wasm/full_aot.hpp"
#include "../wasm/numeric_loop_batch.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <optional>

namespace xyo {

// Defined beside the short broadcast receiver index in runtime.cpp.
void xyo_release_joined_short_threads(Runtime& rt,
                                      const std::vector<Thread*>& threads);

// 並列実行対策として thread_local（通常インタプリタはメインのみだが、
// 万一 worker で compat が走っても破壊しないようにする）
static thread_local BlockUtility g_util;

// Instrument known built-in interpreter stateful dispatch only with the
// same IR-001 opt-in as the native JIT. The default path has no
// registry lock. Unrecognized extensions remain unproven.
static bool ir001TraceInterpreterWritesEnabled() {
    static const bool enabled = [] {
        const char* flag = std::getenv("XYO_IR001_TRACE_EFFECT_PC");
        return flag && flag[0] == '1' && flag[1] == 0;
    }();
    return enabled;
}

static bool ir001TraceInterpreterWriteLogEnabled() {
    static const bool enabled = [] {
        const char* flag = std::getenv("XYO_IR001_TRACE_INTERP_WRITE");
        return flag && flag[0] == '1' && flag[1] == 0;
    }();
    return enabled;
}

// Runtime::startHats() can synchronously execute another thread while a
// primitive is running (e.g. switch backdrop and wait). The nested execute()
// must not leave g_util bound to the new thread when the caller resumes.
struct ScopedBlockUtility {
    BlockUtility saved;
    ScopedBlockUtility(Sequencer& seq, Thread& thread) : saved(g_util) {
        g_util.sequencer = &seq;
        g_util.thread = &thread;
        g_util.jitCompatEc = nullptr;
        g_util.op = nullptr;
        g_util.primitiveContext = nullptr;
    }
    ~ScopedBlockUtility() { g_util = saved; }
};

namespace {

enum class FastNumericOp : uint8_t {
    Constant, Variable, Days,
    Add, Sub, Mul, Div, Mod, Round,
    Less, Greater, Equal,
    And, Or, Not
};

struct FastNumericInstruction {
    FastNumericOp op;
    uint16_t aux = 0;
};

struct FastNumericVariable {
    std::string id;
    std::u16string name;
};

struct FastNumericProgram {
    std::vector<FastNumericInstruction> instructions;
    std::vector<Value> constants;
    std::vector<FastNumericVariable> variables;
};

struct FastNumericLoopStatement {
    bool change = false;
    FastNumericVariable target;
    FastNumericProgram value;
};

struct FastNumericLoopProgram {
    FastNumericProgram condition;
    std::vector<FastNumericLoopStatement> statements;
    std::shared_ptr<wasm::NumericLoopBatch> batch;
    bool batchCompileAttempted = false;
    uint32_t batchWarmups = 0;
    uint32_t batchFailures = 0;
};

const Block* fastInputBlock(const Blocks& blocks, const BlockInput& input) {
    // Blocks::getCachedExecute also uses only the active input block. In an
    // INPUT_BLOCK_NO_SHADOW/INPUT_SAME_BLOCK_SHADOW import this is the exact
    // flattened reporter; do not invent fallback semantics the interpreter
    // does not have.
    return input.block.empty() ? nullptr : blocks.getBlock(input.block);
}

bool unaryInputShape(const Block* block, const char* name) {
    return block && block->inputs.items.size() == 1 &&
           block->inputs.items[0].first == name;
}

bool binaryInputShape(const Block* block, const char* first,
                      const char* second) {
    return block && block->inputs.items.size() == 2 &&
           block->inputs.items[0].first == first &&
           block->inputs.items[1].first == second;
}

bool compileFastNumericNode(const Blocks& blocks, const Block* block,
                            FastNumericProgram& program,
                            unsigned depth = 0) {
    if (!block || depth >= 32 || program.instructions.size() >= 64)
        return false;
    const std::string& op = block->opcode;
    auto emit = [&](FastNumericOp code, uint16_t aux = 0) {
        program.instructions.push_back({code, aux});
    };
    if (op == "math_number" || op == "math_integer" ||
        op == "math_whole_number" || op == "math_positive_number" ||
        op == "math_angle") {
        const auto field = block->fields.find("NUM");
        if (field == block->fields.end() || program.constants.size() >= 64)
            return false;
        emit(FastNumericOp::Constant,
             static_cast<uint16_t>(program.constants.size()));
        program.constants.push_back(field->second.value);
        return true;
    }
    if (op == "data_variable") {
        const auto field = block->fields.find("VARIABLE");
        if (field == block->fields.end() || program.variables.size() >= 32)
            return false;
        SStr* name = cast::toString(field->second.value);
        emit(FastNumericOp::Variable,
             static_cast<uint16_t>(program.variables.size()));
        program.variables.push_back({
            field->second.id, std::u16string(name->view())});
        return true;
    }
    if (op == "sensing_dayssince2000") {
        emit(FastNumericOp::Days);
        return true;
    }

    const bool unaryNot = op == "operator_not";
    const bool unaryRound = op == "operator_round";
    if (unaryNot || unaryRound) {
        const char* inputName = unaryNot ? "OPERAND" : "NUM";
        if (!unaryInputShape(block, inputName)) return false;
        const Block* child = fastInputBlock(blocks, block->inputs.items[0].second);
        if (!compileFastNumericNode(blocks, child, program, depth + 1))
            return false;
        emit(unaryNot ? FastNumericOp::Not : FastNumericOp::Round);
        return true;
    }

    FastNumericOp binary = FastNumericOp::Constant;
    const char* first = nullptr;
    const char* second = nullptr;
    if (op == "operator_add") {
        binary = FastNumericOp::Add; first = "NUM1"; second = "NUM2";
    } else if (op == "operator_subtract") {
        binary = FastNumericOp::Sub; first = "NUM1"; second = "NUM2";
    } else if (op == "operator_multiply") {
        binary = FastNumericOp::Mul; first = "NUM1"; second = "NUM2";
    } else if (op == "operator_divide") {
        binary = FastNumericOp::Div; first = "NUM1"; second = "NUM2";
    } else if (op == "operator_mod") {
        binary = FastNumericOp::Mod; first = "NUM1"; second = "NUM2";
    } else if (op == "operator_lt") {
        binary = FastNumericOp::Less; first = "OPERAND1"; second = "OPERAND2";
    } else if (op == "operator_gt") {
        binary = FastNumericOp::Greater; first = "OPERAND1"; second = "OPERAND2";
    } else if (op == "operator_equals") {
        binary = FastNumericOp::Equal; first = "OPERAND1"; second = "OPERAND2";
    } else if (op == "operator_and") {
        binary = FastNumericOp::And; first = "OPERAND1"; second = "OPERAND2";
    } else if (op == "operator_or") {
        binary = FastNumericOp::Or; first = "OPERAND1"; second = "OPERAND2";
    } else {
        return false;
    }
    if (!binaryInputShape(block, first, second)) return false;
    const Block* left = fastInputBlock(blocks, block->inputs.items[0].second);
    const Block* right = fastInputBlock(blocks, block->inputs.items[1].second);
    if (!compileFastNumericNode(blocks, left, program, depth + 1) ||
        !compileFastNumericNode(blocks, right, program, depth + 1))
        return false;
    emit(binary);
    return true;
}


std::optional<Value> evalFastNumericProgram(
        const FastNumericProgram& program, Target& target,
        const std::vector<Variable*>* resolvedVariables = nullptr) {
    Value stack[64];
    size_t sp = 0;
    auto push = [&](Value value) {
        if (sp >= 64) return false;
        stack[sp++] = value;
        return true;
    };
    auto binaryValues = [&](Value& left, Value& right) {
        if (sp < 2) return false;
        right = stack[--sp];
        left = stack[--sp];
        return true;
    };
    for (const FastNumericInstruction& instruction : program.instructions) {
        switch (instruction.op) {
        case FastNumericOp::Constant:
            if (instruction.aux >= program.constants.size() ||
                !push(program.constants[instruction.aux]))
                return std::nullopt;
            break;
        case FastNumericOp::Variable: {
            if (instruction.aux >= program.variables.size()) return std::nullopt;
            const FastNumericVariable& binding =
                program.variables[instruction.aux];
            Variable* variable = nullptr;
            if (resolvedVariables) {
                if (instruction.aux >= resolvedVariables->size())
                    return std::nullopt;
                variable = (*resolvedVariables)[instruction.aux];
            } else {
                variable = target.lookupOrCreateVariable(
                    binding.id, binding.name);
            }
            if (!push(variable ? variable->value : Value::emptyStr()))
                return std::nullopt;
            break;
        }
        case FastNumericOp::Days:
            if (!push(Value::num(rt::daysSince2000()))) return std::nullopt;
            break;
        case FastNumericOp::Not: {
            if (sp < 1) return std::nullopt;
            stack[sp - 1] = Value::boolean(!cast::toBoolean(stack[sp - 1]));
            break;
        }
        case FastNumericOp::Round: {
            if (sp < 1) return std::nullopt;
            stack[sp - 1] = Value::num(
                jsnum::jsRound(cast::toNumber(stack[sp - 1])));
            break;
        }
        default: {
            Value left, right;
            if (!binaryValues(left, right)) return std::nullopt;
            Value result;
            switch (instruction.op) {
            case FastNumericOp::Add:
                result = Value::num(cast::toNumber(left) + cast::toNumber(right));
                break;
            case FastNumericOp::Sub:
                result = Value::num(cast::toNumber(left) - cast::toNumber(right));
                break;
            case FastNumericOp::Mul:
                result = Value::num(cast::toNumber(left) * cast::toNumber(right));
                break;
            case FastNumericOp::Div:
                result = Value::num(cast::toNumber(left) / cast::toNumber(right));
                break;
            case FastNumericOp::Mod:
                result = Value::num(rt::mod(
                    cast::toNumber(left), cast::toNumber(right)));
                break;
            case FastNumericOp::Less:
                result = Value::boolean(cast::compare(left, right) < 0);
                break;
            case FastNumericOp::Greater:
                result = Value::boolean(cast::compare(left, right) > 0);
                break;
            case FastNumericOp::Equal:
                result = Value::boolean(cast::compare(left, right) == 0);
                break;
            case FastNumericOp::And:
                result = Value::boolean(
                    cast::toBoolean(left) && cast::toBoolean(right));
                break;
            case FastNumericOp::Or:
                result = Value::boolean(
                    cast::toBoolean(left) || cast::toBoolean(right));
                break;
            default:
                return std::nullopt;
            }
            if (!push(result)) return std::nullopt;
            break;
        }
        }
    }
    if (sp != 1) return std::nullopt;
    return stack[0];
}

FastNumericProgram* fastNumericConditionProgram(
        BlockCached& cached, const Blocks& blocks, const Block* root) {
    uint8_t state = cached.fastNumericConditionState.load(std::memory_order_acquire);
    if (state == 1) return nullptr;
    if (state == 2)
        return static_cast<FastNumericProgram*>(
            cached.fastNumericConditionProgram.get());

    static std::mutex compileMutex;
    std::lock_guard<std::mutex> lock(compileMutex);
    state = cached.fastNumericConditionState.load(std::memory_order_relaxed);
    if (state == 1) return nullptr;
    if (state == 2)
        return static_cast<FastNumericProgram*>(
            cached.fastNumericConditionProgram.get());

    auto program = std::make_shared<FastNumericProgram>();
    const bool valid = compileFastNumericNode(blocks, root, *program);
    if (valid) cached.fastNumericConditionProgram = std::move(program);
    cached.fastNumericConditionState.store(valid ? 2 : 1,
                                           std::memory_order_release);
    return valid
        ? static_cast<FastNumericProgram*>(
              cached.fastNumericConditionProgram.get())
        : nullptr;
}

bool compileFastNumericLoopStatement(
        const Blocks& blocks, const Block* block,
        FastNumericLoopStatement& statement) {
    if (!block) return false;
    if (block->opcode == "data_setvariableto") statement.change = false;
    else if (block->opcode == "data_changevariableby") statement.change = true;
    else return false;
    if (!unaryInputShape(block, "VALUE")) return false;
    const auto field = block->fields.find("VARIABLE");
    if (field == block->fields.end()) return false;
    SStr* name = cast::toString(field->second.value);
    if (!name) return false;
    statement.target = {field->second.id, std::u16string(name->view())};
    const Block* valueRoot = fastInputBlock(blocks, block->inputs.items[0].second);
    return compileFastNumericNode(blocks, valueRoot, statement.value);
}

FastNumericLoopProgram* fastNumericLoopProgram(
        BlockCached& cached, const Blocks& blocks,
        const Block* conditionRoot, const Block* bodyRoot) {
    uint8_t state = cached.fastNumericLoopState.load(std::memory_order_acquire);
    if (state == 1) return nullptr;
    if (state == 2)
        return static_cast<FastNumericLoopProgram*>(
            cached.fastNumericLoopProgram.get());

    static std::mutex compileMutex;
    std::lock_guard<std::mutex> lock(compileMutex);
    state = cached.fastNumericLoopState.load(std::memory_order_relaxed);
    if (state == 1) return nullptr;
    if (state == 2)
        return static_cast<FastNumericLoopProgram*>(
            cached.fastNumericLoopProgram.get());

    auto program = std::make_shared<FastNumericLoopProgram>();
    bool valid = compileFastNumericNode(blocks, conditionRoot, program->condition);
    const Block* statement = bodyRoot;
    for (; valid && statement && program->statements.size() < 8;) {
        FastNumericLoopStatement compiled;
        if (!compileFastNumericLoopStatement(blocks, statement, compiled)) {
            valid = false;
            break;
        }
        program->statements.push_back(std::move(compiled));
        statement = statement->next.empty()
            ? nullptr : blocks.getBlock(statement->next);
    }
    valid = valid && !statement && !program->statements.empty();
    if (valid) cached.fastNumericLoopProgram = std::move(program);
    cached.fastNumericLoopState.store(valid ? 2 : 1,
                                      std::memory_order_release);
    return valid
        ? static_cast<FastNumericLoopProgram*>(
              cached.fastNumericLoopProgram.get())
        : nullptr;
}

Variable* lookupExistingFastNumericVariable(
        Target& target, const FastNumericVariable& binding) {
    if (Variable* variable = target.lookupVariableById(binding.id))
        return variable;
    return target.lookupVariableByNameAndType(
        binding.name, Variable::kScalarType);
}

bool resolveFastNumericVariables(
        const FastNumericProgram& program, Target& target,
        std::vector<Variable*>& resolved) {
    resolved.clear();
    resolved.reserve(program.variables.size());
    for (const FastNumericVariable& binding : program.variables) {
        Variable* variable = lookupExistingFastNumericVariable(target, binding);
        if (!variable) return false;
        resolved.push_back(variable);
    }
    return true;
}

struct ResolvedFastNumericLoop {
    std::vector<Variable*> condition;
    std::vector<std::vector<Variable*>> values;
    std::vector<Variable*> targets;
};

bool resolveFastNumericLoopBody(
        const FastNumericLoopProgram& program, Target& target,
        ResolvedFastNumericLoop& resolved) {
    resolved.values.clear();
    resolved.targets.clear();
    resolved.values.reserve(program.statements.size());
    resolved.targets.reserve(program.statements.size());
    for (const FastNumericLoopStatement& statement : program.statements) {
        std::vector<Variable*> valueVariables;
        if (!resolveFastNumericVariables(
                statement.value, target, valueVariables))
            return false;
        Variable* variable = lookupExistingFastNumericVariable(
            target, statement.target);
        if (!variable) return false;
        resolved.values.push_back(std::move(valueVariables));
        resolved.targets.push_back(variable);
    }
    return true;
}

bool fastNumericProgramUsesDays(const FastNumericProgram& program) {
    for (const FastNumericInstruction& instruction : program.instructions)
        if (instruction.op == FastNumericOp::Days) return true;
    return false;
}

bool independentFastNumericWaiter(
        Thread& waiter, const std::vector<Variable*>& writtenVariables) {
    if (!waiter.target || !waiter.blockContainer)
        return false;
    const BlockCached* waitCached = nullptr;
    if (waiter.numericSession &&
        waiter.numericSession->continuation.hasCommittedSlice() &&
        !waiter.numericSession->continuation.completed() &&
        waiter.numericSession->sourceUnchanged(waiter)) {
        const uint64_t pc = waiter.numericSession->continuation.currentPc();
        for (const auto& boundary :
             waiter.numericSession->kernel->executable.yieldBoundaries) {
            if (boundary.header != pc) continue;
            waitCached = waiter.blockContainer->getCachedExecute(
                boundary.scratchBlockId);
            break;
        }
    }
    if (!waitCached) {
        if (waiter.stackFrames.empty()) return false;
        waitCached = waiter.stackFrames.back()->currentBlock;
    }
    if (!waitCached || waitCached->opcode != "control_wait_until")
        return false;
    const BlockInput* conditionInput = waitCached->inputs.find("CONDITION");
    const Block* conditionRoot = conditionInput
        ? fastInputBlock(*waiter.blockContainer, *conditionInput) : nullptr;
    FastNumericProgram* condition = fastNumericConditionProgram(
        *const_cast<BlockCached*>(waitCached), *waiter.blockContainer,
        conditionRoot);
    if (!condition || fastNumericProgramUsesDays(*condition))
        return false;
    std::vector<Variable*> conditionVariables;
    if (!resolveFastNumericVariables(
            *condition, *waiter.target, conditionVariables))
        return false;
    // The waiter may have become ready after its last scheduler turn even
    // when the upcoming loop writes disjoint variables. Prove that it is
    // still false now; disjointness then keeps it false for the whole burst.
    const auto currentValue = evalFastNumericProgram(
        *condition, *waiter.target, &conditionVariables);
    if (!currentValue || cast::toBoolean(*currentValue))
        return false;
    for (Variable* written : writtenVariables)
        for (Variable* watched : conditionVariables)
            if (written == watched) return false;
    return true;
}

bool numericBurstThreadsIsolated(
        const Runtime& runtime, const Thread& active,
        const std::vector<Variable*>& writtenVariables) {
    for (Thread* thread : runtime.threads) {
        if (!thread || thread == &active) continue;
        if (thread->isKilled || thread->status == STATUS_DONE) continue;
        // A pure wait-until cannot observe this burst when its condition
        // reads disjoint variables and has no clock input. Since the body
        // cannot spawn threads or mutate block structure, that proof remains
        // valid for the whole bounded group.
        if (!independentFastNumericWaiter(*thread, writtenVariables))
            return false;
    }
    return true;
}

bool executeFastNumericLoopBody(
        const FastNumericLoopProgram& program,
        const ResolvedFastNumericLoop& resolved,
        Target& target, Runtime& runtime) {
    for (size_t i = 0; i < program.statements.size(); ++i) {
        const FastNumericLoopStatement& statement = program.statements[i];
        const auto value = evalFastNumericProgram(
            statement.value, target, &resolved.values[i]);
        Variable* variable = resolved.targets[i];
        if (!value || !variable) return false;
        if (statement.change) {
            variable->value = Value::num(
                cast::toNumber(variable->value) + cast::toNumber(*value));
        } else {
            variable->value = *value;
        }
        runtime.notifyWaitVariableWrite(*variable);
        if (jitMode() == JitMode::HotSpot)
            variable->observeValueType(variable->value);
    }
    return true;
}

bool fastSchedulerLoopDebugEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("XYO_FAST_SCHED_LOOP_DEBUG");
        return env && env[0] == '1';
    }();
    return enabled;
}

enum class FastLoopStatementKind : uint8_t {
    Numeric, Broadcast, BroadcastWait
};

struct FastLoopStatement {
    FastLoopStatementKind kind = FastLoopStatementKind::Numeric;
    size_t numericIndex = 0;
    std::string blockId;
    const BlockCached* cached = nullptr;
    std::string broadcastId;
    std::u16string broadcastName;
};

struct FastSchedulerLoopProgram {
    FastNumericProgram condition;
    FastNumericLoopProgram numeric;
    std::vector<FastLoopStatement> statements;
    int waitIndex = -1;
    bool whileLoop = false;
    bool hasBroadcast = false;
};

bool staticBroadcastInput(Blocks& blocks, const Block* block,
                          std::string& id, std::u16string& name) {
    // Only a still-shadowed BROADCAST_INPUT is static. ArgValues cannot prove
    // that: dynamic reporter evaluation rewrites the same slot at runtime.
    const BlockInput* input = block->inputs.find("BROADCAST_INPUT");
    if (!input || input->block.empty() || input->shadow.empty() ||
        input->block != input->shadow)
        return false;
    const Block* shadow = blocks.getBlock(input->shadow);
    if (!shadow) return false;
    const auto field = shadow->fields.find("BROADCAST_OPTION");
    if (field == shadow->fields.end()) return false;
    id = field->second.id;
    SStr* value = cast::toString(field->second.value);
    name = value->view();
    return !id.empty() || !name.empty();
}

FastSchedulerLoopProgram* fastSchedulerLoopProgram(
        const BlockCached& cached, Blocks& blocks, const Block* loopBlock) {
    uint8_t state = cached.fastSchedulerLoopState.load(std::memory_order_acquire);
    if (state == 1) return nullptr;
    if (state == 2)
        return static_cast<FastSchedulerLoopProgram*>(
            cached.fastSchedulerLoopProgram.get());

    static std::mutex compileMutex;
    std::lock_guard<std::mutex> lock(compileMutex);
    state = cached.fastSchedulerLoopState.load(std::memory_order_relaxed);
    if (state == 1) return nullptr;
    if (state == 2)
        return static_cast<FastSchedulerLoopProgram*>(
            cached.fastSchedulerLoopProgram.get());

    auto program = std::make_shared<FastSchedulerLoopProgram>();
    bool valid = loopBlock &&
        (loopBlock->opcode == "control_repeat_until" ||
         loopBlock->opcode == "control_while");
    if (valid) {
        program->whileLoop = loopBlock->opcode == "control_while";
        const BlockInput* conditionInput = loopBlock->inputs.find("CONDITION");
        const Block* conditionRoot = conditionInput
            ? fastInputBlock(blocks, *conditionInput) : nullptr;
        valid = compileFastNumericNode(
            blocks, conditionRoot, program->condition);
    }
    if (valid) {
        const BlockInput* bodyInput = loopBlock->inputs.find("SUBSTACK");
        const Block* body = bodyInput
            ? fastInputBlock(blocks, *bodyInput) : nullptr;
        for (; valid && body && program->statements.size() < 16;) {
            FastLoopStatement statement;
            statement.blockId = body->id;
            if (body->opcode == "event_broadcast" ||
                body->opcode == "event_broadcastandwait") {
                statement.kind = body->opcode == "event_broadcast"
                    ? FastLoopStatementKind::Broadcast
                    : FastLoopStatementKind::BroadcastWait;
                if (statement.kind == FastLoopStatementKind::BroadcastWait) {
                    if (program->waitIndex >= 0) {
                        valid = false;
                        break;
                    }
                    program->waitIndex =
                        static_cast<int>(program->statements.size());
                }
                valid = staticBroadcastInput(
                    blocks, body, statement.broadcastId,
                    statement.broadcastName);
                if (valid &&
                    statement.kind == FastLoopStatementKind::BroadcastWait) {
                    statement.cached = blocks.getCachedExecute(body->id);
                    valid = statement.cached != nullptr;
                }
            } else {
                FastNumericLoopStatement numeric;
                if (!compileFastNumericLoopStatement(blocks, body, numeric)) {
                    valid = false;
                    break;
                }
                statement.kind = FastLoopStatementKind::Numeric;
                statement.numericIndex = program->numeric.statements.size();
                program->numeric.statements.push_back(std::move(numeric));
            }
            if (!valid) break;
            program->statements.push_back(std::move(statement));
            body = body->next.empty()
                ? nullptr : blocks.getBlock(body->next);
        }
        valid = valid && !body && !program->statements.empty();
        program->hasBroadcast = std::any_of(
            program->statements.begin(), program->statements.end(),
            [](const FastLoopStatement& statement) {
                return statement.kind != FastLoopStatementKind::Numeric;
            });
    }
    if (valid) cached.fastSchedulerLoopProgram = std::move(program);
    cached.fastSchedulerLoopState.store(valid ? 2 : 1,
                                        std::memory_order_release);
    if (fastSchedulerLoopDebugEnabled())
        std::fprintf(stderr, "[fast-sched-loop] compile id=%s valid=%d\n",
            cached.id.c_str(), int(valid));
    return valid
        ? static_cast<FastSchedulerLoopProgram*>(
              cached.fastSchedulerLoopProgram.get())
        : nullptr;
}

uint32_t fastNumericLoopBurstValue() {
    static const uint32_t burst = [] {
        const char* env = std::getenv("XYO_FAST_NUMERIC_LOOP_BURST");
        if (env && *env) {
            const unsigned long value = std::strtoul(env, nullptr, 10);
            return value > 256 ? 256u : static_cast<uint32_t>(value);
        }
#if defined(__EMSCRIPTEN__)
        // Browser WASM has no compiled non-warp continuation tier that can
        // keep a scalar loop near native speed. The burst proof still falls
        // back whenever a renderer, wait registry, observer thread, journal,
        // or non-isolated waiter could observe the coalesced turns.
        return 256u;
#else
        // Coalescing scheduler turns is a Mega-profile optimization on native
        // targets, just like the LLVM repeat burst. Interactive/play semantics
        // keep one Scratch loop turn per scheduler yield unless explicitly
        // enabled.
        const char* mega = std::getenv("XYO_JIT_MEGA_REPEAT_BURST");
        return mega && mega[0] == '1' ? 64u : 0u;
#endif
    }();
    return burst;
}

bool waitWakeRegistryEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("XYO_WAIT_WAKE_REGISTRY");
        return env && env[0] == '1';
    }();
    return enabled;
}

bool fastSchedulerLoopEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("XYO_FAST_SCHED_LOOP");
        if (env && env[0]) return env[0] != '0';
#if defined(__EMSCRIPTEN__)
        // Browser WASM has no LLVM tier that can adopt the loop later. The
        // frame-less interpreter slice is the fastest exact execution there.
        return true;
#else
        // On native targets the same source loop can still be JIT-compiled and
        // OSR-adopted. Bypassing execute() here would prevent that tier-up and
        // can replace generated machine code with a slower interpreter slice.
        return false;
#endif
    }();
    return enabled;
}

struct FastBroadcastTarget {
    Variable* variable = nullptr;
    bool selfReceiver = false;
};

FastBroadcastTarget resolveFastBroadcastTarget(
    Runtime& runtime, Thread& thread,
    const std::string& id, const std::u16string& name) {
    FastBroadcastTarget result;
    Target* stage = runtime.getTargetForStage();
    if (!stage) return result;
    result.variable = stage->lookupBroadcastMsg(id, name);
    if (!result.variable) return result;
    const auto receivers = runtime.broadcastReceivers(result.variable->name);
    if (!receivers) return result;
    for (const Runtime::BroadcastReceiver& receiver : *receivers)
        if (receiver.target == thread.target &&
            receiver.blockId == thread.topBlock) {
            result.selfReceiver = true;
            break;
        }
    return result;
}

struct BroadcastWaitScan {
    bool waiting = false;
    bool allWaiting = true;
};

BroadcastWaitScan scanBroadcastWait(Runtime& runtime, ExecContext& context) {
    BroadcastWaitScan scan;
    // O(1) completion via the shared JoinCounter (all receivers left the
    // join exactly once). The list scan below still computes allWaiting
    // while receivers are pending.
    if (context.joinCounter && context.joinCounter->done()) return scan;
    for (Thread* receiver : context.startedThreads) {
        if (!runtime.containsThread(receiver)) continue;
        scan.waiting = true;
        if (receiver->status != STATUS_PROMISE_WAIT &&
            receiver->status != STATUS_YIELD_TICK &&
            !receiver->stack.empty() && receiver->status != STATUS_DONE)
            scan.allWaiting = false;
    }
    return scan;
}

struct PreparedFastLoop {
    ResolvedFastNumericLoop numeric;
    std::vector<Variable*> broadcasts;
    uint64_t broadcastGeneration = 0;
    bool broadcastsResolved = false;
    const void* program = nullptr;
    const void* blocks = nullptr;
    uint64_t sourceRevision = 0;
    const Target* target = nullptr;
    const Target* stage = nullptr;
    uint64_t localGeneration = 0;
    uint64_t stageGeneration = 0;
    bool resolved = false;
};

PreparedFastLoop& preparedFastLoop(StackFrame& frame) {
    if (!frame.executionContext)
        frame.executionContext = std::make_unique<ExecContext>();
    if (!frame.executionContext->fastLoopState)
        frame.executionContext->fastLoopState =
            std::make_shared<PreparedFastLoop>();
    return *static_cast<PreparedFastLoop*>(
        frame.executionContext->fastLoopState.get());
}

bool prepareFastLoopResolution(
    Thread& thread, const FastSchedulerLoopProgram& program,
    PreparedFastLoop& prepared, bool* resolutionCurrentOut = nullptr) {
    const auto stamp = thread.target->variableBindingStamp();
    const bool resolutionCurrent = prepared.resolved &&
        prepared.program == &program &&
        prepared.blocks == thread.blockContainer &&
        prepared.sourceRevision == thread.blockContainer->revision() &&
        prepared.target == thread.target &&
        prepared.stage == stamp.stage &&
        prepared.localGeneration == stamp.localGeneration &&
        prepared.stageGeneration == stamp.stageGeneration;
    if (resolutionCurrentOut) *resolutionCurrentOut = resolutionCurrent;
    if (!resolutionCurrent) {
        prepared.numeric.values.resize(program.numeric.statements.size());
        prepared.numeric.targets.resize(program.numeric.statements.size());
        if (!resolveFastNumericVariables(
                program.condition, *thread.target,
                prepared.numeric.condition))
            return false;
        for (size_t i = 0; i < program.numeric.statements.size(); ++i) {
            const FastNumericLoopStatement& statement =
                program.numeric.statements[i];
            if (!resolveFastNumericVariables(
                    statement.value, *thread.target,
                    prepared.numeric.values[i]))
                return false;
            Variable* variable = lookupExistingFastNumericVariable(
                *thread.target, statement.target);
            if (!variable) return false;
            prepared.numeric.targets[i] = variable;
        }
        prepared.program = &program;
        prepared.blocks = thread.blockContainer;
        prepared.sourceRevision = thread.blockContainer->revision();
        prepared.target = thread.target;
        prepared.stage = stamp.stage;
        prepared.localGeneration = stamp.localGeneration;
        prepared.stageGeneration = stamp.stageGeneration;
        prepared.resolved = true;
    }
    return true;
}

bool prepareFastLoopExecution(
    Runtime& runtime, Thread& thread,
    const FastSchedulerLoopProgram& program,
    PreparedFastLoop& prepared) {
    bool resolutionCurrent = false;
    if (!prepareFastLoopResolution(
            thread, program, prepared, &resolutionCurrent))
        return false;
    // Broadcast receiver topology changes independently of variable map
    // generations. Reuse the stage variable and self-receiver proof only
    // when the immutable source proof above is current and Runtime's
    // broadcast-index generation has not advanced.
    static const bool broadcastCacheEnabled = [] {
        const char* env = std::getenv("XYO_FAST_LOOP_BROADCAST_CACHE");
        return !env || env[0] != '0';
    }();
    if (broadcastCacheEnabled && resolutionCurrent &&
        prepared.broadcastsResolved &&
        prepared.broadcastGeneration == runtime.broadcastIndexGeneration)
        return true;
    // A failed re-resolution must not leave an older successful broadcast
    // proof behind: numeric generations can become current again while the
    // Stage broadcast variable is absent or points at a replacement.
    prepared.broadcastsResolved = false;
    prepared.broadcastGeneration = 0;
    prepared.broadcasts.assign(program.statements.size(), nullptr);
    for (size_t i = 0; i < program.statements.size(); ++i) {
        const FastLoopStatement& statement = program.statements[i];
        if (statement.kind == FastLoopStatementKind::Numeric) continue;
        const FastBroadcastTarget target = resolveFastBroadcastTarget(
            runtime, thread, statement.broadcastId, statement.broadcastName);
        if (target.selfReceiver) return false;
        prepared.broadcasts[i] = target.variable;
    }
    prepared.broadcastGeneration = runtime.broadcastIndexGeneration;
    prepared.broadcastsResolved = true;
    return true;
}

bool executeFastLoopNumericStatement(
    const FastNumericLoopStatement& statement,
    Variable* variable, const std::vector<Variable*>& valueVariables,
    Target& target, Runtime& runtime) {
    if (!variable) return false;
    const auto value = evalFastNumericProgram(
        statement.value, target, &valueVariables);
    if (!value) return false;
    if (statement.change) {
        variable->value = Value::num(
            cast::toNumber(variable->value) + cast::toNumber(*value));
    } else {
        variable->value = *value;
    }
    runtime.notifyWaitVariableWrite(*variable);
    if (jitMode() == JitMode::HotSpot)
        variable->observeValueType(variable->value);
    return true;
}

bool executeFastLoopStatements(
    Runtime& runtime, Thread& thread, Blocks& blocks,
    const FastSchedulerLoopProgram& program,
    const PreparedFastLoop& prepared, size_t first) {
    for (size_t i = first; i < program.statements.size(); ++i) {
        const FastLoopStatement& statement = program.statements[i];
        if (statement.kind == FastLoopStatementKind::Numeric) {
            const size_t n = statement.numericIndex;
            if (n >= program.numeric.statements.size() ||
                n >= prepared.numeric.targets.size() ||
                n >= prepared.numeric.values.size() ||
                !executeFastLoopNumericStatement(
                    program.numeric.statements[n],
                    prepared.numeric.targets[n], prepared.numeric.values[n],
                    *thread.target, runtime))
                return false;
            continue;
        }
        Variable* broadcast = prepared.broadcasts[i];
        if (!broadcast) continue;
        if (statement.kind == FastLoopStatementKind::Broadcast) {
            runtime.startBroadcast(broadcast->name);
            continue;
        }

        thread.pushStack(statement.blockId);
        StackFrame* broadcastFrame = thread.peekStackFrame();
        if (!broadcastFrame) return false;
        if (!statement.cached) return false;
        broadcastFrame->currentBlock = statement.cached;
        broadcastFrame->op = broadcastFrame->currentBlock;
        if (!broadcastFrame->executionContext)
            broadcastFrame->executionContext = std::make_unique<ExecContext>();
        ExecContext& context = *broadcastFrame->executionContext;
        context.broadcastVar = broadcast;
        context.hasStartedThreads = true;
        context.startedThreads =
            runtime.startBroadcastAndWait(broadcast->name, &context.joinCounter);
        const BroadcastWaitScan scan = scanBroadcastWait(runtime, context);
        if (scan.waiting) {
            thread.status = scan.allWaiting
                ? STATUS_YIELD_TICK : STATUS_RUNNING;
            return true;
        }
        xyo_release_joined_short_threads(runtime, context.startedThreads);
        thread.popStack();
        thread.recycleTrashFrames();
        thread.status = STATUS_RUNNING;
    }
    return true;
}

} // namespace

/// JS truthiness（`if (v)` / `!v`）。Scratch キャストではなく JS の意味。
static bool jsTruthy(Value v) {
    if (v.isUndefined() || v.isNaN()) return false;
    if (v.isBool()) return v.asBool();
    if (v.isNumber()) return v.asNumberUnchecked() != 0;
    if (v.isString()) {
        SStr* s = v.asStrPtr();
        return s && s->len > 0;
    }
    return true;   // color 等のオブジェクトは truthy
}

/// handleReport — 報告値の処理（ハット判定・分岐・モニタ・ビジュアル報告）
static void handleReport(Value resolvedValue, Sequencer& seq, Thread& thread,
                         const BlockCached* op, bool lastOperation) {
    const std::string& currentBlockId = op->id;
    Runtime& runtime = seq.runtime;

    thread.pushReportedValue(resolvedValue);
    if (op->isHat) {
        if (thread.stackClick) {
            thread.status = STATUS_RUNNING;
        } else if (runtime.getIsEdgeActivatedHat(op->opcode)) {
            const bool hasOld = thread.target->hasEdgeActivatedValue(currentBlockId);
            Value oldV = thread.target->updateEdgeActivatedValue(currentBlockId, resolvedValue);
            const bool edge = hasOld
                ? (!jsTruthy(oldV) && jsTruthy(resolvedValue))
                : jsTruthy(resolvedValue);
            if (std::getenv("XYO_HAT_TRACE")) {
                std::fprintf(stderr,
                    "[hat] id=%s op=%s num=%d hasOld=%d oldTruthy=%d "
                    "newTruthy=%d edge=%d\n",
                    currentBlockId.c_str(), op->opcode.c_str(),
                    resolvedValue.isNumber() ? 1 : 0, int(hasOld),
                    int(jsTruthy(oldV)), int(jsTruthy(resolvedValue)),
                    int(edge));
            }
            if (edge) thread.status = STATUS_RUNNING;
            else seq.retireThread(thread);
        } else if (jsTruthy(resolvedValue)) {
            thread.status = STATUS_RUNNING;
        } else {
            seq.retireThread(thread);
        }
    } else if ((op->isConditional || op->isLoop) && !resolvedValue.isUndefined()) {
        seq.stepToBranch(thread, int(cast::toNumber(resolvedValue)), op->isLoop);
    } else {
        if (lastOperation && !resolvedValue.isUndefined() && thread.atStackTop()) {
            if (thread.stackClick) {
                runtime.visualReport(thread.target, currentBlockId, resolvedValue);
            }
            if (thread.updateMonitor) {
                const Block* mb = runtime.monitorBlocks->getBlock(currentBlockId);
                std::u16string spriteName;
                if (mb && !mb->targetId.empty()) {
                    Target* t = runtime.getTargetById(mb->targetId);
                    if (!t) return;
                    spriteName = t->getName();
                }
                runtime.requestUpdateMonitorValue(currentBlockId, resolvedValue, spriteName);
            }
        }
        thread.status = STATUS_RUNNING;
    }
}

/// BROADCAST_INPUT 入力書き込み（JS: argValues.BROADCAST_OPTION.name = toString(v)）
static void writeInputValue(BlockCached* op, Value inputValue) {
    if (op->parentValueSlot) {
        *op->parentValueSlot = inputValue;
    } else if (op->parentKey == "BROADCAST_INPUT") {
        IdName& bo = op->parentValues->refObj("BROADCAST_OPTION");
        bo.id.clear();
        SStr* s = cast::toString(inputValue);
        bo.name = s->view();
    } else {
        op->parentValues->ref(op->parentKey) = inputValue;
    }
}

/// 中断した _ops を promise 解決相当で再開（handlePromiseResolution 移植）
static void resolveThreadOps(Value resolvedValue, Sequencer& seq, Thread& thread,
                             const BlockCached* op, bool lastOperation) {
    handleReport(resolvedValue, seq, thread, op, lastOperation);
    if (lastOperation && (!op->isHat || thread.stackClick)) {
        StackFrame* stackFrame;
        std::string nextBlockId;
        do {
            const std::string popped = thread.popStack();
            if (popped.empty()) return;
            nextBlockId = thread.target->blocks->getNextBlock(popped);
            if (!nextBlockId.empty()) break;
            stackFrame = thread.peekStackFrame();
        } while (stackFrame != nullptr && !stackFrame->isLoop);
        thread.pushStack(nextBlockId);
    }
}

FastSchedulerLoopStep stepFastSchedulerLoop(
    Sequencer& sequencer, Thread& thread) {
    if (!fastSchedulerLoopEnabled() || thread.stack.empty() ||
        !thread.target || !thread.blockContainer || thread.stackClick ||
        thread.updateMonitor || thread.numericSession || thread.jitCtx ||
        thread.fiber || thread.wasmLoopPhase != 0 ||
        thread.isKilled || thread.status == STATUS_DONE)
        return FastSchedulerLoopStep::NotApplicable;
    Runtime& runtime = sequencer.runtime;
    if (runtime.blockCountEnabled || runtime.observableJournal)
        return FastSchedulerLoopStep::NotApplicable;
    StackFrame* currentFrame = thread.peekStackFrame();
    if (!currentFrame || currentFrame->warpMode ||
        currentFrame->hasReported || currentFrame->waitingReporter)
        return FastSchedulerLoopStep::NotApplicable;

    Blocks* blocks = thread.blockContainer;
    const std::string currentId = thread.peekStack();
    const BlockCached* currentCached = nullptr;
    if (currentFrame->currentBlock &&
        currentFrame->currentBlock->id == currentId &&
        currentFrame->currentBlock->sourceRevision == blocks->revision()) {
        currentCached = currentFrame->currentBlock;
    } else {
        currentCached = blocks->getCachedExecute(currentId);
    }
    if (!currentCached) return FastSchedulerLoopStep::NotApplicable;

    const auto programForLoop = [&](const std::string& loopId,
                                    const Block*& loopBlock,
                                    const StackFrame* frameHint = nullptr)
        -> FastSchedulerLoopProgram* {
        loopBlock = nullptr;
        const BlockCached* loopCached = nullptr;
        if (frameHint && frameHint->currentBlock &&
            frameHint->currentBlock->id == loopId &&
            frameHint->currentBlock->sourceRevision == blocks->revision()) {
            loopCached = frameHint->currentBlock;
        } else {
            loopCached = loopId == currentId
                ? currentCached : blocks->getCachedExecute(loopId);
        }
        if (!loopCached) return nullptr;
        const uint8_t state = loopCached->fastSchedulerLoopState.load(
            std::memory_order_acquire);
        if (state == 1) return nullptr;
        if (state == 2)
            return static_cast<FastSchedulerLoopProgram*>(
                loopCached->fastSchedulerLoopProgram.get());
        loopBlock = blocks->getBlock(loopId);
        return loopBlock
            ? fastSchedulerLoopProgram(*loopCached, *blocks, loopBlock)
            : nullptr;
    };

    // Completion poll for a broadcast-and-wait frame. The frame layout is
    // deliberately the same one the ordinary interpreter would have while
    // the receiver join is pending.
    if (currentCached->opcode == "event_broadcastandwait" &&
        thread.stack.size() >= 2) {
        const Block* loopBlock = nullptr;
        const StackFrame* loopFrameHint =
            thread.stackFrames.size() >= 2
                ? thread.stackFrames[thread.stackFrames.size() - 2].get()
                : nullptr;
        FastSchedulerLoopProgram* program = programForLoop(
            thread.stack[thread.stack.size() - 2], loopBlock, loopFrameHint);
        if (program && program->waitIndex >= 0 &&
            program->statements[program->waitIndex].blockId == currentId) {
            ExecContext* context = currentFrame->executionContext.get();
            if (!context || !context->hasStartedThreads)
                return FastSchedulerLoopStep::NotApplicable;
            const BroadcastWaitScan scan = scanBroadcastWait(runtime, *context);
            if (scan.waiting) {
                // evBroadcastAndWait uses yield() normally and yieldTick()
                // only when every surviving receiver is itself parked. The
                // ordinary interpreter immediately normalizes STATUS_YIELD
                // back to RUNNING when returning to the scheduler.
                thread.status = scan.allWaiting
                    ? STATUS_YIELD_TICK : STATUS_RUNNING;
                return FastSchedulerLoopStep::Yield;
            }

            // Resolve suffix inputs before committing to the fast completion
            // path. A failure leaves the broadcast frame untouched so the
            // ordinary primitive can resume at exactly the same point.
            if (thread.stackFrames.size() < 2)
                return FastSchedulerLoopStep::NotApplicable;
            PreparedFastLoop& prepared = preparedFastLoop(
                *thread.stackFrames[thread.stackFrames.size() - 2]);
            if (!prepareFastLoopExecution(
                    runtime, thread, *program, prepared))
                return FastSchedulerLoopStep::NotApplicable;
            xyo_release_joined_short_threads(runtime, context->startedThreads);
            thread.popStack();
            thread.recycleTrashFrames();
            thread.status = STATUS_RUNNING;
            if (!executeFastLoopStatements(
                    runtime, thread, *blocks, *program, prepared,
                    size_t(program->waitIndex) + 1))
                return FastSchedulerLoopStep::NotApplicable;
            // The body is complete; a nonwarp loop always yields once at
            // its backedge before the condition is evaluated again.
            return FastSchedulerLoopStep::Yield;
        }
    }

    if (currentCached->opcode != "control_repeat_until" &&
        currentCached->opcode != "control_while")
        return FastSchedulerLoopStep::NotApplicable;
    const Block* loopBlock = nullptr;
    FastSchedulerLoopProgram* program = programForLoop(
        currentId, loopBlock);
    if (!program) return FastSchedulerLoopStep::NotApplicable;
    currentFrame->currentBlock = currentCached;
    currentFrame->op = currentFrame->currentBlock;
    const bool hasBroadcast = program->hasBroadcast;
    PreparedFastLoop& prepared = preparedFastLoop(*currentFrame);
    if (!prepareFastLoopResolution(thread, *program, prepared))
        return FastSchedulerLoopStep::NotApplicable;
    const auto condition = evalFastNumericProgram(
        program->condition, *thread.target, &prepared.numeric.condition);
    if (!condition) return FastSchedulerLoopStep::NotApplicable;
    const bool truthy = cast::toBoolean(*condition);
    const bool continues = program->whileLoop ? truthy : !truthy;
    // Mega's numeric burst already coalesces scalar-only loop turns when
    // its isolation proof applies. Leave those loops to the stronger
    // scheduler optimization; use this exact one-turn path for broadcast
    // bodies and for scalar loops where the burst proof is unavailable.
    if (continues && !hasBroadcast && fastNumericLoopBurstValue() > 1 &&
        runtime.waitQueue.empty() && !runtime.renderer &&
        !runtime.observableJournal && !waitWakeRegistryEnabled() &&
        !ir001TraceInterpreterWritesEnabled() &&
        numericBurstThreadsIsolated(
            runtime, thread, prepared.numeric.targets))
        return FastSchedulerLoopStep::NotApplicable;
    if (!continues) {
        // This is the exact control-flow result of the ordinary primitive:
        // no branch is entered and the loop header advances to its successor
        // in the same scheduler turn.
        thread.goToNextBlock();
        return FastSchedulerLoopStep::Continue;
    }

    // Resolve every variable/broadcast target before the first effect. The
    // fast path is atomic with respect to fallback: either the whole body is
    // representable and executes in source order, or the ordinary interpreter
    // starts the body without any partial fast-path writes.
    if (!prepareFastLoopExecution(
            runtime, thread, *program, prepared))
        return FastSchedulerLoopStep::NotApplicable;
    currentFrame->isLoop = true;
    if (!executeFastLoopStatements(
            runtime, thread, *blocks, *program, prepared, 0))
        return FastSchedulerLoopStep::NotApplicable;
    return FastSchedulerLoopStep::Yield;
}

bool execute(Sequencer& sequencer, Thread& thread) {
    if (wasm::fullAotActive() && !thread.updateMonitor) {
        std::fprintf(stderr, "xyo-full-aot: interpreter entry forbidden for %s\n", thread.topBlock.c_str());
        std::abort();
    }
    thread.pendingShortBroadcast = false;
    Runtime& runtime = sequencer.runtime;
    ScopedBlockUtility utilityScope(sequencer, thread);

    const std::string& currentBlockId = thread.stack.back();
    StackFrame* currentStackFrame = thread.peekStackFrame();

    Blocks* blockContainer = thread.blockContainer;
    BlockCached* blockCached = blockContainer->getCachedExecute(currentBlockId);
    if (!blockCached) {
        blockContainer = runtime.flyoutBlocks.get();
        blockCached = blockContainer->getCachedExecute(currentBlockId);
        if (!blockCached) {
            sequencer.retireThread(thread);
            thread.recycleTrashFrames();
            return true;
        }
    }

    // The scheduler can advance to the cached successor without re-hashing the ID.
    currentStackFrame->currentBlock = blockCached;

    // This is the *only* dispatch point for nested-WASM promotion. The
    // interpreter already performed the BlockCached lookup; skip the JIT
    // map entirely for opaque opcodes, reporter resumption and arbitrary
    // external calls to execute() outside stepThreadBound().
    const bool nestedEligible = thread.nestedWasmEligible;
    thread.nestedWasmEligible = false;
    if (nestedEligible &&
        !blockCached->nestedWasmRejected.load(std::memory_order_relaxed) &&
        (sequencer.nestedWarpOnly()
            ? blockCached->nestedWasmWarpCandidate
            : blockCached->nestedWasmCandidate)) {
        std::string pastEnd;
        // An optimized nested body may change VM state without any
        // interpreter opcode dispatch. It is not yet a proven complete
        // native write path; expire diagnostic evidence conservatively.
        if (ir001TraceInterpreterWritesEnabled())
            ir::NativeSourceEffectTimelineRegistry::get()
                .noteNonJournalMutation(&thread);
        if (sequencer.tryNestedWasm(thread, *blockCached, pastEnd)) {
            thread.reuseStackForNextBlock(pastEnd);
            thread.recycleTrashFrames();
            return false;
        }
    }

    auto& ops = blockCached->ops;
    const size_t length = ops.size();
    size_t i = 0;

    // Loop/if conditions are re-evaluated on every interpreter tick. Run a
    // cached bytecode form of the allocation-free numeric/boolean subset and
    // skip only the reporter prefix; the final control primitive still uses
    // the exact ordinary argValues/control-flow path. Unsupported reporters
    // keep the original flattened `_ops` sequence byte-for-byte.
    static const bool fastNumericConditions = [] {
        const char* env = std::getenv("XYO_FAST_NUMERIC_CONDITION");
        return !env || env[0] != '0';
    }();
    const uint32_t fastNumericLoopBurst = fastNumericLoopBurstValue();
    const bool waitWakeRegistry = waitWakeRegistryEnabled();
    if (fastNumericConditions && !runtime.blockCountEnabled && length > 1 &&
        ops.back() == blockCached && thread.target &&
        (blockCached->opcode == "control_repeat_until" ||
         blockCached->opcode == "control_while" ||
         blockCached->opcode == "control_if" ||
         blockCached->opcode == "control_if_else" ||
         blockCached->opcode == "control_wait_until")) {
        const BlockInput* conditionInput = blockCached->inputs.find("CONDITION");
        const Block* conditionRoot = conditionInput
            ? fastInputBlock(*blockContainer, *conditionInput) : nullptr;
        bool handledCondition = false;
        // A straight-line numeric body cannot spawn threads or perform I/O.
        // Other live threads must either be finished or be pure wait-until
        // threads whose currently false conditions cannot be affected by the
        // burst's writes. Keep the final turn on the ordinary control-flow
        // path so the loop frame/yield machinery remains authoritative.
        if (fastNumericLoopBurst > 1 &&
            (blockCached->opcode == "control_repeat_until" ||
             blockCached->opcode == "control_while") &&
            runtime.waitQueue.empty() &&
            !thread.peekStackFrame()->warpMode &&
            (runtime.turboMode || !runtime.redrawRequested) &&
            !runtime.renderer && !runtime.observableJournal &&
            !waitWakeRegistry && !ir001TraceInterpreterWritesEnabled()) {
            // BlockCached deliberately filters SUBSTACK out of executable
            // inputs; loop bodies are control-flow edges, not reporters.
            // Read that edge from the immutable source block instead.
            const Block* sourceBlock = blockContainer->getBlock(blockCached->id);
            const BlockInput* bodyInput = sourceBlock
                ? sourceBlock->inputs.find("SUBSTACK") : nullptr;
            const Block* bodyRoot = bodyInput
                ? fastInputBlock(*blockContainer, *bodyInput) : nullptr;
            if (FastNumericLoopProgram* program = fastNumericLoopProgram(
                    *blockCached, *blockContainer, conditionRoot, bodyRoot)) {
                ResolvedFastNumericLoop resolved;
                const bool resolvedAll = resolveFastNumericVariables(
                    program->condition, *thread.target, resolved.condition) &&
                    resolveFastNumericLoopBody(
                        *program, *thread.target, resolved);
                std::optional<Value> initial;
                if (resolvedAll &&
                    numericBurstThreadsIsolated(
                        runtime, thread, resolved.targets))
                    initial = evalFastNumericProgram(
                        program->condition, *thread.target, &resolved.condition);
                if (initial) {
                    const bool whileLoop = blockCached->opcode == "control_while";
                    bool continues = whileLoop
                        ? cast::toBoolean(*initial) : !cast::toBoolean(*initial);
                    Value conditionValue = *initial;
                    if (continues) {
                        bool interpretedTurns = true;
#if defined(__EMSCRIPTEN__)
                        if (jitEnabled() &&
                            !program->batch && !program->batchCompileAttempted) {
                            if (program->batchWarmups < 3) {
                                ++program->batchWarmups;
                            } else {
                                program->batchCompileAttempted = true;
                                program->batch = wasm::compileNumericLoopBatch(
                                    *blockContainer, *sourceBlock,
                                    fastNumericLoopBurst - 1);
                            }
                        }
                        if (jitEnabled() && program->batch) {
                            double batchTurns = 0.0;
                            if (wasm::executeNumericLoopBatch(
                                    *program->batch, thread, batchTurns)) {
                                program->batchFailures = 0;
                                interpretedTurns = false;
                                if (batchTurns < program->batch->maxTurns) {
                                    // The generated loop stopped before its
                                    // cap only because the original condition
                                    // became terminal after the last committed
                                    // body. Re-evaluating the clock here would
                                    // not be the same value as inside the batch.
                                    continues = false;
                                    conditionValue = Value::boolean(!whileLoop);
                                } else {
                                    const auto condition = evalFastNumericProgram(
                                        program->condition, *thread.target,
                                        &resolved.condition);
                                    if (condition) {
                                        conditionValue = *condition;
                                        continues = whileLoop
                                            ? cast::toBoolean(*condition)
                                            : !cast::toBoolean(*condition);
                                    }
                                }
                            } else {
                                // A type guard, clock-boundary validation or
                                // host-helper bailout has already rolled the
                                // whole speculative batch back. One fallback is
                                // exact, but repeated failures mean the batch is
                                // doing wasted speculative work (for example a
                                // clock loop whose conversions take >1ms).
                                ++program->batchFailures;
                                if (program->batchFailures >= 2)
                                    program->batch.reset();
                            }
                        }
#endif
                        if (interpretedTurns) {
                            for (uint32_t turn = 1; turn < fastNumericLoopBurst; ++turn) {
                                if (!executeFastNumericLoopBody(
                                        *program, resolved, *thread.target, runtime))
                                    break;
                                const auto condition = evalFastNumericProgram(
                                    program->condition, *thread.target,
                                    &resolved.condition);
                                if (!condition) break;
                                conditionValue = *condition;
                                continues = whileLoop
                                    ? cast::toBoolean(*condition)
                                    : !cast::toBoolean(*condition);
                                if (!continues) break;
                            }
                        }
                    }
                    blockCached->argValues.ref("CONDITION") = conditionValue;
                    i = length - 1;
                    handledCondition = true;
                }
            }
        }
        if (!handledCondition) {
            if (FastNumericProgram* program = fastNumericConditionProgram(
                    *blockCached, *blockContainer, conditionRoot)) {
                if (const auto value = evalFastNumericProgram(
                        *program, *thread.target)) {
                    blockCached->argValues.ref("CONDITION") = *value;
                    i = length - 1;
                }
            }
        }
    }

    if (currentStackFrame->hasReported) {
        auto& reported = currentStackFrame->reported;
        for (; i < reported.size(); ++i) {
            const ReportedEntry& rep = reported[i];
            BlockCached* found = nullptr;
            for (BlockCached* o : ops) {
                if (o->id == rep.opCachedId) { found = o; break; }
            }
            if (found && found->parentValues) {
                writeInputValue(found, rep.inputValue);
            }
        }
        if (!reported.empty()) {
            // 最後に報告した op の次から再開
            size_t resume = 0;
            for (int r = int(reported.size()) - 1; r >= 0; --r) {
                for (size_t oi = 0; oi < ops.size(); ++oi) {
                    if (ops[oi]->id == reported[r].opCachedId) { resume = oi + 1; goto found; }
                }
            }
            i = 0;
            goto after_resume;
        found:;
            i = resume;
        after_resume:;
        } else {
            i = 0;
        }

        // 中断中リポータの報告値を注入
        if (!thread.justReported.isUndefined() && i < ops.size() &&
            ops[i]->id == currentStackFrame->reporting) {
            BlockCached* opCached = ops[i];
            Value inputValue = thread.justReported;
            thread.justReported = Value::undefined();
            if (opCached->parentValues) {
                writeInputValue(opCached, inputValue);
            }
            i += 1;
        }

        currentStackFrame->reporting.clear();
        currentStackFrame->hasReported = false;
        currentStackFrame->reported.clear();
        currentStackFrame->waitingReporter = false;
    }

    for (; i < length; ++i) {
        const bool lastOperation = (i == length - 1);
        BlockCached* opCached = ops[i];
        currentStackFrame->op = opCached;

        if (!blockContainer->forceNoGlow) {
            thread.requestScriptGlowInFrame = true;
        }

        if (runtime.blockCountEnabled && opCached->blockFunction)
            runtime.executedBlocks.fetch_add(1, std::memory_order_relaxed);

        // Central interpreter dispatch covers standalone blocks AND
        // flattened reporter/statement operation sequences. Record before
        // the primitive: even a no-op may deny source diagnostics without
        // changing Scratch semantics. Data, motion, looks, pen, sound and
        // known scheduler/sensing mutations are included.
        if (opCached->blockFunction &&
            ir001TraceInterpreterWritesEnabled() &&
            ir::isInterpreterStateMutation(opCached->opcode)) {
            ir::noteSourceEffectUnjournaledMutation();
            ir::NativeSourceEffectTimelineRegistry::get()
                .noteInterpreterMutation(&thread);
            if (ir001TraceInterpreterWriteLogEnabled())
                std::fprintf(stderr, "[ir001-interp-vm-write] opcode=%s\n",
                             opCached->opcode.c_str());
        }

        g_util.op = opCached;
        g_util.primitiveContext = opCached->primitiveContext;
        const Value rv = opCached->blockFunction
            ? opCached->blockFunction(opCached->argValues, g_util)
            : Value::undefined();

        if (thread.status == STATUS_PROMISE_WAIT ||
            currentStackFrame->waitingReporter) {
            // 非同期中断 — 既報告値を凍結して次回再開に備える
            thread.justReported = Value::undefined();
            currentStackFrame->reporting = opCached->id;
            currentStackFrame->suspendLast = lastOperation;
            currentStackFrame->reported.clear();
            for (size_t r = 0; r < i; ++r) {
                BlockCached* rc = ops[r];
                if (!rc->parentValues) continue;
                ReportedEntry e;
                e.opCachedId = rc->id;
                if (rc->parentKey == "BROADCAST_INPUT") {
                    IdName& bo = rc->parentValues->refObj("BROADCAST_OPTION");
                    e.inputValue = Value::string(SStr::create(bo.name));
                } else {
                    e.inputValue = rc->parentValues->get(rc->parentKey);
                }
                currentStackFrame->reported.push_back(e);
            }
            currentStackFrame->hasReported = true;
            break;
        } else if (thread.status == STATUS_RUNNING) {
            if (lastOperation) {
                handleReport(rv, sequencer, thread, opCached, lastOperation);
            } else if (opCached->parentValues) {
                writeInputValue(opCached, rv);
            }
        } else if (thread.status == STATUS_DONE) {
            break;
        }
    }

    // ポップ済みフレームは execute 内のポインタ生存期間を守るためだけに
    // 保持していた — ここで解放（JS の _StackFrame.release 相当）
    thread.recycleTrashFrames();
    return true;
}

namespace { double sndTraceMs() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
} }
/// 非同期プリミティブ完了時の再開（JS promise .then 相当）。
/// handlePromiseResolution: 中断した op に報告値を渡し、最終 op なら
/// スタックを次ブロックまでポップする。スレッドは次の stepThreads で再開。
void resolveWait(Sequencer& seq, Thread& thread, Value resolvedValue) {
    if (std::getenv("XYO_SND_TRACE"))
        std::fprintf(stderr, "[snd] resolveWait th=%p status=%d fiber=%d jit=%d @%.1fms",
                     (void*)&thread, int(thread.status), thread.fiber ? 1 : 0,
                     thread.isCompiled ? 1 : 0, sndTraceMs());
    StackFrame* sf = thread.peekStackFrame();
    const BlockCached* op = sf ? sf->op : nullptr;
    if (!op) {
        seq.runtime.transitionThread(thread, STATUS_RUNNING);
        thread.pushReportedValue(resolvedValue);
        return;
    }
    // The browser fiber-less coroutine bridge is one interpreter primitive
    // for an entire compiled script. Runtime waits are only polling
    // timeouts for that suspended coroutine; resolving one must wake the
    // same bridge primitive, not advance/pop its flat interpreter ops as if
    // the wait belonged to an ordinary built-in block.
    if (op->opcode == "xyo_compiled_script" && thread.jitCtx &&
        thread.jitCtx->coroHandle) {
        seq.runtime.transitionThread(thread, STATUS_RUNNING);
        return;
    }
    resolveThreadOps(resolvedValue, seq, thread, op, sf->suspendLast);
    seq.runtime.transitionThread(thread, STATUS_RUNNING);
    thread.recycleTrashFrames();
}

} // namespace xyo
