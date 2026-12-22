// xyo-mir-zig: port of packages/xyo-mir/src/opt/if_hoist.cpp.
// Hoists identical leading pure ops shared by both branches of a two-sided
// CtrlIf above the if, remapping both removed result ids to a fresh id.
const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const EffectMask = mir.EffectMask;
const Op = mir.Op;
const OpNode = mir.OpNode;
const Region = mir.Region;
const SourceRef = mir.SourceRef;
const TypeMask = mir.TypeMask;
const ValType = mir.ValType;
const ValueId = mir.ValueId;

fn collectDefs(region: *const Region, defs: *std.AutoHashMap(ValueId, void)) !void {
    for (region.params) |param| try defs.put(param.id, {});
    for (region.ops) |*node| {
        for (node.results) |result| try defs.put(result.id, {});
        switch (node.op.kind) {
            .ctrl_if => {
                try collectDefs(node.op.then_region, defs);
                if (node.op.else_region) |else_region| try collectDefs(else_region, defs);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectDefs(node.op.body, defs),
            .ctrl_while => {
                try collectDefs(node.op.cond_region, defs);
                try collectDefs(node.op.body_region, defs);
            },
            else => {},
        }
    }
}

fn freshId(next: *ValueId) ValueId {
    const id = next.*;
    next.* +%= 1;
    return id;
}

fn walkRegionMax(region: *const Region, max: *?ValueId) void {
    for (region.params) |param| {
        if (max.* == null or param.id > max.*.?) max.* = param.id;
    }
    for (region.ops) |*node| {
        for (node.results) |result| {
            if (max.* == null or result.id > max.*.?) max.* = result.id;
        }
        switch (node.op.kind) {
            .ctrl_if => {
                walkRegionMax(node.op.then_region, max);
                if (node.op.else_region) |else_region| walkRegionMax(else_region, max);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => walkRegionMax(node.op.body, max),
            .ctrl_while => {
                walkRegionMax(node.op.cond_region, max);
                walkRegionMax(node.op.body_region, max);
            },
            else => {},
        }
    }
}

fn maxValueId(module: *const mir.Module) ?ValueId {
    var max: ?ValueId = null;
    for (module.targets) |*target| {
        for (target.procedures) |*proc| walkRegionMax(&proc.body, &max);
        for (target.scripts) |*script| walkRegionMax(&script.body, &max);
    }
    return max;
}

const HoistOne = struct {
    op: Op,
    ty: ValType,
    then_result: ValueId,
    else_result: ValueId,
    source: ?SourceRef,
};

fn hoistOneAt(allocator: Allocator, region: *Region, idx: usize, next: *ValueId) !bool {
    var one: HoistOne = undefined;
    {
        if (idx >= region.ops.len) return false;
        const if_op = &region.ops[idx].op;
        if (if_op.kind != .ctrl_if or if_op.else_region == null) return false;
        const then_region = if_op.then_region;
        const else_region = if_op.else_region.?;
        if (then_region.ops.len == 0 or else_region.ops.len == 0) return false;
        const then_head = &then_region.ops[0];
        const else_head = &else_region.ops[0];
        if (then_head.results.len != 1 or else_head.results.len != 1) return false;
        if (!then_head.effects.isPure() or !else_head.effects.isPure()) return false;
        if (!then_head.op.eql(&else_head.op)) return false;
        if (then_head.results[0].ty != else_head.results[0].ty) return false;
        var local_defs = std.AutoHashMap(ValueId, void).init(allocator);
        defer local_defs.deinit();
        try collectDefs(then_region, &local_defs);
        try collectDefs(else_region, &local_defs);
        const operands = try mir.opDirectUses(allocator, &then_head.op);
        defer allocator.free(operands);
        for (operands) |id| {
            if (local_defs.contains(id)) return false;
        }
        one = .{
            .op = then_head.op,
            .ty = then_head.results[0].ty,
            .then_result = then_head.results[0].id,
            .else_result = else_head.results[0].id,
            .source = then_head.source,
        };
    }

    const fresh = freshId(next);
    const node = region.ops[idx];
    if (node.op.kind == .ctrl_if and node.op.else_region != null) {
        const then_region = node.op.then_region;
        const else_region = node.op.else_region.?;
        then_region.ops = then_region.ops[1..];
        else_region.ops = else_region.ops[1..];
        {
            var map = std.AutoHashMap(ValueId, ValueId).init(allocator);
            defer map.deinit();
            try map.put(one.then_result, fresh);
            for (then_region.ops) |*n| mir.remapOpUsesWithMap(&n.op, &map);
        }
        {
            var map = std.AutoHashMap(ValueId, ValueId).init(allocator);
            defer map.deinit();
            try map.put(one.else_result, fresh);
            for (else_region.ops) |*n| mir.remapOpUsesWithMap(&n.op, &map);
        }
    } else {
        return false;
    }

    const results = try allocator.alloc(mir.OpResult, 1);
    results[0] = .{ .id = fresh, .ty = one.ty, .mask = TypeMask.fromValType(one.ty) };
    var hoisted = OpNode.make(one.op, results);
    hoisted.source = one.source;

    var list = std.ArrayList(OpNode).empty;
    defer list.deinit(allocator);
    try list.appendSlice(allocator, region.ops[0..idx]);
    try list.append(allocator, hoisted);
    try list.append(allocator, node);
    try list.appendSlice(allocator, region.ops[idx + 1 ..]);
    region.ops = try list.toOwnedSlice(allocator);
    return true;
}

fn hoistInRegion(allocator: Allocator, region: *Region, next: *ValueId) Allocator.Error!usize {
    var hoisted: usize = 0;
    var i: usize = 0;
    while (i < region.ops.len) {
        const is_two_sided_if =
            region.ops[i].op.kind == .ctrl_if and region.ops[i].op.else_region != null;
        if (is_two_sided_if) {
            var if_idx = i;
            while (try hoistOneAt(allocator, region, if_idx, next)) {
                hoisted += 1;
                if_idx += 1;
            }
            var scan = i;
            while (scan < region.ops.len and region.ops[scan].op.kind != .ctrl_if) {
                scan += 1;
            }
            if_idx = scan;
            if (if_idx < region.ops.len and region.ops[if_idx].op.kind == .ctrl_if) {
                const if_op = &region.ops[if_idx].op;
                hoisted += try hoistInRegion(allocator, if_op.then_region, next);
                if (if_op.else_region) |else_region| {
                    hoisted += try hoistInRegion(allocator, else_region, next);
                }
                i = if_idx + 1;
            } else {
                i += 1;
            }
        } else {
            hoisted += try hoistInOp(allocator, &region.ops[i].op, next);
            i += 1;
        }
    }
    return hoisted;
}

fn hoistInOp(allocator: Allocator, op: *Op, next: *ValueId) Allocator.Error!usize {
    return switch (op.kind) {
        .ctrl_if => blk: {
            var n = try hoistInRegion(allocator, op.then_region, next);
            if (op.else_region) |else_region| n += try hoistInRegion(allocator, else_region, next);
            break :blk n;
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try hoistInRegion(allocator, op.body, next),
        .ctrl_while => blk: {
            var n = try hoistInRegion(allocator, op.cond_region, next);
            n += try hoistInRegion(allocator, op.body_region, next);
            break :blk n;
        },
        else => 0,
    };
}

/// Hoists shared leading pure ops out of two-sided CtrlIf branches.
/// Returns the number of hoisted ops. In-place on `module`.
pub fn runIfHoist(allocator: Allocator, module: *mir.Module) !usize {
    var next: ValueId = if (maxValueId(module)) |max_id| max_id +% 1 else 0;
    var hoisted: usize = 0;
    for (module.targets) |*target| {
        for (target.procedures) |*proc| {
            hoisted += try hoistInRegion(allocator, &proc.body, &next);
        }
        for (target.scripts) |*script| {
            hoisted += try hoistInRegion(allocator, &script.body, &next);
        }
    }
    return hoisted;
}
