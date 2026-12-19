#include "xyo_mir/flow_graph.hpp"

#include <algorithm>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace xyo::mir::analysis {
namespace {

bool isLoop(std::string_view op) {
    return op == "control_repeat" || op == "control_repeat_until" ||
           op == "control_while" || op == "control_forever" ||
           op == "control_for_each";
}

struct Builder {
    const BlockLookupFn& lookup;
    FlowGraph graph;
    uint32_t maxNodes;

    Builder(const BlockLookupFn& lookupFn, uint32_t maxNodesIn)
        : lookup(lookupFn), maxNodes(maxNodesIn) {}

    bool lookupBlock(const std::string& id, BlockNavInfo& out) const {
        if (!lookup) return false;
        return lookup(id, out);
    }

    uint32_t add(FlowNodeKind kind, const BlockNavInfo* block = nullptr) {
        const uint32_t index = static_cast<uint32_t>(graph.nodes.size());
        FlowNode node;
        node.kind = kind;
        if (block) {
            node.blockId = block->id;
            node.opcode = block->opcode;
            graph.blockNodes[block->id].push_back(index);
        }
        graph.nodes.push_back(std::move(node));
        return index;
    }

    void edge(uint32_t from, uint32_t to) {
        auto& successors = graph.nodes[from].successors;
        if (std::find(successors.begin(), successors.end(), to) !=
            successors.end()) return;
        successors.push_back(to);
        graph.nodes[to].predecessors.push_back(from);
    }

    uint32_t barrier(uint32_t next) {
        graph.truncated = true;
        const uint32_t node = add(FlowNodeKind::Barrier);
        edge(node, next);
        return node;
    }

    uint32_t chain(const std::string& first, uint32_t successor, unsigned nesting) {
        if (first.empty()) return successor;
        if (nesting > 128 || graph.nodes.size() >= maxNodes)
            return barrier(successor);

        // Use an iterative traversal for linear stacks: a large .sb3 may
        // contain thousands of consecutive blocks without deep nesting.
        std::vector<BlockNavInfo> linear;
        std::unordered_set<std::string> seen;
        std::string id = first;
        while (!id.empty()) {
            if (linear.size() + graph.nodes.size() >= maxNodes) {
                graph.truncated = true;
                break;
            }
            if (!seen.insert(id).second) {
                graph.truncated = true;
                break;
            }
            BlockNavInfo info;
            if (!lookupBlock(id, info)) {
                graph.truncated = true;
                break;
            }
            if (info.id.empty()) info.id = id;
            const std::string next = info.next;
            linear.push_back(std::move(info));
            id = next;
        }
        // If malformed or truncated, do not falsely claim knowledge of the
        // omitted instructions: the barrier invalidates all scalar facts.
        if (!id.empty()) successor = barrier(successor);

        for (auto it = linear.rbegin(); it != linear.rend(); ++it) {
            const BlockNavInfo& block = *it;
            if (graph.nodes.size() >= maxNodes) {
                successor = barrier(successor);
                continue;
            }
            const uint32_t current = add(FlowNodeKind::Statement, &block);
            if (block.opcode == "control_if" ||
                block.opcode == "control_if_else") {
                // An absent SUBSTACK/SUBSTACK2 is an empty id here, and
                // chain("") returns the successor — same as the
                // input-present check in the original builder.
                const uint32_t yes = chain(block.substack, successor, nesting + 1);
                const uint32_t no = block.opcode == "control_if_else"
                    ? chain(block.substack2, successor, nesting + 1)
                    : successor;
                edge(current, yes);
                edge(current, no);
            } else if (isLoop(block.opcode)) {
                // The interpreter may yield at every iteration, including
                // non-warp loops and scheduler deadlines in warp loops.
                // Treat every backedge as an external-mutation boundary.
                const uint32_t latch = add(FlowNodeKind::LoopLatch);
                edge(latch, current);
                const uint32_t bodyEntry = chain(block.substack, latch, nesting + 1);
                edge(current, bodyEntry);
                // Include zero-iteration exit as a safe over-approximation.
                edge(current, successor);
            } else {
                edge(current, successor);
            }
            successor = current;
        }
        return successor;
    }
};

void computeDominators(FlowGraph& graph) {
    const size_t n = graph.nodes.size();
    std::vector<uint8_t> visited(n);
    std::vector<uint32_t> postorder;
    std::vector<std::pair<uint32_t, size_t>> dfs;
    dfs.emplace_back(graph.entry, 0);
    visited[graph.entry] = 1;
    while (!dfs.empty()) {
        auto& [node, offset] = dfs.back();
        if (offset < graph.nodes[node].successors.size()) {
            const uint32_t next = graph.nodes[node].successors[offset++];
            if (!visited[next]) {
                visited[next] = 1;
                dfs.emplace_back(next, 0);
            }
        } else {
            postorder.push_back(node);
            dfs.pop_back();
        }
    }

    std::reverse(postorder.begin(), postorder.end());
    std::vector<int> rank(n, -1);
    for (size_t i = 0; i < postorder.size(); ++i)
        rank[postorder[i]] = static_cast<int>(i);

    auto& idom = graph.immediateDominators;
    idom.assign(n, -1);
    idom[graph.entry] = static_cast<int>(graph.entry);
    auto intersect = [&](uint32_t a, uint32_t b) {
        while (a != b) {
            while (rank[a] > rank[b]) a = static_cast<uint32_t>(idom[a]);
            while (rank[b] > rank[a]) b = static_cast<uint32_t>(idom[b]);
        }
        return a;
    };
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 1; i < postorder.size(); ++i) {
            const uint32_t node = postorder[i];
            int newIdom = -1;
            for (uint32_t pred : graph.nodes[node].predecessors) {
                if (idom[pred] < 0) continue;
                newIdom = newIdom < 0
                    ? static_cast<int>(pred)
                    : static_cast<int>(intersect(
                          static_cast<uint32_t>(newIdom), pred));
            }
            if (newIdom >= 0 && idom[node] != newIdom) {
                idom[node] = newIdom;
                changed = true;
            }
        }
    }
}

} // namespace

bool FlowGraph::dominates(uint32_t a, uint32_t b) const {
    if (a >= nodes.size() || b >= nodes.size() ||
        immediateDominators.size() != nodes.size() ||
        immediateDominators[a] < 0 ||
        immediateDominators[b] < 0) return false;
    // The entry's idom points to itself.
    uint32_t node = b;
    for (size_t steps = 0; steps < nodes.size(); ++steps) {
        if (node == a) return true;
        const int parent = immediateDominators[node];
        if (parent < 0 || parent == static_cast<int>(node)) return false;
        node = static_cast<uint32_t>(parent);
    }
    return false;
}

FlowGraph buildFlowGraphFromLookup(const BlockLookupFn& lookup,
                                   const std::string& firstBlockId,
                                   uint32_t maxNodes) {
    Builder builder(lookup, std::max<uint32_t>(maxNodes, 2));
    builder.graph.entry = builder.add(FlowNodeKind::Entry);
    builder.graph.exit = builder.add(FlowNodeKind::Exit);
    const uint32_t start = builder.chain(firstBlockId, builder.graph.exit, 0);
    builder.edge(builder.graph.entry, start);
    computeDominators(builder.graph);
    return std::move(builder.graph);
}

} // namespace xyo::mir::analysis
