// Bounded generated-WASM batches for interpreter-owned numeric non-warp loops.
#pragma once

#include <cstdint>
#include <memory>

namespace xyo {
class Blocks;
class Thread;
struct Block;

namespace wasm {
struct HotCode;

struct NumericLoopBatch {
    std::shared_ptr<HotCode> code;
    uint32_t maxTurns = 0;
};

// Compile one repeat_until/while loop into a single transactional WASM
// invocation that executes at most maxTurns complete Scratch loop turns.
// The scheduler remains responsible for yielding and for the final ordinary
// control primitive. Unsupported source shapes return nullptr.
std::shared_ptr<NumericLoopBatch> compileNumericLoopBatch(
    Blocks& blocks, const Block& loopBlock, uint32_t maxTurns);

// Returns false only when the generated segment bailed before committing.
// On success turns is the exact number of loop bodies committed by that
// transaction; zero means the loop condition was already terminal.
bool executeNumericLoopBatch(
    const NumericLoopBatch& batch, Thread& thread, double& turns);

} // namespace wasm
} // namespace xyo
