//! Numeric variable specialization to F64 fast paths + cast elimination.
//! Port of packages/xyo-mir/src/opt/specialize.cpp.
//! Core schema as in proc_summary.zig. Rewrites mutate `op.kind` in place
//! (plus result type / node effects), mirroring the C++ fresh-`Op`
//! replacement for the fields each kind reads.

const std = @import("std");
const mir = @import("../mir.zig");

const Allocator = std.mem.Allocator;
const Region = mir.Region;
const Op = mir.Op;
const TypeMask = mir.TypeMask;
const ValType = mir.ValType;

const TyMap = std.AutoHashMap(mir.ValueId, ValType);
const MaskMap = std.AutoHashMap(mir.ValueId, TypeMask);
const Remap = std.AutoHashMap(mir.ValueId, mir.ValueId);
const ValueSet = std.AutoHashMap(mir.ValueId, void);
const VarSet = std.AutoHashMap(mir.VarId, void);

fn directOperandsAccept(op: *const Op, target: mir.ValueId) bool {
    return switch (op.kind) {
        .i64_add, .i64_sub, .i64_mul, .i64_eq, .i64_lt, .i64_gt, .bool_and, .bool_or => op.a != target and op.b != target,
        .bool_not, .i64_to_f64 => op.a != target,
        .list_get_f64, .list_replace_f64 => op.index != target,
        .list_zip, .list_map_scalar => op.len != target,
        .ctrl_if => op.cond != target,
        else => true,
    };
}

fn paramTypes(alloc: Allocator, region: *const Region) ![]ValType {
    const pt = try alloc.alloc(ValType, region.params.len);
    for (region.params, 0..) |*p, i| pt[i] = p.ty;
    return pt;
}

fn checkRegionUses(alloc: Allocator, region: *const Region, expected: ?[]const ValType, target: mir.ValueId) !bool {
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_yield_values, .ctrl_continue => {
                if (expected) |exp| {
                    for (op.values, 0..) |v, i| {
                        if (v == target and (i >= exp.len or exp[i] != .f64)) return false;
                    }
                }
            },
            .ctrl_if => {
                if (op.cond == target) return false;
                const exp = try alloc.alloc(ValType, node.results.len);
                defer alloc.free(exp);
                for (node.results, 0..) |*r, i| exp[i] = r.ty;
                if (!try checkRegionUses(alloc, op.then_region, exp, target)) return false;
                if (op.else_region) |el| {
                    if (!try checkRegionUses(alloc, el, exp, target)) return false;
                }
            },
            .ctrl_repeat => {
                const body = op.body;
                for (op.init_args, 0..) |v, i| {
                    if (v == target and (i >= body.params.len or body.params[i].ty != .f64)) return false;
                }
                const pt = try paramTypes(alloc, body);
                defer alloc.free(pt);
                if (!try checkRegionUses(alloc, body, pt, target)) return false;
            },
            .ctrl_for_each => {
                const body = op.body;
                for (op.init_args, 0..) |v, i| {
                    if (v == target and (i >= body.params.len or body.params[i].ty != .f64)) return false;
                }
                const pt = try paramTypes(alloc, body);
                defer alloc.free(pt);
                if (!try checkRegionUses(alloc, body, pt, target)) return false;
            },
            .ctrl_while => {
                const cond_region = op.cond_region;
                const body_region = op.body_region;
                for (op.init_args, 0..) |v, i| {
                    if (v == target) {
                        const c_ok = i < cond_region.params.len and cond_region.params[i].ty == .f64;
                        const b_ok = i < body_region.params.len and body_region.params[i].ty == .f64;
                        if (!c_ok or !b_ok) return false;
                    }
                }
                const bool_exp = [_]ValType{.bool};
                if (!try checkRegionUses(alloc, cond_region, &bool_exp, target)) return false;
                const pt = try paramTypes(alloc, body_region);
                defer alloc.free(pt);
                if (!try checkRegionUses(alloc, body_region, pt, target)) return false;
            },
            .ctrl_forever => {
                const body = op.body;
                for (op.init_args, 0..) |v, i| {
                    if (v == target and (i >= body.params.len or body.params[i].ty != .f64)) return false;
                }
                const pt = try paramTypes(alloc, body);
                defer alloc.free(pt);
                if (!try checkRegionUses(alloc, body, pt, target)) return false;
            },
            else => {
                if (!directOperandsAccept(op, target)) return false;
            },
        }
    }
    return true;
}

fn allUsesAcceptF64(alloc: Allocator, root: *const Region, target: mir.ValueId) !bool {
    return checkRegionUses(alloc, root, null, target);
}

fn collectDefs(region: *const Region, ty: *TyMap, mask: *MaskMap) !void {
    for (region.params) |*p| {
        try ty.put(p.id, p.ty);
        try mask.put(p.id, p.mask);
    }
    for (region.ops) |*node| {
        for (node.results) |*r| {
            try ty.put(r.id, r.ty);
            try mask.put(r.id, r.mask);
        }
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                try collectDefs(op.then_region, ty, mask);
                if (op.else_region) |el| try collectDefs(el, ty, mask);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectDefs(op.body, ty, mask),
            .ctrl_while => {
                try collectDefs(op.cond_region, ty, mask);
                try collectDefs(op.body_region, ty, mask);
            },
            else => {},
        }
    }
}

fn collectVargetsInner(alloc: Allocator, region: *const Region, candidates: *const VarSet, root: *const Region, out: *ValueSet) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        if (op.kind == .var_get and candidates.contains(op.var_id)) {
            if (node.results.len > 0) {
                const rid = node.results[0].id;
                if (try allUsesAcceptF64(alloc, root, rid)) try out.put(rid, {});
            }
        }
        switch (op.kind) {
            .ctrl_if => {
                try collectVargetsInner(alloc, op.then_region, candidates, root, out);
                if (op.else_region) |el| try collectVargetsInner(alloc, el, candidates, root, out);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectVargetsInner(alloc, op.body, candidates, root, out),
            .ctrl_while => {
                try collectVargetsInner(alloc, op.cond_region, candidates, root, out);
                try collectVargetsInner(alloc, op.body_region, candidates, root, out);
            },
            else => {},
        }
    }
}

fn rewriteVargets(region: *Region, candidates: *const VarSet, convertible: *const ValueSet, def_ty: *TyMap) !usize {
    var n: usize = 0;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_get => {
                if (node.results.len > 0) {
                    const id = node.results[0].id;
                    const v = op.var_id;
                    if (candidates.contains(v) and convertible.contains(id)) {
                        node.op.kind = .var_get_f64;
                        node.results[0].ty = .f64;
                        node.effects = node.op.defaultEffects();
                        try def_ty.put(id, .f64);
                        n += 1;
                    }
                }
            },
            .ctrl_if => {
                n += try rewriteVargets(op.then_region, candidates, convertible, def_ty);
                if (op.else_region) |el| {
                    n += try rewriteVargets(el, candidates, convertible, def_ty);
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                n += try rewriteVargets(op.body, candidates, convertible, def_ty);
            },
            .ctrl_while => {
                n += try rewriteVargets(op.cond_region, candidates, convertible, def_ty);
                n += try rewriteVargets(op.body_region, candidates, convertible, def_ty);
            },
            else => {},
        }
    }
    return n;
}

fn collectScInner(alloc: Allocator, region: *const Region, root: *const Region, ty: *const TyMap, out: *ValueSet) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        const is_arith = op.kind == .sc_add or op.kind == .sc_sub or op.kind == .sc_mul or op.kind == .sc_div;
        const is_cmp = op.kind == .sc_eq or op.kind == .sc_lt or op.kind == .sc_gt;
        if ((is_arith or is_cmp) and node.results.len > 0) {
            const ta = ty.get(op.a);
            const tb = ty.get(op.b);
            if (ta != null and tb != null and ta.? == .f64 and tb.? == .f64) {
                const id = node.results[0].id;
                if (is_cmp or try allUsesAcceptF64(alloc, root, id)) try out.put(id, {});
            }
        }
        switch (op.kind) {
            .ctrl_if => {
                try collectScInner(alloc, op.then_region, root, ty, out);
                if (op.else_region) |el| try collectScInner(alloc, el, root, ty, out);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectScInner(alloc, op.body, root, ty, out),
            .ctrl_while => {
                try collectScInner(alloc, op.cond_region, root, ty, out);
                try collectScInner(alloc, op.body_region, root, ty, out);
            },
            else => {},
        }
    }
}

fn rewriteScResults(region: *Region, targets: *const ValueSet) usize {
    var n: usize = 0;
    for (region.ops) |*node| {
        if (node.results.len > 0 and targets.contains(node.results[0].id)) {
            var new_kind: ?mir.OpKind = null;
            var is_cmp = false;
            switch (node.op.kind) {
                .sc_add => new_kind = .f64_add,
                .sc_sub => new_kind = .f64_sub,
                .sc_mul => new_kind = .f64_mul,
                .sc_div => new_kind = .f64_div,
                .sc_eq => {
                    new_kind = .f64_eq;
                    is_cmp = true;
                },
                .sc_lt => {
                    new_kind = .f64_lt;
                    is_cmp = true;
                },
                .sc_gt => {
                    new_kind = .f64_gt;
                    is_cmp = true;
                },
                else => {},
            }
            if (new_kind) |k| {
                node.op.kind = k;
                if (!is_cmp) node.results[0].ty = .f64;
                node.effects = node.op.defaultEffects();
                n += 1;
            }
        }
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                n += rewriteScResults(op.then_region, targets);
                if (op.else_region) |el| n += rewriteScResults(el, targets);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                n += rewriteScResults(op.body, targets);
            },
            .ctrl_while => {
                n += rewriteScResults(op.cond_region, targets);
                n += rewriteScResults(op.body_region, targets);
            },
            else => {},
        }
    }
    return n;
}

fn rewriteVarsets(region: *Region, candidates: *const VarSet, ty: *const TyMap) usize {
    var n: usize = 0;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_set => {
                if (candidates.contains(op.var_id)) {
                    if (ty.get(op.value)) |t| {
                        if (t == .f64) {
                            node.op.kind = .var_set_f64;
                            node.effects = node.op.defaultEffects();
                            n += 1;
                        }
                    }
                }
            },
            .ctrl_if => {
                n += rewriteVarsets(op.then_region, candidates, ty);
                if (op.else_region) |el| n += rewriteVarsets(el, candidates, ty);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                n += rewriteVarsets(op.body, candidates, ty);
            },
            .ctrl_while => {
                n += rewriteVarsets(op.cond_region, candidates, ty);
                n += rewriteVarsets(op.body_region, candidates, ty);
            },
            else => {},
        }
    }
    return n;
}

fn collectCastRemaps(region: *const Region, ty: *const TyMap, mask: *const MaskMap, remap: *Remap) !void {
    for (region.ops) |*node| {
        const op = &node.op;
        if (op.kind == .cast_to_bool) {
            if (ty.get(op.a)) |t| {
                if (t == .bool and node.results.len > 0) {
                    try remap.put(node.results[0].id, op.a);
                }
            }
        } else if (op.kind == .cast_to_num) {
            if (ty.get(op.a)) |t| {
                if (t == .f64) {
                    if (mask.get(op.a)) |m| {
                        if (m.always(TypeMask.NUMBER) and node.results.len > 0) {
                            try remap.put(node.results[0].id, op.a);
                        }
                    }
                }
            }
        }
        switch (op.kind) {
            .ctrl_if => {
                try collectCastRemaps(op.then_region, ty, mask, remap);
                if (op.else_region) |el| try collectCastRemaps(el, ty, mask, remap);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => try collectCastRemaps(op.body, ty, mask, remap),
            .ctrl_while => {
                try collectCastRemaps(op.cond_region, ty, mask, remap);
                try collectCastRemaps(op.body_region, ty, mask, remap);
            },
            else => {},
        }
    }
}

fn remapValue(v: *mir.ValueId, remap: *const Remap) void {
    if (remap.get(v.*)) |to| v.* = to;
}
fn remapMany(vals: []mir.ValueId, remap: *const Remap) void {
    for (vals) |*v| remapValue(v, remap);
}

fn remapOp(op: *Op, remap: *const Remap) void {
    if (remap.count() == 0) return;
    switch (op.kind) {
        .const_f64, .const_i64, .const_bool, .const_str, .var_get, .var_get_f64, .list_delete_all, .list_contents, .list_len, .ctrl_stop, .yield => {},
        .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .cast_to_str, .cast_box, .sc_str_len, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_round, .f64_sqrt, .f64_sin, .f64_cos, .f64_tan, .f64_asin, .f64_acos, .f64_atan, .f64_ln, .f64_log10, .f64_exp, .f64_pow10, .i64_to_f64, .f64_to_i64, .bool_not => remapValue(&op.a, remap),
        .list_get, .list_get_f64, .list_delete => remapValue(&op.index, remap),
        .list_index_of, .list_contains => remapValue(&op.item, remap),
        .ctrl_return => {
            if (op.return_value) |*rv| remapValue(rv, remap);
        },
        .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_eq, .sc_lt, .sc_gt, .sc_join, .sc_letter_of, .sc_str_contains, .sc_random, .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_eq, .f64_lt, .f64_gt, .i64_add, .i64_sub, .i64_mul, .i64_eq, .i64_lt, .i64_gt, .bool_and, .bool_or => {
            remapValue(&op.a, remap);
            remapValue(&op.b, remap);
        },
        .list_replace, .list_replace_f64 => {
            remapValue(&op.index, remap);
            remapValue(&op.value, remap);
        },
        .var_set, .var_set_f64, .list_push => remapValue(&op.value, remap),
        .list_insert => {
            remapValue(&op.index, remap);
            remapValue(&op.value, remap);
        },
        .host, .ext_call, .ctrl_call, .host_call => remapMany(op.args, remap),
        .list_zip => remapValue(&op.len, remap),
        .list_map_scalar => {
            remapValue(&op.scalar, remap);
            remapValue(&op.len, remap);
        },
        .ctrl_if => remapValue(&op.cond, remap),
        .ctrl_repeat, .ctrl_for_each => {
            remapValue(&op.count, remap);
            remapMany(op.init_args, remap);
        },
        .ctrl_while, .ctrl_forever => remapMany(op.init_args, remap),
        .ctrl_yield_values, .ctrl_continue => remapMany(op.values, remap),
    }
}

fn remapOperandsInRegion(region: *Region, remap: *const Remap) void {
    for (region.ops) |*node| {
        remapOp(&node.op, remap);
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                remapOperandsInRegion(op.then_region, remap);
                if (op.else_region) |el| remapOperandsInRegion(el, remap);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                remapOperandsInRegion(op.body, remap);
            },
            .ctrl_while => {
                remapOperandsInRegion(op.cond_region, remap);
                remapOperandsInRegion(op.body_region, remap);
            },
            else => {},
        }
    }
}

fn removeCastNodes(region: *Region, eliminated: *const ValueSet) usize {
    var removed: usize = 0;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                removed += removeCastNodes(op.then_region, eliminated);
                if (op.else_region) |el| removed += removeCastNodes(el, eliminated);
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                removed += removeCastNodes(op.body, eliminated);
            },
            .ctrl_while => {
                removed += removeCastNodes(op.cond_region, eliminated);
                removed += removeCastNodes(op.body_region, eliminated);
            },
            else => {},
        }
    }
    const before = region.ops.len;
    var w: usize = 0;
    for (region.ops) |*node| {
        var drop_it = false;
        if (node.op.kind == .cast_to_bool or node.op.kind == .cast_to_num) {
            if (node.results.len > 0 and eliminated.contains(node.results[0].id)) {
                drop_it = true;
            }
        }
        if (!drop_it) {
            region.ops[w] = node.*;
            w += 1;
        }
    }
    region.ops = region.ops[0..w];
    removed += before - w;
    return removed;
}

fn eliminateRedundantCasts(alloc: Allocator, root: *Region) !usize {
    var ty = TyMap.init(alloc);
    defer ty.deinit();
    var mask = MaskMap.init(alloc);
    defer mask.deinit();
    try collectDefs(root, &ty, &mask);
    var remap = Remap.init(alloc);
    defer remap.deinit();
    try collectCastRemaps(root, &ty, &mask, &remap);
    if (remap.count() == 0) return 0;
    const keys = try alloc.alloc(mir.ValueId, remap.count());
    defer alloc.free(keys);
    {
        var kit = remap.keyIterator();
        var i: usize = 0;
        while (kit.next()) |k| : (i += 1) keys[i] = k.*;
    }
    for (keys) |k| {
        var cur = remap.get(k).?;
        var seen = ValueSet.init(alloc);
        defer seen.deinit();
        try seen.put(k, {});
        while (true) {
            const nxt = remap.get(cur) orelse break;
            if (seen.contains(cur)) break;
            try seen.put(cur, {});
            cur = nxt;
        }
        try remap.put(k, cur);
    }
    remapOperandsInRegion(root, &remap);
    var eliminated = ValueSet.init(alloc);
    defer eliminated.deinit();
    var kit = remap.keyIterator();
    while (kit.next()) |k| try eliminated.put(k.*, {});
    return removeCastNodes(root, &eliminated);
}

fn specializeRoot(alloc: Allocator, root: *Region, candidates: *const VarSet) !usize {
    var count: usize = 0;

    {
        var def_ty = TyMap.init(alloc);
        defer def_ty.deinit();
        var def_mask = MaskMap.init(alloc);
        defer def_mask.deinit();
        try collectDefs(root, &def_ty, &def_mask);
        var convertible = ValueSet.init(alloc);
        defer convertible.deinit();
        try collectVargetsInner(alloc, root, candidates, root, &convertible);
        if (convertible.count() > 0) {
            count += try rewriteVargets(root, candidates, &convertible, &def_ty);
        }
    }

    while (true) {
        var ty = TyMap.init(alloc);
        defer ty.deinit();
        var mask = MaskMap.init(alloc);
        defer mask.deinit();
        try collectDefs(root, &ty, &mask);
        var to_convert = ValueSet.init(alloc);
        defer to_convert.deinit();
        try collectScInner(alloc, root, root, &ty, &to_convert);
        if (to_convert.count() == 0) break;
        const rewritten = rewriteScResults(root, &to_convert);
        count += rewritten;
        // Defensive only: collected targets always rewrite (see C++ loop).
        if (rewritten == 0) break;
    }

    {
        var ty = TyMap.init(alloc);
        defer ty.deinit();
        var mask = MaskMap.init(alloc);
        defer mask.deinit();
        try collectDefs(root, &ty, &mask);
        count += rewriteVarsets(root, candidates, &ty);
    }

    count += try eliminateRedundantCasts(alloc, root);
    return count;
}

/// Returns the number of specialized ops (C++ `runSpecialize`).
pub fn run(alloc: Allocator, module: *mir.Module) !usize {
    var total: usize = 0;
    for (module.targets) |*target| {
        var candidates = VarSet.init(alloc);
        defer candidates.deinit();
        for (target.variables) |*decl| {
            if (decl.facts.type_mask.always(TypeMask.NUMBER_OR_NAN) and
                std.math.isFinite(decl.initial_number) and
                !decl.facts.is_cloud and !decl.facts.is_monitored_slider)
            {
                try candidates.put(decl.id, {});
            }
        }
        for (target.procedures) |*proc| {
            total += try specializeRoot(alloc, &proc.body, &candidates);
        }
        for (target.scripts) |*script| {
            total += try specializeRoot(alloc, &script.body, &candidates);
        }
    }
    return total;
}

pub const runSpecialize = run;
