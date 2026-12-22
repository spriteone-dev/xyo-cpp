//! Forward TypeMask refinement.
//! Port of packages/xyo-mir/src/opt/type_flow.cpp.
//! Core schema as in proc_summary.zig, plus
//! `mir.hostOpResultType(host_op) -> ?struct{ ty: ValType, mask: TypeMask }`.

const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const Region = mir.Region;
const Op = mir.Op;
const TypeMask = mir.TypeMask;

const Env = std.AutoHashMap(mir.ValueId, TypeMask);
const VarStores = std.AutoHashMap(mir.VarId, TypeMask);

fn inferredMask(op: *const Op, env: *const Env) ?TypeMask {
    return switch (op.kind) {
        .const_f64 => TypeMask.fromF64(op.f64_value),
        .const_i64 => blk: {
            if (op.i64_value == 0) break :blk TypeMask.NUMBER_ZERO;
            if (op.i64_value > 0) break :blk TypeMask.NUMBER_POS_INT;
            break :blk TypeMask.NUMBER_NEG_INT;
        },
        .const_bool => TypeMask.BOOLEAN,
        .const_str => TypeMask.STRING,
        .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_round, .f64_sqrt, .f64_sin, .f64_cos, .f64_tan, .f64_asin, .f64_acos, .f64_atan, .f64_ln, .f64_log10, .f64_exp, .f64_pow10 => TypeMask.NUMBER_OR_NAN,
        .f64_eq, .f64_lt, .f64_gt, .i64_eq, .i64_lt, .i64_gt, .bool_not, .bool_and, .bool_or, .cast_to_bool, .sc_str_contains, .list_contains => TypeMask.BOOLEAN,
        .i64_add, .i64_sub, .i64_mul, .i64_to_f64, .f64_to_i64 => TypeMask.NUMBER_INT,
        .cast_to_num => TypeMask.NUMBER,
        .cast_to_num_or_nan => TypeMask.NUMBER_OR_NAN,
        .cast_to_str, .list_contents => TypeMask.STRING,
        .sc_str_len, .list_index_of => TypeMask.NUMBER_WHOLE,
        .sc_random => TypeMask.NUMBER_REAL,
        .host => blk: {
            if (mir.hostOpResultType(op.host_op)) |rt| break :blk rt.mask;
            break :blk null;
        },
        .cast_box => env.get(op.a),
        else => null,
    };
}

fn processRegion(region: *Region, env: *Env, var_stores: *VarStores, count: *usize) !void {
    for (region.params) |*p| {
        if (!env.contains(p.id)) try env.put(p.id, p.mask);
    }
    for (region.ops) |*node| {
        if (inferredMask(&node.op, env)) |inf| {
            for (node.results) |*res| {
                if (res.mask.eql(TypeMask.NONE)) {
                    res.mask = inf;
                    count.* += 1;
                } else {
                    const narrowed = res.mask.intersect(inf);
                    if (!narrowed.eql(res.mask) and !narrowed.eql(TypeMask.NONE)) {
                        res.mask = narrowed;
                        count.* += 1;
                    }
                }
            }
        }
        for (node.results) |*res| {
            try env.put(res.id, res.mask);
        }
        const op = &node.op;
        if (op.kind == .var_set or op.kind == .var_set_f64) {
            const m = env.get(op.value) orelse TypeMask.ANY;
            if (var_stores.getPtr(op.var_id)) |cur| {
                cur.* = cur.unionWith(m);
            } else {
                try var_stores.put(op.var_id, m);
            }
        }
        switch (op.kind) {
            .ctrl_if => {
                var child = try env.clone();
                defer child.deinit();
                try processRegion(op.then_region, &child, var_stores, count);
                if (op.else_region) |el| {
                    var child2 = try env.clone();
                    defer child2.deinit();
                    try processRegion(el, &child2, var_stores, count);
                }
            },
            .ctrl_repeat, .ctrl_forever => {
                var child = try env.clone();
                defer child.deinit();
                try processRegion(op.body, &child, var_stores, count);
            },
            .ctrl_for_each => {
                var child = try env.clone();
                defer child.deinit();
                try processRegion(op.body, &child, var_stores, count);
            },
            .ctrl_while => {
                var child = try env.clone();
                defer child.deinit();
                try processRegion(op.cond_region, &child, var_stores, count);
                var child2 = try env.clone();
                defer child2.deinit();
                try processRegion(op.body_region, &child2, var_stores, count);
            },
            else => {},
        }
    }
}

fn applyVarStores(target: *mir.Target, var_stores: *const VarStores, count: *usize) void {
    var it = var_stores.iterator();
    while (it.next()) |entry| {
        const var_id = entry.key_ptr.*;
        const uni = entry.value_ptr.*;
        if (uni.eql(TypeMask.NONE)) continue;
        for (target.variables) |*decl| {
            if (decl.id != var_id) continue;
            if (decl.facts.type_mask.eql(TypeMask.NONE)) {
                decl.facts.type_mask = uni;
                count.* += 1;
            } else {
                const narrowed = decl.facts.type_mask.intersect(uni);
                if (!narrowed.eql(decl.facts.type_mask) and !narrowed.eql(TypeMask.NONE)) {
                    decl.facts.type_mask = narrowed;
                    count.* += 1;
                }
            }
            break;
        }
    }
}

/// Returns the number of refined masks (C++ `runTypeFlow`).
pub fn run(alloc: Allocator, module: *mir.Module) !usize {
    var count: usize = 0;
    for (module.targets) |*target| {
        for (target.procedures) |*proc| {
            var env = Env.init(alloc);
            defer env.deinit();
            for (proc.params) |*p| try env.put(p.id, p.mask);
            var var_stores = VarStores.init(alloc);
            defer var_stores.deinit();
            try processRegion(&proc.body, &env, &var_stores, &count);
            applyVarStores(target, &var_stores, &count);
        }
        for (target.scripts) |*script| {
            var env = Env.init(alloc);
            defer env.deinit();
            var var_stores = VarStores.init(alloc);
            defer var_stores.deinit();
            try processRegion(&script.body, &env, &var_stores, &count);
            applyVarStores(target, &var_stores, &count);
        }
    }
    return count;
}

pub const runTypeFlow = run;
