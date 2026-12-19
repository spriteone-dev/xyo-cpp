// Control-flow graph for conservative Scratch scalar type analysis.
#pragma once

#include <cstddef>
#include <string>

#include <xyo_mir/flow_graph.hpp>

namespace xyo { class Blocks; }
namespace xyo::analysis {

using xyo::mir::analysis::FlowGraph;
using xyo::mir::analysis::FlowNode;
using xyo::mir::analysis::FlowNodeKind;

FlowGraph buildFlowGraph(const Blocks& blocks, const std::string& firstBlock,
                         size_t maxNodes = 16384);

} // namespace xyo::analysis
