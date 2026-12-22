//! Integer promotion & interval analysis.
//! Port of packages/xyo-mir/src/opt/int_range.cpp.
//! Core schema as in proc_summary.zig. Per-target temporaries live in an
//! arena (nothing is retained in the module except copied facts).

const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const Region = mir.Region;
const Op = mir.Op;
const TypeMask = mir.TypeMask;

/// Closed integer interval [min, max] (C++ `Interval` = pair<i64,i64>).
pub const Interval = struct {
    min: i64,
    max: i64,
};

const Env = std.AutoHashMap(mir.ValueId, Interval);
const VarRanges = std.AutoHashMap(mir.VarId, Interval);
const Remap = std.AutoHashMap(mir.ValueId, mir.ValueId);
const ValueSet = std.AutoHashMap(mir.ValueId, void);

pub const i64_min = std.math.minInt(i64);
pub const i64_max = std.math.maxInt(i64);

pub fn asExactInt(v: f64) ?i64 {
    if (!std.math.isFinite(v) or @trunc(v) != v) return null;
    if (v < @as(f64, @floatFromInt(i64_min)) or v > @as(f64, @floatFromInt(i64_max))) return null;
    // v == 2^63 (float(INT64_MAX)) passes the check above; saturate like Rust `as`.
    if (v >= 9223372036854775808.0) return i64_max;
    return @intFromFloat(v);
}

fn clamp128(v: i128) i64 {
    if (v > i64_max) return i64_max;
    if (v < i64_min) return i64_min;
    return @intCast(v);
}
pub fn satAdd(a: i64, b: i64) i64 {
    return clamp128(@as(i128, a) + b);
}
pub fn satSub(a: i64, b: i64) i64 {
    return clamp128(@as(i128, a) - b);
}
pub fn satMul(a: i64, b: i64) i64 {
    return clamp128(@as(i128, a) * b);
}

pub fn addIv(a: Interval, b: Interval) Interval {
    return .{ .min = satAdd(a.min, b.min), .max = satAdd(a.max, b.max) };
}
pub fn subIv(a: Interval, b: Interval) Interval {
    return .{ .min = satSub(a.min, b.max), .max = satSub(a.max, b.min) };
}
pub fn mulIv(a: Interval, b: Interval) Interval {
    const p0 = satMul(a.min, b.min);
    const p1 = satMul(a.min, b.max);
    const p2 = satMul(a.max, b.min);
    const p3 = satMul(a.max, b.max);
    return .{
        .min = @min(@min(p0, p1), @min(p2, p3)),
        .max = @max(@max(p0, p1), @max(p2, p3)),
    };
}

fn envGet(env: *const Env, id: mir.ValueId) ?Interval {
    return env.get(id);
}

fn inferOp(op: *const Op, env: *const Env, var_ranges: *const VarRanges) ?Interval {
    return switch (op.kind) {
        .const_f64 => blk: {
            const i = asExactInt(op.f64_value) orelse break :blk null;
            break :blk Interval{ .min = i, .max = i };
        },
        .const_i64 => Interval{ .min = op.i64_value, .max = op.i64_value },
        .i64_add, .f64_add => blk: {
            const x = envGet(env, op.a) orelse break :blk null;
            const y = envGet(env, op.b) orelse break :blk null;
            break :blk addIv(x, y);
        },
        .i64_sub, .f64_sub => blk: {
            const x = envGet(env, op.a) orelse break :blk null;
            const y = envGet(env, op.b) orelse break :blk null;
            break :blk subIv(x, y);
        },
        .i64_mul, .f64_mul => blk: {
            const x = envGet(env, op.a) orelse break :blk null;
            const y = envGet(env, op.b) orelse break :blk null;
            break :blk mulIv(x, y);
        },
        .i64_to_f64, .f64_to_i64, .f64_floor, .f64_ceil, .f64_round => envGet(env, op.a),
        .list_len => Interval{ .min = 0, .max = i64_max },
        .var_get_f64 => var_ranges.get(op.var_id),
        else => null,
    };
}

fn walkInfer(region: *const Region, env: *Env, var_ranges: *const VarRanges) !void {
    for (region.ops) |*node| {
        if (inferOp(&node.op, env, var_ranges)) |iv| {
            for (node.results) |*res| try env.put(res.id, iv);
        }
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                var child = try env.clone();
                defer child.deinit();
                try walkInfer(op.then_region, &child, var_ranges);
                if (op.else_region) |el| {
                    var child2 = try env.clone();
                    defer child2.deinit();
                    try walkInfer(el, &child2, var_ranges);
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                var child = try env.clone();
                defer child.deinit();
                try walkInfer(op.body, &child, var_ranges);
            },
            .ctrl_while => {
                var child = try env.clone();
                defer child.deinit();
                try walkInfer(op.cond_region, &child, var_ranges);
                var child2 = try env.clone();
                defer child2.deinit();
                try walkInfer(op.body_region, &child2, var_ranges);
            },
            else => {},
        }
    }
}

const VarStore = struct { var_id: mir.VarId, value: mir.ValueId };
const ListStore = struct { list: mir.ListId, value: mir.ValueId };

fn collectVarStores(alloc: Allocator, region: *const Region, out: *std.ArrayList(VarStore)) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        if (op.kind == .var_set or op.kind == .var_set_f64) {
            try out.append(alloc, .{ .var_id = op.var_id, .value = op.value });
        }
        switch (op.kind) {
            .ctrl_if => {
                try collectVarStores(alloc, op.then_region, out);
                if (op.else_region) |el| try collectVarStores(alloc, el, out);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectVarStores(alloc, op.body, out),
            .ctrl_while => {
                try collectVarStores(alloc, op.cond_region, out);
                try collectVarStores(alloc, op.body_region, out);
            },
            else => {},
        }
    }
}

fn collectListStores(alloc: Allocator, region: *const Region, out: *std.ArrayList(ListStore)) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .list_replace, .list_replace_f64, .list_push, .list_insert => {
                try out.append(alloc, .{ .list = op.list, .value = op.value });
            },
            else => {},
        }
        switch (op.kind) {
            .ctrl_if => {
                try collectListStores(alloc, op.then_region, out);
                if (op.else_region) |el| try collectListStores(alloc, el, out);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectListStores(alloc, op.body, out),
            .ctrl_while => {
                try collectListStores(alloc, op.cond_region, out);
                try collectListStores(alloc, op.body_region, out);
            },
            else => {},
        }
    }
}

const BodyEnvs = struct {
    proc_envs: []Env,
    script_envs: []Env,
};

fn computeEnvs(alloc: Allocator, procs: []const mir.Procedure, scripts: []const mir.Script, var_ranges: *const VarRanges) !BodyEnvs {
    const proc_envs = try alloc.alloc(Env, procs.len);
    for (procs, 0..) |*proc, i| {
        var env = Env.init(alloc);
        try walkInfer(&proc.body, &env, var_ranges);
        proc_envs[i] = env;
    }
    const script_envs = try alloc.alloc(Env, scripts.len);
    for (scripts, 0..) |*script, i| {
        var env = Env.init(alloc);
        try walkInfer(&script.body, &env, var_ranges);
        script_envs[i] = env;
    }
    return .{ .proc_envs = proc_envs, .script_envs = script_envs };
}

fn remapOne(v: *mir.ValueId, map: *const Remap) void {
    if (map.get(v.*)) |to| v.* = to;
}
fn remapMany(vals: []mir.ValueId, map: *const Remap) void {
    for (vals) |*v| remapOne(v, map);
}

fn remapOp(op: *Op, map: *const Remap) void {
    switch (op.kind) {
        .const_f64, .const_i64, .const_bool, .const_str, .var_get, .var_get_f64, .list_len, .list_contents, .list_delete_all, .ctrl_stop, .yield => {},
        .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .cast_to_str, .cast_box, .sc_str_len, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_round, .f64_sqrt, .f64_sin, .f64_cos, .f64_tan, .f64_asin, .f64_acos, .f64_atan, .f64_ln, .f64_log10, .f64_exp, .f64_pow10, .i64_to_f64, .f64_to_i64, .bool_not => remapOne(&op.a, map),
        .list_delete, .list_get, .list_get_f64 => remapOne(&op.index, map),
        .list_index_of, .list_contains => remapOne(&op.item, map),
        .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_eq, .sc_lt, .sc_gt, .sc_join, .sc_letter_of, .sc_str_contains, .sc_random, .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_eq, .f64_lt, .f64_gt, .i64_add, .i64_sub, .i64_mul, .i64_eq, .i64_lt, .i64_gt, .bool_and, .bool_or => {
            remapOne(&op.a, map);
            remapOne(&op.b, map);
        },
        .var_set, .var_set_f64, .list_push => remapOne(&op.value, map),
        .list_replace, .list_replace_f64, .list_insert => {
            remapOne(&op.index, map);
            remapOne(&op.value, map);
        },
        .host, .ext_call, .ctrl_call, .host_call => remapMany(op.args, map),
        .list_zip => remapOne(&op.len, map),
        .list_map_scalar => {
            remapOne(&op.scalar, map);
            remapOne(&op.len, map);
        },
        .ctrl_if => remapOne(&op.cond, map),
        .ctrl_repeat, .ctrl_for_each => {
            remapOne(&op.count, map);
            remapMany(op.init_args, map);
        },
        .ctrl_while, .ctrl_forever => remapMany(op.init_args, map),
        .ctrl_yield_values, .ctrl_continue => remapMany(op.values, map),
        .ctrl_return => {
            if (op.return_value) |*rv| remapOne(rv, map);
        },
    }
}

fn remapRegion(region: *Region, map: *const Remap) void {
    if (map.count() == 0) return;
    for (region.ops) |*node| {
        remapOp(&node.op, map);
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                remapRegion(op.then_region, map);
                if (op.else_region) |el| remapRegion(el, map);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => remapRegion(op.body, map),
            .ctrl_while => {
                remapRegion(op.cond_region, map);
                remapRegion(op.body_region, map);
            },
            else => {},
        }
    }
}

fn collectRedundant(region: *const Region, env: *Env, var_ranges: *const VarRanges, out: *Remap) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        if (op.kind == .f64_floor or op.kind == .f64_ceil or op.kind == .f64_round) {
            if (env.contains(op.a) and node.results.len == 1) {
                try out.put(node.results[0].id, op.a);
            }
        }
        if (inferOp(op, env, var_ranges)) |iv| {
            for (node.results) |*res| try env.put(res.id, iv);
        }
        switch (op.kind) {
            .ctrl_if => {
                var child = try env.clone();
                defer child.deinit();
                try collectRedundant(op.then_region, &child, var_ranges, out);
                if (op.else_region) |el| {
                    var child2 = try env.clone();
                    defer child2.deinit();
                    try collectRedundant(el, &child2, var_ranges, out);
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                var child = try env.clone();
                defer child.deinit();
                try collectRedundant(op.body, &child, var_ranges, out);
            },
            .ctrl_while => {
                var child = try env.clone();
                defer child.deinit();
                try collectRedundant(op.cond_region, &child, var_ranges, out);
                var child2 = try env.clone();
                defer child2.deinit();
                try collectRedundant(op.body_region, &child2, var_ranges, out);
            },
            else => {},
        }
    }
}

fn isRoundKind(kind: mir.OpKind) bool {
    return kind == .f64_floor or kind == .f64_ceil or kind == .f64_round;
}

fn removeRedundant(region: *Region, redundant: *const ValueSet) usize {
    var removed: usize = 0;
    var w: usize = 0;
    for (region.ops) |*node| {
        const drop_it = isRoundKind(node.op.kind) and node.results.len == 1 and
            redundant.contains(node.results[0].id);
        if (drop_it) {
            removed += 1;
        } else {
            region.ops[w] = node.*;
            w += 1;
        }
    }
    region.ops = region.ops[0..w];
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                removed += removeRedundant(op.then_region, redundant);
                if (op.else_region) |el| removed += removeRedundant(el, redundant);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                removed += removeRedundant(op.body, redundant);
            },
            .ctrl_while => {
                removed += removeRedundant(op.cond_region, redundant);
                removed += removeRedundant(op.body_region, redundant);
            },
            else => {},
        }
    }
    return removed;
}

fn intRangeEql(a: ?mir.IntRange, b: ?mir.IntRange) bool {
    if (a == null or b == null) return a == null and b == null;
    return a.?.min == b.?.min and a.?.max == b.?.max;
}

/// Returns the number of proven ranges / removed redundant ops (C++ `runIntRange`).
pub fn run(alloc: Allocator, module: *mir.Module) !usize {
    var count: usize = 0;
    for (module.targets) |*target| {
        var arena = std.heap.ArenaAllocator.init(alloc);
        defer arena.deinit();
        const a = arena.allocator();

        var var_ranges = VarRanges.init(a);
        for (target.variables) |*decl| {
            if (decl.facts.int_range) |r| {
                try var_ranges.put(decl.id, .{ .min = r.min, .max = r.max });
            }
        }

        const pass1 = try computeEnvs(a, target.procedures, target.scripts, &var_ranges);

        const var_store_lists = try a.alloc([]VarStore, target.procedures.len + target.scripts.len);
        for (target.procedures, 0..) |*proc, i| {
            var s: std.ArrayList(VarStore) = .empty;
            try collectVarStores(a, &proc.body, &s);
            var_store_lists[i] = try s.toOwnedSlice(a);
        }
        for (target.scripts, 0..) |*script, i| {
            var s: std.ArrayList(VarStore) = .empty;
            try collectVarStores(a, &script.body, &s);
            var_store_lists[target.procedures.len + i] = try s.toOwnedSlice(a);
        }
        const all_envs = try a.alloc(*const Env, pass1.proc_envs.len + pass1.script_envs.len);
        for (pass1.proc_envs, 0..) |*e, i| all_envs[i] = e;
        for (pass1.script_envs, 0..) |*e, i| all_envs[pass1.proc_envs.len + i] = e;

        const proven_vars = blk: {
            var list: std.ArrayList(struct { var_id: mir.VarId, iv: Interval }) = .empty;
            for (target.variables) |*decl| {
                if (decl.facts.is_cloud or decl.facts.is_monitored_slider) continue;
                const init = asExactInt(decl.initial_number) orelse continue;
                var lo = init;
                var hi = init;
                var ok = true;
                var bi: usize = 0;
                while (bi < var_store_lists.len and ok) : (bi += 1) {
                    for (var_store_lists[bi]) |store| {
                        if (store.var_id != decl.id) continue;
                        if (envGet(all_envs[bi], store.value)) |got| {
                            lo = @min(lo, got.min);
                            hi = @max(hi, got.max);
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
                if (!ok) continue;
                try list.append(a, .{ .var_id = decl.id, .iv = .{ .min = lo, .max = hi } });
            }
            break :blk try list.toOwnedSlice(a);
        };

        for (proven_vars) |pv| {
            for (target.variables) |*decl| {
                if (decl.id != pv.var_id) continue;
                const want: ?mir.IntRange = .{ .min = pv.iv.min, .max = pv.iv.max };
                const changed_range = !intRangeEql(decl.facts.int_range, want);
                if (changed_range) {
                    decl.facts.int_range = want;
                    count += 1;
                }
                const narrowed: TypeMask = if (decl.facts.type_mask.eql(TypeMask.NONE))
                    TypeMask.NUMBER_INT
                else
                    decl.facts.type_mask.intersect(TypeMask.NUMBER_INT);
                if (!narrowed.eql(TypeMask.NONE) and !narrowed.eql(decl.facts.type_mask)) {
                    decl.facts.type_mask = narrowed;
                    if (!changed_range) count += 1;
                } else if (changed_range and decl.facts.type_mask.eql(TypeMask.NONE)) {
                    decl.facts.type_mask = TypeMask.NUMBER_INT;
                }
                try var_ranges.put(pv.var_id, pv.iv);
                break;
            }
        }

        const pass2 = try computeEnvs(a, target.procedures, target.scripts, &var_ranges);
        const all_envs2 = try a.alloc(*const Env, pass2.proc_envs.len + pass2.script_envs.len);
        for (pass2.proc_envs, 0..) |*e, i| all_envs2[i] = e;
        for (pass2.script_envs, 0..) |*e, i| all_envs2[pass2.proc_envs.len + i] = e;

        const list_store_lists = try a.alloc([]ListStore, target.procedures.len + target.scripts.len);
        for (target.procedures, 0..) |*proc, i| {
            var s: std.ArrayList(ListStore) = .empty;
            try collectListStores(a, &proc.body, &s);
            list_store_lists[i] = try s.toOwnedSlice(a);
        }
        for (target.scripts, 0..) |*script, i| {
            var s: std.ArrayList(ListStore) = .empty;
            try collectListStores(a, &script.body, &s);
            list_store_lists[target.procedures.len + i] = try s.toOwnedSlice(a);
        }

        const proven_lists = blk: {
            var list: std.ArrayList(struct { list: mir.ListId, iv: Interval }) = .empty;
            for (target.lists) |*decl| {
                var inits: std.ArrayList(i64) = .empty;
                var ok = true;
                for (decl.initial_numbers) |f| {
                    if (asExactInt(f)) |i| {
                        try inits.append(a, i);
                    } else {
                        ok = false;
                        break;
                    }
                }
                if (!ok) continue;
                var lo: i64 = 0;
                var hi: i64 = 0;
                if (inits.items.len > 0) {
                    lo = inits.items[0];
                    hi = inits.items[0];
                    for (inits.items) |v| {
                        lo = @min(lo, v);
                        hi = @max(hi, v);
                    }
                }
                var bi: usize = 0;
                while (bi < list_store_lists.len and ok) : (bi += 1) {
                    for (list_store_lists[bi]) |store| {
                        if (store.list != decl.id) continue;
                        if (envGet(all_envs2[bi], store.value)) |got| {
                            lo = @min(lo, got.min);
                            hi = @max(hi, got.max);
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
                if (!ok) continue;
                lo = @min(lo, 0);
                hi = @max(hi, 0);
                try list.append(a, .{ .list = decl.id, .iv = .{ .min = lo, .max = hi } });
            }
            break :blk try list.toOwnedSlice(a);
        };

        for (proven_lists) |pl| {
            for (target.lists) |*decl| {
                if (decl.id != pl.list) continue;
                const want: ?mir.IntRange = .{ .min = pl.iv.min, .max = pl.iv.max };
                const changed = !intRangeEql(decl.facts.elem_int_range, want) or !decl.facts.dense_numeric;
                if (changed) {
                    decl.facts.elem_int_range = want;
                    decl.facts.dense_numeric = true;
                    count += 1;
                }
                break;
            }
        }

        const n_procs = target.procedures.len;
        const n_bodies = n_procs + target.scripts.len;
        for (0..n_bodies) |bi| {
            var redundant = Remap.init(a);
            const root: *Region = if (bi < n_procs) &target.procedures[bi].body else &target.scripts[bi - n_procs].body;
            var env = Env.init(a);
            try collectRedundant(root, &env, &var_ranges, &redundant);
            if (redundant.count() == 0) continue;
            var dead = ValueSet.init(a);
            var kit = redundant.keyIterator();
            while (kit.next()) |k| try dead.put(k.*, {});
            remapRegion(root, &redundant);
            count += removeRedundant(root, &dead);
        }
    }
    return count;
}

pub const runIntRange = run;
