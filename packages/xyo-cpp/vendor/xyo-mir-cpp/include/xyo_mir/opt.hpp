// xyo-mir: IR -> IR 多段最適化パイプラインと個別パス宣言。
#pragma once

#include <cstddef>
#include <string>

#include "xyo_mir/mir.hpp"

namespace xyo::mir::opt {

struct OptStats {
    size_t proc_summaries = 0;
    size_t refined_masks = 0;
    size_t int_ranges = 0;
    size_t specialized_ops = 0;
    size_t folded_constants = 0;
    size_t folded_loops = 0;
    size_t cse_eliminated = 0;
    size_t removed_dce = 0;
    size_t promoted_loop_vars = 0;
    size_t hoisted_if_ops = 0;
    size_t fused_list_ops = 0;
    size_t lifted_list_ops = 0;

    bool operator==(const OptStats&) const = default;
};

/// 全多段最適化パイプラインを in-place で実行する。
OptStats optimizeModule(Module& module);

/// 診断出力用フォーマット（stderr の "opt stats: ..." 互換）。
std::string formatOptStats(const OptStats& stats);

// --- 個別パス ---
size_t runProcSummary(Module& module);
size_t runTypeFlow(Module& module);
size_t runIntRange(Module& module);
size_t runSpecialize(Module& module);
size_t runConstFold(Module& module);
size_t runCse(Module& module);
size_t runDce(Module& module);
size_t runLoopPromote(Module& module);
size_t runConstLoopFold(Module& module);
size_t runIfHoist(Module& module);
size_t runFuseListNumeric(Module& module);
size_t runListVec(Module& module);

} // namespace xyo::mir::opt
