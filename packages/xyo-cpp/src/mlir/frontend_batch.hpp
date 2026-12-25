#pragma once
#include "frontend.hpp"
#if defined(XYO_JIT)
#include <unordered_map>
#include <unordered_set>

namespace xyo { struct Block; }
namespace xyo::mlir {

// Reuse only within one export of an immutable project, never across JIT runs.
/// ブロック → そのブロックへ到達し得る実行ルート（トップレベル hat の
/// ブロック id）の集合。手続き定義の本体は、その手続きを（推移的に）
/// 呼ぶ実行ルートへ帰属させる。どのルートからも呼ばれない手続きの
/// ブロックは含まれない（実際には実行されない）。
struct ReachableRoots {
    void ensure(Runtime& runtime);
    bool ready = false;
    std::unordered_map<const xyo::Block*, std::unordered_set<std::string>>
        byBlock;
    const std::unordered_set<std::string>* of(const xyo::Block& b) const {
        auto it = byBlock.find(&b);
        return it == byBlock.end() ? nullptr : &it->second;
    }
};

// Create one per target. Each script still owns its IR and mutable pass state.
class TargetAnalysis {
    Runtime& runtime;
    Target* target;
    Blocks* blocks;
    ReachableRoots& reach;
    Module facts;
    bool intReady = false;
    bool numericReady = false;
public:
    TargetAnalysis(Runtime& rt, Target* t, Blocks* b, ReachableRoots& roots)
        : runtime(rt), target(t), blocks(b), reach(roots) {}
    void seedIntegers(Module&);
    void annotateNumbers(Module&);
};

} // namespace xyo::mlir
#endif
