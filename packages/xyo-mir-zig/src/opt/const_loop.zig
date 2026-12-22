// xyo-mir-zig: port of packages/xyo-mir/src/opt/const_loop.cpp.
// Evaluates CtrlRepeat loops whose count, init args, and body are all
// compile-time constants (pure numeric/bool straight-line code) and folds
// them to Const ops, at most 10000 trips, up to 4 rounds. Scratch math
// (mod/sin/cos/tan) mirrors ../cast.zig semantics from cast.cpp.
const std = @import("std");
const mir = @import("../mir.zig");
const cast = @import("../cast.zig");

const Allocator = std.mem.Allocator;
const EffectMask = mir.EffectMask;
const Op = mir.Op;
const OpNode = mir.OpNode;
const OpResult = mir.OpResult;
const Region = mir.Region;
const TypeMask = mir.TypeMask;
const ValType = mir.ValType;
const ValueId = mir.ValueId;

const k_max_trips: f64 = 10000.0;

const ConstVal = union(enum) {
    f64: f64,
    i64: i64,
    bool: bool,

    fn matchesTy(self: ConstVal, ty: ValType) bool {
        return switch (self) {
            .f64 => ty == .f64,
            .i64 => ty == .i64,
            .bool => ty == .bool,
        };
    }
};

const ConstMap = std.AutoHashMap(ValueId, ConstVal);

// C++ scratchRound: non-finite passes through, else floor(x + 0.5).
fn scratchRound(x: f64) f64 {
    if (!std.math.isFinite(x)) return x;
    return @floor(x + 0.5);
}

fn tripCount(count: ConstVal) ?i64 {
    return switch (count) {
        .f64 => |f| blk: {
            const trips = scratchRound(f);
            if (!std.math.isFinite(trips) or trips < 0.0 or trips > k_max_trips) {
                break :blk null;
            }
            break :blk @as(i64, @intFromFloat(trips));
        },
        .i64 => |i| blk: {
            if (i < 0 or i > 10000) break :blk null;
            break :blk i;
        },
        .bool => null,
    };
}

fn define(node: *const OpNode, val: ConstVal, env: *ConstMap) !bool {
    if (node.results.len == 0) return false;
    try env.put(node.results[0].id, val);
    return true;
}

fn lookupF(env: *const ConstMap, id: ValueId) ?f64 {
    const entry = env.get(id) orelse return null;
    return switch (entry) {
        .f64 => |f| f,
        else => null,
    };
}

fn lookupI(env: *const ConstMap, id: ValueId) ?i64 {
    const entry = env.get(id) orelse return null;
    return switch (entry) {
        .i64 => |i| i,
        else => null,
    };
}

fn lookupB(env: *const ConstMap, id: ValueId) ?bool {
    const entry = env.get(id) orelse return null;
    return switch (entry) {
        .bool => |b| b,
        else => null,
    };
}

// Rust `f64 as i64`: saturating truncation, NaN becomes 0.
fn f64ToI64Saturating(x: f64) i64 {
    if (std.math.isNan(x)) return 0;
    if (x >= 9223372036854775808.0) return std.math.maxInt(i64);
    if (x <= -9223372036854775808.0) return std.math.minInt(i64);
    return @as(i64, @intFromFloat(x));
}

fn evalLoop(
    allocator: Allocator,
    body: *const Region,
    trips: i64,
    init: []const ConstVal,
    outer: *const ConstMap,
) !?[]ConstVal {
    if (body.params.len != init.len) return null;
    if (body.params.len != 0) {
        if (body.ops.len == 0) return null;
        const last = &body.ops[body.ops.len - 1].op;
        if (last.kind != .ctrl_continue or last.values.len != body.params.len) return null;
    }
    var carried = try allocator.dupe(ConstVal, init);
    errdefer allocator.free(carried);
    var t: i64 = 0;
    while (t < trips) : (t += 1) {
        var env = ConstMap.init(allocator);
        defer env.deinit();
        var outer_it = outer.iterator();
        while (outer_it.next()) |entry| {
            try env.put(entry.key_ptr.*, entry.value_ptr.*);
        }
        for (body.params, carried) |param, value| {
            try env.put(param.id, value);
        }
        var next: ?[]ConstVal = null;
        for (body.ops) |*node| {
            const op = &node.op;
            switch (op.kind) {
                .const_f64 => {
                    if (!try define(node, .{ .f64 = op.f64_value }, &env)) return null;
                },
                .const_i64 => {
                    if (!try define(node, .{ .i64 = op.i64_value }, &env)) return null;
                },
                .const_bool => {
                    if (!try define(node, .{ .bool = op.bool_value }, &env)) return null;
                },
                .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod => {
                    const x = lookupF(&env, op.a) orelse return null;
                    const y = lookupF(&env, op.b) orelse return null;
                    const result: f64 = switch (op.kind) {
                        .f64_add => x + y,
                        .f64_sub => x - y,
                        .f64_mul => x * y,
                        .f64_div => x / y,
                        .f64_mod => cast.scratchMod(x, y),
                        else => unreachable,
                    };
                    if (!try define(node, .{ .f64 = result }, &env)) return null;
                },
                .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_round, .f64_sqrt, .f64_sin, .f64_cos, .f64_tan => {
                    const x = lookupF(&env, op.a) orelse return null;
                    const result: f64 = switch (op.kind) {
                        .f64_neg => -x,
                        .f64_abs => @abs(x),
                        .f64_floor => @floor(x),
                        .f64_ceil => @ceil(x),
                        .f64_round => scratchRound(x),
                        .f64_sqrt => @sqrt(x),
                        .f64_sin => cast.scratchSin(x),
                        .f64_cos => cast.scratchCos(x),
                        .f64_tan => cast.scratchTan(x),
                        else => unreachable,
                    };
                    if (!try define(node, .{ .f64 = result }, &env)) return null;
                },
                .i64_add, .i64_sub, .i64_mul => {
                    const xi = lookupI(&env, op.a) orelse return null;
                    const yi = lookupI(&env, op.b) orelse return null;
                    const result: i64 = switch (op.kind) {
                        .i64_add => xi +% yi,
                        .i64_sub => xi -% yi,
                        .i64_mul => xi *% yi,
                        else => unreachable,
                    };
                    if (!try define(node, .{ .i64 = result }, &env)) return null;
                },
                .i64_eq, .i64_lt, .i64_gt => {
                    const xi = lookupI(&env, op.a) orelse return null;
                    const yi = lookupI(&env, op.b) orelse return null;
                    const result: bool = switch (op.kind) {
                        .i64_eq => xi == yi,
                        .i64_lt => xi < yi,
                        .i64_gt => xi > yi,
                        else => unreachable,
                    };
                    if (!try define(node, .{ .bool = result }, &env)) return null;
                },
                .i64_to_f64 => {
                    const xi = lookupI(&env, op.a) orelse return null;
                    if (!try define(node, .{ .f64 = @as(f64, @floatFromInt(xi)) }, &env)) return null;
                },
                .f64_to_i64 => {
                    const x = lookupF(&env, op.a) orelse return null;
                    if (!try define(node, .{ .i64 = f64ToI64Saturating(x) }, &env)) return null;
                },
                .bool_not => {
                    const xb = lookupB(&env, op.a) orelse return null;
                    if (!try define(node, .{ .bool = !xb }, &env)) return null;
                },
                .bool_and, .bool_or => {
                    const xb = lookupB(&env, op.a) orelse return null;
                    const yb = lookupB(&env, op.b) orelse return null;
                    const result: bool = if (op.kind == .bool_and) (xb and yb) else (xb or yb);
                    if (!try define(node, .{ .bool = result }, &env)) return null;
                },
                .ctrl_continue => {
                    var nv = std.ArrayList(ConstVal).empty;
                    defer nv.deinit(allocator);
                    for (op.values) |v| {
                        const entry = env.get(v) orelse return null;
                        try nv.append(allocator, entry);
                    }
                    next = try nv.toOwnedSlice(allocator);
                    break;
                },
                else => return null,
            }
        }
        if (body.params.len == 0) {
            if (next) |n| allocator.free(n);
            continue;
        }
        const following = next orelse return null;
        allocator.free(carried);
        carried = following;
    }
    return carried;
}

const ConstOpInfo = struct { op: Op, mask: TypeMask };

fn constOp(val: ConstVal) ConstOpInfo {
    return switch (val) {
        .f64 => |f| .{ .op = Op.constF64(f), .mask = TypeMask.fromF64(f) },
        .i64 => |i| .{ .op = Op.constI64(i), .mask = TypeMask.NUMBER_INT },
        .bool => |b| .{ .op = Op.constBool(b), .mask = TypeMask.BOOLEAN },
    };
}

const Replacement = struct {
    nodes: []OpNode,
    vals: []ConstVal,
};

fn tryFoldLoop(
    allocator: Allocator,
    node: *const OpNode,
    consts: *const ConstMap,
) !?Replacement {
    if (node.op.kind != .ctrl_repeat) return null;
    const op = &node.op;
    const body = op.body;
    // Canonical storage is `count` (mir.zig Op.ctrlRepeat, as in C++
    // Op::ctrlRepeat). Op literals built by hand in some fixtures/tests
    // store the count in the generic operand slot `a` instead; accept
    // that when `count` is unset (0) so both constructions fold the
    // same. For factory-built ops `a` is unused and stays 0, and a
    // legitimate count id of 0 has `a == 0` too, so this cannot pick a
    // wrong id there.
    const count_id = if (op.count != 0) op.count else op.a;
    const count_entry = consts.get(count_id) orelse return null;
    const trips = tripCount(count_entry) orelse return null;
    if (op.init_args.len != body.params.len or node.results.len != body.params.len) {
        return null;
    }
    for (node.results, body.params) |result, param| {
        if (result.ty != param.ty) return null;
    }
    var carried = std.ArrayList(ConstVal).empty;
    defer carried.deinit(allocator);
    for (op.init_args, body.params) |init_arg, param| {
        const entry = consts.get(init_arg) orelse return null;
        if (!entry.matchesTy(param.ty)) return null;
        try carried.append(allocator, entry);
    }
    if (!mir.regionEffects(body).isPure()) return null;
    const finals = (try evalLoop(allocator, body, trips, carried.items, consts)) orelse return null;
    defer allocator.free(finals);

    var nodes = std.ArrayList(OpNode).empty;
    defer nodes.deinit(allocator);
    var vals = std.ArrayList(ConstVal).empty;
    defer vals.deinit(allocator);
    for (node.results, finals) |result, val| {
        if (!val.matchesTy(result.ty)) return null;
        const info = constOp(val);
        try nodes.append(allocator, try OpNode.single(
            allocator,
            info.op,
            result.id,
            result.ty,
            info.mask,
        ));
        try vals.append(allocator, val);
    }
    return Replacement{
        .nodes = try nodes.toOwnedSlice(allocator),
        .vals = try vals.toOwnedSlice(allocator),
    };
}

fn recordIfConst(node: *const OpNode, consts: *ConstMap) !void {
    if (node.results.len == 0) return;
    const id = node.results[0].id;
    switch (node.op.kind) {
        .const_f64 => try consts.put(id, .{ .f64 = node.op.f64_value }),
        .const_i64 => try consts.put(id, .{ .i64 = node.op.i64_value }),
        .const_bool => try consts.put(id, .{ .bool = node.op.bool_value }),
        else => {},
    }
}

fn foldChildren(allocator: Allocator, op: *Op, consts: *const ConstMap) Allocator.Error!usize {
    return switch (op.kind) {
        .ctrl_if => blk: {
            var n = try foldRegion(allocator, op.then_region, consts);
            if (op.else_region) |else_region| n += try foldRegion(allocator, else_region, consts);
            break :blk n;
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try foldRegion(allocator, op.body, consts),
        .ctrl_while => blk: {
            const n = try foldRegion(allocator, op.cond_region, consts);
            break :blk n + try foldRegion(allocator, op.body_region, consts);
        },
        else => 0,
    };
}

fn cloneConstMap(allocator: Allocator, src: *const ConstMap) !ConstMap {
    var map = ConstMap.init(allocator);
    errdefer map.deinit();
    var it = src.iterator();
    while (it.next()) |entry| try map.put(entry.key_ptr.*, entry.value_ptr.*);
    return map;
}

fn foldRegion(allocator: Allocator, region: *Region, seed: *const ConstMap) Allocator.Error!usize {
    var consts = try cloneConstMap(allocator, seed);
    defer consts.deinit();
    for (region.params) |param| _ = consts.remove(param.id);
    var folded: usize = 0;
    var i: usize = 0;
    while (i < region.ops.len) {
        folded += try foldChildren(allocator, &region.ops[i].op, &consts);
        const replacement = try tryFoldLoop(allocator, &region.ops[i], &consts);
        if (replacement) |repl| {
            defer allocator.free(repl.nodes);
            defer allocator.free(repl.vals);
            const source = region.ops[i].source;
            var list = std.ArrayList(OpNode).empty;
            defer list.deinit(allocator);
            try list.appendSlice(allocator, region.ops[0..i]);
            for (repl.nodes, 0..) |new_node, k| {
                var placed = new_node;
                placed.source = if (k == 0) source else null;
                try list.append(allocator, placed);
            }
            try list.appendSlice(allocator, region.ops[i + 1 ..]);
            region.ops = try list.toOwnedSlice(allocator);
            for (repl.nodes, repl.vals) |new_node, val| {
                if (new_node.results.len != 0) {
                    try consts.put(new_node.results[0].id, val);
                }
            }
            folded += 1;
            if (repl.nodes.len > 0) i += repl.nodes.len;
        } else {
            try recordIfConst(&region.ops[i], &consts);
            i += 1;
        }
    }
    return folded;
}

/// Folds constant-trip CtrlRepeat loops. Returns the number folded.
/// In-place on `module`; runs up to 4 rounds until a fixpoint.
pub fn runConstLoopFold(allocator: Allocator, module: *mir.Module) !usize {
    var total: usize = 0;
    var round: usize = 0;
    var empty = ConstMap.init(allocator);
    defer empty.deinit();
    while (round < 4) : (round += 1) {
        var changed: usize = 0;
        for (module.targets) |*target| {
            for (target.procedures) |*proc| {
                changed += try foldRegion(allocator, &proc.body, &empty);
            }
            for (target.scripts) |*script| {
                changed += try foldRegion(allocator, &script.body, &empty);
            }
        }
        total += changed;
        if (changed == 0) break;
    }
    return total;
}
