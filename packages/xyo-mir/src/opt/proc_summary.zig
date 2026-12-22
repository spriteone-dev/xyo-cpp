//! Inter-procedural effect summary & may_yield fixed-point analysis.
//! Port of packages/xyo-mir/src/opt/proc_summary.cpp.
//!
//! Core schema: ../mir.zig (flat `Op` with snake_case `OpKind`/payload
//! fields, boxed regions as `*Region`, `else_region: ?*Region`,
//! `Region { params: []BlockParam, ops: []OpNode }`, mutable slices),
//! ../types.zig (`TypeMask`/`EffectMask` with UPPER_SNAKE constants and
//! `unionWith`/`intersect`/`always`/`contains`/`fromF64`),
//! `Op.defaultEffects()`. The C++ `op.var` field is spelled `var_id`.

const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const Region = mir.Region;
const EffectMask = mir.EffectMask;

const IdToIdx = std.AutoHashMap(mir.ProcId, usize);

fn resolveProc(map: *const IdToIdx, pid: mir.ProcId, n: usize) ?usize {
    if (map.get(pid)) |idx| return idx;
    const i: usize = pid;
    if (i < n) return i;
    return null;
}

fn collectDirect(alloc: Allocator, region: *const Region, acc: *EffectMask, calls: *std.ArrayList(mir.ProcId)) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_call => try calls.append(alloc, op.proc_id),
            .ctrl_if => {
                try collectDirect(alloc, op.then_region, acc, calls);
                if (op.else_region) |el| try collectDirect(alloc, el, acc, calls);
            },
            .ctrl_repeat, .ctrl_forever => try collectDirect(alloc, op.body, acc, calls),
            .ctrl_for_each => {
                acc.* = acc.unionWith(EffectMask.WRITES_VAR);
                try collectDirect(alloc, op.body, acc, calls);
            },
            .ctrl_while => {
                try collectDirect(alloc, op.cond_region, acc, calls);
                try collectDirect(alloc, op.body_region, acc, calls);
            },
            else => acc.* = acc.unionWith(node.effects),
        }
    }
}

fn findRecursive(alloc: Allocator, edges: []const []const usize) ![]bool {
    const n = edges.len;
    const out = try alloc.alloc(bool, n);
    @memset(out, false);
    for (0..n) |start| {
        var stack: std.ArrayList(usize) = .empty;
        defer stack.deinit(alloc);
        try stack.appendSlice(alloc, edges[start]);
        const visited = try alloc.alloc(bool, n);
        defer alloc.free(visited);
        @memset(visited, false);
        while (stack.pop()) |cur| {
            if (cur == start) {
                out[start] = true;
                break;
            }
            if (visited[cur]) continue;
            visited[cur] = true;
            for (edges[cur]) |next| {
                if (!visited[next]) try stack.append(alloc, next);
            }
        }
    }
    return out;
}

fn refineRegion(region: *Region, id_to_idx: *const IdToIdx, callee_effects: []const EffectMask, proc_count: usize, count: *usize) !EffectMask {
    var acc = EffectMask.PURE;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_call => {
                if (resolveProc(id_to_idx, op.proc_id, proc_count)) |idx| {
                    if (idx < callee_effects.len) {
                        const precise = callee_effects[idx];
                        if (!node.effects.eql(precise)) {
                            node.effects = precise;
                            count.* += 1;
                        }
                    }
                }
            },
            .ctrl_if => {
                _ = try refineRegion(op.then_region, id_to_idx, callee_effects, proc_count, count);
                if (op.else_region) |el| {
                    _ = try refineRegion(el, id_to_idx, callee_effects, proc_count, count);
                }
                node.effects = node.op.defaultEffects();
            },
            .ctrl_repeat, .ctrl_forever => {
                _ = try refineRegion(op.body, id_to_idx, callee_effects, proc_count, count);
                node.effects = node.op.defaultEffects();
            },
            .ctrl_for_each => {
                _ = try refineRegion(op.body, id_to_idx, callee_effects, proc_count, count);
                node.effects = node.op.defaultEffects();
            },
            .ctrl_while => {
                _ = try refineRegion(op.cond_region, id_to_idx, callee_effects, proc_count, count);
                _ = try refineRegion(op.body_region, id_to_idx, callee_effects, proc_count, count);
                node.effects = node.op.defaultEffects();
            },
            else => {},
        }
        acc = acc.unionWith(node.effects);
    }
    return acc;
}

/// Returns the number of refined summaries / call-node effects (C++ `runProcSummary`).
pub fn run(alloc: Allocator, module: *mir.Module) !usize {
    var total: usize = 0;
    for (module.targets) |*target| {
        const n = target.procedures.len;
        if (n == 0) continue;

        var arena = std.heap.ArenaAllocator.init(alloc);
        defer arena.deinit();
        const a = arena.allocator();

        var id_to_idx = IdToIdx.init(a);
        for (target.procedures, 0..) |*proc, idx| {
            // try_emplace: first definition wins.
            if (!id_to_idx.contains(proc.id)) try id_to_idx.put(proc.id, idx);
        }

        const direct = try a.alloc(EffectMask, n);
        const edges = try a.alloc([]usize, n);
        for (target.procedures, 0..) |*proc, i| {
            var acc = EffectMask.PURE;
            var calls: std.ArrayList(mir.ProcId) = .empty;
            try collectDirect(a, &proc.body, &acc, &calls);
            direct[i] = acc;
            var callee_idx: std.ArrayList(usize) = .empty;
            for (calls.items) |pid| {
                if (resolveProc(&id_to_idx, pid, n)) |j| {
                    var present = false;
                    for (callee_idx.items) |c| {
                        if (c == j) present = true;
                    }
                    if (!present) try callee_idx.append(a, j);
                }
            }
            edges[i] = try callee_idx.toOwnedSlice(a);
        }

        const on_cycle = try findRecursive(a, edges);

        const eff = try a.alloc(EffectMask, n);
        @memcpy(eff, direct);
        var changed_loop = true;
        var rounds: usize = 0;
        while (changed_loop and rounds <= n + 1) {
            changed_loop = false;
            rounds += 1;
            for (0..n) |i| {
                var next = direct[i];
                for (edges[i]) |j| next = next.unionWith(eff[j]);
                if (on_cycle[i] and !target.procedures[i].warp) {
                    next = next.unionWith(EffectMask.MAY_YIELD);
                }
                if (!next.eql(eff[i])) {
                    eff[i] = next;
                    changed_loop = true;
                }
            }
        }

        for (target.procedures, 0..) |*proc, i| {
            const new_yield = eff[i].contains(EffectMask.MAY_YIELD);
            if (!proc.effects.eql(eff[i]) or proc.may_yield != new_yield or proc.is_recursive != on_cycle[i]) {
                proc.effects = eff[i];
                proc.may_yield = new_yield;
                proc.is_recursive = on_cycle[i];
                total += 1;
            }
        }

        for (target.procedures) |*proc| {
            _ = try refineRegion(&proc.body, &id_to_idx, eff, n, &total);
        }
        for (target.scripts) |*script| {
            const body_yield = try refineRegion(&script.body, &id_to_idx, eff, n, &total);
            if (body_yield.contains(EffectMask.MAY_YIELD) and !script.may_yield) {
                script.may_yield = true;
            }
        }
    }
    return total;
}

pub const runProcSummary = run;
