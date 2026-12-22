//! Dead code elimination (port of C++ `src/opt/dce.cpp`).
//!
//! Removes unused-result `PURE` ops (recursively, including nested regions,
//! to a fixed point) and drops ops unreachable after `ctrlReturn`/`ctrlStop`.
//!
//! Against `../mir.zig`: flat `Op` (snake_case kinds/fields), child regions
//! as `*Region`, `Op.defaultEffects()`, `Region.ops: []OpNode`
//! (duplicated before mutation; the shared `empty_region` singleton is
//! never mutated — empty regions return early). Use collection below mirrors
//! `mir.opUses`/`opDirectUses` (`remapDirect` field table) plus nested
//! regions, written locally so this file only depends on the core structs.

const std = @import("std");
const mir = @import("../mir.zig");

pub const Module = mir.Module;
pub const ValueId = mir.ValueId;
pub const Region = mir.Region;
pub const Op = mir.Op;
pub const OpNode = mir.OpNode;

fn isTerminator(op: *const Op) bool {
    return switch (op.kind) {
        .ctrl_return, .ctrl_stop, .ctrl_continue, .ctrl_yield_values => true,
        else => false,
    };
}

fn isRegionOp(op: *const Op) bool {
    return switch (op.kind) {
        .ctrl_if, .ctrl_repeat, .ctrl_for_each, .ctrl_while, .ctrl_forever => true,
        else => false,
    };
}

const UsedSet = std.AutoHashMap(ValueId, void);

fn collectDirectUses(op: *const Op, used: *UsedSet) !void {
    switch (op.kind) {
        .cast_to_num,
        .cast_to_num_or_nan,
        .cast_to_bool,
        .cast_to_str,
        .cast_box,
        .sc_str_len,
        .f64_neg,
        .f64_abs,
        .f64_floor,
        .f64_ceil,
        .f64_round,
        .f64_sqrt,
        .f64_sin,
        .f64_cos,
        .f64_tan,
        .f64_asin,
        .f64_acos,
        .f64_atan,
        .f64_ln,
        .f64_log10,
        .f64_exp,
        .f64_pow10,
        .i64_to_f64,
        .f64_to_i64,
        .bool_not,
        => try used.put(op.a, {}),
        .sc_add,
        .sc_sub,
        .sc_mul,
        .sc_div,
        .sc_mod,
        .sc_eq,
        .sc_lt,
        .sc_gt,
        .sc_join,
        .sc_letter_of,
        .sc_str_contains,
        .sc_random,
        .f64_add,
        .f64_sub,
        .f64_mul,
        .f64_div,
        .f64_mod,
        .f64_eq,
        .f64_lt,
        .f64_gt,
        .i64_add,
        .i64_sub,
        .i64_mul,
        .i64_eq,
        .i64_lt,
        .i64_gt,
        .bool_and,
        .bool_or,
        => {
            try used.put(op.a, {});
            try used.put(op.b, {});
        },
        .var_set, .var_set_f64, .list_push => try used.put(op.value, {}),
        .list_get, .list_get_f64, .list_delete => try used.put(op.index, {}),
        .list_replace, .list_replace_f64, .list_insert => {
            try used.put(op.index, {});
            try used.put(op.value, {});
        },
        .list_index_of, .list_contains => try used.put(op.item, {}),
        .list_zip => try used.put(op.len, {}),
        .list_map_scalar => {
            try used.put(op.scalar, {});
            try used.put(op.len, {});
        },
        .ctrl_if => try used.put(op.cond, {}),
        .ctrl_repeat, .ctrl_for_each => {
            try used.put(op.count, {});
            for (op.init_args) |id| try used.put(id, {});
        },
        .ctrl_while, .ctrl_forever => {
            for (op.init_args) |id| try used.put(id, {});
        },
        .ctrl_yield_values, .ctrl_continue => {
            for (op.values) |id| try used.put(id, {});
        },
        .ctrl_call, .host, .ext_call, .host_call => {
            for (op.args) |id| try used.put(id, {});
        },
        .ctrl_return => {
            if (op.return_value) |rv| try used.put(rv, {});
        },
        else => {},
    }
}

fn collectRegionUses(region: *const Region, used: *UsedSet) error{OutOfMemory}!void {
    for (region.ops) |*node| {
        try collectDirectUses(&node.op, used);
        try collectNestedUses(&node.op, used);
    }
}

/// Equivalent to C++ `opUses`: direct uses + uses inside nested regions.
fn collectNestedUses(op: *const Op, used: *UsedSet) error{OutOfMemory}!void {
    switch (op.kind) {
        .ctrl_if => {
            try collectRegionUses(op.then_region, used);
            if (op.else_region) |else_region| {
                try collectRegionUses(else_region, used);
            }
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
            try collectRegionUses(op.body, used);
        },
        .ctrl_while => {
            try collectRegionUses(op.cond_region, used);
            try collectRegionUses(op.body_region, used);
        },
        else => {},
    }
}

fn dceChildRegions(allocator: std.mem.Allocator, op: *Op) error{OutOfMemory}!usize {
    switch (op.kind) {
        .ctrl_if => {
            var n = try dceRegion(allocator, op.then_region);
            if (op.else_region) |else_region| {
                n += try dceRegion(allocator, else_region);
            }
            return n;
        },
        .ctrl_repeat, .ctrl_for_each, .ctrl_forever => {
            return dceRegion(allocator, op.body);
        },
        .ctrl_while => {
            var n = try dceRegion(allocator, op.cond_region);
            n += try dceRegion(allocator, op.body_region);
            return n;
        },
        else => return 0,
    }
}

fn dceRegion(allocator: std.mem.Allocator, region: *Region) error{OutOfMemory}!usize {
    if (region.ops.len == 0) return 0;
    var removed: usize = 0;

    // Owned mutable working copy (incoming ops slice may be foreign-owned).
    var ops = try allocator.dupe(OpNode, region.ops);
    region.ops = ops;

    for (ops) |*node| {
        removed += try dceChildRegions(allocator, &node.op);
        if (isRegionOp(&node.op)) node.effects = node.op.defaultEffects();
    }

    // Drop ops after the first terminator (Return/Stop).
    for (ops, 0..) |*node, pos| {
        if (node.op.kind == .ctrl_return or node.op.kind == .ctrl_stop) {
            const tail = ops.len - (pos + 1);
            if (tail > 0) {
                ops = ops[0 .. pos + 1];
                region.ops = ops;
                removed += tail;
            }
            break;
        }
    }

    var used = UsedSet.init(allocator);
    defer used.deinit();
    for (ops) |*node| {
        try collectDirectUses(&node.op, &used);
        try collectNestedUses(&node.op, &used);
    }

    const before = ops.len;
    var w: usize = 0;
    for (ops) |*node| {
        const keep_it = blk: {
            if (isTerminator(&node.op)) break :blk true;
            if (!node.effects.isPure()) break :blk true;
            if (node.results.len == 0) break :blk false;
            for (node.results) |*r| {
                if (used.contains(r.id)) break :blk true;
            }
            break :blk false;
        };
        if (keep_it) {
            ops[w] = node.*;
            w += 1;
        }
    }
    region.ops = ops[0..w];
    removed += before - w;
    return removed;
}

pub fn runDce(allocator: std.mem.Allocator, module: *Module) !usize {
    var total: usize = 0;
    while (true) {
        var changed: usize = 0;
        const targets: []mir.Target = @constCast(module.targets);
        for (targets) |*target| {
            const procs: []mir.Procedure = @constCast(target.procedures);
            for (procs) |*proc| {
                changed += try dceRegion(allocator, &proc.body);
            }
            const scripts: []mir.Script = @constCast(target.scripts);
            for (scripts) |*script| {
                changed += try dceRegion(allocator, &script.body);
            }
        }
        total += changed;
        if (changed == 0) break;
    }
    return total;
}
