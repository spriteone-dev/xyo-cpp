// Control-flow graph for conservative Scratch scalar type analysis.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace xyo::mir::analysis {

enum class FlowNodeKind : uint8_t { Entry, Statement, LoopLatch, Exit, Barrier };

struct FlowNode {
    FlowNodeKind kind = FlowNodeKind::Statement;
    std::string blockId;
    std::string opcode;
    std::vector<uint32_t> successors;
    std::vector<uint32_t> predecessors;
};

struct FlowGraph {
    std::vector<FlowNode> nodes;
    uint32_t entry = 0;
    uint32_t exit = 1;
    bool truncated = false;
    // -1 = unreachable, entry dominates itself.
    std::vector<int> immediateDominators;
    std::unordered_map<std::string, std::vector<uint32_t>> blockNodes;

    bool dominates(uint32_t a, uint32_t b) const;
};

// Runtime-independent navigation view of one block: only the fields the
// CFG builder needs (identity, opcode, linear successor and the two
// SUBSTACK inputs). Callers adapt their own block store to this
// shape via BlockLookupFn.
struct BlockNavInfo {
    std::string id;
    std::string opcode;
    std::string next;
    std::string substack;
    std::string substack2;
};

using BlockLookupFn = std::function<bool(const std::string& id, BlockNavInfo& out)>;

FlowGraph buildFlowGraphFromLookup(const BlockLookupFn& lookup,
                                   const std::string& firstBlockId,
                                   uint32_t maxNodes = 16384);

} // namespace xyo::mir::analysis
