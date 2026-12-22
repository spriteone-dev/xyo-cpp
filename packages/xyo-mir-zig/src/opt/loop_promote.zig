// xyo-mir-zig: port of packages/xyo-mir/src/opt/loop_promote.cpp.
// Promotes scalar variables read/written once per CtrlRepeat iteration into
// loop-carried SSA values (init_args / block params / CtrlContinue values /
// loop results), bracketed by a hoisted VarGetF64 load and a VarSetF64 store.
// Assumes the ../mir.zig model (Op with *Region subregions, [] slices).
const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const BlockParam = mir.BlockParam;
const EffectMask = mir.EffectMask;
const Op = mir.Op;
const OpKind = mir.OpKind;
const OpNode = mir.OpNode;
const OpResult = mir.OpResult;
const Region = mir.Region;
const SourceRef = mir.SourceRef;
const TypeMask = mir.TypeMask;
const ValType = mir.ValType;
const ValueId = mir.ValueId;
const VarId = mir.VarId;

const GetInfo = struct {
    id: ValueId,
    mask: TypeMask,
    source: ?SourceRef,
};

const PromotionPlan = struct {
    vars: []VarId,
    masks: []TypeMask,
    sources: []?SourceRef,
};

fn fresh(next: *ValueId) ValueId {
    const id = next.*;
    next.* +%= 1;
    return id;
}

fn walkRegionForMax(region: *const Region, max: *?ValueId) void {
    for (region.params) |param| {
        if (max.* == null or param.id > max.*.?) max.* = param.id;
    }
    for (region.ops) |*node| {
        for (node.results) |result| {
            if (max.* == null or result.id > max.*.?) max.* = result.id;
        }
        walkOpForMax(&node.op, max);
    }
}

fn walkOpForMax(op: *const Op, max: *?ValueId) void {
    switch (op.kind) {
        .ctrl_if => {
            walkRegionForMax(op.then_region, max);
            if (op.else_region) |else_region| walkRegionForMax(else_region, max);
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => walkRegionForMax(op.body, max),
        .ctrl_while => {
            walkRegionForMax(op.cond_region, max);
            walkRegionForMax(op.body_region, max);
        },
        else => {},
    }
}

fn maxValueId(module: *const mir.Module) ?ValueId {
    var max: ?ValueId = null;
    for (module.targets) |*target| {
        for (target.procedures) |*proc| walkRegionForMax(&proc.body, &max);
        for (target.scripts) |*script| walkRegionForMax(&script.body, &max);
    }
    return max;
}

fn regionBlocked(region: *const Region) bool {
    for (region.ops) |*node| {
        if (node.effects.intersects(EffectMask.MAY_YIELD)) return true;
        if (node.op.kind == .ext_call) return true;
        if (node.op.kind == .host and
            node.effects.intersects(EffectMask.MAY_YIELD.unionWith(EffectMask.SPAWNS_OR_STOPS)))
        {
            return true;
        }
        if (walkBlockedOp(&node.op)) return true;
    }
    return false;
}

fn walkBlockedOp(op: *const Op) bool {
    return switch (op.kind) {
        .yield, .ctrl_call, .host_call, .ext_call, .ctrl_stop, .ctrl_return => true,
        .ctrl_if => blk: {
            if (regionBlocked(op.then_region)) break :blk true;
            if (op.else_region) |else_region| {
                if (regionBlocked(else_region)) break :blk true;
            }
            break :blk false;
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => regionBlocked(op.body),
        .ctrl_while => regionBlocked(op.cond_region) or regionBlocked(op.body_region),
        else => false,
    };
}

fn subregionUsesVar(op: *const Op, variable: VarId) bool {
    return switch (op.kind) {
        .ctrl_if => blk: {
            if (regionUsesVar(op.then_region, variable)) break :blk true;
            if (op.else_region) |else_region| {
                break :blk regionUsesVar(else_region, variable);
            }
            break :blk false;
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => regionUsesVar(op.body, variable),
        .ctrl_while => regionUsesVar(op.cond_region, variable) or
            regionUsesVar(op.body_region, variable),
        else => false,
    };
}

fn regionUsesVar(region: *const Region, variable: VarId) bool {
    for (region.ops) |*node| {
        const op = &node.op;
        if ((op.kind == .var_get or op.kind == .var_get_f64) and op.var_id == variable) {
            return true;
        }
        if ((op.kind == .var_set or op.kind == .var_set_f64) and op.var_id == variable) {
            return true;
        }
        if (subregionUsesVar(op, variable)) return true;
    }
    return false;
}

fn planPromotion(allocator: Allocator, node: *const OpNode) !?PromotionPlan {
    if (node.op.kind != .ctrl_repeat) return null;
    const op = &node.op;
    const body = op.body;
    if (op.init_args.len != 0 or body.params.len != 0) return null;
    if (body.ops.len == 0) return null;
    {
        const last = &body.ops[body.ops.len - 1].op;
        const empty_terminator =
            (last.kind == .ctrl_continue or last.kind == .ctrl_yield_values) and
            last.values.len == 0;
        if (!empty_terminator) return null;
    }
    if (regionBlocked(body)) return null;

    // First VarGetF64 occurrence per variable (mask/source), set-once counts,
    // and generic (boxed) accesses, mirroring the C++ collection pass.
    var first_get = std.AutoHashMap(VarId, GetInfo).init(allocator);
    defer first_get.deinit();
    var sets = std.AutoHashMap(VarId, usize).init(allocator);
    defer sets.deinit();
    var generic_access = std.AutoHashMap(VarId, void).init(allocator);
    defer generic_access.deinit();

    for (body.ops) |*body_node| {
        const bop = &body_node.op;
        if (bop.kind == .var_get_f64) {
            if (body_node.results.len != 0) {
                const r = body_node.results[0];
                if (!first_get.contains(bop.var_id)) {
                    try first_get.put(bop.var_id, .{
                        .id = r.id,
                        .mask = r.mask,
                        .source = body_node.source,
                    });
                }
            }
        } else if (bop.kind == .var_set_f64) {
            const entry = try sets.getOrPut(bop.var_id);
            if (!entry.found_existing) entry.value_ptr.* = 0;
            entry.value_ptr.* += 1;
        } else if (bop.kind == .var_get or bop.kind == .var_set) {
            try generic_access.put(bop.var_id, {});
        }
    }

    var vars = std.ArrayList(VarId).empty;
    defer vars.deinit(allocator);
    var masks = std.ArrayList(TypeMask).empty;
    defer masks.deinit(allocator);
    var sources = std.ArrayList(?SourceRef).empty;
    defer sources.deinit(allocator);

    var get_it = first_get.iterator();
    while (get_it.next()) |entry| {
        const variable = entry.key_ptr.*;
        const set_count = sets.get(variable) orelse continue;
        if (set_count != 1) continue;
        if (generic_access.contains(variable)) continue;
        var nested = false;
        for (body.ops) |*n| {
            if (subregionUsesVar(&n.op, variable)) {
                nested = true;
                break;
            }
        }
        if (nested) continue;
        try vars.append(allocator, variable);
        try masks.append(allocator, entry.value_ptr.mask);
        try sources.append(allocator, entry.value_ptr.source);
    }
    if (vars.items.len == 0) return null;

    const order = try allocator.alloc(usize, vars.items.len);
    defer allocator.free(order);
    for (order, 0..) |*slot, i| slot.* = i;
    std.mem.sort(usize, order, vars.items, struct {
        fn lt(list: []const VarId, x: usize, y: usize) bool {
            return list[x] < list[y];
        }
    }.lt);

    var sorted_vars = std.ArrayList(VarId).empty;
    defer sorted_vars.deinit(allocator);
    var sorted_masks = std.ArrayList(TypeMask).empty;
    defer sorted_masks.deinit(allocator);
    var sorted_sources = std.ArrayList(?SourceRef).empty;
    defer sorted_sources.deinit(allocator);
    for (order) |k| {
        try sorted_vars.append(allocator, vars.items[k]);
        try sorted_masks.append(allocator, masks.items[k]);
        try sorted_sources.append(allocator, sources.items[k]);
    }
    return PromotionPlan{
        .vars = try sorted_vars.toOwnedSlice(allocator),
        .masks = try sorted_masks.toOwnedSlice(allocator),
        .sources = try sorted_sources.toOwnedSlice(allocator),
    };
}

fn remapOperands(op: *Op, sub: *const std.AutoHashMap(ValueId, ValueId)) void {
    if (sub.count() == 0) return;
    const mapOne = struct {
        fn f(map: *const std.AutoHashMap(ValueId, ValueId), v: *ValueId) void {
            if (map.get(v.*)) |mapped| v.* = mapped;
        }
    }.f;
    const mapMany = struct {
        fn f(map: *const std.AutoHashMap(ValueId, ValueId), vals: []ValueId) void {
            for (vals) |*v| {
                if (map.get(v.*)) |mapped| v.* = mapped;
            }
        }
    }.f;
    switch (op.kind) {
        .const_f64, .const_i64, .const_bool, .const_str, .var_get, .var_get_f64, .list_delete_all, .list_contents, .list_len, .ctrl_stop, .yield => {},
        .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .cast_to_str, .cast_box, .sc_str_len, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_round, .f64_sqrt, .f64_sin, .f64_cos, .f64_tan, .f64_asin, .f64_acos, .f64_atan, .f64_ln, .f64_log10, .f64_exp, .f64_pow10, .i64_to_f64, .f64_to_i64, .bool_not => mapOne(sub, &op.a),
        .list_get, .list_get_f64, .list_delete => mapOne(sub, &op.index),
        .list_index_of, .list_contains => mapOne(sub, &op.item),
        .ctrl_return => {
            if (op.return_value) |*v| mapOne(sub, v);
        },
        .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_eq, .sc_lt, .sc_gt, .sc_join, .sc_letter_of, .sc_str_contains, .sc_random, .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_eq, .f64_lt, .f64_gt, .i64_add, .i64_sub, .i64_mul, .i64_eq, .i64_lt, .i64_gt, .bool_and, .bool_or => {
            mapOne(sub, &op.a);
            mapOne(sub, &op.b);
        },
        .list_replace, .list_replace_f64 => {
            mapOne(sub, &op.index);
            mapOne(sub, &op.value);
        },
        .var_set, .var_set_f64, .list_push => mapOne(sub, &op.value),
        .list_insert => {
            mapOne(sub, &op.index);
            mapOne(sub, &op.value);
        },
        .host, .ext_call => mapMany(sub, op.args),
        .list_zip => mapOne(sub, &op.len),
        .list_map_scalar => {
            mapOne(sub, &op.scalar);
            mapOne(sub, &op.len);
        },
        .ctrl_if => mapOne(sub, &op.cond),
        .ctrl_repeat, .ctrl_for_each => {
            // Count lives in `count` (canonical, as in C++); hand-built
            // Op literals that put it in `a` are remapped there instead
            // (mirrors const_loop's effective-count fallback).
            if (op.count != 0 or op.a == 0) {
                mapOne(sub, &op.count);
            } else {
                mapOne(sub, &op.a);
            }
            mapMany(sub, op.init_args);
        },
        .ctrl_while, .ctrl_forever => mapMany(sub, op.init_args),
        .ctrl_yield_values, .ctrl_continue => mapMany(sub, op.values),
        .ctrl_call, .host_call => mapMany(sub, op.args),
    }
}

fn spliceReplace(
    allocator: Allocator,
    region: *Region,
    idx: usize,
    remove_count: usize,
    replacement: []const OpNode,
) !void {
    var list = std.ArrayList(OpNode).empty;
    defer list.deinit(allocator);
    try list.appendSlice(allocator, region.ops[0..idx]);
    try list.appendSlice(allocator, replacement);
    try list.appendSlice(allocator, region.ops[idx + remove_count ..]);
    region.ops = try list.toOwnedSlice(allocator);
}

fn tryPromoteLoopAt(
    allocator: Allocator,
    region: *Region,
    idx: usize,
    next: *ValueId,
) !?usize {
    const plan = (try planPromotion(allocator, &region.ops[idx])) orelse return null;
    defer allocator.free(plan.vars);
    defer allocator.free(plan.masks);
    defer allocator.free(plan.sources);
    const n_vars = plan.vars.len;

    // Ownership of `hoist_ids` transfers to the promoted node's
    // `init_args` below (C++ moves the vector into the op); it must NOT
    // be freed here. Freeing it left `init_args` dangling at recycled
    // arena memory, which later allocations overwrote (the verifier
    // then reported a garbage undefined SSA id such as 0xAAAAAAA2).
    const hoist_ids = try allocator.alloc(ValueId, n_vars);
    const param_ids = try allocator.alloc(ValueId, n_vars);
    defer allocator.free(param_ids);
    const result_ids = try allocator.alloc(ValueId, n_vars);
    defer allocator.free(result_ids);
    for (0..n_vars) |i| {
        hoist_ids[i] = fresh(next);
        param_ids[i] = fresh(next);
        result_ids[i] = fresh(next);
    }

    var node = region.ops[idx];
    if (node.op.kind != .ctrl_repeat) return null;

    {
        const body = node.op.body;
        node.op.init_args = hoist_ids;

        var carried = std.AutoHashMap(VarId, ValueId).init(allocator);
        defer carried.deinit();
        for (plan.vars, param_ids) |variable, param_id| {
            try carried.put(variable, param_id);
        }
        var sub = std.AutoHashMap(ValueId, ValueId).init(allocator);
        defer sub.deinit();

        var new_ops = std.ArrayList(OpNode).empty;
        defer new_ops.deinit(allocator);
        const old_ops = body.ops;
        for (old_ops) |*body_node| {
            const carried_value = carried.get(body_node.op.var_id);
            const is_carried_get = body_node.op.kind == .var_get_f64 and carried_value != null;
            const is_carried_set = body_node.op.kind == .var_set_f64 and carried_value != null;
            if (is_carried_get) {
                if (body_node.results.len != 0) {
                    try sub.put(body_node.results[0].id, carried_value.?);
                }
            } else if (is_carried_set) {
                var value = body_node.op.value;
                if (sub.get(value)) |mapped| value = mapped;
                try carried.put(body_node.op.var_id, value);
            } else {
                remapOperands(&body_node.op, &sub);
                try new_ops.append(allocator, body_node.*);
            }
        }
        if (new_ops.items.len != 0) {
            const last_op = &new_ops.items[new_ops.items.len - 1].op;
            if (last_op.kind == .ctrl_continue or last_op.kind == .ctrl_yield_values) {
                var values = std.ArrayList(ValueId).empty;
                defer values.deinit(allocator);
                try values.appendSlice(allocator, last_op.values);
                for (plan.vars) |variable| {
                    const v = carried.get(variable) orelse 0;
                    try values.append(allocator, sub.get(v) orelse v);
                }
                last_op.values = try values.toOwnedSlice(allocator);
            }
        }
        body.ops = try new_ops.toOwnedSlice(allocator);
        const params = try allocator.alloc(BlockParam, n_vars);
        for (plan.vars, 0..) |_, i| {
            params[i] = .{ .id = param_ids[i], .ty = .f64, .mask = plan.masks[i] };
        }
        body.params = params;
    }

    const new_results = try allocator.alloc(OpResult, n_vars);
    for (0..n_vars) |i| {
        new_results[i] = .{ .id = result_ids[i], .ty = .f64, .mask = plan.masks[i] };
    }
    node.results = new_results;
    if (node.op.kind == .ctrl_repeat) {
        node.effects = mir.regionEffects(node.op.body);
    }

    var splice = std.ArrayList(OpNode).empty;
    defer splice.deinit(allocator);
    try splice.ensureTotalCapacity(allocator, n_vars + 1 + n_vars);
    for (plan.vars, 0..) |variable, i| {
        var load = try OpNode.single(
            allocator,
            Op.varGetF64(variable),
            hoist_ids[i],
            .f64,
            plan.masks[i],
        );
        load.source = plan.sources[i];
        try splice.append(allocator, load);
    }
    try splice.append(allocator, node);
    for (plan.vars, 0..) |variable, i| {
        try splice.append(allocator, OpNode.makeVoid(Op.varSetF64(variable, result_ids[i])));
    }
    const replacement = try splice.toOwnedSlice(allocator);
    defer allocator.free(replacement);
    try spliceReplace(allocator, region, idx, 1, replacement);
    return n_vars;
}

fn promoteInRegion(allocator: Allocator, region: *Region, next: *ValueId) Allocator.Error!usize {
    var promoted: usize = 0;
    var i: usize = 0;
    while (i < region.ops.len) {
        if (try tryPromoteLoopAt(allocator, region, i, next)) |n_vars| {
            const loop_idx = i + n_vars;
            if (region.ops[loop_idx].op.kind == .ctrl_repeat) {
                promoted += try promoteInRegion(allocator, region.ops[loop_idx].op.body, next);
            }
            promoted += n_vars;
            i = loop_idx + 1 + n_vars;
        } else {
            promoted += try promoteInOp(allocator, &region.ops[i].op, next);
            i += 1;
        }
    }
    return promoted;
}

fn promoteInOp(allocator: Allocator, op: *Op, next: *ValueId) Allocator.Error!usize {
    return switch (op.kind) {
        .ctrl_if => blk: {
            var n = try promoteInRegion(allocator, op.then_region, next);
            if (op.else_region) |else_region| n += try promoteInRegion(allocator, else_region, next);
            break :blk n;
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try promoteInRegion(allocator, op.body, next),
        .ctrl_while => blk: {
            var n = try promoteInRegion(allocator, op.cond_region, next);
            n += try promoteInRegion(allocator, op.body_region, next);
            break :blk n;
        },
        else => 0,
    };
}

/// Promotes eligible CtrlRepeat loop variables to loop-carried SSA values.
/// Returns the number of promoted variables. In-place on `module`.
pub fn runLoopPromote(allocator: Allocator, module: *mir.Module) !usize {
    var next: ValueId = if (maxValueId(module)) |max_id| max_id +% 1 else 0;
    var promoted: usize = 0;
    for (module.targets) |*target| {
        for (target.procedures) |*proc| {
            promoted += try promoteInRegion(allocator, &proc.body, &next);
        }
        for (target.scripts) |*script| {
            promoted += try promoteInRegion(allocator, &script.body, &next);
        }
    }
    return promoted;
}
