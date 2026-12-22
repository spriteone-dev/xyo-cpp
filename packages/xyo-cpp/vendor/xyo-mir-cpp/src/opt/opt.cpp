// xyo-mir: IR -> IR 多段最適化パイプライン（Rust `src/opt/mod.rs` の移植）。
#include "xyo_mir/opt.hpp"

#include <string>

namespace xyo::mir::opt {

/// Run the full multi-layer IR -> IR optimization pipeline in place.
OptStats optimizeModule(Module& module) {
    OptStats stats{};

    // 1. Inter-procedural effect & yield summary
    stats.proc_summaries += runProcSummary(module);

    // 2. Type flow + integer interval analysis + numeric specialization
    stats.refined_masks += runTypeFlow(module);
    stats.int_ranges += runIntRange(module);
    stats.specialized_ops += runSpecialize(module);
    stats.fused_list_ops += runFuseListNumeric(module);

    // 3. Pre-computation (constant folding) + CSE + DCE fixed-point rounds
    for (int round = 0; round < 4; ++round) {
        const size_t f = runConstFold(module);
        const size_t c = runCse(module);
        const size_t d = runDce(module);
        stats.folded_constants += f;
        stats.cse_eliminated += c;
        stats.removed_dce += d;
        if (f + c + d == 0) {
            break;
        }
    }

    // 4. Loop promotion + constant warp loop closed-form folding + if hoisting
    //    + list vectorization
    stats.promoted_loop_vars += runLoopPromote(module);
    stats.folded_loops += runConstLoopFold(module);
    stats.hoisted_if_ops += runIfHoist(module);
    stats.lifted_list_ops += runListVec(module);

    // 5. Post-cleanup
    stats.folded_constants += runConstFold(module);
    stats.cse_eliminated += runCse(module);
    stats.removed_dce += runDce(module);

    return stats;
}

/// Diagnostic formatting compatible with the Rust `{:?}` debug output used
/// for the stderr "opt stats: ..." line (the prefix is added by the caller).
std::string formatOptStats(const OptStats& stats) {
    std::string out = "OptStats { proc_summaries: ";
    out += std::to_string(stats.proc_summaries);
    out += ", refined_masks: ";
    out += std::to_string(stats.refined_masks);
    out += ", int_ranges: ";
    out += std::to_string(stats.int_ranges);
    out += ", specialized_ops: ";
    out += std::to_string(stats.specialized_ops);
    out += ", folded_constants: ";
    out += std::to_string(stats.folded_constants);
    out += ", folded_loops: ";
    out += std::to_string(stats.folded_loops);
    out += ", cse_eliminated: ";
    out += std::to_string(stats.cse_eliminated);
    out += ", removed_dce: ";
    out += std::to_string(stats.removed_dce);
    out += ", promoted_loop_vars: ";
    out += std::to_string(stats.promoted_loop_vars);
    out += ", hoisted_if_ops: ";
    out += std::to_string(stats.hoisted_if_ops);
    out += ", fused_list_ops: ";
    out += std::to_string(stats.fused_list_ops);
    out += ", lifted_list_ops: ";
    out += std::to_string(stats.lifted_list_ops);
    out += " }";
    return out;
}

}  // namespace xyo::mir::opt
