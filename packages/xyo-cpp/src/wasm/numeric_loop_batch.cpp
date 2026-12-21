#include "numeric_loop_batch.hpp"

#include "binaryen_backend.hpp"
#include "binaryen_c_api.hpp"
#include "host_bridge.hpp"
#include "hot_jit.hpp"
#include "wasm_compile.hpp"
#include "../ir/scratch_pipeline.hpp"
#include "../model/blocks.hpp"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <memory>
#include <cstdio>

namespace xyo::wasm {

namespace {

bool batchableBodyStatement(const Stmt& statement) {
    if (!statement.body.empty() || !statement.elseBody.empty() ||
        !statement.returnSites.empty() || !statement.argumentExprs.empty() ||
        !statement.argumentSlots.empty())
        return false;
    switch (statement.k) {
    case SK::SetVar:
    case SK::SetVarRaw:
    case SK::SetVarValue:
    case SK::SetVarBoolean:
    case SK::ChangeVar:
        return true;
    default:
        return false;
    }
}

void fillWritableSlots(HotCode& code, const Program& program) {
    code.writableSlots.resize(code.slotIds.size(), 0);
    for (const auto& statement : program.stmts) {
        const bool tagged =
            statement.k == SK::SetVarRaw ||
            statement.k == SK::SetVarValue ||
            statement.k == SK::SetVarBoolean;
        const bool numeric =
            statement.k == SK::SetVar ||
            statement.k == SK::ChangeVar ||
            statement.k == SK::ForEach;
        if ((tagged || numeric) &&
            statement.var < code.writableSlots.size()) {
            code.writableSlots[statement.var] = std::max<uint8_t>(
                code.writableSlots[statement.var], tagged ? 2 : 1);
        }
    }
}

} // namespace

std::shared_ptr<NumericLoopBatch> compileNumericLoopBatch(
    Blocks& blocks, const Block& loopBlock, uint32_t maxTurns) {
#if !defined(__EMSCRIPTEN__) || !defined(XYO_WASM_HOTSPOT)
    (void)blocks; (void)loopBlock; (void)maxTurns;
    return nullptr;
#else
    if (!maxTurns ||
        (loopBlock.opcode != "control_repeat_until" &&
         loopBlock.opcode != "control_while"))
        return nullptr;
    const auto unit = ir::ScratchCompilationUnit::capture(
        blocks, &loopBlock);
    if (!unit.valid()) return nullptr;
    Program program;
    if (!lowerCapturedStatement(
            unit.script, unit.effects, loopBlock.id, program) ||
        program.main.size() != 1 || program.main.front() >= program.stmts.size())
        return nullptr;

    const uint32_t rootIndex = program.main.front();
    Stmt root = program.stmts[rootIndex];
    if ((root.k != SK::Until && root.k != SK::While) ||
        root.expr >= program.exprs.size() || root.body.empty() ||
        root.body.size() > 16 || program.slotIds.size() > 256 ||
        !program.listIds.empty() ||
        program.nSlots != program.slotIds.size())
        return nullptr;
    for (uint32_t id : root.body) {
        if (id >= program.stmts.size() ||
            !batchableBodyStatement(program.stmts[id]))
            return nullptr;
    }
    for (const auto& statement : program.stmts)
        if (statement.k == SK::Effect)
            return nullptr;

    // The invocation-local result slot doubles as the batch counter. It is
    // not a Scratch variable and is never committed to Target. Capping inside
    // generated code lets one JS/WASM entry execute exactly the same bounded
    // group that the host numeric burst would otherwise interpret one turn at
    // a time. A later type/guard failure rolls back the whole group before
    // anything is published, so the interpreter can restart it exactly.
    const uint32_t batchSlot = program.nSlots;
    const uint32_t clockSlot = program.nSlots + 3;
    const uint32_t clockMsSlot = program.nSlots + 4;
    const uint32_t validationSlot = program.nSlots + 5;
    bool usesDays = false;
    for (const auto& expression : program.exprs)
        if (expression.k == EK::DaysSince2000) usesDays = true;
    if (usesDays) {
        // Date.now() is integer-millisecond quantized. Evaluate it once at
        // the start of this synchronous batch and substitute that value in
        // the loop. The exact raw millisecond clock is kept separately; after
        // the loop, read it once more. If the millisecond changed, the
        // pre-commit validation slot aborts the whole private transaction and
        // the interpreter re-executes the batch with fresh clock reads. When
        // it commits, every cached read is bit-identical to what a fresh read
        // inside the batch would have returned.
        for (auto& expression : program.exprs) {
            if (expression.k == EK::DaysSince2000) {
                expression.k = EK::VarGet;
                expression.var = clockSlot;
            }
        }
    }
    const uint32_t zero = program.exprNum(0.0);
    Stmt initialize;
    initialize.k = SK::SetVar;
    initialize.var = batchSlot;
    initialize.expr = zero;
    const uint32_t initializeId = program.stmt(std::move(initialize));

    uint32_t initializeClockMsId = UINT32_MAX;
    uint32_t initializeClockId = UINT32_MAX;
    if (usesDays) {
        Expr epochMs;
        epochMs.k = EK::EpochMilliseconds;
        const uint32_t startMs = program.expr(epochMs);
        Stmt initializeMs;
        initializeMs.k = SK::SetVar;
        initializeMs.var = clockMsSlot;
        initializeMs.expr = startMs;
        initializeClockMsId = program.stmt(std::move(initializeMs));

        // Reproduce the exact JS helper formula in IEEE double arithmetic:
        // (Date.now() - 946684800000) / 86400000. Both input milliseconds
        // and these constants are exactly representable at current dates,
        // so this is bit-identical to the host reporter for the same clock.
        const uint32_t msRead = program.exprVar(clockMsSlot);
        const uint32_t epoch = program.exprNum(946684800000.0);
        const uint32_t sinceEpoch = program.exprBin(EK::Sub, msRead, epoch);
        const uint32_t divisor = program.exprNum(86400000.0);
        const uint32_t startDays = program.exprBin(
            EK::Div, sinceEpoch, divisor);
        Stmt initializeClock;
        initializeClock.k = SK::SetVar;
        initializeClock.var = clockSlot;
        initializeClock.expr = startDays;
        initializeClockId = program.stmt(std::move(initializeClock));
    }

    const uint32_t batchRead = program.exprVar(batchSlot);
    const uint32_t limit = program.exprNum(double(maxTurns));
    const uint32_t belowLimit = program.exprBin(
        EK::LessThan, batchRead, limit);
    if (root.k == SK::Until) {
        const uint32_t limitReached = program.exprUn(EK::Not, belowLimit);
        root.expr = program.exprBin(EK::Or, root.expr, limitReached);
    } else {
        root.expr = program.exprBin(EK::And, root.expr, belowLimit);
    }

    const uint32_t batchReadAgain = program.exprVar(batchSlot);
    const uint32_t one = program.exprNum(1.0);
    const uint32_t incremented = program.exprBin(
        EK::Add, batchReadAgain, one);
    Stmt increment;
    increment.k = SK::SetVar;
    increment.var = batchSlot;
    increment.expr = incremented;
    root.body.push_back(program.stmt(std::move(increment)));

    uint32_t validateClockId = UINT32_MAX;
    if (usesDays) {
        const uint32_t startReadMs = program.exprVar(clockMsSlot);
        Expr endMsExpr;
        endMsExpr.k = EK::EpochMilliseconds;
        const uint32_t endMs = program.expr(endMsExpr);
        const uint32_t sameMs = program.exprBin(
            EK::Equals, startReadMs, endMs);
        const uint32_t changedMs = program.exprUn(EK::Not, sameMs);
        Stmt validateClock;
        validateClock.k = SK::SetVar;
        validateClock.var = validationSlot;
        validateClock.expr = changedMs;
        validateClockId = program.stmt(std::move(validateClock));
    }

    program.stmts[rootIndex] = std::move(root);
    program.main.clear();
    program.main.push_back(initializeId);
    if (initializeClockMsId != UINT32_MAX)
        program.main.push_back(initializeClockMsId);
    if (initializeClockId != UINT32_MAX)
        program.main.push_back(initializeClockId);
    program.main.push_back(rootIndex);
    if (validateClockId != UINT32_MAX)
        program.main.push_back(validateClockId);
    program.useHostMath = true;
    program.allowBoundedConditionalLoop = true;
    program.allowBoundedRecursion = false;

    const auto selection = selectHotWasmBackend(
        std::getenv("XYO_WASM_HOT_EMITTER"),
        hasBinaryenCAPI(), hasHostOptimizer());
    if (!selection.valid()) return nullptr;
    auto emitted = compileWithBackend(program, selection.emitter, 1);
    if (!emitted.error.empty() || emitted.bytes.empty() ||
        emitted.bytes.size() > 1024 * 1024)
        return nullptr;
    const int handle = instantiate(
        emitted.bytes.data(), static_cast<int>(emitted.bytes.size()),
        selection.hostOptimize, InstantiateEntryKind::Hot);
    if (handle < 0) return nullptr;

    auto code = std::make_shared<HotCode>(handle, program.slotIds);
    code->listIds = program.listIds;
    code->stringLiterals = program.stringLiterals;
    // Dynamic numeric conversion may allocate or scan a heap string even in
    // a scalar-only source shape. Keep the conservative speculative GC root
    // protection used by the other exact transactional regions.
    code->usesStringHost = true;
    if (usesDays) {
        code->extraScratchWords = 3;
        code->precommitZeroSlot = int32_t(validationSlot);
    }
    fillWritableSlots(*code, program);

    auto batch = std::make_shared<NumericLoopBatch>();
    batch->code = std::move(code);
    batch->maxTurns = maxTurns;
    if (const char* debug = std::getenv("XYO_WASM_LOOP_BATCH_DEBUG");
        debug && debug[0] == '1')
        std::fprintf(stderr, "[wasm-loop-batch] compiled maxTurns=%u bytes=%zu\n",
                     maxTurns, emitted.bytes.size());
    return batch;
#endif
}

bool executeNumericLoopBatch(
    const NumericLoopBatch& batch, Thread& thread, double& turns) {
    if (!batch.code || batch.maxTurns == 0) return false;
    double captured = 0.0;
    if (!executeHotSegmentWithCapture(*batch.code, thread, captured))
        return false;
    turns = captured;
    return true;
}

} // namespace xyo::wasm
