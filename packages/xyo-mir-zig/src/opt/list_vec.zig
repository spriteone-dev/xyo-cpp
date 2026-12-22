// xyo-mir-zig: port of packages/xyo-mir/src/opt/list_vec.cpp.
// - runListVec: lifts elementwise CtrlForEach loops and affine-induction
//   CtrlRepeat loops into ListZip / ListMapScalar vector ops.
// - runFuseListNumeric: fuses ListGet(CastToNum) pairs on dense-numeric
//   lists into ListGetF64.
const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const BlockParam = mir.BlockParam;
const EffectMask = mir.EffectMask;
const ListBinOp = mir.ListBinOp;
const ListId = mir.ListId;
const Op = mir.Op;
const OpNode = mir.OpNode;
const OpResult = mir.OpResult;
const Region = mir.Region;
const TypeMask = mir.TypeMask;
const ValType = mir.ValType;
const ValueId = mir.ValueId;
const VarId = mir.VarId;

// Loops whose bodies touch any of these effects can never be vectorized.
fn forbiddenBodyEffects() EffectMask {
    return EffectMask.MAY_YIELD
        .unionWith(EffectMask.SPAWNS_OR_STOPS)
        .unionWith(EffectMask.WRITES_VAR)
        .unionWith(EffectMask.WRITES_HOST);
}

const LiftPlan = struct {
    is_zip: bool = false,
    dst: ListId = 0,
    lhs: ListId = 0,
    rhs: ListId = 0,
    src: ListId = 0,
    scalar: ValueId = 0,
    hoisted_const: ?f64 = null,
    bin_op: ListBinOp = .add,
    // True when `count` is F64 and needs an F64ToI64 conversion node.
    needs_len_conv: bool = false,
};

const BinOpInfo = struct {
    bin_op: ListBinOp,
    a: ValueId,
    b: ValueId,
};

fn mapBinop(op: *const Op) ?BinOpInfo {
    return switch (op.kind) {
        .f64_add => .{ .bin_op = .add, .a = op.a, .b = op.b },
        .f64_sub => .{ .bin_op = .sub, .a = op.a, .b = op.b },
        .f64_mul => .{ .bin_op = .mul, .a = op.a, .b = op.b },
        .f64_div => .{ .bin_op = .div, .a = op.a, .b = op.b },
        else => null,
    };
}

fn freshId(next_id: *u32) u32 {
    const id = next_id.*;
    if (next_id.* != std.math.maxInt(u32)) next_id.* += 1;
    return id;
}

fn saturatingAdd1(v: u32) u32 {
    return if (v == std.math.maxInt(u32)) v else v + 1;
}

// Recursively reject bodies with scheduler/host/var-write effects or list
// resizing ops. WRITES_LIST itself is allowed (the element store is the
// point); only ListPush/ListDelete/ListDeleteAll (and ListInsert) rejected.
fn bodyIsClean(region: *const Region) bool {
    for (region.ops) |*node| {
        if (node.effects.intersects(forbiddenBodyEffects())) return false;
        switch (node.op.kind) {
            .list_push, .list_insert, .list_delete, .list_delete_all, .yield, .ctrl_stop, .ctrl_call, .host_call, .host, .ext_call, .var_set, .var_set_f64 => return false,
            .ctrl_if => {
                if (!bodyIsClean(node.op.then_region)) return false;
                if (node.op.else_region) |else_region| {
                    if (!bodyIsClean(else_region)) return false;
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                if (!bodyIsClean(node.op.body)) return false;
            },
            .ctrl_while => {
                if (!bodyIsClean(node.op.cond_region) or !bodyIsClean(node.op.body_region)) {
                    return false;
                }
            },
            else => {},
        }
    }
    return true;
}

fn isEmptyTerminator(op: *const Op) bool {
    return (op.kind == .ctrl_continue or op.kind == .ctrl_yield_values) and
        op.values.len == 0;
}

fn isNonEmptyTerminator(op: *const Op) bool {
    return (op.kind == .ctrl_continue or op.kind == .ctrl_yield_values) and
        op.values.len != 0;
}

const IdSet = std.AutoHashMap(ValueId, void);
const TypeEnv = std.AutoHashMap(ValueId, ValType);
const ConstVals = std.AutoHashMap(ValueId, f64);

// Strict shape check used by both patterns: every statement must be part of
// the recognized pattern.
fn stmtAllowedForLift(
    node: *const OpNode,
    variable: VarId,
    varget_any: *const IdSet,
    f64_vals: *const IdSet,
    allow_const: bool,
    allow_var_set: bool,
) bool {
    const op = &node.op;
    return switch (op.kind) {
        .var_get_f64, .var_get => op.var_id == variable,
        .cast_to_num, .cast_to_num_or_nan => varget_any.contains(op.a),
        .f64_to_i64 => f64_vals.contains(op.a),
        .list_get_f64, .list_replace_f64 => true,
        .var_set, .var_set_f64 => allow_var_set and op.var_id == variable,
        .const_f64 => allow_const,
        else => mapBinop(op) != null,
    };
}

fn envGet(env: *const TypeEnv, id: ValueId) ?ValType {
    return env.get(id);
}

const LoadInfo = struct { result: ValueId, list: ListId };
const StoreInfo = struct { list: ListId, index: ValueId, value: ValueId };
const BinopInfo = struct { result: ValueId, bin_op: ListBinOp, a: ValueId, b: ValueId };

fn stmtEndOf(body: *const Region) ?usize {
    var stmt_end = body.ops.len;
    if (isEmptyTerminator(&body.ops[body.ops.len - 1].op)) {
        stmt_end = body.ops.len - 1;
    } else if (isNonEmptyTerminator(&body.ops[body.ops.len - 1].op)) {
        return null;
    }
    if (stmt_end == 0) return null;
    return stmt_end;
}

// Try to recognize a vectorizable CtrlForEach body. `env` maps every SSA
// value defined before the loop to its ValType.
fn tryLift(
    allocator: Allocator,
    variable: VarId,
    count: ValueId,
    body: *const Region,
    loop_results_empty: bool,
    env: *const TypeEnv,
) !?LiftPlan {
    if (body.params.len != 0 or !loop_results_empty) return null;
    if (body.ops.len == 0) return null;
    if (!bodyIsClean(body)) return null;

    const stmt_end = stmtEndOf(body) orelse return null;
    const stmts = body.ops[0..stmt_end];

    var def_op = std.AutoHashMap(ValueId, usize).init(allocator);
    defer def_op.deinit();
    for (stmts, 0..) |*node, i| {
        for (node.results) |result| {
            const entry = try def_op.getOrPut(result.id);
            if (entry.found_existing) return null;
            entry.value_ptr.* = i;
        }
    }

    var f64_vals = IdSet.init(allocator);
    defer f64_vals.deinit();
    var varget_any = IdSet.init(allocator);
    defer varget_any.deinit();
    for (stmts) |*node| {
        if (node.op.kind == .var_get_f64 and node.op.var_id == variable) {
            for (node.results) |r| try f64_vals.put(r.id, {});
        } else if (node.op.kind == .var_get and node.op.var_id == variable) {
            for (node.results) |r| try varget_any.put(r.id, {});
        }
    }
    for (stmts) |*node| {
        if ((node.op.kind == .cast_to_num or node.op.kind == .cast_to_num_or_nan) and
            varget_any.contains(node.op.a))
        {
            for (node.results) |r| try f64_vals.put(r.id, {});
        }
    }
    var idx_vals = IdSet.init(allocator);
    defer idx_vals.deinit();
    for (stmts) |*node| {
        if (node.op.kind == .f64_to_i64 and f64_vals.contains(node.op.a)) {
            for (node.results) |r| try idx_vals.put(r.id, {});
        }
    }
    if (idx_vals.count() == 0) return null;

    var loads = std.ArrayList(LoadInfo).empty;
    defer loads.deinit(allocator);
    var stores = std.ArrayList(StoreInfo).empty;
    defer stores.deinit(allocator);
    var binops = std.ArrayList(BinopInfo).empty;
    defer binops.deinit(allocator);
    var scalar_const_defs = std.AutoHashMap(ValueId, f64).init(allocator);
    defer scalar_const_defs.deinit();
    for (stmts) |*node| {
        if (node.op.kind == .list_get_f64) {
            if (node.results.len != 1 or node.results[0].ty != .f64) return null;
            try loads.append(allocator, .{ .result = node.results[0].id, .list = node.op.list });
        } else if (node.op.kind == .list_replace_f64) {
            try stores.append(allocator, .{
                .list = node.op.list,
                .index = node.op.index,
                .value = node.op.value,
            });
        } else if (mapBinop(&node.op)) |bop| {
            if (node.results.len != 1 or node.results[0].ty != .f64) return null;
            try binops.append(allocator, .{
                .result = node.results[0].id,
                .bin_op = bop.bin_op,
                .a = bop.a,
                .b = bop.b,
            });
        } else if (node.op.kind == .const_f64) {
            if (node.results.len == 1) {
                try scalar_const_defs.put(node.results[0].id, node.op.f64_value);
            }
        }
    }

    for (stmts) |*node| {
        if (node.op.kind == .list_get_f64 or node.op.kind == .list_replace_f64) {
            if (!idx_vals.contains(node.op.index)) return null;
        }
    }

    if (stores.items.len != 1 or binops.items.len != 1) return null;
    const dst = stores.items[0].list;
    const stored_val = stores.items[0].value;
    const binop_res = binops.items[0].result;
    const binop = binops.items[0].bin_op;
    const bin_a = binops.items[0].a;
    const bin_b = binops.items[0].b;
    if (stored_val != binop_res) return null;

    const needs_len_conv = switch (envGet(env, count) orelse return null) {
        .i64 => false,
        .f64 => true,
        else => return null,
    };

    var load_list = std.AutoHashMap(ValueId, ListId).init(allocator);
    defer load_list.deinit();
    for (loads.items) |ld| try load_list.put(ld.result, ld.list);

    if (loads.items.len == 2) {
        const lhs = load_list.get(bin_a) orelse return null;
        const rhs = load_list.get(bin_b) orelse return null;
        for (stmts) |*node| {
            if (!stmtAllowedForLift(node, variable, &varget_any, &f64_vals, false, false)) {
                return null;
            }
        }
        return LiftPlan{
            .is_zip = true,
            .dst = dst,
            .lhs = lhs,
            .rhs = rhs,
            .bin_op = binop,
            .needs_len_conv = needs_len_conv,
        };
    }
    if (loads.items.len == 1) {
        const loaded = loads.items[0].result;
        const src = loads.items[0].list;
        var scalar: ValueId = 0;
        if (bin_a == loaded) {
            scalar = bin_b;
        } else if (bin_b == loaded) {
            scalar = bin_a;
        } else {
            return null;
        }
        const scalar_on_left = bin_a != loaded;
        if ((binop == .sub or binop == .div) and scalar_on_left) return null;

        var hoisted_const: ?f64 = null;
        if (scalar_const_defs.get(scalar)) |c| {
            hoisted_const = c;
        } else {
            if (def_op.contains(scalar)) return null;
            if (envGet(env, scalar) != .f64) return null;
        }
        if (f64_vals.contains(scalar) or idx_vals.contains(scalar) or
            load_list.contains(scalar))
        {
            return null;
        }
        for (stmts) |*node| {
            if (!stmtAllowedForLift(node, variable, &varget_any, &f64_vals, true, false)) {
                return null;
            }
        }
        var const_it = scalar_const_defs.iterator();
        while (const_it.next()) |entry| {
            const expected: ?ValueId = if (hoisted_const != null) scalar else null;
            const actual: ?ValueId = entry.key_ptr.*;
            if (actual != expected) return null;
        }
        return LiftPlan{
            .is_zip = false,
            .dst = dst,
            .src = src,
            .scalar = scalar,
            .hoisted_const = hoisted_const,
            .bin_op = binop,
            .needs_len_conv = needs_len_conv,
        };
    }

    return null;
}

// Try to recognize a vectorizable CtrlRepeat with an affine induction
// variable. `init_one` is the ValueId holding 1.0 from the preceding VarSet.
// `outer_consts` holds ConstF64 values defined before the loop.
fn tryLiftRepeat(
    allocator: Allocator,
    variable: VarId,
    count: ValueId,
    body: *const Region,
    loop_results_empty: bool,
    init_one: ValueId,
    env: *const TypeEnv,
    outer_consts: *const ConstVals,
) !?LiftPlan {
    if (body.params.len != 0 or !loop_results_empty) return null;
    if (body.ops.len == 0) return null;

    const stmt_end = stmtEndOf(body) orelse return null;
    const stmts = body.ops[0..stmt_end];

    for (stmts) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if, .ctrl_repeat, .ctrl_for_each, .ctrl_while, .ctrl_forever, .yield, .ctrl_stop, .ctrl_call, .host_call, .host, .ext_call, .list_push, .list_insert, .list_delete, .list_delete_all, .ctrl_continue, .ctrl_yield_values, .list_get, .list_replace => return null,
            .var_set, .var_set_f64 => {
                if (op.var_id != variable) return null;
            },
            .var_get, .var_get_f64 => {
                if (op.var_id != variable) return null;
            },
            else => {},
        }
    }

    var def_op = std.AutoHashMap(ValueId, usize).init(allocator);
    defer def_op.deinit();
    for (stmts, 0..) |*node, i| {
        for (node.results) |result| {
            const entry = try def_op.getOrPut(result.id);
            if (entry.found_existing) return null;
            entry.value_ptr.* = i;
        }
    }

    var f64_vals = IdSet.init(allocator);
    defer f64_vals.deinit();
    var varget_any = IdSet.init(allocator);
    defer varget_any.deinit();
    for (stmts) |*node| {
        if (node.op.kind == .var_get_f64 and node.op.var_id == variable) {
            for (node.results) |r| try f64_vals.put(r.id, {});
        } else if (node.op.kind == .var_get and node.op.var_id == variable) {
            for (node.results) |r| try varget_any.put(r.id, {});
        }
    }
    for (stmts) |*node| {
        if ((node.op.kind == .cast_to_num or node.op.kind == .cast_to_num_or_nan) and
            varget_any.contains(node.op.a))
        {
            for (node.results) |r| try f64_vals.put(r.id, {});
        }
    }
    var idx_vals = IdSet.init(allocator);
    defer idx_vals.deinit();
    for (stmts) |*node| {
        if (node.op.kind == .f64_to_i64 and f64_vals.contains(node.op.a)) {
            for (node.results) |r| try idx_vals.put(r.id, {});
        }
    }
    if (idx_vals.count() == 0) return null;

    var loads = std.ArrayList(LoadInfo).empty;
    defer loads.deinit(allocator);
    var stores = std.ArrayList(StoreInfo).empty;
    defer stores.deinit(allocator);
    var binop_cands = std.ArrayList(BinopInfo).empty;
    defer binop_cands.deinit(allocator);
    var const_defs = std.AutoHashMap(ValueId, f64).init(allocator);
    defer const_defs.deinit();
    var incr_sets = std.ArrayList(ValueId).empty;
    defer incr_sets.deinit(allocator);
    for (stmts) |*node| {
        if (node.op.kind == .list_get_f64) {
            if (node.results.len != 1 or node.results[0].ty != .f64) return null;
            try loads.append(allocator, .{ .result = node.results[0].id, .list = node.op.list });
        } else if (node.op.kind == .list_replace_f64) {
            try stores.append(allocator, .{
                .list = node.op.list,
                .index = node.op.index,
                .value = node.op.value,
            });
        } else if ((node.op.kind == .var_set or node.op.kind == .var_set_f64) and
            node.op.var_id == variable)
        {
            try incr_sets.append(allocator, node.op.value);
        } else if (mapBinop(&node.op)) |bop| {
            if (node.results.len != 1 or node.results[0].ty != .f64) return null;
            try binop_cands.append(allocator, .{
                .result = node.results[0].id,
                .bin_op = bop.bin_op,
                .a = bop.a,
                .b = bop.b,
            });
        } else if (node.op.kind == .const_f64) {
            if (node.results.len == 1) {
                try const_defs.put(node.results[0].id, node.op.f64_value);
            }
        }
    }

    if (incr_sets.items.len != 1) return null;
    const incr_val = incr_sets.items[0];
    const incr_def_idx = def_op.get(incr_val) orelse return null;
    const incr_def_op = &stmts[incr_def_idx].op;
    if (incr_def_op.kind != .f64_add) return null;
    const incr_a = incr_def_op.a;
    const incr_b = incr_def_op.b;
    var one_side: ValueId = 0;
    if (f64_vals.contains(incr_a)) {
        one_side = incr_b;
    } else if (f64_vals.contains(incr_b)) {
        one_side = incr_a;
    } else {
        return null;
    }
    const one_is_init = one_side == init_one;
    var one_is_body_const = false;
    if (const_defs.get(one_side)) |c| one_is_body_const = c == 1.0;
    var one_is_outer_const = false;
    if (outer_consts.get(one_side)) |c| one_is_outer_const = c == 1.0;
    if (!one_is_init and !one_is_body_const and !one_is_outer_const) return null;

    var binops = std.ArrayList(BinopInfo).empty;
    defer binops.deinit(allocator);
    for (binop_cands.items) |cand| {
        if (cand.result == incr_val) continue;
        try binops.append(allocator, cand);
    }

    for (stmts) |*node| {
        if (node.op.kind == .list_get_f64 or node.op.kind == .list_replace_f64) {
            if (!idx_vals.contains(node.op.index)) return null;
        }
    }

    if (stores.items.len != 1 or binops.items.len != 1) return null;
    const dst = stores.items[0].list;
    const stored_val = stores.items[0].value;
    const binop_res = binops.items[0].result;
    const binop = binops.items[0].bin_op;
    const bin_a = binops.items[0].a;
    const bin_b = binops.items[0].b;
    if (stored_val != binop_res) return null;

    const needs_len_conv = switch (envGet(env, count) orelse return null) {
        .i64 => false,
        .f64 => true,
        else => return null,
    };

    var load_list = std.AutoHashMap(ValueId, ListId).init(allocator);
    defer load_list.deinit();
    for (loads.items) |ld| try load_list.put(ld.result, ld.list);

    if (loads.items.len == 2) {
        const lhs = load_list.get(bin_a) orelse return null;
        const rhs = load_list.get(bin_b) orelse return null;
        for (stmts) |*node| {
            if (!stmtAllowedForLift(node, variable, &varget_any, &f64_vals, true, true)) {
                return null;
            }
        }
        var const_it = const_defs.iterator();
        while (const_it.next()) |entry| {
            if (entry.key_ptr.* == one_side and entry.value_ptr.* == 1.0) continue;
            return null;
        }
        return LiftPlan{
            .is_zip = true,
            .dst = dst,
            .lhs = lhs,
            .rhs = rhs,
            .bin_op = binop,
            .needs_len_conv = needs_len_conv,
        };
    }
    if (loads.items.len == 1) {
        const loaded = loads.items[0].result;
        const src = loads.items[0].list;
        var scalar: ValueId = 0;
        if (bin_a == loaded) {
            scalar = bin_b;
        } else if (bin_b == loaded) {
            scalar = bin_a;
        } else {
            return null;
        }
        const scalar_on_left = bin_a != loaded;
        if ((binop == .sub or binop == .div) and scalar_on_left) return null;
        if (scalar == incr_val or f64_vals.contains(scalar) or idx_vals.contains(scalar)) {
            return null;
        }
        var hoisted_const: ?f64 = null;
        if (const_defs.get(scalar)) |c| {
            hoisted_const = c;
        } else {
            if (def_op.contains(scalar)) return null;
            if (envGet(env, scalar) != .f64) return null;
        }
        if (load_list.contains(scalar)) return null;
        for (stmts) |*node| {
            if (!stmtAllowedForLift(node, variable, &varget_any, &f64_vals, true, true)) {
                return null;
            }
        }
        var const_it = const_defs.iterator();
        while (const_it.next()) |entry| {
            const is_scalar = hoisted_const != null and entry.key_ptr.* == scalar;
            const is_one = entry.key_ptr.* == one_side;
            if (!is_scalar and !is_one) return null;
        }
        return LiftPlan{
            .is_zip = false,
            .dst = dst,
            .src = src,
            .scalar = scalar,
            .hoisted_const = hoisted_const,
            .bin_op = binop,
            .needs_len_conv = needs_len_conv,
        };
    }

    return null;
}

fn maxDefinedInRegion(region: *const Region, max: *u32) void {
    for (region.params) |param| {
        if (param.id > max.*) max.* = param.id;
    }
    for (region.ops) |*node| {
        for (node.results) |result| {
            if (result.id > max.*) max.* = result.id;
        }
        switch (node.op.kind) {
            .ctrl_if => {
                maxDefinedInRegion(node.op.then_region, max);
                if (node.op.else_region) |else_region| maxDefinedInRegion(else_region, max);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => maxDefinedInRegion(node.op.body, max),
            .ctrl_while => {
                maxDefinedInRegion(node.op.cond_region, max);
                maxDefinedInRegion(node.op.body_region, max);
            },
            else => {},
        }
    }
}

fn emitLiftReplacement(
    allocator: Allocator,
    plan: LiftPlan,
    count: ValueId,
    env: *TypeEnv,
    const_vals: *ConstVals,
    next_id: *u32,
) ![]OpNode {
    var replacement = std.ArrayList(OpNode).empty;
    errdefer replacement.deinit(allocator);
    var len_id = count;
    if (plan.needs_len_conv) {
        const id = freshId(next_id);
        try replacement.append(
            allocator,
            try OpNode.single(allocator, Op.f64ToI64(count), id, .i64, TypeMask.NUMBER_INT),
        );
        try env.put(id, .i64);
        len_id = id;
    }
    if (plan.is_zip) {
        try replacement.append(
            allocator,
            OpNode.makeVoid(Op.listZip(plan.dst, plan.lhs, plan.rhs, plan.bin_op, len_id)),
        );
    } else {
        var scalar_id = plan.scalar;
        if (plan.hoisted_const) |c| {
            const id = freshId(next_id);
            try replacement.append(
                allocator,
                try OpNode.single(allocator, Op.constF64(c), id, .f64, TypeMask.fromF64(c)),
            );
            try env.put(id, .f64);
            try const_vals.put(id, c);
            scalar_id = id;
        }
        try replacement.append(
            allocator,
            OpNode.makeVoid(Op.listMapScalar(plan.dst, plan.src, scalar_id, plan.bin_op, len_id)),
        );
    }
    return replacement.toOwnedSlice(allocator);
}

fn spliceReplace(
    allocator: Allocator,
    ops: *[]OpNode,
    pos: usize,
    replacement: []const OpNode,
) !void {
    var list = std.ArrayList(OpNode).empty;
    defer list.deinit(allocator);
    try list.appendSlice(allocator, ops.*[0..pos]);
    try list.appendSlice(allocator, replacement);
    try list.appendSlice(allocator, ops.*[pos + 1 ..]);
    ops.* = try list.toOwnedSlice(allocator);
}

fn cloneTypeEnv(allocator: Allocator, src: *const TypeEnv) !TypeEnv {
    var map = TypeEnv.init(allocator);
    errdefer map.deinit();
    var it = src.iterator();
    while (it.next()) |entry| try map.put(entry.key_ptr.*, entry.value_ptr.*);
    return map;
}

fn cloneConstVals(allocator: Allocator, src: *const ConstVals) !ConstVals {
    var map = ConstVals.init(allocator);
    errdefer map.deinit();
    var it = src.iterator();
    while (it.next()) |entry| try map.put(entry.key_ptr.*, entry.value_ptr.*);
    return map;
}

const RepeatPlan = struct {
    plan: LiftPlan,
    count: ValueId,
    var_id: VarId,
    init_is_f64: bool,
    one_id: ValueId,
};

fn processRegion(
    allocator: Allocator,
    region: *Region,
    env: *TypeEnv,
    const_vals: *ConstVals,
    next_id: *u32,
    lifted: *usize,
) Allocator.Error!void {
    for (region.params) |param| try env.put(param.id, param.ty);
    var i: usize = 0;
    while (i < region.ops.len) {
        // Attempt lift for empty-carry CtrlForEach.
        var plan: ?LiftPlan = null;
        var foreach_count: ValueId = 0;
        {
            const op = &region.ops[i].op;
            if (op.kind == .ctrl_for_each and op.init_args.len == 0) {
                const empty = region.ops[i].results.len == 0;
                plan = try tryLift(allocator, op.var_id, op.count, op.body, empty, env);
                if (plan != null) foreach_count = op.count;
            }
        }
        if (plan) |p| {
            const replacement = try emitLiftReplacement(allocator, p, foreach_count, env, const_vals, next_id);
            defer allocator.free(replacement);
            const n_new = replacement.len;
            try spliceReplace(allocator, &region.ops, i, replacement);
            lifted.* += 1;
            i += n_new;
            continue;
        }

        // Attempt affine-induction lift for CtrlRepeat preceded by `i = 1.0`.
        var repeat_plan: ?RepeatPlan = null;
        {
            const op = &region.ops[i].op;
            if (op.kind == .ctrl_repeat and op.init_args.len == 0 and i > 0 and
                region.ops[i].results.len == 0)
            {
                const prev = &region.ops[i - 1].op;
                if (prev.kind == .var_set or prev.kind == .var_set_f64) {
                    const is_f64 = prev.kind == .var_set_f64;
                    if (const_vals.get(prev.value)) |c| {
                        if (c == 1.0) {
                            if (try tryLiftRepeat(
                                allocator,
                                prev.var_id,
                                op.count,
                                op.body,
                                true,
                                prev.value,
                                env,
                                const_vals,
                            )) |lift| {
                                repeat_plan = .{
                                    .plan = lift,
                                    .count = op.count,
                                    .var_id = prev.var_id,
                                    .init_is_f64 = is_f64,
                                    .one_id = prev.value,
                                };
                            }
                        }
                    }
                }
            }
        }
        if (repeat_plan) |rp| {
            const count_ty = envGet(env, rp.count);
            var replacement_list = std.ArrayList(OpNode).empty;
            defer replacement_list.deinit(allocator);
            const base = try emitLiftReplacement(allocator, rp.plan, rp.count, env, const_vals, next_id);
            defer allocator.free(base);
            try replacement_list.appendSlice(allocator, base);
            const push_var_set = struct {
                fn f(allocator_: Allocator, list: *std.ArrayList(OpNode), variable: VarId, init_is_f64: bool, final_id: ValueId) !void {
                    if (init_is_f64) {
                        try list.append(allocator_, OpNode.makeVoid(Op.varSetF64(variable, final_id)));
                    } else {
                        try list.append(allocator_, OpNode.makeVoid(Op.varSet(variable, final_id)));
                    }
                }
            }.f;
            if (count_ty == .f64) {
                const final_id = freshId(next_id);
                try replacement_list.append(
                    allocator,
                    try OpNode.single(allocator, Op.f64Add(rp.count, rp.one_id), final_id, .f64, TypeMask.NUMBER_REAL),
                );
                try env.put(final_id, .f64);
                try push_var_set(allocator, &replacement_list, rp.var_id, rp.init_is_f64, final_id);
            } else if (count_ty == .i64) {
                const tmp_id = freshId(next_id);
                try replacement_list.append(
                    allocator,
                    try OpNode.single(allocator, Op.i64ToF64(rp.count), tmp_id, .f64, TypeMask.NUMBER_REAL),
                );
                try env.put(tmp_id, .f64);
                const final_id = freshId(next_id);
                try replacement_list.append(
                    allocator,
                    try OpNode.single(allocator, Op.f64Add(tmp_id, rp.one_id), final_id, .f64, TypeMask.NUMBER_REAL),
                );
                try env.put(final_id, .f64);
                try push_var_set(allocator, &replacement_list, rp.var_id, rp.init_is_f64, final_id);
            }
            const replacement = try replacement_list.toOwnedSlice(allocator);
            defer allocator.free(replacement);
            const n_new = replacement.len;
            try spliceReplace(allocator, &region.ops, i, replacement);
            lifted.* += 1;
            i += n_new;
            continue;
        }

        // Recurse into nested regions (child defs never escape).
        {
            const op = &region.ops[i].op;
            switch (op.kind) {
                .ctrl_if => {
                    var child = try cloneTypeEnv(allocator, env);
                    defer child.deinit();
                    var child_consts = try cloneConstVals(allocator, const_vals);
                    defer child_consts.deinit();
                    try processRegion(allocator, op.then_region, &child, &child_consts, next_id, lifted);
                    if (op.else_region) |else_region| {
                        var child2 = try cloneTypeEnv(allocator, env);
                        defer child2.deinit();
                        var child_consts2 = try cloneConstVals(allocator, const_vals);
                        defer child_consts2.deinit();
                        try processRegion(allocator, else_region, &child2, &child_consts2, next_id, lifted);
                    }
                },
                .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                    var child = try cloneTypeEnv(allocator, env);
                    defer child.deinit();
                    var child_consts = try cloneConstVals(allocator, const_vals);
                    defer child_consts.deinit();
                    try processRegion(allocator, op.body, &child, &child_consts, next_id, lifted);
                },
                .ctrl_while => {
                    var child = try cloneTypeEnv(allocator, env);
                    defer child.deinit();
                    var child_consts = try cloneConstVals(allocator, const_vals);
                    defer child_consts.deinit();
                    try processRegion(allocator, op.cond_region, &child, &child_consts, next_id, lifted);
                    var child2 = try cloneTypeEnv(allocator, env);
                    defer child2.deinit();
                    var child_consts2 = try cloneConstVals(allocator, const_vals);
                    defer child_consts2.deinit();
                    try processRegion(allocator, op.body_region, &child2, &child_consts2, next_id, lifted);
                },
                else => {},
            }
        }
        // Record defs (and constant values) for subsequent induction checks.
        const op_kind = region.ops[i].op.kind;
        const f64_value = region.ops[i].op.f64_value;
        const results = region.ops[i].results;
        for (results) |result| try env.put(result.id, result.ty);
        if (op_kind == .const_f64 and results.len == 1) {
            try const_vals.put(results[0].id, f64_value);
        }
        i += 1;
    }
}

/// Semantic list vectorization. Returns the number of lifted loops and
/// records the "list_vec" feature when at least one loop is lifted.
pub fn runListVec(allocator: Allocator, module: *mir.Module) !usize {
    var lifted: usize = 0;
    for (module.targets) |*target| {
        for (target.procedures) |*proc| {
            var max: u32 = 0;
            for (proc.params) |param| {
                if (param.id > max) max = param.id;
            }
            maxDefinedInRegion(&proc.body, &max);
            var next_id = saturatingAdd1(max);
            var env = TypeEnv.init(allocator);
            defer env.deinit();
            for (proc.params) |param| try env.put(param.id, param.ty);
            var const_vals = ConstVals.init(allocator);
            defer const_vals.deinit();
            try processRegion(allocator, &proc.body, &env, &const_vals, &next_id, &lifted);
        }
        for (target.scripts) |*script| {
            var max: u32 = 0;
            maxDefinedInRegion(&script.body, &max);
            var next_id = saturatingAdd1(max);
            var env = TypeEnv.init(allocator);
            defer env.deinit();
            var const_vals = ConstVals.init(allocator);
            defer const_vals.deinit();
            try processRegion(allocator, &script.body, &env, &const_vals, &next_id, &lifted);
        }
    }
    if (lifted > 0) try module.addFeature(allocator, "list_vec");
    return lifted;
}

fn countOperandUses(
    allocator: Allocator,
    op: *const Op,
    uses: *std.AutoHashMap(ValueId, usize),
) !void {
    const operands = try mir.opDirectUses(allocator, op);
    defer allocator.free(operands);
    for (operands) |v| {
        const entry = try uses.getOrPut(v);
        if (!entry.found_existing) entry.value_ptr.* = 0;
        entry.value_ptr.* += 1;
    }
}

fn collectTypesRecursive(region: *const Region, env: *TypeEnv) Allocator.Error!void {
    for (region.params) |param| try env.put(param.id, param.ty);
    for (region.ops) |*node| {
        for (node.results) |result| try env.put(result.id, result.ty);
        switch (node.op.kind) {
            .ctrl_if => {
                try collectTypesRecursive(node.op.then_region, env);
                if (node.op.else_region) |else_region| try collectTypesRecursive(else_region, env);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectTypesRecursive(node.op.body, env),
            .ctrl_while => {
                try collectTypesRecursive(node.op.cond_region, env);
                try collectTypesRecursive(node.op.body_region, env);
            },
            else => {},
        }
    }
}

fn collectUsesRecursive(
    allocator: Allocator,
    region: *const Region,
    uses: *std.AutoHashMap(ValueId, usize),
) Allocator.Error!void {
    for (region.ops) |*node| {
        try countOperandUses(allocator, &node.op, uses);
        switch (node.op.kind) {
            .ctrl_if => {
                try collectUsesRecursive(allocator, node.op.then_region, uses);
                if (node.op.else_region) |else_region| {
                    try collectUsesRecursive(allocator, else_region, uses);
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectUsesRecursive(allocator, node.op.body, uses),
            .ctrl_while => {
                try collectUsesRecursive(allocator, node.op.cond_region, uses);
                try collectUsesRecursive(allocator, node.op.body_region, uses);
            },
            else => {},
        }
    }
}

fn fuseRegion(
    allocator: Allocator,
    region: *Region,
    dense: *const std.AutoHashMap(ListId, void),
    env: *const TypeEnv,
    global_uses: *const std.AutoHashMap(ValueId, usize),
    fused: *usize,
) Allocator.Error!void {
    var i: usize = 0;
    while (i < region.ops.len) {
        // Recurse first so nested pairs fuse even if the outer scan removes siblings.
        {
            const op = &region.ops[i].op;
            switch (op.kind) {
                .ctrl_if => {
                    try fuseRegion(allocator, op.then_region, dense, env, global_uses, fused);
                    if (op.else_region) |else_region| {
                        try fuseRegion(allocator, else_region, dense, env, global_uses, fused);
                    }
                },
                .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try fuseRegion(allocator, op.body, dense, env, global_uses, fused),
                .ctrl_while => {
                    try fuseRegion(allocator, op.cond_region, dense, env, global_uses, fused);
                    try fuseRegion(allocator, op.body_region, dense, env, global_uses, fused);
                },
                else => {},
            }
        }
        var cand_list: ?ListId = null;
        var cand_index: ValueId = 0;
        var get_id: ValueId = 0;
        {
            const op = &region.ops[i].op;
            if (op.kind == .list_get and dense.contains(op.list) and
                envGet(env, op.index) == .i64 and region.ops[i].results.len == 1)
            {
                cand_list = op.list;
                cand_index = op.index;
                get_id = region.ops[i].results[0].id;
            }
        }
        if (cand_list) |cand| {
            const use_count = global_uses.get(get_id) orelse 0;
            if (use_count == 1) {
                var cast_pos: ?usize = null;
                for (region.ops, 0..) |*node, j| {
                    if (j == i) continue;
                    if (node.op.kind == .cast_to_num and node.op.a == get_id and
                        node.results.len == 1 and node.results[0].ty == .f64)
                    {
                        cast_pos = j;
                        break;
                    }
                }
                if (cast_pos) |j| {
                    const cast_results = region.ops[j].results;
                    const cast_source = region.ops[j].source;
                    const new_op = Op.listGetF64(cand, cand_index);
                    region.ops[j] = .{
                        .op = new_op,
                        .results = cast_results,
                        .effects = new_op.defaultEffects(),
                        .source = cast_source,
                    };
                    var list = std.ArrayList(OpNode).empty;
                    defer list.deinit(allocator);
                    try list.appendSlice(allocator, region.ops[0..i]);
                    try list.appendSlice(allocator, region.ops[i + 1 ..]);
                    region.ops = try list.toOwnedSlice(allocator);
                    fused.* += 1;
                    continue;
                }
            }
        }
        i += 1;
    }
}

/// Fuse ListGet + CastToNum into ListGetF64 for dense numeric lists.
/// Returns the number of fused pairs.
pub fn runFuseListNumeric(allocator: Allocator, module: *mir.Module) !usize {
    var fused: usize = 0;
    for (module.targets) |*target| {
        var dense = std.AutoHashMap(ListId, void).init(allocator);
        defer dense.deinit();
        for (target.lists) |*list| {
            if (list.facts.dense_numeric) try dense.put(list.id, {});
        }
        if (dense.count() == 0) continue;
        for (target.procedures) |*proc| {
            var env = TypeEnv.init(allocator);
            defer env.deinit();
            for (proc.params) |param| try env.put(param.id, param.ty);
            try collectTypesRecursive(&proc.body, &env);
            var uses = std.AutoHashMap(ValueId, usize).init(allocator);
            defer uses.deinit();
            try collectUsesRecursive(allocator, &proc.body, &uses);
            try fuseRegion(allocator, &proc.body, &dense, &env, &uses, &fused);
        }
        for (target.scripts) |*script| {
            var env = TypeEnv.init(allocator);
            defer env.deinit();
            try collectTypesRecursive(&script.body, &env);
            var uses = std.AutoHashMap(ValueId, usize).init(allocator);
            defer uses.deinit();
            try collectUsesRecursive(allocator, &script.body, &uses);
            try fuseRegion(allocator, &script.body, &dense, &env, &uses, &fused);
        }
    }
    return fused;
}
