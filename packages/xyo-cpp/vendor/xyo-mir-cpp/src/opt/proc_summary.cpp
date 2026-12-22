// xyo-mir: inter-procedural effect summary & may_yield fixed-point analysis.
// Rust `src/opt/proc_summary.rs` の移植。
#include "xyo_mir/opt.hpp"

#include <cstddef>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

using IdToIdx = std::unordered_map<ProcId, size_t>;

std::optional<size_t> resolveProc(ProcId pid, const IdToIdx& map, size_t n) {
    auto it = map.find(pid);
    if (it != map.end()) return it->second;
    const size_t i = static_cast<size_t>(pid);
    if (i < n) return i;
    return std::nullopt;
}

void collectDirect(const Region& region, EffectMask& acc, std::vector<ProcId>& calls) {
    for (const OpNode& node : region.ops) {
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlCall:
                calls.push_back(op.procId);
                break;
            case OpKind::CtrlIf:
                collectDirect(*op.thenRegion, acc, calls);
                if (op.elseRegion) collectDirect(**op.elseRegion, acc, calls);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
                collectDirect(*op.body, acc, calls);
                break;
            case OpKind::CtrlForEach:
                acc |= EffectMask::WRITES_VAR;
                collectDirect(*op.body, acc, calls);
                break;
            case OpKind::CtrlWhile:
                collectDirect(*op.condRegion, acc, calls);
                collectDirect(*op.bodyRegion, acc, calls);
                break;
            default:
                acc |= node.effects;
                break;
        }
    }
}

std::vector<bool> findRecursive(const std::vector<std::vector<size_t>>& edges) {
    const size_t n = edges.size();
    std::vector<bool> out(n, false);
    for (size_t start = 0; start < n; ++start) {
        std::vector<size_t> stack = edges[start];
        std::vector<bool> visited(n, false);
        while (!stack.empty()) {
            const size_t cur = stack.back();
            stack.pop_back();
            if (cur == start) {
                out[start] = true;
                break;
            }
            if (visited[cur]) continue;
            visited[cur] = true;
            for (size_t next : edges[cur]) {
                if (!visited[next]) stack.push_back(next);
            }
        }
    }
    return out;
}

EffectMask refineRegion(Region& region, const IdToIdx& idToIdx,
                        const std::vector<EffectMask>& calleeEffects,
                        size_t procCount, size_t& count) {
    EffectMask acc = EffectMask::PURE;
    for (OpNode& node : region.ops) {
        Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlCall: {
                std::optional<size_t> idx = resolveProc(op.procId, idToIdx, procCount);
                if (idx && *idx < calleeEffects.size()) {
                    const EffectMask precise = calleeEffects[*idx];
                    if (node.effects != precise) {
                        node.effects = precise;
                        count += 1;
                    }
                }
                break;
            }
            case OpKind::CtrlIf:
                refineRegion(*op.thenRegion, idToIdx, calleeEffects, procCount, count);
                if (op.elseRegion) {
                    refineRegion(**op.elseRegion, idToIdx, calleeEffects, procCount, count);
                }
                node.effects = op.defaultEffects();
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
                refineRegion(*op.body, idToIdx, calleeEffects, procCount, count);
                node.effects = op.defaultEffects();
                break;
            case OpKind::CtrlForEach:
                refineRegion(*op.body, idToIdx, calleeEffects, procCount, count);
                node.effects = op.defaultEffects();
                break;
            case OpKind::CtrlWhile:
                refineRegion(*op.condRegion, idToIdx, calleeEffects, procCount, count);
                refineRegion(*op.bodyRegion, idToIdx, calleeEffects, procCount, count);
                node.effects = op.defaultEffects();
                break;
            default:
                break;
        }
        acc |= node.effects;
    }
    return acc;
}

} // namespace

size_t runProcSummary(Module& module) {
    size_t total = 0;
    for (Target& target : module.targets) {
        const size_t n = target.procedures.size();
        if (n == 0) continue;

        IdToIdx idToIdx;
        idToIdx.reserve(n);
        for (size_t idx = 0; idx < n; ++idx) {
            idToIdx.try_emplace(target.procedures[idx].id, idx);
        }

        std::vector<EffectMask> direct;
        direct.reserve(n);
        std::vector<std::vector<size_t>> edges(n);
        for (size_t i = 0; i < n; ++i) {
            EffectMask acc = EffectMask::PURE;
            std::vector<ProcId> calls;
            collectDirect(target.procedures[i].body, acc, calls);
            direct.push_back(acc);
            std::vector<size_t> calleeIdx;
            for (ProcId pid : calls) {
                std::optional<size_t> j = resolveProc(pid, idToIdx, n);
                if (j) {
                    bool present = false;
                    for (size_t c : calleeIdx) {
                        if (c == *j) present = true;
                    }
                    if (!present) calleeIdx.push_back(*j);
                }
            }
            edges[i] = std::move(calleeIdx);
        }

        const std::vector<bool> onCycle = findRecursive(edges);

        std::vector<EffectMask> eff = direct;
        bool changedLoop = true;
        size_t rounds = 0;
        while (changedLoop && rounds <= n + 1) {
            changedLoop = false;
            rounds += 1;
            for (size_t i = 0; i < n; ++i) {
                EffectMask next = direct[i];
                for (size_t j : edges[i]) next |= eff[j];
                if (onCycle[i] && !target.procedures[i].warp) {
                    next |= EffectMask::MAY_YIELD;
                }
                if (next != eff[i]) {
                    eff[i] = next;
                    changedLoop = true;
                }
            }
        }

        for (size_t i = 0; i < n; ++i) {
            Procedure& proc = target.procedures[i];
            const bool newYield = eff[i].contains(EffectMask::MAY_YIELD);
            if (proc.effects != eff[i] || proc.mayYield != newYield ||
                proc.isRecursive != onCycle[i]) {
                proc.effects = eff[i];
                proc.mayYield = newYield;
                proc.isRecursive = onCycle[i];
                total += 1;
            }
        }

        const std::vector<EffectMask> calleeEffects = eff;

        for (Procedure& proc : target.procedures) {
            refineRegion(proc.body, idToIdx, calleeEffects, n, total);
        }
        for (Script& script : target.scripts) {
            const EffectMask bodyYield =
                refineRegion(script.body, idToIdx, calleeEffects, n, total);
            const bool shouldYield = bodyYield.contains(EffectMask::MAY_YIELD);
            if (shouldYield && !script.mayYield) script.mayYield = true;
        }
    }
    return total;
}

} // namespace xyo::mir::opt
