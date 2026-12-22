//! Constant folding (port of C++ `src/opt/const_fold.cpp`).
//!
//! Replaces pure scalar ops over known constants with `const*` ops, using
//! exact Scratch 3.0 semantics (mirroring C++ `xyo_mir/cast.hpp`; the
//! helpers are local, as in sibling `const_loop.zig`, and `trimEs`
//! mirrors `../cast.zig`). Also simplifies constant `ctrl_if` conditions
//! and removes `ctrl_repeat` with non-positive constant counts.
//!
//! Against `../mir.zig`: flat `Op` (snake_case kinds/fields, `var_id`
//! for the variable id), child regions as `*Region` (`body`,
//! `then_region`, `else_region: ?*Region`, `cond_region`, `body_region`),
//! `Region { params: []BlockParam, ops: []OpNode }`.
//! The optimizer owns the module (C++ `Module&`), so `ops` arrays are
//! duplicated before mutation and superseded top-level `ops` arrays are
//! leaked rather than freed (they may be foreign-owned). The shared
//! `empty_region` singleton is never mutated (empty regions return early).

const std = @import("std");
const mir = @import("../mir.zig");

pub const Module = mir.Module;
pub const ValueId = mir.ValueId;
pub const StrId = mir.StrId;
pub const Region = mir.Region;
pub const Op = mir.Op;
pub const OpNode = mir.OpNode;
pub const OpKind = mir.OpKind;
pub const TypeMask = mir.TypeMask;
pub const EffectMask = mir.EffectMask;

// --- Scratch cast helpers (from C++ cast.cpp) ---

fn scratchMod(a: f64, b: f64) f64 {
    var r = @rem(a, b);
    if (r / b < 0.0) r += b;
    return r;
}

fn stdRound(x: f64) f64 {
    return if (x >= 0.0) @floor(x + 0.5) else @ceil(x - 0.5);
}

const pi: f64 = 3.14159265358979323846264338327950288;

fn scratchSin(deg: f64) f64 {
    return stdRound(std.math.sin(pi * deg / 180.0) * 1e10) / 1e10;
}

fn scratchCos(deg: f64) f64 {
    return stdRound(std.math.cos(pi * deg / 180.0) * 1e10) / 1e10;
}

fn scratchTan(deg: f64) f64 {
    const angle = @rem(deg, 360.0);
    if (angle == -270.0 or angle == 90.0) return std.math.inf(f64);
    if (angle == -90.0 or angle == 270.0) return -std.math.inf(f64);
    return stdRound(std.math.tan(pi * angle / 180.0) * 1e10) / 1e10;
}

fn isEsWhitespace(cp: u32) bool {
    return switch (cp) {
        0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x0020, 0x00A0, 0x1680, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000, 0xFEFF => true,
        else => false,
    };
}

const Decoded = struct { cp: u32, len: usize };

fn decodeNext(s: []const u8, pos: usize) ?Decoded {
    if (pos >= s.len) return null;
    const b0 = s[pos];
    if (b0 < 0x80) return .{ .cp = b0, .len = 1 };
    var need: usize = 0;
    var v: u32 = 0;
    if ((b0 & 0xE0) == 0xC0) {
        need = 1;
        v = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        need = 2;
        v = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        need = 3;
        v = b0 & 0x07;
    } else {
        return .{ .cp = b0, .len = 1 };
    }
    var i: usize = 1;
    while (i <= need) : (i += 1) {
        if (pos + i >= s.len) return .{ .cp = b0, .len = 1 };
        const bi = s[pos + i];
        if ((bi & 0xC0) != 0x80) return .{ .cp = b0, .len = 1 };
        v = (v << 6) | (bi & 0x3F);
    }
    return .{ .cp = v, .len = need + 1 };
}

fn decodePrev(s: []const u8, end_pos: usize) ?Decoded {
    if (end_pos == 0 or end_pos > s.len) return null;
    var start = end_pos - 1;
    var i: usize = 0;
    while (i < 3 and start > 0) : (i += 1) {
        const b = s[start];
        if ((b & 0xC0) == 0x80) {
            start -= 1;
        } else break;
    }
    const d = decodeNext(s, start) orelse return null;
    if (start + d.len != end_pos) return .{ .cp = s[end_pos - 1], .len = 1 };
    return d;
}

fn trimEs(s: []const u8) []const u8 {
    var t = s;
    while (decodeNext(t, 0)) |d| {
        if (!isEsWhitespace(d.cp)) break;
        t = t[d.len..];
    }
    while (decodePrev(t, t.len)) |d| {
        if (!isEsWhitespace(d.cp)) break;
        t = t[0 .. t.len - d.len];
    }
    return t;
}

fn digitVal(c: u8) ?u64 {
    return switch (c) {
        '0'...'9' => c - '0',
        'a'...'f' => c - 'a' + 10,
        'A'...'F' => c - 'A' + 10,
        else => null,
    };
}

/// ECMAScript `Number(string)` (NaN on failure), then Scratch `toNumber`
/// (NaN -> 0). Mirrors C++ `cast::parseEsNumber` + `cast::toNumber`.
fn scratchToNumberStr(s_in: []const u8) f64 {
    const s = trimEs(s_in);
    if (s.len == 0) return 0.0;
    if (std.mem.eql(u8, s, "Infinity") or std.mem.eql(u8, s, "+Infinity")) return std.math.inf(f64);
    if (std.mem.eql(u8, s, "-Infinity")) return -std.math.inf(f64);

    if (s.len >= 2 and s[0] == '0' and (s[1] == 'x' or s[1] == 'X' or s[1] == 'b' or s[1] == 'B' or s[1] == 'o' or s[1] == 'O')) {
        const base: u64 = if (s[1] == 'x' or s[1] == 'X') 16 else if (s[1] == 'b' or s[1] == 'B') 2 else 8;
        const rest = s[2..];
        if (rest.len == 0) return 0.0; // NaN -> 0
        var exact: u64 = 0;
        var wide: f64 = 0;
        var overflow = false;
        for (rest) |c| {
            const d = digitVal(c) orelse return 0.0;
            if (d >= base) return 0.0;
            wide = wide * @as(f64, @floatFromInt(base)) + @as(f64, @floatFromInt(d));
            if (!overflow) {
                const shifted = @mulWithOverflow(exact, base);
                if (shifted[1] != 0) {
                    overflow = true;
                } else {
                    exact = shifted[0] +% @as(u64, @intCast(d));
                    if (exact < shifted[0]) overflow = true;
                }
            }
        }
        if (!overflow) return @floatFromInt(exact);
        return wide;
    }

    // StrDecimalLiteral validation, then parse.
    var i: usize = 0;
    if (i < s.len and (s[i] == '+' or s[i] == '-')) i += 1;
    var any_digit = false;
    while (i < s.len and std.ascii.isDigit(s[i])) : (i += 1) any_digit = true;
    if (i < s.len and s[i] == '.') {
        i += 1;
        while (i < s.len and std.ascii.isDigit(s[i])) : (i += 1) any_digit = true;
    }
    if (!any_digit) return 0.0;
    if (i < s.len and (s[i] == 'e' or s[i] == 'E')) {
        i += 1;
        if (i < s.len and (s[i] == '+' or s[i] == '-')) i += 1;
        if (i >= s.len or !std.ascii.isDigit(s[i])) return 0.0;
        while (i < s.len and std.ascii.isDigit(s[i])) i += 1;
    }
    if (i != s.len) return 0.0;
    // Zig's parseFloat yields +/-inf on overflow (no error).
    const v = std.fmt.parseFloat(f64, s) catch return 0.0;
    if (std.math.isNan(v)) return 0.0;
    return v;
}

// --- folding core ---

const ConstVal = union(enum) {
    f64: f64,
    i64: i64,
    boolean: bool,
    str: StrId,
};

const ConstMap = std.AutoHashMap(ValueId, ConstVal);

fn getConst(consts: *const ConstMap, id: ValueId) ?ConstVal {
    return consts.get(id);
}

fn getF1(consts: *const ConstMap, a: ValueId, out: *f64) bool {
    const c = getConst(consts, a) orelse return false;
    if (c != .f64) return false;
    out.* = c.f64;
    return true;
}

fn getF2(consts: *const ConstMap, a: ValueId, b: ValueId, x: *f64, y: *f64) bool {
    return getF1(consts, a, x) and getF1(consts, b, y);
}

fn getI2(consts: *const ConstMap, a: ValueId, b: ValueId, x: *i64, y: *i64) bool {
    const ca = getConst(consts, a) orelse return false;
    const cb = getConst(consts, b) orelse return false;
    if (ca != .i64 or cb != .i64) return false;
    x.* = ca.i64;
    y.* = cb.i64;
    return true;
}

fn getB2(consts: *const ConstMap, a: ValueId, b: ValueId, x: *bool, y: *bool) bool {
    const ca = getConst(consts, a) orelse return false;
    const cb = getConst(consts, b) orelse return false;
    if (ca != .boolean or cb != .boolean) return false;
    x.* = ca.boolean;
    y.* = cb.boolean;
    return true;
}

const Step = union(enum) {
    keep,
    remove,
    take_branch: bool,
    replace: struct {
        op: Op,
        val: ConstVal,
        mask: TypeMask,
    },
};

fn mkF64(v: f64) Step {
    return .{ .replace = .{
        .op = Op.constF64(v),
        .val = .{ .f64 = v },
        .mask = TypeMask.fromF64(v),
    } };
}

fn mkI64(v: i64) Step {
    return .{ .replace = .{
        .op = Op.constI64(v),
        .val = .{ .i64 = v },
        .mask = TypeMask.NUMBER_INT,
    } };
}

fn mkBool(v: bool) Step {
    return .{ .replace = .{
        .op = Op.constBool(v),
        .val = .{ .boolean = v },
        .mask = TypeMask.BOOLEAN,
    } };
}

fn scratchRound(x: f64) f64 {
    if (!std.math.isFinite(x)) return x;
    return @floor(x + 0.5);
}

fn toDegrees(rad: f64) f64 {
    return rad * (180.0 / std.math.pi);
}

/// Rust `as i64` saturating truncation.
fn saturatingF64ToI64(x: f64) i64 {
    if (std.math.isNan(x)) return 0;
    if (x >= @as(f64, @floatFromInt(std.math.maxInt(i64)))) return std.math.maxInt(i64);
    if (x <= @as(f64, @floatFromInt(std.math.minInt(i64)))) return std.math.minInt(i64);
    return @intFromFloat(x);
}

fn wrapAdd(x: i64, y: i64) i64 {
    const ux: u64 = @bitCast(x);
    const uy: u64 = @bitCast(y);
    return @bitCast(ux +% uy);
}

fn wrapSub(x: i64, y: i64) i64 {
    const ux: u64 = @bitCast(x);
    const uy: u64 = @bitCast(y);
    return @bitCast(ux -% uy);
}

fn wrapMul(x: i64, y: i64) i64 {
    const ux: u64 = @bitCast(x);
    const uy: u64 = @bitCast(y);
    return @bitCast(ux *% uy);
}

fn containsCtrlContinue(region: *const Region) bool {
    for (region.ops) |*node| {
        switch (node.op.kind) {
            .ctrl_continue => return true,
            .ctrl_if => {
                if (containsCtrlContinue(node.op.then_region)) return true;
                if (node.op.else_region) |else_region| {
                    if (containsCtrlContinue(else_region)) return true;
                }
            },
            .ctrl_repeat, .ctrl_for_each, .ctrl_forever => {
                if (containsCtrlContinue(node.op.body)) return true;
            },
            .ctrl_while => {
                if (containsCtrlContinue(node.op.cond_region)) return true;
                if (containsCtrlContinue(node.op.body_region)) return true;
            },
            else => {},
        }
    }
    return false;
}

fn recordIfConst(node: *const OpNode, consts: *ConstMap) !void {
    if (node.results.len == 0) return;
    const v: ConstVal = switch (node.op.kind) {
        .const_f64 => .{ .f64 = node.op.f64_value },
        .const_i64 => .{ .i64 = node.op.i64_value },
        .const_bool => .{ .boolean = node.op.bool_value },
        .const_str => .{ .str = node.op.str_value },
        else => return,
    };
    try consts.put(node.results[0].id, v);
}

fn plan(node: *const OpNode, consts: *const ConstMap, strings: []const []const u8) Step {
    var x: f64 = 0;
    var y: f64 = 0;
    var ix: i64 = 0;
    var iy: i64 = 0;
    var bx: bool = false;
    var by: bool = false;
    const op = &node.op;

    switch (op.kind) {
        .f64_add => return if (getF2(consts, op.a, op.b, &x, &y)) mkF64(x + y) else .keep,
        .f64_sub => return if (getF2(consts, op.a, op.b, &x, &y)) mkF64(x - y) else .keep,
        .f64_mul => return if (getF2(consts, op.a, op.b, &x, &y)) mkF64(x * y) else .keep,
        .f64_div => return if (getF2(consts, op.a, op.b, &x, &y)) mkF64(x / y) else .keep,
        .f64_mod => return if (getF2(consts, op.a, op.b, &x, &y)) mkF64(scratchMod(x, y)) else .keep,
        .f64_neg => return if (getF1(consts, op.a, &x)) mkF64(-x) else .keep,
        .f64_abs => return if (getF1(consts, op.a, &x)) mkF64(@abs(x)) else .keep,
        .f64_floor => return if (getF1(consts, op.a, &x)) mkF64(@floor(x)) else .keep,
        .f64_ceil => return if (getF1(consts, op.a, &x)) mkF64(@ceil(x)) else .keep,
        .f64_round => return if (getF1(consts, op.a, &x)) mkF64(scratchRound(x)) else .keep,
        .f64_sqrt => return if (getF1(consts, op.a, &x)) mkF64(@sqrt(x)) else .keep,
        .f64_sin => return if (getF1(consts, op.a, &x)) mkF64(scratchSin(x)) else .keep,
        .f64_cos => return if (getF1(consts, op.a, &x)) mkF64(scratchCos(x)) else .keep,
        .f64_tan => return if (getF1(consts, op.a, &x)) mkF64(scratchTan(x)) else .keep,
        .f64_asin => return if (getF1(consts, op.a, &x)) mkF64(toDegrees(std.math.asin(x))) else .keep,
        .f64_acos => return if (getF1(consts, op.a, &x)) mkF64(toDegrees(std.math.acos(x))) else .keep,
        .f64_atan => return if (getF1(consts, op.a, &x)) mkF64(toDegrees(std.math.atan(x))) else .keep,
        .f64_ln => return if (getF1(consts, op.a, &x)) mkF64(@log(x)) else .keep,
        .f64_log10 => return if (getF1(consts, op.a, &x)) mkF64(std.math.log10(x)) else .keep,
        .f64_exp => return if (getF1(consts, op.a, &x)) mkF64(@exp(x)) else .keep,
        .f64_pow10 => return if (getF1(consts, op.a, &x)) mkF64(std.math.pow(f64, 10, x)) else .keep,
        .f64_eq => return if (getF2(consts, op.a, op.b, &x, &y)) mkBool(x == y) else .keep,
        .f64_lt => return if (getF2(consts, op.a, op.b, &x, &y)) mkBool(x < y) else .keep,
        .f64_gt => return if (getF2(consts, op.a, op.b, &x, &y)) mkBool(x > y) else .keep,
        .i64_add => return if (getI2(consts, op.a, op.b, &ix, &iy)) mkI64(wrapAdd(ix, iy)) else .keep,
        .i64_sub => return if (getI2(consts, op.a, op.b, &ix, &iy)) mkI64(wrapSub(ix, iy)) else .keep,
        .i64_mul => return if (getI2(consts, op.a, op.b, &ix, &iy)) mkI64(wrapMul(ix, iy)) else .keep,
        .i64_eq => return if (getI2(consts, op.a, op.b, &ix, &iy)) mkBool(ix == iy) else .keep,
        .i64_lt => return if (getI2(consts, op.a, op.b, &ix, &iy)) mkBool(ix < iy) else .keep,
        .i64_gt => return if (getI2(consts, op.a, op.b, &ix, &iy)) mkBool(ix > iy) else .keep,
        .i64_to_f64 => {
            const c = getConst(consts, op.a) orelse return .keep;
            if (c == .i64) return mkF64(@floatFromInt(c.i64));
            return .keep;
        },
        .f64_to_i64 => {
            const c = getConst(consts, op.a) orelse return .keep;
            if (c == .f64) return mkI64(saturatingF64ToI64(c.f64));
            return .keep;
        },
        .bool_not => {
            const c = getConst(consts, op.a) orelse return .keep;
            if (c == .boolean) return mkBool(!c.boolean);
            return .keep;
        },
        .bool_and => return if (getB2(consts, op.a, op.b, &bx, &by)) mkBool(bx and by) else .keep,
        .bool_or => return if (getB2(consts, op.a, op.b, &bx, &by)) mkBool(bx or by) else .keep,
        .cast_to_num => {
            const c = getConst(consts, op.a) orelse return .keep;
            switch (c) {
                .f64 => return mkF64(c.f64),
                .i64 => return mkF64(@floatFromInt(c.i64)),
                .boolean => return mkF64(if (c.boolean) @as(f64, 1.0) else 0.0),
                .str => {
                    if (@as(usize, c.str) < strings.len) {
                        return mkF64(scratchToNumberStr(strings[c.str]));
                    }
                    return .keep;
                },
            }
        },
        .ctrl_if => {
            if (node.results.len != 0) return .keep;
            const c = getConst(consts, op.cond) orelse return .keep;
            if (c != .boolean) return .keep;
            const taken = c.boolean;
            if (op.then_region.params.len != 0) return .keep;
            if (op.else_region) |else_region| {
                if (else_region.params.len != 0) return .keep;
            }
            const branch: ?*const Region = if (taken)
                op.then_region
            else if (op.else_region) |else_region|
                else_region
            else
                null;
            if (branch) |b| {
                if (containsCtrlContinue(b)) return .keep;
            }
            return .{ .take_branch = taken };
        },
        .ctrl_repeat => {
            if (node.results.len != 0) return .keep;
            const c = getConst(consts, op.count) orelse return .keep;
            var n: f64 = 0;
            switch (c) {
                .f64 => n = if (std.math.isNan(c.f64)) 0.0 else c.f64,
                .i64 => n = @floatFromInt(c.i64),
                .boolean => n = if (c.boolean) @as(f64, 1.0) else 0.0,
                .str => {
                    if (@as(usize, c.str) >= strings.len) return .keep;
                    n = scratchToNumberStr(strings[c.str]);
                },
            }
            return if (n <= 0.0) .remove else .keep;
        },
        else => return .keep,
    }
}

fn cloneConstMap(allocator: std.mem.Allocator, src: *const ConstMap) !ConstMap {
    var dst = ConstMap.init(allocator);
    errdefer dst.deinit();
    var it = src.iterator();
    while (it.next()) |entry| {
        try dst.put(entry.key_ptr.*, entry.value_ptr.*);
    }
    return dst;
}

fn foldChildRegions(
    op: *Op,
    strings: []const []const u8,
    consts: *const ConstMap,
    allocator: std.mem.Allocator,
) error{OutOfMemory}!usize {
    switch (op.kind) {
        .ctrl_if => {
            var copy_then = try cloneConstMap(allocator, consts);
            defer copy_then.deinit();
            var n = try foldRegion(op.then_region, strings, &copy_then, allocator);
            if (op.else_region) |else_region| {
                var copy_else = try cloneConstMap(allocator, consts);
                defer copy_else.deinit();
                n += try foldRegion(else_region, strings, &copy_else, allocator);
            }
            return n;
        },
        .ctrl_repeat, .ctrl_for_each, .ctrl_forever => {
            var copy = try cloneConstMap(allocator, consts);
            defer copy.deinit();
            return foldRegion(op.body, strings, &copy, allocator);
        },
        .ctrl_while => {
            var copy_cond = try cloneConstMap(allocator, consts);
            defer copy_cond.deinit();
            var n = try foldRegion(op.cond_region, strings, &copy_cond, allocator);
            var copy_body = try cloneConstMap(allocator, consts);
            defer copy_body.deinit();
            n += try foldRegion(op.body_region, strings, &copy_body, allocator);
            return n;
        },
        else => return 0,
    }
}

/// Replaces `ops[i..i+removed]` with `insert` (shallow node copies).
/// The old array is leaked: it may be foreign-owned (`[]OpNode`).
fn spliceOps(
    allocator: std.mem.Allocator,
    ops: []const OpNode,
    i: usize,
    removed: usize,
    insert: []const OpNode,
) ![]OpNode {
    const new_len = ops.len + insert.len - removed;
    const out = try allocator.alloc(OpNode, new_len);
    @memcpy(out[0..i], ops[0..i]);
    @memcpy(out[i .. i + insert.len], insert);
    @memcpy(out[i + insert.len ..], ops[i + removed ..]);
    return out;
}

fn foldRegion(
    region: *Region,
    strings: []const []const u8,
    consts: *ConstMap,
    allocator: std.mem.Allocator,
) error{OutOfMemory}!usize {
    if (region.ops.len == 0) return 0;
    for (region.params) |*p| _ = consts.remove(p.id);
    // Work on an owned mutable copy; the incoming slice may be foreign-owned.
    var ops = try allocator.dupe(OpNode, region.ops);
    region.ops = ops;
    var folded: usize = 0;
    var i: usize = 0;
    while (i < ops.len) {
        folded += try foldChildRegions(&ops[i].op, strings, consts, allocator);
        const step = plan(&ops[i], consts, strings);
        switch (step) {
            .replace => |rep| {
                const node = &ops[i];
                node.op = rep.op;
                node.effects = EffectMask.PURE;
                if (node.results.len != 0) {
                    const results = try allocator.dupe(mir.OpResult, node.results);
                    results[0].mask = rep.mask;
                    node.results = results;
                    try consts.put(node.results[0].id, rep.val);
                }
                folded += 1;
                i += 1;
            },
            .take_branch => |taken| {
                // `plan` only emits this for ctrlIf.
                const branch_ops: []const OpNode = blk: {
                    const op = &ops[i].op;
                    if (taken) break :blk op.then_region.ops;
                    if (op.else_region) |else_region| break :blk else_region.ops;
                    break :blk &.{};
                };
                const n = branch_ops.len;
                ops = try spliceOps(allocator, ops, i, 1, branch_ops);
                region.ops = ops;
                for (0..n) |j| {
                    try recordIfConst(&ops[i + j], consts);
                }
                folded += 1;
                i += n;
            },
            .remove => {
                ops = try spliceOps(allocator, ops, i, 1, &.{});
                region.ops = ops;
                folded += 1;
            },
            .keep => {
                try recordIfConst(&ops[i], consts);
                i += 1;
            },
        }
    }
    return folded;
}

pub fn runConstFold(allocator: std.mem.Allocator, module: *Module) !usize {
    const strings = module.strings;
    var total: usize = 0;
    while (true) {
        var changed: usize = 0;
        const targets: []mir.Target = @constCast(module.targets);
        for (targets) |*target| {
            const procs: []mir.Procedure = @constCast(target.procedures);
            for (procs) |*proc| {
                var consts = ConstMap.init(allocator);
                defer consts.deinit();
                changed += try foldRegion(&proc.body, strings, &consts, allocator);
            }
            const scripts: []mir.Script = @constCast(target.scripts);
            for (scripts) |*script| {
                var consts = ConstMap.init(allocator);
                defer consts.deinit();
                changed += try foldRegion(&script.body, strings, &consts, allocator);
            }
        }
        total += changed;
        if (changed == 0) break;
    }
    return total;
}
