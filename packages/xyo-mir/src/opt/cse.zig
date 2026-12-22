//! Common subexpression elimination (port of C++ `src/opt/cse.cpp`).
//!
//! Per region, removes duplicate pure single-result ops and rewires later
//! uses (including nested regions) to the first definition. Region ops and
//! terminators are never removed, but their operands and bodies are remapped.
//!
//! Against `../mir.zig`: flat `Op` (snake_case kinds/fields, `var_id`
//! for the variable id, `fields: []StrPair`), child regions as `*Region`,
//! `Region.ops: []OpNode` (duplicated before mutation; superseded arrays
//! are leaked, never freed — they may be foreign-owned). The shared
//! `empty_region` singleton is never mutated (empty regions return early).
//! Note: the C++ CSE remap table is ported verbatim, including
//! `list_get_f64` being remapped through `op.a` (not `op.index`).

const std = @import("std");
const mir = @import("../mir.zig");

pub const Module = mir.Module;
pub const ValueId = mir.ValueId;
pub const Region = mir.Region;
pub const Op = mir.Op;
pub const OpNode = mir.OpNode;
pub const OpKind = mir.OpKind;

fn isRegionOp(op: *const Op) bool {
    return switch (op.kind) {
        .ctrl_if, .ctrl_repeat, .ctrl_for_each, .ctrl_while, .ctrl_forever => true,
        else => false,
    };
}

fn isTerminator(op: *const Op) bool {
    return switch (op.kind) {
        .ctrl_yield_values, .ctrl_continue, .ctrl_return, .ctrl_stop => true,
        else => false,
    };
}

const AliasMap = std.AutoHashMap(ValueId, ValueId);

fn resolveId(id: ValueId, aliases: *const AliasMap) ValueId {
    var cur = id;
    while (true) {
        const next = aliases.get(cur) orelse return cur;
        if (next == cur) return cur;
        cur = next;
    }
}

fn remapId(id: *ValueId, aliases: *const AliasMap) void {
    id.* = resolveId(id.*, aliases);
}

fn remapIds(ids: []ValueId, aliases: *const AliasMap) void {
    for (ids) |*id| remapId(id, aliases);
}

/// Only this op's direct operands (no nested regions) — as in C++.
/// `op` operand slices are `[]ValueId` in mir.zig; remapping a
/// slice in place requires a mutable backing copy, done via dupe.
fn remapOp(allocator: std.mem.Allocator, op: *Op, aliases: *const AliasMap) !void {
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
        .list_get_f64,
        .i64_to_f64,
        .f64_to_i64,
        .bool_not,
        => remapId(&op.a, aliases),
        .ctrl_return => {
            if (op.return_value) |*rv| remapId(rv, aliases);
        },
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
            remapId(&op.a, aliases);
            remapId(&op.b, aliases);
        },
        .var_set, .var_set_f64 => remapId(&op.value, aliases),
        .list_get, .list_delete => remapId(&op.index, aliases),
        .list_index_of, .list_contains => remapId(&op.item, aliases),
        .list_replace, .list_replace_f64, .list_insert => {
            remapId(&op.index, aliases);
            remapId(&op.value, aliases);
        },
        .list_push => remapId(&op.value, aliases),
        .host, .ext_call => try remapIdsOwned(allocator, &op.args, aliases),
        .list_zip => remapId(&op.len, aliases),
        .list_map_scalar => {
            remapId(&op.len, aliases);
            remapId(&op.scalar, aliases);
        },
        .ctrl_if => remapId(&op.cond, aliases),
        .ctrl_repeat, .ctrl_for_each => {
            remapId(&op.count, aliases);
            try remapIdsOwned(allocator, &op.init_args, aliases);
        },
        .ctrl_while, .ctrl_forever => try remapIdsOwned(allocator, &op.init_args, aliases),
        .ctrl_yield_values, .ctrl_continue => try remapIdsOwned(allocator, &op.values, aliases),
        .ctrl_call, .host_call => try remapIdsOwned(allocator, &op.args, aliases),
        else => {},
    }
}

fn remapIdsOwned(allocator: std.mem.Allocator, ids: *[]ValueId, aliases: *const AliasMap) !void {
    if (ids.len == 0) return;
    const copy = try allocator.dupe(ValueId, ids.*);
    remapIds(copy, aliases);
    ids.* = copy;
}

fn appendBytes(out: *std.ArrayList(u8), allocator: std.mem.Allocator, bytes: []const u8) !void {
    for (bytes) |b| try out.append(allocator, b);
}

fn appendU64(out: *std.ArrayList(u8), allocator: std.mem.Allocator, v: u64) !void {
    var buf: [8]u8 = undefined;
    std.mem.writeInt(u64, &buf, v, .little);
    try appendBytes(out, allocator, &buf);
}

fn appendU32(out: *std.ArrayList(u8), allocator: std.mem.Allocator, v: u32) !void {
    var buf: [4]u8 = undefined;
    std.mem.writeInt(u32, &buf, v, .little);
    try appendBytes(out, allocator, &buf);
}

fn appendI64(out: *std.ArrayList(u8), allocator: std.mem.Allocator, v: i64) !void {
    try appendU64(out, allocator, @bitCast(v));
}

fn appendF64(out: *std.ArrayList(u8), allocator: std.mem.Allocator, v: f64) !void {
    try appendU64(out, allocator, @bitCast(v));
}

fn appendChar(out: *std.ArrayList(u8), allocator: std.mem.Allocator, c: u8) !void {
    try out.append(allocator, c);
}

fn appendIdVec(out: *std.ArrayList(u8), allocator: std.mem.Allocator, ids: []const ValueId) !void {
    try appendU64(out, allocator, @as(u64, ids.len));
    for (ids) |id| try appendU32(out, allocator, id);
}

/// Structural key over the op's relevant payload (binary, C++-compatible).
fn opKey(allocator: std.mem.Allocator, op: *const Op) ![]u8 {
    var k = std.ArrayList(u8).empty;
    errdefer k.deinit(allocator);
    try appendU32(&k, allocator, @intFromEnum(op.kind));
    switch (op.kind) {
        .const_f64 => try appendF64(&k, allocator, op.f64_value),
        .const_i64 => try appendI64(&k, allocator, op.i64_value),
        .const_bool => try appendChar(&k, allocator, if (op.bool_value) 1 else 0),
        .const_str => try appendU32(&k, allocator, op.str_value),
        .var_get, .var_get_f64 => try appendU32(&k, allocator, op.var_id),
        .list_len, .list_contents, .list_delete_all => try appendU32(&k, allocator, op.list),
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
        => try appendU32(&k, allocator, op.a),
        .list_get_f64 => {
            try appendU32(&k, allocator, op.list);
            try appendU32(&k, allocator, op.index);
        },
        .ctrl_return => {
            try appendChar(&k, allocator, if (op.return_value != null) 1 else 0);
            if (op.return_value) |rv| try appendU32(&k, allocator, rv);
        },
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
            try appendU32(&k, allocator, op.a);
            try appendU32(&k, allocator, op.b);
        },
        .var_set, .var_set_f64 => {
            try appendU32(&k, allocator, op.var_id);
            try appendU32(&k, allocator, op.value);
        },
        .list_get, .list_delete => {
            try appendU32(&k, allocator, op.list);
            try appendU32(&k, allocator, op.index);
        },
        .list_index_of, .list_contains => {
            try appendU32(&k, allocator, op.list);
            try appendU32(&k, allocator, op.item);
        },
        .list_replace, .list_replace_f64, .list_insert => {
            try appendU32(&k, allocator, op.list);
            try appendU32(&k, allocator, op.index);
            try appendU32(&k, allocator, op.value);
        },
        .list_push => {
            try appendU32(&k, allocator, op.list);
            try appendU32(&k, allocator, op.value);
        },
        .list_zip => {
            try appendU32(&k, allocator, op.dst);
            try appendU32(&k, allocator, op.lhs);
            try appendU32(&k, allocator, op.rhs);
            try appendU32(&k, allocator, @intFromEnum(op.list_bin_op));
            try appendU32(&k, allocator, op.len);
        },
        .list_map_scalar => {
            try appendU32(&k, allocator, op.dst);
            try appendU32(&k, allocator, op.src);
            try appendU32(&k, allocator, op.scalar);
            try appendU32(&k, allocator, @intFromEnum(op.list_bin_op));
            try appendU32(&k, allocator, op.len);
        },
        .host => {
            try appendU32(&k, allocator, @intFromEnum(op.host_op));
            try appendIdVec(&k, allocator, op.args);
        },
        .ext_call => {
            try appendU32(&k, allocator, op.opcode);
            try appendIdVec(&k, allocator, op.args);
            try appendU64(&k, allocator, @as(u64, op.fields.len));
            for (op.fields) |f| {
                try appendU32(&k, allocator, f.first);
                try appendU32(&k, allocator, f.second);
            }
        },
        .host_call => {
            try appendU32(&k, allocator, op.name_id);
            try appendIdVec(&k, allocator, op.args);
        },
        .ctrl_if => try appendU32(&k, allocator, op.cond),
        .ctrl_repeat => {
            try appendU32(&k, allocator, op.count);
            try appendIdVec(&k, allocator, op.init_args);
        },
        .ctrl_for_each => {
            try appendU32(&k, allocator, op.var_id);
            try appendU32(&k, allocator, op.count);
            try appendIdVec(&k, allocator, op.init_args);
        },
        .ctrl_while, .ctrl_forever => try appendIdVec(&k, allocator, op.init_args),
        .ctrl_yield_values, .ctrl_continue => try appendIdVec(&k, allocator, op.values),
        .ctrl_call => {
            try appendU32(&k, allocator, op.proc_id);
            try appendIdVec(&k, allocator, op.args);
        },
        .ctrl_stop => try appendU32(&k, allocator, @intFromEnum(op.stop_kind)),
        .yield => {
            try appendU32(&k, allocator, @intFromEnum(op.yield_kind.kind));
            try appendU32(&k, allocator, @intFromEnum(op.yield_kind.poll));
        },
    }
    return k.toOwnedSlice(allocator);
}

fn cloneAliasMap(allocator: std.mem.Allocator, src: *const AliasMap) !AliasMap {
    var dst = AliasMap.init(allocator);
    errdefer dst.deinit();
    var it = src.iterator();
    while (it.next()) |entry| {
        try dst.put(entry.key_ptr.*, entry.value_ptr.*);
    }
    return dst;
}

fn cseRegion(
    allocator: std.mem.Allocator,
    region: *Region,
    inherited: *const AliasMap,
    count: *usize,
) error{OutOfMemory}!void {
    if (region.ops.len == 0) return;
    var active = try cloneAliasMap(allocator, inherited);
    defer active.deinit();
    var seen = std.StringHashMap(ValueId).init(allocator);
    defer {
        var it = seen.keyIterator();
        while (it.next()) |key| allocator.free(key.*);
        seen.deinit();
    }
    // Owned mutable working copy (incoming ops slice may be foreign-owned).
    const ops = try allocator.dupe(OpNode, region.ops);
    region.ops = ops;
    const remove = try allocator.alloc(bool, ops.len);
    defer allocator.free(remove);
    @memset(remove, false);

    for (ops, 0..) |*node, idx| {
        try remapOp(allocator, &node.op, &active);
        const pure = node.effects.isPure();
        if (pure and node.results.len == 1 and !isRegionOp(&node.op) and !isTerminator(&node.op)) {
            const key = try opKey(allocator, &node.op);
            if (seen.get(key)) |first| {
                try active.put(node.results[0].id, first);
                remove[idx] = true;
                count.* += 1;
                allocator.free(key);
                continue;
            }
            try seen.put(key, node.results[0].id);
        }
    }

    var w: usize = 0;
    for (ops, 0..) |*node, idx| {
        if (!remove[idx]) {
            ops[w] = node.*;
            w += 1;
        }
    }
    const kept = ops[0..w];
    region.ops = kept;

    for (kept) |*node| try remapOp(allocator, &node.op, &active);

    for (kept) |*node| {
        switch (node.op.kind) {
            .ctrl_if => {
                try cseRegion(allocator, node.op.then_region, &active, count);
                if (node.op.else_region) |else_region| {
                    try cseRegion(allocator, else_region, &active, count);
                }
            },
            .ctrl_repeat, .ctrl_for_each, .ctrl_forever => {
                try cseRegion(allocator, node.op.body, &active, count);
            },
            .ctrl_while => {
                try cseRegion(allocator, node.op.cond_region, &active, count);
                try cseRegion(allocator, node.op.body_region, &active, count);
            },
            else => {},
        }
    }
}

pub fn runCse(allocator: std.mem.Allocator, module: *Module) !usize {
    var count: usize = 0;
    var empty = AliasMap.init(allocator);
    defer empty.deinit();
    const targets: []mir.Target = @constCast(module.targets);
    for (targets) |*target| {
        const procs: []mir.Procedure = @constCast(target.procedures);
        for (procs) |*proc| {
            try cseRegion(allocator, &proc.body, &empty, &count);
        }
        const scripts: []mir.Script = @constCast(target.scripts);
        for (scripts) |*script| {
            try cseRegion(allocator, &script.body, &empty, &count);
        }
    }
    return count;
}
