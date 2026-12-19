// xyo-mir: `CtrlIf` の両枝の同一な先頭純粋 op のホイスト
// （Rust `src/opt/if_hoist.rs` の移植）。
//
// `then_region` と `else_region` の両方を持つ `Op::CtrlIf` について、2 枝の
// 先頭 op を頭から比較する。両方の op が、単一の同じ `ValType` の結果を持ち、
// `PURE` で、構造的に同一で、両枝の外で定義された値のみを使う場合、そのペアを
// `CtrlIf` の直前へホイストする。ホイストした op は新しい結果 id を受け、
// 除去した 2 つの結果 id への使用は各枝でそれへ付け替えられる。新しい先頭が
// まだ一致する間、ホイストを繰り返す（先にホイストした値を使う op を含む
// 連鎖もすべて外へ移る）。
#include "xyo_mir/opt.hpp"

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::opt {
namespace {

void collectDefs(const Region& region, std::unordered_set<ValueId>& defs) {
    for (const BlockParam& param : region.params) defs.insert(param.id);
    for (const OpNode& node : region.ops) {
        for (const OpResult& result : node.results) defs.insert(result.id);
        switch (node.op.kind) {
            case OpKind::CtrlIf:
                collectDefs(*node.op.thenRegion, defs);
                if (node.op.elseRegion) collectDefs(**node.op.elseRegion, defs);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                collectDefs(*node.op.body, defs);
                break;
            case OpKind::CtrlWhile:
                collectDefs(*node.op.condRegion, defs);
                collectDefs(*node.op.bodyRegion, defs);
                break;
            default:
                break;
        }
    }
}

void remapRegion(Region& region, const std::unordered_map<ValueId, ValueId>& map) {
    remapRegionUses(region, [&map](ValueId v) {
        auto it = map.find(v);
        return it == map.end() ? v : it->second;
    });
}

// Rust `operand_ids`: この op の直接被演算子（`directUses` と同等）。
std::vector<ValueId> operandIds(const Op& op) { return opDirectUses(op); }

ValueId freshId(ValueId& next) {
    const ValueId id = next;
    next = static_cast<ValueId>(next + 1u);
    return id;
}

void walkRegionMax(const Region& region, std::optional<ValueId>& max) {
    for (const BlockParam& param : region.params) {
        if (!max || param.id > *max) max = param.id;
    }
    for (const OpNode& node : region.ops) {
        for (const OpResult& result : node.results) {
            if (!max || result.id > *max) max = result.id;
        }
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf:
                walkRegionMax(*op.thenRegion, max);
                if (op.elseRegion) walkRegionMax(**op.elseRegion, max);
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                walkRegionMax(*op.body, max);
                break;
            case OpKind::CtrlWhile:
                walkRegionMax(*op.condRegion, max);
                walkRegionMax(*op.bodyRegion, max);
                break;
            default:
                break;
        }
    }
}

std::optional<ValueId> maxValueId(const Module& module) {
    std::optional<ValueId> max;
    for (const Target& target : module.targets) {
        for (const Procedure& proc : target.procedures) walkRegionMax(proc.body, max);
        for (const Script& script : target.scripts) walkRegionMax(script.body, max);
    }
    return max;
}

size_t hoistInRegion(Region& region, ValueId& next);

size_t hoistInOp(Op& op, ValueId& next) {
    switch (op.kind) {
        case OpKind::CtrlIf: {
            size_t n = hoistInRegion(*op.thenRegion, next);
            if (op.elseRegion) n += hoistInRegion(**op.elseRegion, next);
            return n;
        }
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            return hoistInRegion(*op.body, next);
        case OpKind::CtrlWhile: {
            size_t n = hoistInRegion(*op.condRegion, next);
            n += hoistInRegion(*op.bodyRegion, next);
            return n;
        }
        default:
            return 0;
    }
}

/// `region.ops[idx]` の `CtrlIf` の単一の先頭 op ペアをホイストできるか。
bool hoistOneAt(Region& region, size_t idx, ValueId& next) {
    struct HoistOne {
        Op op{};
        ValType ty = ValType::Any;
        ValueId thenResult = 0;
        ValueId elseResult = 0;
        std::optional<SourceRef> source;
    };
    std::optional<HoistOne> one;
    {
        if (idx >= region.ops.size()) return false;
        const Op& ifOp = region.ops[idx].op;
        if (ifOp.kind != OpKind::CtrlIf || !ifOp.elseRegion) return false;
        const Region& thenRegion = *ifOp.thenRegion;
        const Region& elseRegion = **ifOp.elseRegion;
        if (thenRegion.ops.empty() || elseRegion.ops.empty()) return false;
        const OpNode& thenHead = thenRegion.ops.front();
        const OpNode& elseHead = elseRegion.ops.front();
        if (thenHead.results.size() != 1 || elseHead.results.size() != 1) return false;
        if (!thenHead.effects.isPure() || !elseHead.effects.isPure()) return false;
        if (thenHead.op != elseHead.op) return false;
        if (thenHead.results[0].ty != elseHead.results[0].ty) return false;
        std::unordered_set<ValueId> localDefs;
        collectDefs(thenRegion, localDefs);
        collectDefs(elseRegion, localDefs);
        for (ValueId id : operandIds(thenHead.op)) {
            if (localDefs.find(id) != localDefs.end()) return false;
        }
        HoistOne h;
        h.op = thenHead.op;
        h.ty = thenHead.results[0].ty;
        h.thenResult = thenHead.results[0].id;
        h.elseResult = elseHead.results[0].id;
        h.source = thenHead.source;
        one = std::move(h);
    }

    const ValueId fresh = freshId(next);
    OpNode node = std::move(region.ops[idx]);
    region.ops.erase(region.ops.begin() + static_cast<std::ptrdiff_t>(idx));
    if (node.op.kind == OpKind::CtrlIf && node.op.elseRegion) {
        Region& thenRegion = *node.op.thenRegion;
        Region& elseRegion = **node.op.elseRegion;
        thenRegion.ops.erase(thenRegion.ops.begin());
        elseRegion.ops.erase(elseRegion.ops.begin());
        {
            std::unordered_map<ValueId, ValueId> map;
            map[one->thenResult] = fresh;
            remapRegion(thenRegion, map);
        }
        {
            std::unordered_map<ValueId, ValueId> map;
            map[one->elseResult] = fresh;
            remapRegion(elseRegion, map);
        }
    } else {
        region.ops.insert(region.ops.begin() + static_cast<std::ptrdiff_t>(idx), std::move(node));
        return false;
    }
    OpNode hoisted = OpNode::make(one->op, {OpResult{fresh, one->ty, TypeMask::fromValType(one->ty)}});
    hoisted.source = one->source;
    region.ops.insert(region.ops.begin() + static_cast<std::ptrdiff_t>(idx), std::move(hoisted));
    region.ops.insert(region.ops.begin() + static_cast<std::ptrdiff_t>(idx + 1), std::move(node));
    return true;
}

size_t hoistInRegion(Region& region, ValueId& next) {
    size_t hoisted = 0;
    size_t i = 0;
    while (i < region.ops.size()) {
        const bool isTwoSidedIf =
            region.ops[i].op.kind == OpKind::CtrlIf && region.ops[i].op.elseRegion.has_value();
        if (isTwoSidedIf) {
            size_t ifIdx = i;
            // 一度に 1 op ずつホイストする（挿入で `CtrlIf` は 1 つ後ろへ移るので
            // `ifIdx` を追従させる）。先行結果がホイスト済み id へ統一されれば
            // 後続の先頭も一致しうる。
            while (hoistOneAt(region, ifIdx, next)) {
                hoisted += 1;
                ifIdx += 1;
            }
            // `hoistOneAt` はホイストした op を `i` の前に挿入するので、`CtrlIf`
            // は今 `i + hoisted_since_entry` にある。Rust と同様に再計算する。
            size_t scan = i;
            while (scan < region.ops.size() && region.ops[scan].op.kind != OpKind::CtrlIf) {
                scan += 1;
            }
            ifIdx = scan;
            if (ifIdx < region.ops.size() && region.ops[ifIdx].op.kind == OpKind::CtrlIf) {
                Op& ifOp = region.ops[ifIdx].op;
                hoisted += hoistInRegion(*ifOp.thenRegion, next);
                if (ifOp.elseRegion) hoisted += hoistInRegion(**ifOp.elseRegion, next);
                i = ifIdx + 1;
            } else {
                i += 1;
            }
        } else {
            hoisted += hoistInOp(region.ops[i].op, next);
            i += 1;
        }
    }
    return hoisted;
}

} // namespace

size_t runIfHoist(Module& module) {
    auto maxId = maxValueId(module);
    ValueId next = maxId ? static_cast<ValueId>(*maxId + 1u) : 0;
    size_t hoisted = 0;
    for (Target& target : module.targets) {
        for (Procedure& proc : target.procedures) hoisted += hoistInRegion(proc.body, next);
        for (Script& script : target.scripts) hoisted += hoistInRegion(script.body, next);
    }
    return hoisted;
}

} // namespace xyo::mir::opt
