// xyo-mir: 不要コード除去（Rust `src/opt/dce.rs` の移植）。
// 結果が使われていない `EffectMask::PURE` op を（ネストした Region を含めて
// 再帰的に、固定点まで）除去し、`CtrlReturn` / `CtrlStop` の後に到達不能な
// op を落とす。
#include "xyo_mir/opt.hpp"

#include <cstddef>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

bool isTerminator(const Op& op) {
    switch (op.kind) {
        case OpKind::CtrlReturn:
        case OpKind::CtrlStop:
        case OpKind::CtrlContinue:
        case OpKind::CtrlYieldValues:
            return true;
        default:
            return false;
    }
}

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

size_t dceRegion(Region& region);

// Rust `collect_uses` はネストした Region 内の使用も集める。これは
// `opUses`（直接使用 + ネストした使用）と等価。
void collectUses(const Op& op, std::unordered_set<ValueId>& used) {
    for (ValueId id : opUses(op)) used.insert(id);
}

size_t dceChildRegions(Op& op) {
    switch (op.kind) {
        case OpKind::CtrlIf: {
            size_t n = dceRegion(*op.thenRegion);
            if (op.elseRegion) n += dceRegion(**op.elseRegion);
            return n;
        }
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForEach:
        case OpKind::CtrlForever:
            return dceRegion(*op.body);
        case OpKind::CtrlWhile: {
            size_t n = dceRegion(*op.condRegion);
            n += dceRegion(*op.bodyRegion);
            return n;
        }
        default:
            return 0;
    }
}

size_t dceRegion(Region& region) {
    size_t removed = 0;

    for (OpNode& node : region.ops) {
        removed += dceChildRegions(node.op);
        if (isRegionOp(node.op)) node.effects = node.op.defaultEffects();
    }

    // 最初の terminator（Return/Stop）の後の到達不能 op を落とす。
    for (size_t pos = 0; pos < region.ops.size(); ++pos) {
        const OpKind k = region.ops[pos].op.kind;
        if (k == OpKind::CtrlReturn || k == OpKind::CtrlStop) {
            const size_t tail = region.ops.size() - (pos + 1);
            if (tail > 0) {
                region.ops.resize(pos + 1);
                removed += tail;
            }
            break;
        }
    }

    std::unordered_set<ValueId> used;
    for (const OpNode& node : region.ops) collectUses(node.op, used);

    const size_t before = region.ops.size();
    std::vector<OpNode> kept;
    kept.reserve(before);
    for (OpNode& node : region.ops) {
        if (isTerminator(node.op)) {
            kept.push_back(std::move(node));
            continue;
        }
        if (!node.effects.isPure()) {
            kept.push_back(std::move(node));
            continue;
        }
        if (node.results.empty()) continue;
        bool anyUsed = false;
        for (const OpResult& r : node.results) {
            if (used.find(r.id) != used.end()) { anyUsed = true; break; }
        }
        if (anyUsed) kept.push_back(std::move(node));
    }
    removed += before - kept.size();
    region.ops = std::move(kept);
    return removed;
}

} // namespace

size_t runDce(Module& module) {
    size_t total = 0;
    for (;;) {
        size_t changed = 0;
        for (Target& target : module.targets) {
            for (Procedure& proc : target.procedures) changed += dceRegion(proc.body);
            for (Script& script : target.scripts) changed += dceRegion(script.body);
        }
        total += changed;
        if (changed == 0) break;
    }
    return total;
}

} // namespace xyo::mir::opt
