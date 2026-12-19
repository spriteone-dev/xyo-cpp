#include "control_flow.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

#include <xyo_mir/flow_graph.hpp>

#include "../model/blocks.hpp"

namespace xyo::analysis {

FlowGraph buildFlowGraph(const Blocks& blocks, const std::string& firstBlock,
                         size_t maxNodes) {
    const auto lookup = [&blocks](const std::string& id,
                                  xyo::mir::analysis::BlockNavInfo& out) {
        const Block* block = blocks.getBlock(id);
        if (!block) return false;
        out.id = block->id;
        out.opcode = block->opcode;
        out.next = block->next;
        out.substack.clear();
        out.substack2.clear();
        if (const BlockInput* substack = block->inputs.find("SUBSTACK"))
            out.substack = substack->block;
        if (const BlockInput* substack2 = block->inputs.find("SUBSTACK2"))
            out.substack2 = substack2->block;
        return true;
    };
    const uint32_t maxNodes32 = static_cast<uint32_t>(std::min<size_t>(
        maxNodes, std::numeric_limits<uint32_t>::max()));
    return xyo::mir::analysis::buildFlowGraphFromLookup(lookup, firstBlock,
                                                        maxNodes32);
}

} // namespace xyo::analysis
