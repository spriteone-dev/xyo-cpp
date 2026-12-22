//! Multi-stage IR -> IR optimization pipeline (port of C++
//! `src/opt/opt.cpp` + `include/xyo_mir/opt.hpp`).
//!
//! Sibling pass modules in this directory, each exporting
//! `runX(allocator: std.mem.Allocator, module: *mir.Module) !usize`
//! (verified for proc_summary/type_flow/int_range/specialize):
//! `proc_summary.runProcSummary`, `type_flow.runTypeFlow`,
//! `int_range.runIntRange`, `specialize.runSpecialize`,
//! `list_vec.runFuseListNumeric` / `list_vec.runListVec`,
//! `loop_promote.runLoopPromote`, `const_loop.runConstLoopFold`,
//! `if_hoist.runIfHoist` (plus `const_fold`, `cse`, `dce` in this port).

const std = @import("std");
const mir = @import("../mir.zig");

const proc_summary = @import("proc_summary.zig");
const type_flow = @import("type_flow.zig");
const int_range = @import("int_range.zig");
const specialize = @import("specialize.zig");
const const_fold = @import("const_fold.zig");
const cse = @import("cse.zig");
const dce = @import("dce.zig");
const loop_promote = @import("loop_promote.zig");
const const_loop = @import("const_loop.zig");
const if_hoist = @import("if_hoist.zig");
const list_vec = @import("list_vec.zig");

pub const Module = mir.Module;

pub const runProcSummary = proc_summary.runProcSummary;
pub const runTypeFlow = type_flow.runTypeFlow;
pub const runIntRange = int_range.runIntRange;
pub const runSpecialize = specialize.runSpecialize;
pub const runConstFold = const_fold.runConstFold;
pub const runCse = cse.runCse;
pub const runDce = dce.runDce;
pub const runLoopPromote = loop_promote.runLoopPromote;
pub const runConstLoopFold = const_loop.runConstLoopFold;
pub const runIfHoist = if_hoist.runIfHoist;
pub const runFuseListNumeric = list_vec.runFuseListNumeric;
pub const runListVec = list_vec.runListVec;

pub const OptStats = struct {
    proc_summaries: usize = 0,
    refined_masks: usize = 0,
    int_ranges: usize = 0,
    specialized_ops: usize = 0,
    folded_constants: usize = 0,
    folded_loops: usize = 0,
    cse_eliminated: usize = 0,
    removed_dce: usize = 0,
    promoted_loop_vars: usize = 0,
    hoisted_if_ops: usize = 0,
    fused_list_ops: usize = 0,
    lifted_list_ops: usize = 0,
};

pub const run = optimizeModule;

/// Run the full multi-layer IR -> IR optimization pipeline in place.
pub fn optimizeModule(allocator: std.mem.Allocator, module: *Module) !OptStats {
    var stats = OptStats{};

    // 1. Inter-procedural effect & yield summary
    stats.proc_summaries += try runProcSummary(allocator, module);

    // 2. Type flow + integer interval analysis + numeric specialization
    stats.refined_masks += try runTypeFlow(allocator, module);
    stats.int_ranges += try runIntRange(allocator, module);
    stats.specialized_ops += try runSpecialize(allocator, module);
    stats.fused_list_ops += try runFuseListNumeric(allocator, module);

    // 3. Pre-computation (constant folding) + CSE + DCE fixed-point rounds
    for (0..4) |_| {
        const f = try runConstFold(allocator, module);
        const c = try runCse(allocator, module);
        const d = try runDce(allocator, module);
        stats.folded_constants += f;
        stats.cse_eliminated += c;
        stats.removed_dce += d;
        if (f + c + d == 0) break;
    }

    // 4. Loop promotion + constant warp loop closed-form folding + if hoisting
    //    + list vectorization
    stats.promoted_loop_vars += try runLoopPromote(allocator, module);
    stats.folded_loops += try runConstLoopFold(allocator, module);
    stats.hoisted_if_ops += try runIfHoist(allocator, module);
    stats.lifted_list_ops += try runListVec(allocator, module);

    // 5. Post-cleanup
    stats.folded_constants += try runConstFold(allocator, module);
    stats.cse_eliminated += try runCse(allocator, module);
    stats.removed_dce += try runDce(allocator, module);

    return stats;
}

/// Diagnostic formatting compatible with the Rust `{:?}` debug output used
/// for the stderr "opt stats: ..." line (the prefix is added by the caller).
pub fn formatOptStats(allocator: std.mem.Allocator, stats: OptStats) ![]u8 {
    return std.fmt.allocPrint(
        allocator,
        "OptStats {{ proc_summaries: {}, refined_masks: {}, int_ranges: {}, " ++
            "specialized_ops: {}, folded_constants: {}, folded_loops: {}, " ++
            "cse_eliminated: {}, removed_dce: {}, promoted_loop_vars: {}, " ++
            "hoisted_if_ops: {}, fused_list_ops: {}, lifted_list_ops: {} }}",
        .{
            stats.proc_summaries,
            stats.refined_masks,
            stats.int_ranges,
            stats.specialized_ops,
            stats.folded_constants,
            stats.folded_loops,
            stats.cse_eliminated,
            stats.removed_dce,
            stats.promoted_loop_vars,
            stats.hoisted_if_ops,
            stats.fused_list_ops,
            stats.lifted_list_ops,
        },
    );
}
