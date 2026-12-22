// xyo-mir dialect passes (Zig port of `src/dialect/dialect_passes.cpp`).
//
// Passes: canonicalize (constant folding), CSE, hoistIfDuplicates,
// DCE, promoteNumericLoopVars, inlineSmallProcedures, plus the
// pipeline helpers foldConstantRepeatLoops, hoistInvariantListSearch,
// fuseNumericListToNum and promoteNumericArith, composed by
// runStandardPipeline.
//
// Constant evaluation goes through `dialect_ir.EvalHooks` (pure
// defaults unless the host registers real runtime evaluators).
//
// Port notes vs the C++ original:
//  * C++ getenv gates (XYO_MLIR_NOPROMOTE, XYO_MLIR_NOHOIST,
//    XYO_MLIR_NOCONSTLOOP, XYO_MLIR_NOFUSENUM, XYO_MLIR_NONESTPROMOTE,
//    XYO_MLIR_PROMOTE_WARP_ONLY, XYO_MLIR_INLINE_MAX/FMAX,
//    XYO_MLIR_CMPGUARD, ...) become fields of `PassOptions`; the pure
//    Zig port stays WASM-compatible (no environ access).
//  * The numeric loop promoter is ported in its direct form:
//    loop-carried (bits, f64) pairs ('b') or proven i32 ('i') block
//    arguments with spill/reload around yields and nested loops.
//    C++'s guarded/box-repeating loop-duplication variants and the
//    'p'/'d' pair kinds are not reproduced; such loops fall back to
//    the direct 'b' promotion instead of the guarded 'i' copy.
//  * All passes are fallible (`!void` / `!u64`) for OOM propagation.

const std = @import("std");
const ir = @import("dialect_ir.zig");

pub const Allocator = ir.Allocator;
pub const Module = ir.Module;
pub const Op = ir.Op;
pub const Block = ir.Block;
pub const Region = ir.Region;
pub const Value = ir.Value;
pub const Type = ir.Type;
pub const Attr = ir.Attr;
pub const AttrMap = ir.AttrMap;
pub const AttrEntry = ir.AttrEntry;

pub const PassStats = ir.PassStats;

pub const PassOptions = struct {
    fold_const_loops: bool = true, // !XYO_MLIR_NOCONSTLOOP
    promote: bool = true, // !XYO_MLIR_NOPROMOTE
    hoist_if_duplicates: bool = true, // !XYO_MLIR_NOHOIST
    post_cse: bool = true, // !XYO_MLIR_NOPOSTCSE
    fuse_numeric_list: bool = true, // !XYO_MLIR_NOFUSENUM
    nested_loop_promote: bool = true, // !XYO_MLIR_NONESTPROMOTE
    promote_warp_only: bool = false, // XYO_MLIR_PROMOTE_WARP_ONLY
    cmp_guard: bool = false, // XYO_MLIR_CMPGUARD (default off)
    inline_max_callee_ops: usize = 200, // XYO_MLIR_INLINE_MAX
    inline_max_fn_ops: usize = 2500, // XYO_MLIR_INLINE_FMAX
};

fn nameIs(op: *const Op, n: []const u8) bool {
    return std.mem.eql(u8, op.name, n);
}
fn nameIn(op: *const Op, list: []const []const u8) bool {
    for (list) |n| {
        if (std.mem.eql(u8, op.name, n)) return true;
    }
    return false;
}
fn startsWith(s: []const u8, prefix: []const u8) bool {
    return std.mem.startsWith(u8, s, prefix);
}
fn endsWith(s: []const u8, suffix: []const u8) bool {
    return std.mem.endsWith(u8, s, suffix);
}

// ================================================================ helpers ====

fn blockTerminated(b: *const Block) bool {
    const last = b.lastOp() orelse return false;
    return ir.isTerminator(last.name);
}

pub const BlockVisitor = *const fn (ctx: ?*anyopaque, blk: *Block) Allocator.Error!void;

fn walkBlockTree(blk: *Block, ctx: ?*anyopaque, visitor: BlockVisitor) Allocator.Error!void {
    try visitor(ctx, blk);
    for (blk.ops.items) |op| {
        for (op.regions.items) |r| {
            for (r.blocks.items) |child| try walkBlockTree(child, ctx, visitor);
        }
    }
}

pub fn walkBlocks(m: *Module, ctx: ?*anyopaque, visitor: BlockVisitor) Allocator.Error!void {
    for (m.functions_.items) |*f| {
        if (f.body) |b| try walkBlockTree(b, ctx, visitor);
    }
}

const CollectBlocksCtx = struct { list: *std.ArrayList(*Block), alloc: Allocator };
fn collectBlocksVisit(ctx: ?*anyopaque, blk: *Block) Allocator.Error!void {
    const c: *CollectBlocksCtx = @ptrCast(@alignCast(ctx.?));
    try c.list.append(c.alloc, blk);
}

/// Every block in the module (function bodies + nested regions),
/// preorder. Caller owns the slice.
pub fn collectBlocks(m: *Module) ![]*Block {
    var list: std.ArrayList(*Block) = .empty;
    errdefer list.deinit(m.alloc);
    var c = CollectBlocksCtx{ .list = &list, .alloc = m.alloc };
    try walkBlocks(m, &c, collectBlocksVisit);
    return list.toOwnedSlice(m.alloc);
}

pub fn insertBefore(alloc: Allocator, blk: *Block, index: usize, op: *Op) !*Op {
    op.parent = blk;
    try blk.ops.insert(alloc, index, op);
    return op;
}
pub fn insertAfter(alloc: Allocator, blk: *Block, index: usize, op: *Op) !*Op {
    return insertBefore(alloc, blk, index + 1, op);
}

const ReplaceUsesCtx = struct {
    from: *Op,
    from_index: u32,
    to: Value,
};
fn replaceUsesVisit(ctx: ?*anyopaque, op: *Op) void {
    const c: *ReplaceUsesCtx = @ptrCast(@alignCast(ctx.?));
    for (op.operands.items) |*operand| {
        if (operand.op == c.from and operand.index == c.from_index)
            operand.* = c.to;
    }
}

/// Replace every use of `from[from_index]` in the module with `to`.
pub fn replaceAllUses(m: *Module, from: *Op, from_index: u32, to: Value) void {
    var c = ReplaceUsesCtx{ .from = from, .from_index = from_index, .to = to };
    m.forEachOp(&c, replaceUsesVisit);
}

pub fn eraseFromBlock(alloc: Allocator, blk: *Block, op: *Op) void {
    for (blk.ops.items, 0..) |o, i| {
        if (o == op) {
            _ = blk.ops.orderedRemove(i);
            return;
        }
    }
    _ = alloc;
}

fn makeConstant(m: *Module, t: Type, name: []const u8, entries: []const AttrEntry) !Value {
    const op = try m.createE(name, &.{}, &.{t}, entries);
    return op.result(0);
}
fn makeBoxedConst(m: *Module, bits: u64) !Value {
    return makeConstant(m, Type.value(), "xyo.const", &.{
        .{ .key = "bits", .value = Attr.integer(@bitCast(bits)) },
    });
}

fn constF64(op: *const Op, out: *f64) bool {
    const a = op.attr("d") orelse return false;
    if (a.* != .double) return false;
    out.* = a.double;
    return true;
}
fn constBits(op: *const Op, out: *u64) bool {
    const a = op.attr("bits") orelse return false;
    if (a.* != .int) return false;
    out.* = @bitCast(a.int);
    return true;
}
fn constBitsOf(op: *const Op, out: *u64) bool {
    if (!nameIs(op, "xyo.const")) return false;
    return constBits(op, out);
}
fn isNumericBits(bits: u64) bool {
    return ir.val.isNumberBits(bits);
}
fn isOpaqueHeapString(bits: u64) bool {
    return ir.val.isStringBits(bits) and bits != ir.val.kEmptyStr;
}
fn heapStringPtr(bits: u64) usize {
    if (!isOpaqueHeapString(bits)) return 0;
    return @intCast(bits & ir.val.kPtrMask);
}
fn canPinHeapString(bits: u64) bool {
    if (heapStringPtr(bits) == 0) return false;
    if (ir.getEvalHooks().int_literal_bits == null) return false;
    return true;
}

/// Constant numeric value of a Value (boxed const via hook to_number,
/// or const.f64). Strings-as-numbers are handled through the hook.
pub fn constNumValue(v: Value, out: *f64) bool {
    const op = v.op orelse return false;
    if (nameIs(op, "xyo.const.f64")) return constF64(op, out);
    if (!nameIs(op, "xyo.const")) return false;
    var bits: u64 = 0;
    if (!constBits(op, &bits)) return false;
    out.* = hx_to_num(bits);
    return true;
}

/// Integer literal value from xyo.const / xyo.const.f64 in i32 range.
pub fn intConstValue(v: Value, out: *i64) bool {
    const op = v.op orelse return false;
    if (nameIs(op, "xyo.const")) {
        var bits: u64 = 0;
        if (!constBits(op, &bits)) return false;
        if (isOpaqueHeapString(bits) and ir.getEvalHooks().int_literal_bits == null)
            return false;
        return ir.intLiteralBits(bits, out);
    }
    if (nameIs(op, "xyo.const.f64")) {
        const a = op.attr("d") orelse return false;
        if (a.* != .double) return false;
        const d = a.double;
        if (std.math.isNan(d) or d < -2147483648.0 or d > 2147483647.0) return false;
        if (@trunc(d) != d) return false;
        out.* = @intFromFloat(d);
        return true;
    }
    return false;
}

fn renameOp(alloc: Allocator, op: *Op, new_name: []const u8) !void {
    const owned = try alloc.dupe(u8, new_name);
    if (op.name.len > 0) alloc.free(op.name);
    op.name = owned;
}
fn clearAttrMap(alloc: Allocator, op: *Op) void {
    var it = op.attrs.iterator();
    while (it.next()) |e| {
        alloc.free(e.key_ptr.*);
        if (e.value_ptr.* == .str) alloc.free(e.value_ptr.*.str);
    }
    op.attrs.deinit(alloc);
    op.attrs = .empty;
}
fn setAttr(alloc: Allocator, op: *Op, key: []const u8, value: Attr) !void {
    if (op.attrs.getPtr(key)) |slot| {
        if (slot.* == .str) alloc.free(slot.str);
        slot.* = value;
        return;
    }
    const owned_key = try alloc.dupe(u8, key);
    errdefer alloc.free(owned_key);
    const owned_val: Attr = if (value == .str)
        .{ .str = try alloc.dupe(u8, value.str) }
    else
        value;
    try op.attrs.put(alloc, owned_key, owned_val);
}

// ============================================================ hook wrappers ====

fn hx_add(a: u64, b: u64) u64 {
    const h = ir.getEvalHooks();
    return if (h.add) |f| f(a, b) else ir.val.kUndefined;
}
fn hx_sub(a: u64, b: u64) u64 {
    const h = ir.getEvalHooks();
    return if (h.sub) |f| f(a, b) else ir.val.kUndefined;
}
fn hx_mul(a: u64, b: u64) u64 {
    const h = ir.getEvalHooks();
    return if (h.mul) |f| f(a, b) else ir.val.kUndefined;
}
fn hx_div(a: u64, b: u64) u64 {
    const h = ir.getEvalHooks();
    return if (h.div) |f| f(a, b) else ir.val.kUndefined;
}
fn hx_mod(a: u64, b: u64) u64 {
    const h = ir.getEvalHooks();
    return if (h.mod) |f| f(a, b) else ir.val.kUndefined;
}
fn hx_lt(a: u64, b: u64) i32 {
    const h = ir.getEvalHooks();
    return if (h.lt) |f| f(a, b) else 0;
}
fn hx_gt(a: u64, b: u64) i32 {
    const h = ir.getEvalHooks();
    return if (h.gt) |f| f(a, b) else 0;
}
fn hx_eq(a: u64, b: u64) i32 {
    const h = ir.getEvalHooks();
    return if (h.eq) |f| f(a, b) else 0;
}
fn hx_truthy(a: u64) i32 {
    const h = ir.getEvalHooks();
    return if (h.truthy) |f| f(a) else 0;
}
fn hx_to_num(a: u64) f64 {
    const h = ir.getEvalHooks();
    return if (h.to_num) |f| f(a) else 0.0;
}
fn hx_int_exact_ok(a: u64, nonneg: i32) i32 {
    const h = ir.getEvalHooks();
    return if (h.int_exact_ok) |f| f(a, nonneg) else 0;
}
fn hx_num(d: f64) u64 {
    const h = ir.getEvalHooks();
    return if (h.num) |f| f(d) else ir.val.numCanonicalBits(d);
}
fn hx_round(d: f64) f64 {
    const h = ir.getEvalHooks();
    return if (h.round) |f| f(d) else 0.0;
}
fn hx_join(a: u64, b: u64) u64 {
    const h = ir.getEvalHooks();
    return if (h.join) |f| f(a, b) else ir.val.kUndefined;
}

fn repeatTripCount(c: f64) i64 {
    if (!std.math.isFinite(c) or c > 1e9) return -1;
    if (c < 0.5) return 0;
    return @intFromFloat(@floor(c + 0.5));
}

// ================================================================ canonicalize ====

const Folder = struct {
    m: *Module,
    folded: u64 = 0,

    fn replaceWithBoxed(self: *Folder, blk: *Block, index: usize, op: *Op, bits: u64) !bool {
        const c = try makeBoxedConst(self.m, bits);
        _ = try insertBefore(self.m.alloc, blk, index, c.op.?);
        replaceAllUses(self.m, op, 0, c);
        eraseFromBlock(self.m.alloc, blk, op);
        self.folded += 1;
        return true;
    }
    fn replaceWithF64(self: *Folder, blk: *Block, index: usize, op: *Op, d: f64) !bool {
        const c = try makeConstant(self.m, Type.f64(), "xyo.const.f64", &.{
            .{ .key = "d", .value = Attr.real(d) },
        });
        _ = try insertBefore(self.m.alloc, blk, index, c.op.?);
        replaceAllUses(self.m, op, 0, c);
        eraseFromBlock(self.m.alloc, blk, op);
        self.folded += 1;
        return true;
    }
    fn replaceWithBool(self: *Folder, blk: *Block, index: usize, op: *Op, v: bool) !bool {
        return self.replaceWithBoxed(blk, index, op, if (v) ir.val.kTrue else ir.val.kFalse);
    }

    fn run(self: *Folder, blk: *Block) !void {
        var i: usize = 0;
        while (i < blk.ops.items.len) {
            const op = blk.ops.items[i];
            if (try self.foldOp(blk, i, op)) continue;
            i += 1;
        }
    }

    fn boxedNum(op: *const Op, k: usize, out: *f64) bool {
        if (k >= op.operands.items.len) return false;
        const v = op.operands.items[k];
        const src = v.op orelse return false;
        var bits: u64 = 0;
        if (!constBits(src, &bits) or !isNumericBits(bits)) return false;
        out.* = hx_to_num(bits);
        return true;
    }
    fn f64Const(op: *const Op, k: usize, out: *f64) bool {
        if (k >= op.operands.items.len) return false;
        const src = op.operands.items[k].op orelse return false;
        return constF64(src, out);
    }

    fn foldOp(self: *Folder, blk: *Block, i: usize, op: *Op) !bool {
        const n = op.name;
        if (nameIs(op, "xyo.int_exact_ok") and op.operands.items.len == 1 and
            op.operands.items[0].op != null)
        {
            const src = op.operands.items[0].op.?;
            var bits: u64 = 0;
            var have = false;
            if (nameIs(src, "xyo.const") and constBits(src, &bits)) {
                have = true;
            } else if (nameIs(src, "xyo.const.f64")) {
                var d: f64 = 0;
                if (constF64(src, &d)) {
                    bits = @bitCast(d);
                    have = true;
                }
            }
            if (have) {
                const nonneg = op.attrInt("nonneg", 0) != 0;
                const ok = hx_int_exact_ok(bits, if (nonneg) @as(i32, 1) else 0) != 0;
                const c = try makeConstant(self.m, Type.boolean(), "xyo.const", &.{
                    .{ .key = "bits", .value = Attr.integer(if (ok) 1 else 0) },
                });
                _ = try insertBefore(self.m.alloc, blk, i, c.op.?);
                replaceAllUses(self.m, op, 0, c);
                eraseFromBlock(self.m.alloc, blk, op);
                self.folded += 1;
                return true;
            }
        }
        if (nameIs(op, "xyo.add") or nameIs(op, "xyo.sub") or
            nameIs(op, "xyo.mul") or nameIs(op, "xyo.div") or nameIs(op, "xyo.mod"))
        {
            var a: f64 = 0;
            var c: f64 = 0;
            if (!boxedNum(op, 0, &a) or !boxedNum(op, 1, &c)) return false;
            const ab = ir.val.numCanonicalBits(a);
            const cb = ir.val.numCanonicalBits(c);
            const bits: u64 = if (nameIs(op, "xyo.add"))
                hx_add(ab, cb)
            else if (nameIs(op, "xyo.sub"))
                hx_sub(ab, cb)
            else if (nameIs(op, "xyo.mul"))
                hx_mul(ab, cb)
            else if (nameIs(op, "xyo.div"))
                hx_div(ab, cb)
            else
                hx_mod(ab, cb);
            return self.replaceWithBoxed(blk, i, op, bits);
        }
        if (nameIs(op, "xyo.add.f") or nameIs(op, "xyo.sub.f") or
            nameIs(op, "xyo.mul.f") or nameIs(op, "xyo.div.f") or
            nameIs(op, "xyo.mod.f"))
        {
            var a: f64 = 0;
            var c: f64 = 0;
            if (!f64Const(op, 0, &a) or !f64Const(op, 1, &c)) return false;
            const r: f64 = if (nameIs(op, "xyo.add.f"))
                a + c
            else if (nameIs(op, "xyo.sub.f"))
                a - c
            else if (nameIs(op, "xyo.mul.f"))
                a * c
            else if (nameIs(op, "xyo.div.f"))
                a / c
            else
                ir.cast.scratchMod(a, c);
            return self.replaceWithF64(blk, i, op, r);
        }
        if (nameIs(op, "xyo.lt") or nameIs(op, "xyo.gt") or nameIs(op, "xyo.eq")) {
            var a: f64 = 0;
            var c: f64 = 0;
            if (!boxedNum(op, 0, &a) or !boxedNum(op, 1, &c)) return false;
            const ab = ir.val.numCanonicalBits(a);
            const cb = ir.val.numCanonicalBits(c);
            const r: i32 = if (nameIs(op, "xyo.lt"))
                hx_lt(ab, cb)
            else if (nameIs(op, "xyo.gt"))
                hx_gt(ab, cb)
            else
                hx_eq(ab, cb);
            return self.replaceWithBool(blk, i, op, r != 0);
        }
        if (nameIs(op, "xyo.truthy")) {
            var a: f64 = 0;
            if (!boxedNum(op, 0, &a)) return false;
            const ab = ir.val.numCanonicalBits(a);
            return self.replaceWithBool(blk, i, op, hx_truthy(ab) != 0);
        }
        if (nameIs(op, "xyo.to_num")) {
            var a: f64 = 0;
            if (!boxedNum(op, 0, &a)) {
                if (op.operands.items.len == 1 and
                    op.operands.items[0].op != null and
                    nameIs(op.operands.items[0].op.?, "xyo.const"))
                {
                    var bits: u64 = 0;
                    if (constBits(op.operands.items[0].op.?, &bits))
                        return self.replaceWithF64(blk, i, op, hx_to_num(bits));
                }
                return false;
            }
            return self.replaceWithF64(blk, i, op, hx_to_num(ir.val.numCanonicalBits(a)));
        }
        if (nameIs(op, "xyo.from_num")) {
            var a: f64 = 0;
            if (!f64Const(op, 0, &a)) return false;
            return self.replaceWithBoxed(blk, i, op, hx_num(a));
        }
        if (nameIs(op, "xyo.round")) {
            var a: f64 = 0;
            if (!boxedNum(op, 0, &a)) return false;
            return self.replaceWithBoxed(blk, i, op, hx_num(hx_round(a)));
        }
        if (nameIs(op, "xyo.round.f")) {
            var a: f64 = 0;
            if (!f64Const(op, 0, &a)) return false;
            return self.replaceWithF64(blk, i, op, hx_round(a));
        }
        _ = n;
        return false;
    }
};

/// Constant folding and trivial simplifications.
pub fn canonicalize(alloc: Allocator, m: *Module, stats: ?*PassStats) !void {
    _ = alloc; // module arena allocator is authoritative
    var f = Folder{ .m = m };
    const blocks = try collectBlocks(m);
    defer m.alloc.free(blocks);
    for (blocks) |blk| try f.run(blk);
    if (stats) |s| s.folded += f.folded;
}

// ================================================================ CSE ====

pub fn cseKey(alloc: Allocator, op: *Op) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(alloc);
    try list.appendSlice(alloc, op.name);
    try list.append(alloc, '(');
    for (op.operands.items) |v| {
        if (v.op) |o| {
            try list.print(alloc, "o{d}:{d},", .{ o.debug_id, v.index });
        } else if (v.block) |b| {
            try list.print(alloc, "b{x}:{d},", .{ @intFromPtr(b), v.arg_index });
        } else {
            try list.appendSlice(alloc, "?,");
        }
    }
    try list.append(alloc, ')');
    const keys = try ir.sortedAttrKeys(alloc, &op.attrs);
    defer alloc.free(keys);
    for (keys) |k| {
        try list.appendSlice(alloc, k);
        try list.append(alloc, '=');
        const a = op.attrs.get(k).?;
        switch (a) {
            .double => |d| try list.print(alloc, "d{x};", .{@as(u64, @bitCast(d))}),
            .int => |v| try list.print(alloc, "i{d};", .{v}),
            .str => |s| {
                try list.append(alloc, 's');
                try list.appendSlice(alloc, s);
                try list.append(alloc, ';');
            },
            .none => {},
        }
    }
    return list.toOwnedSlice(alloc);
}

pub fn cseEligible(op: *const Op) bool {
    return nameIn(op, &.{
        "xyo.const",    "xyo.const.f64", "xyo.add",     "xyo.sub",
        "xyo.mul",      "xyo.div",       "xyo.mod",     "xyo.add.f",
        "xyo.sub.f",    "xyo.mul.f",     "xyo.div.f",   "xyo.mod.f",
        "xyo.round",    "xyo.round.f",   "xyo.mathop",  "xyo.mathop.f",
        "xyo.to_num",   "xyo.from_num",  "xyo.const.i", "xyo.add.i",
        "xyo.sub.i",    "xyo.mul.i",     "xyo.mod.i",   "xyo.cmp.i",
        "xyo.from_int", "xyo.to_int",
    });
}

/// Per-block CSE; the table clears at side-effecting ops.
pub fn cse(alloc: Allocator, m: *Module, stats: ?*PassStats) !void {
    var hits: u64 = 0;
    const blocks = try collectBlocks(m);
    defer alloc.free(blocks);
    for (blocks) |blk| {
        var table: std.StringArrayHashMapUnmanaged(Value) = .empty;
        defer {
            var it = table.iterator();
            while (it.next()) |e| alloc.free(e.key_ptr.*);
            table.deinit(alloc);
        }
        var dead: std.ArrayList(*Op) = .empty;
        defer dead.deinit(alloc);
        for (blk.ops.items) |op| {
            if (ir.isTerminator(op.name)) continue;
            if (!cseEligible(op)) {
                table.clearRetainingCapacity();
                continue;
            }
            const key = try cseKey(alloc, op);
            if (table.get(key)) |prev| {
                alloc.free(key);
                replaceAllUses(m, op, 0, prev);
                try dead.append(alloc, op);
                hits += 1;
            } else {
                try table.put(alloc, key, op.result(0));
            }
        }
        for (dead.items) |op| eraseFromBlock(alloc, blk, op);
    }
    if (stats) |s| s.cse += hits;
}

// ================================================================ DCE ====

fn runDce(m: *Module, removed: *u64) !void {
    const alloc = m.alloc;
    var changed = true;
    while (changed) {
        changed = false;
        var used: std.AutoHashMapUnmanaged(*Op, void) = .empty;
        defer used.deinit(alloc);
        const all_ops = try m.collectOps();
        defer alloc.free(all_ops);
        for (all_ops) |op| {
            for (op.operands.items) |v| {
                if (v.op) |o| try used.put(alloc, o, {});
            }
        }
        const blocks = try collectBlocks(m);
        defer alloc.free(blocks);
        var dead: std.ArrayList(struct { blk: *Block, op: *Op }) = .empty;
        defer dead.deinit(alloc);
        for (blocks) |blk| {
            for (blk.ops.items) |op| {
                if (ir.isPure(op.name) and !used.contains(op) and
                    op.result_types.items.len > 0)
                    try dead.append(alloc, .{ .blk = blk, .op = op });
            }
        }
        for (dead.items) |d| {
            eraseFromBlock(alloc, d.blk, d.op);
            removed.* += 1;
            changed = true;
        }
    }
}

/// Remove unused pure ops (fixpoint).
pub fn dce(alloc: Allocator, m: *Module, stats: ?*PassStats) !void {
    _ = alloc;
    var removed: u64 = 0;
    try runDce(m, &removed);
    if (stats) |s| s.dce += removed;
}

// ================================================================ hoistIfDuplicates ====

fn hoistValKey(alloc: Allocator, v: Value) ![]u8 {
    if (v.op == null) {
        if (v.block == null) return alloc.dupe(u8, "?");
        return std.fmt.allocPrint(alloc, "b{x}:{d}", .{ @intFromPtr(v.block.?), v.arg_index });
    }
    const op = v.op.?;
    if (nameIs(op, "xyo.const")) {
        const a = op.attr("bits");
        if (a != null and a.?.* == .int)
            return std.fmt.allocPrint(alloc, "c:i{d}", .{a.?.int});
        return alloc.dupe(u8, "?");
    }
    if (nameIs(op, "xyo.const.f64")) {
        const a = op.attr("d");
        if (a != null and a.?.* == .double) {
            const u: u64 = @bitCast(a.?.double);
            return std.fmt.allocPrint(alloc, "c:d{d}", .{u});
        }
        return alloc.dupe(u8, "?");
    }
    if (nameIs(op, "xyo.const.i")) {
        return std.fmt.allocPrint(alloc, "c:I{d}", .{op.attrInt("v", 0)});
    }
    return std.fmt.allocPrint(alloc, "o{x}:{d}", .{ @intFromPtr(op), v.index });
}

fn hoistAttrKey(alloc: Allocator, op: *const Op) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(alloc);
    const keys = try ir.sortedAttrKeys(alloc, &op.attrs);
    defer alloc.free(keys);
    for (keys) |k| {
        try list.appendSlice(alloc, k);
        try list.append(alloc, '=');
        const a = op.attrs.get(k).?;
        switch (a) {
            .int => |v| try list.print(alloc, "{d}", .{v}),
            .double => |d| try list.print(alloc, "{d}", .{@as(u64, @bitCast(d))}),
            .str => |s| try list.appendSlice(alloc, s),
            .none => {},
        }
        try list.append(alloc, ';');
    }
    return list.toOwnedSlice(alloc);
}

fn hoistScopeKey(alloc: Allocator, op: *const Op, args: []const Value) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(alloc);
    try list.appendSlice(alloc, op.name);
    try list.append(alloc, '(');
    for (args) |a| {
        const k = try hoistValKey(alloc, a);
        defer alloc.free(k);
        try list.appendSlice(alloc, k);
        try list.append(alloc, ',');
    }
    try list.append(alloc, ')');
    const ak = try hoistAttrKey(alloc, op);
    defer alloc.free(ak);
    try list.appendSlice(alloc, ak);
    return list.toOwnedSlice(alloc);
}

/// List id+name of a `xyo.list.ptr` value, or null. Caller owns.
fn listIdOf(alloc: Allocator, v: Value) !?[]u8 {
    const op = v.op orelse return null;
    if (!nameIs(op, "xyo.list.ptr")) return null;
    const s = try std.fmt.allocPrint(alloc, "{s}\x1f{s}", .{
        op.attrStr("id"), op.attrStr("name"),
    });
    return s;
}

fn isListStoreName(n: []const u8) bool {
    return std.mem.eql(u8, n, "xyo.list.replace") or
        std.mem.eql(u8, n, "xyo.list.replace.i") or
        std.mem.eql(u8, n, "xyo.list.add") or
        std.mem.eql(u8, n, "xyo.list.insert") or
        std.mem.eql(u8, n, "xyo.list.delete") or
        std.mem.eql(u8, n, "xyo.list.deleteall");
}
fn isListReadName(n: []const u8) bool {
    return std.mem.eql(u8, n, "xyo.list.item") or
        std.mem.eql(u8, n, "xyo.list.item.i") or
        std.mem.eql(u8, n, "xyo.list.item.num") or
        std.mem.eql(u8, n, "xyo.list.item.num.i") or
        std.mem.eql(u8, n, "xyo.list.itemnum") or
        std.mem.eql(u8, n, "xyo.list.length") or
        std.mem.eql(u8, n, "xyo.list.contains") or
        std.mem.eql(u8, n, "xyo.list.contents");
}
fn isNoIndexRead(n: []const u8) bool {
    return std.mem.eql(u8, n, "xyo.list.length") or
        std.mem.eql(u8, n, "xyo.list.contents");
}

fn deepVisitOp(root: *Op, ctx: ?*anyopaque, visitor: *const fn (?*anyopaque, *Op) void) void {
    visitor(ctx, root);
    for (root.regions.items) |r| {
        for (r.blocks.items) |blk| {
            for (blk.ops.items) |o| deepVisitOp(o, ctx, visitor);
        }
    }
}

const DeepRewriteCtx = struct { dead_op: *Op, to: Value };
fn deepRewriteVisit(ctx: ?*anyopaque, op: *Op) void {
    const c: *DeepRewriteCtx = @ptrCast(@alignCast(ctx.?));
    for (op.operands.items) |*operand| {
        if (operand.op == c.dead_op) operand.* = c.to;
    }
}
const DeepUsedCtx = struct { target: *Op, used: *bool };
fn deepUsedVisit(ctx: ?*anyopaque, op: *Op) void {
    const c: *DeepUsedCtx = @ptrCast(@alignCast(ctx.?));
    if (c.used.* or op == c.target) return;
    for (op.operands.items) |operand| {
        if (operand.op == c.target) {
            c.used.* = true;
            return;
        }
    }
}

fn hoistProcessIf(
    alloc: Allocator,
    blk: *Block,
    op: *Op,
    hits: *u64,
) !void {
    if (op.regions.items.len != 2) return;
    var rb: [2]*Block = undefined;
    for (0..2) |r| {
        const region = op.regions.items[r];
        if (region.blocks.items.len != 1) return;
        rb[r] = region.blocks.items[0];
    }
    // Parent scope: pure ops and list reads before the if.
    var scope: std.StringArrayHashMapUnmanaged(Value) = .empty;
    defer {
        var it = scope.iterator();
        while (it.next()) |e| alloc.free(e.key_ptr.*);
        scope.deinit(alloc);
    }
    var read_lists: std.StringArrayHashMapUnmanaged([]const u8) = .empty;
    defer {
        var it = read_lists.iterator();
        while (it.next()) |e| {
            alloc.free(e.key_ptr.*);
            alloc.free(e.value_ptr.*);
        }
        read_lists.deinit(alloc);
    }
    for (blk.ops.items) |po| {
        if (po == op) break;
        if (ir.isTerminator(po.name)) continue;
        if (isListStoreName(po.name)) {
            var lid: ?[]u8 = null;
            if (po.operands.items.len > 0)
                lid = try listIdOf(alloc, po.operands.items[0]);
            const unknown = lid == null or lid.?.len == 0;
            if (unknown) {
                if (lid) |l| alloc.free(l);
                // Drop all tracked reads.
                var it = scope.iterator();
                while (it.next()) |e| {
                    if (read_lists.get(e.key_ptr.*) != null) {
                        // mark for removal below via rebuild
                    }
                }
                // Rebuild scope without read entries.
                var nscope: std.StringArrayHashMapUnmanaged(Value) = .empty;
                errdefer nscope.deinit(alloc);
                var nit = scope.iterator();
                while (nit.next()) |e| {
                    if (read_lists.contains(e.key_ptr.*)) {
                        alloc.free(e.key_ptr.*);
                    } else {
                        try nscope.put(alloc, e.key_ptr.*, e.value_ptr.*);
                    }
                }
                scope.deinit(alloc);
                scope = nscope;
            } else {
                const l = lid.?;
                var nscope: std.StringArrayHashMapUnmanaged(Value) = .empty;
                errdefer nscope.deinit(alloc);
                var nreads: std.StringArrayHashMapUnmanaged([]const u8) = .empty;
                errdefer {
                    var it2 = nreads.iterator();
                    while (it2.next()) |e| {
                        alloc.free(e.key_ptr.*);
                        alloc.free(e.value_ptr.*);
                    }
                    nreads.deinit(alloc);
                }
                var nit = scope.iterator();
                while (nit.next()) |e| {
                    if (read_lists.get(e.key_ptr.*)) |rl| {
                        if (std.mem.eql(u8, rl, l)) {
                            alloc.free(e.key_ptr.*);
                            continue;
                        }
                    }
                    try nscope.put(alloc, e.key_ptr.*, e.value_ptr.*);
                }
                var rit = read_lists.iterator();
                while (rit.next()) |e| {
                    if (std.mem.eql(u8, e.value_ptr.*, l)) {
                        alloc.free(e.key_ptr.*);
                        alloc.free(e.value_ptr.*);
                    } else {
                        try nreads.put(alloc, e.key_ptr.*, e.value_ptr.*);
                    }
                }
                scope.deinit(alloc);
                scope = nscope;
                read_lists.deinit(alloc);
                read_lists = nreads;
                alloc.free(l);
            }
            continue;
        }
        if (isListReadName(po.name)) {
            const no_index = isNoIndexRead(po.name);
            if (po.operands.items.len < (if (no_index) @as(usize, 1) else 2))
                continue;
            const lid_opt = try listIdOf(alloc, po.operands.items[0]);
            const lid = lid_opt orelse continue;
            defer alloc.free(lid);
            var key: []u8 = undefined;
            if (!no_index) {
                key = try hoistScopeKey(alloc, po, &.{po.operands.items[1]});
            } else {
                key = try hoistScopeKey(alloc, po, &.{});
            }
            defer alloc.free(key);
            const full = try std.fmt.allocPrint(alloc, "{s}|L{s}", .{ key, lid });
            if (!scope.contains(full)) {
                const key_owned = try alloc.dupe(u8, full);
                try scope.put(alloc, key_owned, po.result(0));
                const rk = try alloc.dupe(u8, full);
                const rv = try alloc.dupe(u8, lid);
                try read_lists.put(alloc, rk, rv);
            }
            alloc.free(full);
            continue;
        }
        if (!ir.isPure(po.name)) {
            const unknown_effect = po.regions.items.len > 0 or
                nameIs(po, "xyo.call") or nameIs(po, "xyo.loop_yield") or
                nameIs(po, "xyo.warp_yield");
            if (unknown_effect) {
                var nscope: std.StringArrayHashMapUnmanaged(Value) = .empty;
                errdefer nscope.deinit(alloc);
                var nreads: std.StringArrayHashMapUnmanaged([]const u8) = .empty;
                errdefer {
                    var it2 = nreads.iterator();
                    while (it2.next()) |e| {
                        alloc.free(e.key_ptr.*);
                        alloc.free(e.value_ptr.*);
                    }
                    nreads.deinit(alloc);
                }
                var nit = scope.iterator();
                while (nit.next()) |e| {
                    if (read_lists.contains(e.key_ptr.*)) {
                        alloc.free(e.key_ptr.*);
                    } else {
                        try nscope.put(alloc, e.key_ptr.*, e.value_ptr.*);
                    }
                }
                var rit = read_lists.iterator();
                while (rit.next()) |e| {
                    if (scope.contains(e.key_ptr.*)) {
                        alloc.free(e.key_ptr.*);
                        alloc.free(e.value_ptr.*);
                    } else {
                        try nreads.put(alloc, e.key_ptr.*, e.value_ptr.*);
                    }
                }
                scope.deinit(alloc);
                scope = nscope;
                read_lists.deinit(alloc);
                read_lists = nreads;
            }
            continue;
        }
        const key = try hoistScopeKey(alloc, po, po.operands.items);
        defer alloc.free(key);
        if (!scope.contains(key)) {
            const owned = try alloc.dupe(u8, key);
            try scope.put(alloc, owned, po.result(0));
        }
    }

    const hoist_items = true; // XYO_MLIR_HOIST_ITEM default ON
    for (0..2) |r| {
        const region_blk = rb[r];
        var remap: std.AutoHashMapUnmanaged(*Op, Value) = .empty;
        defer remap.deinit(alloc);
        var stored: std.StringArrayHashMapUnmanaged(void) = .empty;
        defer {
            var it = stored.iterator();
            while (it.next()) |e| alloc.free(e.key_ptr.*);
            stored.deinit(alloc);
        }
        var dead: std.ArrayList(*Op) = .empty;
        defer dead.deinit(alloc);
        var reads_blocked = false;

        for (region_blk.ops.items) |o| {
            const n = o.name;
            if (nameIs(o, "xyo.yield")) {
                for (o.operands.items) |*operand| {
                    if (operand.op) |producer| {
                        if (remap.get(producer)) |rv| {
                            if (!(rv.op == null and rv.block == region_blk))
                                operand.* = rv;
                        }
                    }
                }
                continue;
            }
            if (nameIs(o, "xyo.setvar")) {
                if (o.operands.items.len > 0) {
                    const operand = o.operands.items[0];
                    if (operand.op) |producer| {
                        if (remap.get(producer)) |rv| {
                            if (!(rv.op == null and rv.block == region_blk))
                                o.operands.items[0] = rv;
                        }
                    }
                }
                continue;
            }
            if (nameIs(o, "xyo.getvar") or nameIs(o, "xyo.list.ptr")) continue;
            if (isListStoreName(n)) {
                if (o.operands.items.len > 0) {
                    const lid_opt = try listIdOf(alloc, o.operands.items[0]);
                    if (lid_opt) |lid| {
                        defer alloc.free(lid);
                        if (lid.len > 0) {
                            const owned = try alloc.dupe(u8, lid);
                            try stored.put(alloc, owned, {});
                        } else {
                            reads_blocked = true;
                        }
                    } else {
                        reads_blocked = true;
                    }
                }
                continue;
            }
            const is_item = isListReadName(n);
            if (is_item and !hoist_items) continue;
            const is_read = is_item and hoist_items;
            const pure_compute = ir.isPure(n) and !is_read;
            if (!is_read and !pure_compute) {
                reads_blocked = true;
                continue;
            }
            if (o.result_types.items.len != 1) continue;
            var need_ops: usize = 0;
            if (is_read)
                need_ops = if (isNoIndexRead(n)) 1 else 2;
            if (o.operands.items.len < need_ops) continue;
            var start_idx: usize = 0;
            var lid_buf: ?[]u8 = null;
            defer if (lid_buf) |l| alloc.free(l);
            if (is_read) {
                if (reads_blocked) continue;
                lid_buf = try listIdOf(alloc, o.operands.items[0]);
                const lid = lid_buf orelse continue;
                if (lid.len == 0 or stored.contains(lid)) continue;
                start_idx = 1;
            }
            var rargs: std.ArrayList(Value) = .empty;
            defer rargs.deinit(alloc);
            var unres = false;
            var idx = start_idx;
            while (idx < o.operands.items.len) : (idx += 1) {
                var v = o.operands.items[idx];
                if (v.op == null) {
                    if (v.block == region_blk) {
                        unres = true;
                        break;
                    }
                } else if (remap.get(v.op.?)) |rv| {
                    v = rv;
                }
                if (v.op) |producer| {
                    if (nameIs(producer, "xyo.getvar") and
                        producer.parent == region_blk)
                    {
                        unres = true;
                        break;
                    }
                }
                try rargs.append(alloc, v);
            }
            if (unres) continue;
            var key: []u8 = try hoistScopeKey(alloc, o, rargs.items);
            defer alloc.free(key);
            if (is_read) {
                const full = try std.fmt.allocPrint(alloc, "{s}|L{s}", .{
                    key, lid_buf.?,
                });
                defer alloc.free(full);
                alloc.free(key);
                key = try alloc.dupe(u8, full);
            }
            const found = scope.get(key) orelse continue;
            try remap.put(alloc, o, found);
            try dead.append(alloc, o);
            hits.* += 1;
        }
        // Rewrite deep uses inside this region block.
        var rit2 = remap.iterator();
        while (rit2.next()) |e| {
            var c = DeepRewriteCtx{ .dead_op = e.key_ptr.*, .to = e.value_ptr.* };
            for (region_blk.ops.items) |top| deepVisitOp(top, &c, deepRewriteVisit);
        }
        for (dead.items) |o| {
            var used = false;
            var c = DeepUsedCtx{ .target = o, .used = &used };
            for (region_blk.ops.items) |top| {
                deepVisitOp(top, &c, deepUsedVisit);
                if (used) break;
            }
            if (!used) eraseFromBlock(alloc, region_blk, o);
        }
    }
}

/// Merge duplicate pure computations inside `xyo.if` regions with
/// identical computations already done in the parent block.
pub fn hoistIfDuplicates(alloc: Allocator, m: *Module, stats: ?*PassStats) !void {
    var hits: u64 = 0;
    const blocks = try collectBlocks(m);
    defer alloc.free(blocks);
    for (blocks) |blk| {
        var bi: usize = 0;
        while (bi < blk.ops.items.len) : (bi += 1) {
            const op = blk.ops.items[bi];
            if (!nameIs(op, "xyo.if")) continue;
            try hoistProcessIf(alloc, blk, op, &hits);
        }
    }
    if (stats) |s| s.cse += hits;
}

// ================================================================ inline small procedures ====

fn inlineSafeCalleeOp(op: *const Op) bool {
    const n = op.name;
    if (op.regions.items.len > 0) return false;
    if (std.mem.eql(u8, n, "func.return")) return true;
    if (nameIn(op, &.{
        "xyo.yield",      "xyo.condition", "xyo.loop_yield",  "xyo.warp_yield",
        "xyo.call",       "xyo.procret",   "xyo.compat",      "xyo.direct",
        "xyo.direct.get", "xyo.stop_all",  "xyo.stop_script",
    })) return false;
    if (startsWith(n, "xyo.wait") or startsWith(n, "xyo.bcast")) return false;
    if (ir.isPure(n)) return true;
    if (ir.isReadOnly(n)) return true;
    if (std.mem.eql(u8, n, "xyo.setvar")) return true;
    if (startsWith(n, "xyo.list.")) return true;
    return false;
}

fn inlinableCallee(f: *const ir.Function, opts: PassOptions, ops_out: *usize) bool {
    const body = f.body orelse return false;
    var n: usize = 0;
    for (body.ops.items) |op| {
        n += 1;
        if (!inlineSafeCalleeOp(op)) return false;
    }
    if (n == 0 or n > opts.inline_max_callee_ops) return false;
    ops_out.* = n;
    return true;
}

fn countOpsInBlockTree(blk: *Block) usize {
    var n = blk.ops.items.len;
    for (blk.ops.items) |op| {
        for (op.regions.items) |r| {
            for (r.blocks.items) |rb| n += countOpsInBlockTree(rb);
        }
    }
    return n;
}

fn blockTreeContains(root: *Block, target: *Block) bool {
    if (root == target) return true;
    for (root.ops.items) |op| {
        for (op.regions.items) |r| {
            for (r.blocks.items) |rb| {
                if (blockTreeContains(rb, target)) return true;
            }
        }
    }
    return false;
}

fn inlineOneCall(m: *Module, blk: *Block, call_idx: usize, callee: *ir.Function) !bool {
    const alloc = m.alloc;
    const call = blk.ops.items[call_idx];
    const body = callee.body.?;
    var cloned_result: std.AutoHashMapUnmanaged(*Op, Value) = .empty;
    defer cloned_result.deinit(alloc);
    var inserted: std.ArrayList(*Op) = .empty;
    defer inserted.deinit(alloc);
    try inserted.ensureTotalCapacity(alloc, body.ops.items.len);
    var failed = false;
    for (body.ops.items) |src| {
        if (nameIs(src, "func.return")) continue;
        if (nameIs(src, "xyo.arg")) {
            const idx = src.attrInt("index", -1);
            if (idx < 0 or @as(usize, @intCast(idx)) >= call.operands.items.len) {
                failed = true;
                break;
            }
            try cloned_result.put(alloc, src, call.operands.items[@intCast(idx)]);
            continue;
        }
        const c = try m.create(src.name, &.{}, src.result_types.items, &src.attrs);
        for (src.operands.items) |v| {
            if (v.isBlockArg() or v.op == null) {
                failed = true;
                break;
            }
            const mapped = cloned_result.get(v.op.?) orelse {
                failed = true;
                break;
            };
            const nv = Value{
                .op = mapped.op,
                .index = v.index,
                .block = mapped.block,
                .arg_index = mapped.arg_index,
                .type = mapped.type,
            };
            // mapped is a full Value (call operand); preserve index of
            // the cloned producer when result is multi-result is not
            // needed here because cloned_result stores result(0).
            _ = nv;
            try c.operands.append(alloc, mapped);
        }
        if (failed) break;
        c.parent = blk;
        try inserted.append(alloc, c);
        if (src.result_types.items.len > 0)
            try cloned_result.put(alloc, src, c.result(0));
    }
    if (failed) return false;
    var out: std.ArrayList(*Op) = .empty;
    errdefer out.deinit(alloc);
    try out.ensureTotalCapacity(alloc, blk.ops.items.len + inserted.items.len);
    for (blk.ops.items, 0..) |o, i| {
        if (i == call_idx) {
            try out.appendSlice(alloc, inserted.items);
            continue;
        }
        try out.append(alloc, o);
    }
    blk.ops.deinit(alloc);
    blk.ops = out;
    return true;
}

/// Inline small flat pure non-reporter procedures into call sites.
/// Returns the number of inlined calls.
pub fn inlineSmallProcedures(alloc: Allocator, m: *Module) !u64 {
    _ = alloc;
    return inlineSmallProceduresWithOptions(m, .{});
}

pub fn inlineSmallProceduresWithOptions(m: *Module, opts: PassOptions) !u64 {
    const alloc = m.alloc;
    var total: u64 = 0;
    var round: usize = 0;
    while (round < 32) : (round += 1) {
        var eligible: std.StringArrayHashMapUnmanaged(usize) = .empty;
        defer eligible.deinit(alloc);
        {
            var fi: usize = 0;
            while (fi < m.functions_.items.len) : (fi += 1) {
                const f = &m.functions_.items[fi];
                var n: usize = 0;
                if (inlinableCallee(f, opts, &n))
                    try eligible.put(alloc, f.name, n);
            }
        }
        var progress = false;
        const blocks = try collectBlocks(m);
        defer alloc.free(blocks);
        for (blocks) |blk| {
            var i: usize = 0;
            while (i < blk.ops.items.len) : (i += 1) {
                const op = blk.ops.items[i];
                if (!nameIs(op, "xyo.call")) continue;
                if (op.result_types.items.len > 0) continue;
                if (op.attrInt("rec", 0) != 0) continue;
                const callee_name = op.attrStr("callee");
                const callee_ops = eligible.get(callee_name) orelse continue;
                const callee = m.function(callee_name) orelse continue;
                // Explosion guard: owner function size.
                var owner_ok = false;
                var owner_ops: usize = 0;
                for (m.functions_.items) |*f| {
                    if (f.body == null) continue;
                    if (blockTreeContains(f.body.?, blk)) {
                        owner_ok = true;
                        owner_ops = countOpsInBlockTree(f.body.?);
                        break;
                    }
                }
                if (!owner_ok) continue;
                if (owner_ops + callee_ops > opts.inline_max_fn_ops) continue;
                if (!try inlineOneCall(m, blk, i, callee)) continue;
                progress = true;
                total += 1;
            }
        }
        if (!progress) break;
    }
    return total;
}

pub const inline_small_procedures = inlineSmallProcedures;

// ================================================================ promotion ====

fn promotableLeaf(n: []const u8) bool {
    return nameInList(n, &.{
        "xyo.const",         "xyo.const.f64",    "xyo.getvar",      "xyo.setvar",
        "xyo.arg",           "xyo.add",          "xyo.sub",         "xyo.mul",
        "xyo.div",           "xyo.mod",          "xyo.round",       "xyo.mathop",
        "xyo.to_num",        "xyo.from_num",     "xyo.boolval",     "xyo.lt",
        "xyo.gt",            "xyo.eq",           "xyo.truthy",      "xyo.not",
        "xyo.and",           "xyo.or",           "xyo.band",        "xyo.bor",
        "xyo.bnot",          "xyo.cmp.f",        "xyo.select",      "xyo.to_str",
        "xyo.strlen",        "xyo.loop_yield",   "xyo.condition",   "xyo.days2000",
        "xyo.days2000.f64",  "xyo.empty_repeat", "xyo.list.ptr",    "xyo.list.item",
        "xyo.list.itemnum",  "xyo.list.length",  "xyo.list.add",    "xyo.list.deleteall",
        "xyo.list.replace",  "xyo.list.insert",  "xyo.list.delete", "xyo.list.contains",
        "xyo.list.contents", "xyo.letterof",     "xyo.strcontains", "xyo.join",
    });
}
fn nameInList(n: []const u8, list: []const []const u8) bool {
    for (list) |x| {
        if (std.mem.eql(u8, n, x)) return true;
    }
    return false;
}

fn plainNestedLoop(
    op: *Op,
    writes: *std.StringHashMapUnmanaged(void),
    alloc: Allocator,
) Allocator.Error!bool {
    if (!(nameIs(op, "xyo.while") or nameIs(op, "xyo.repeat") or
        nameIs(op, "xyo.forever")))
        return false;
    if (op.regions.items.len == 0) return false;
    for (op.regions.items) |r| {
        for (r.blocks.items) |blk| {
            if (!try plainWalkBlock(blk, writes, alloc)) return false;
        }
    }
    return true;
}

fn plainWalkBlock(
    blk: *Block,
    writes: *std.StringHashMapUnmanaged(void),
    alloc: Allocator,
) Allocator.Error!bool {
    for (blk.ops.items) |o| {
        const n = o.name;
        if (nameIs(o, "xyo.setvar") and o.operands.items.len > 0) {
            try writes.put(alloc, o.attrStr("id"), {});
        }
        if (nameInList(n, &.{
            "xyo.if",         "xyo.yield",  "xyo.condition", "xyo.loop_yield",
            "xyo.warp_yield", "xyo.getvar", "xyo.setvar",
        })) {
            for (o.regions.items) |r| {
                for (r.blocks.items) |child| {
                    if (!try plainWalkBlock(child, writes, alloc)) return false;
                }
            }
            continue;
        }
        if (nameIs(o, "xyo.while") or nameIs(o, "xyo.repeat") or
            nameIs(o, "xyo.forever"))
        {
            if (!try plainNestedLoop(o, writes, alloc)) return false;
            continue;
        }
        if (ir.isRegionOp(n) or !promotableLeaf(n)) return false;
    }
    return true;
}

fn bodyHasPlainNestedLoop(body: *Block, alloc: Allocator, nested_enabled: bool) Allocator.Error!bool {
    if (!nested_enabled) return false;
    return bodyHasPlainWalk(body, alloc);
}
fn bodyHasPlainWalk(blk: *Block, alloc: Allocator) Allocator.Error!bool {
    for (blk.ops.items) |op| {
        if (nameIs(op, "xyo.if")) {
            for (op.regions.items) |r| {
                for (r.blocks.items) |child| {
                    if (try bodyHasPlainWalk(child, alloc)) return true;
                }
            }
            continue;
        }
        var w: std.StringHashMapUnmanaged(void) = .empty;
        defer w.deinit(alloc);
        if (try plainNestedLoop(op, &w, alloc)) return true;
    }
    return false;
}

const LoopCandidate = struct {
    id: []const u8,
    name: []const u8,
    bits: Value = .{},
    d: Value = .{},
    iv: Value = .{},
    init_bits: Value = .{},
    is_int: bool = false,
    int_entry: i64 = 0,
    int_lo: i64 = 0,
    int_hi: i64 = 0,
    written: bool = false,
    kind: u8 = 'b', // 'b' pair(bits,f64) or 'i' i32 carried
};

const Scan = struct {
    cands: std.StringArrayHashMapUnmanaged(LoopCandidate) = .empty,
    nested_ops: std.ArrayList(*Op) = .empty,
    nested_writes: std.StringHashMapUnmanaged(void) = .empty,

    fn deinit(self: *Scan, alloc: Allocator) void {
        self.cands.deinit(alloc);
        self.nested_ops.deinit(alloc);
        self.nested_writes.deinit(alloc);
    }
};

fn scanBlock(
    blk: *Block,
    scan: *Scan,
    depth: usize,
    alloc: Allocator,
    nested_enabled: bool,
) Allocator.Error!bool {
    if (depth > 8) return false;
    for (blk.ops.items) |op| {
        if (nameIs(op, "xyo.if")) {
            if (op.regions.items.len != 2) return false;
            if (op.operands.items.len == 0) return false;
            for (op.regions.items) |r| {
                if (r.blocks.items.len != 1) return false;
                const entry = r.blocks.items[0];
                const last = entry.lastOp() orelse return false;
                if (!nameIs(last, "xyo.yield")) return false;
                if (!try scanBlock(entry, scan, depth + 1, alloc, nested_enabled))
                    return false;
            }
            continue;
        }
        if (ir.isRegionOp(op.name)) {
            var w: std.StringHashMapUnmanaged(void) = .empty;
            defer w.deinit(alloc);
            if (nested_enabled and try plainNestedLoop(op, &w, alloc)) {
                try scan.nested_ops.append(alloc, op);
                var wit = w.iterator();
                while (wit.next()) |e| try scan.nested_writes.put(alloc, e.key_ptr.*, {});
                continue;
            }
            return false;
        }
        if (nameIs(op, "xyo.yield")) continue;
        if (nameIs(op, "xyo.empty_repeat")) {
            var d: f64 = 0;
            if (op.operands.items.len != 1 or
                !constNumValue(op.operands.items[0], &d) or !(d >= 0.0) or
                d > 1099511627776.0 or @floor(d) != d)
                return false;
            continue;
        }
        if (!promotableLeaf(op.name)) return false;
        if (nameIs(op, "xyo.getvar") or nameIs(op, "xyo.setvar")) {
            const id = op.attrStr("id");
            const nm = op.attrStr("name");
            const is_write = nameIs(op, "xyo.setvar");
            if (scan.cands.getPtr(id)) |existing| {
                if (is_write) existing.written = true;
            } else {
                try scan.cands.put(alloc, id, .{
                    .id = id,
                    .name = nm,
                    .written = is_write,
                });
            }
        }
    }
    return true;
}

const IntRange = ir.IntRange;

fn hullRange(a: IntRange, b: IntRange) IntRange {
    return .{ .lo = @min(a.lo, b.lo), .hi = @max(a.hi, b.hi) };
}
fn rangeInI32(r: IntRange) bool {
    return r.lo >= -2147483648 and r.hi <= 2147483647;
}
fn pointRange(v: i64) IntRange {
    return .{ .lo = v, .hi = v };
}

fn intRangeOf(
    m: *Module,
    v: Value,
    ranges: *std.StringArrayHashMapUnmanaged(IntRange),
    depth: usize,
) ?IntRange {
    if (depth > 24) return null;
    if (v.isBlockArg()) {
        const id = m.block_arg_var.get(.{
            .block = v.block.?,
            .arg_index = v.arg_index,
        }) orelse return null;
        return ranges.get(id);
    }
    const op = v.op orelse return null;
    const n = op.name;
    if (nameIs(op, "xyo.const") or nameIs(op, "xyo.const.f64")) {
        var out: i64 = 0;
        if (!intConstValue(v, &out)) return null;
        return pointRange(out);
    }
    if (nameIs(op, "xyo.getvar")) {
        return ranges.get(op.attrStr("id"));
    }
    if (nameIs(op, "xyo.to_num") or nameIs(op, "xyo.from_num") or
        nameIs(op, "xyo.box.f") or nameIs(op, "xyo.to_int") or
        nameIs(op, "xyo.from_int") or nameIs(op, "xyo.round") or
        nameIs(op, "xyo.round.f"))
    {
        if (op.operands.items.len != 1) return null;
        return intRangeOf(m, op.operands.items[0], ranges, depth + 1);
    }
    const is_boxed = nameInList(n, &.{ "xyo.add", "xyo.sub", "xyo.mul", "xyo.div", "xyo.mod" });
    const is_f = nameInList(n, &.{ "xyo.add.f", "xyo.sub.f", "xyo.mul.f", "xyo.div.f", "xyo.mod.f" });
    if (is_boxed or is_f) {
        if (op.operands.items.len != 2) return null;
        const a = intRangeOf(m, op.operands.items[0], ranges, depth + 1) orelse return null;
        const b = intRangeOf(m, op.operands.items[1], ranges, depth + 1) orelse return null;
        const r: IntRange = if (nameInList(n, &.{ "xyo.add", "xyo.add.f" })) blk: {
            const lo = @addWithOverflow(a.lo, b.lo);
            const hi = @addWithOverflow(a.hi, b.hi);
            if (lo[1] != 0 or hi[1] != 0) return null;
            break :blk .{ .lo = lo[0], .hi = hi[0] };
        } else if (nameInList(n, &.{ "xyo.sub", "xyo.sub.f" })) blk: {
            const lo = @subWithOverflow(a.lo, b.hi);
            const hi = @subWithOverflow(a.hi, b.lo);
            if (lo[1] != 0 or hi[1] != 0) return null;
            break :blk .{ .lo = lo[0], .hi = hi[0] };
        } else if (nameInList(n, &.{ "xyo.mul", "xyo.mul.f" })) blk: {
            const cs = [_]i64{ a.lo, a.lo, a.hi, a.hi };
            const ds = [_]i64{ b.lo, b.hi, b.lo, b.hi };
            var lo: i64 = std.math.maxInt(i64);
            var hi: i64 = std.math.minInt(i64);
            for (cs, ds) |x, y| {
                const p = @mulWithOverflow(x, y);
                if (p[1] != 0) return null;
                lo = @min(lo, p[0]);
                hi = @max(hi, p[0]);
            }
            break :blk .{ .lo = lo, .hi = hi };
        } else if (nameInList(n, &.{ "xyo.div", "xyo.div.f" })) blk: {
            if (b.lo <= 0 and 0 <= b.hi) return null;
            const cs = [_]i64{ a.lo, a.lo, a.hi, a.hi };
            const ds = [_]i64{ b.lo, b.hi, b.lo, b.hi };
            var lo: i64 = std.math.maxInt(i64);
            var hi: i64 = std.math.minInt(i64);
            for (cs, ds) |x, y| {
                if (y == 0) return null;
                if (x == std.math.minInt(i64) and y == -1) return null;
                const q = @divTrunc(x, y);
                lo = @min(lo, q);
                hi = @max(hi, q);
            }
            break :blk .{ .lo = lo, .hi = hi };
        } else blk: {
            // mod: divisor range excludes 0 (checked above for div;
            // repeat here since branch is shared).
            if (b.lo <= 0 and 0 <= b.hi) return null;
            if (b.lo > 0) {
                break :blk .{ .lo = 0, .hi = b.hi - 1 };
            } else {
                break :blk .{ .lo = b.lo + 1, .hi = 0 };
            }
        };
        if (!rangeInI32(r)) return null;
        return r;
    }
    if (nameIs(op, "xyo.list.item") or nameIs(op, "xyo.list.item.i")) {
        if (op.operands.items.len != 2) return null;
        const ptr_op = op.operands.items[0].op orelse return null;
        if (!nameIs(ptr_op, "xyo.list.ptr")) return null;
        if (ptr_op.attrInt("numeric", 0) == 0) return null;
        return m.int_list_ranges.get(ptr_op.attrStr("id"));
    }
    return null;
}

const WriteItem = struct { id: []const u8, operand: Value };

const CandState = struct { bits: Value = .{}, d: Value = .{}, iv: Value = .{} };

const RewriteMode = enum { loop_body, loop_cond, if_branch };
const WantKind = enum { any, bits, d, iv };

const Promoter = struct {
    m: *Module,
    parent: *Block,
    loop_index: usize,
    loop: *Op,
    body: *Block,
    cands: std.StringArrayHashMapUnmanaged(LoopCandidate),
    order: [][]const u8,
    nested_ops: std.ArrayList(*Op),
    nested_writes: std.StringHashMapUnmanaged(void),
    warp_loop: bool = false,
    int_loop: bool = false,
    stats: ?*PassStats,
    opts: PassOptions,
    // rewrite state (swapped across nested rewriteBlock calls)
    cur_block: *Block = undefined,
    cur_out: *std.ArrayList(*Op) = undefined,
    removed: std.AutoHashMapUnmanaged(*Op, Value) = .empty,
    getvar_of: std.AutoHashMapUnmanaged(*Op, []const u8) = .empty,
    transformed: std.AutoHashMapUnmanaged(*Op, void) = .empty,

    fn candPtr(self: *Promoter, id: []const u8) ?*LoopCandidate {
        return self.cands.getPtr(id);
    }

    fn isNestedOp(self: *Promoter, op: *Op) bool {
        for (self.nested_ops.items) |o| {
            if (o == op) return true;
        }
        return false;
    }

    fn emitOp(self: *Promoter, op: *Op) !void {
        op.parent = self.cur_block;
        try self.cur_out.append(self.m.alloc, op);
    }

    fn newOp(
        self: *Promoter,
        name: []const u8,
        operands: []const Value,
        result_types: []const Type,
        entries: []const AttrEntry,
    ) !*Op {
        const op = try self.m.createE(name, operands, result_types, entries);
        op.parent = self.cur_block;
        try self.cur_out.append(self.m.alloc, op);
        return op;
    }

    fn bitsOfVal(self: *Promoter, v: Value) !Value {
        if (v.type.eql(Type.value())) return v;
        if (v.type.eql(Type.f64())) {
            const op = try self.newOp("xyo.box.f", &.{v}, &.{Type.value()}, &.{});
            return op.result(0);
        }
        if (v.type.eql(Type.i32())) {
            const op = try self.newOp("xyo.from_int", &.{v}, &.{Type.value()}, &.{});
            return op.result(0);
        }
        if (v.type.eql(Type.boolean())) {
            const op = try self.newOp("xyo.boolval", &.{v}, &.{Type.value()}, &.{});
            return op.result(0);
        }
        // Unknown/none type: treat as already boxed.
        return v;
    }
    fn dOfVal(self: *Promoter, v: Value) !Value {
        if (v.type.eql(Type.f64())) return v;
        if (v.type.eql(Type.value())) {
            const op = try self.newOp("xyo.to_num", &.{v}, &.{Type.f64()}, &.{});
            return op.result(0);
        }
        if (v.type.eql(Type.i32())) {
            const boxed = try self.bitsOfVal(v);
            const op = try self.newOp("xyo.to_num", &.{boxed}, &.{Type.f64()}, &.{});
            return op.result(0);
        }
        if (v.type.eql(Type.boolean())) {
            const boxed = try self.bitsOfVal(v);
            const op = try self.newOp("xyo.to_num", &.{boxed}, &.{Type.f64()}, &.{});
            return op.result(0);
        }
        return v;
    }
    fn ivOfVal(self: *Promoter, v: Value) !Value {
        if (v.type.eql(Type.i32())) return v;
        if (v.type.eql(Type.value())) {
            const op = try self.newOp("xyo.to_int", &.{v}, &.{Type.i32()}, &.{});
            return op.result(0);
        }
        if (v.type.eql(Type.f64())) {
            const boxed = try self.bitsOfVal(v);
            const op = try self.newOp("xyo.to_int", &.{boxed}, &.{Type.i32()}, &.{});
            return op.result(0);
        }
        if (v.type.eql(Type.boolean())) {
            const boxed = try self.bitsOfVal(v);
            const op = try self.newOp("xyo.to_int", &.{boxed}, &.{Type.i32()}, &.{});
            return op.result(0);
        }
        return v;
    }
    fn convertVal(self: *Promoter, v: Value, want: WantKind) !Value {
        return switch (want) {
            .any => v,
            .bits => self.bitsOfVal(v),
            .d => self.dOfVal(v),
            .iv => self.ivOfVal(v),
        };
    }

    fn ensureBits(self: *Promoter, c: *LoopCandidate) !Value {
        if (c.bits.valid()) return c.bits;
        if (c.d.valid()) {
            const op = try self.newOp("xyo.box.f", &.{c.d}, &.{Type.value()}, &.{});
            c.bits = op.result(0);
            return c.bits;
        }
        if (c.iv.valid()) {
            const op = try self.newOp("xyo.from_int", &.{c.iv}, &.{Type.value()}, &.{});
            c.bits = op.result(0);
            return c.bits;
        }
        return error.InvalidPromotion;
    }
    fn ensureD(self: *Promoter, c: *LoopCandidate) !Value {
        if (c.d.valid()) return c.d;
        if (c.bits.valid()) {
            const op = try self.newOp("xyo.to_num", &.{c.bits}, &.{Type.f64()}, &.{});
            c.d = op.result(0);
            return c.d;
        }
        if (c.iv.valid()) {
            const b = try self.bitsOfVal(c.iv);
            const op = try self.newOp("xyo.to_num", &.{b}, &.{Type.f64()}, &.{});
            c.d = op.result(0);
            return c.d;
        }
        return error.InvalidPromotion;
    }
    fn ensureIv(self: *Promoter, c: *LoopCandidate) !Value {
        if (c.iv.valid()) return c.iv;
        if (c.bits.valid()) {
            const op = try self.newOp("xyo.to_int", &.{c.bits}, &.{Type.i32()}, &.{});
            c.iv = op.result(0);
            return c.iv;
        }
        if (c.d.valid()) {
            const b = try self.bitsOfVal(c.d);
            const op = try self.newOp("xyo.to_int", &.{b}, &.{Type.i32()}, &.{});
            c.iv = op.result(0);
            return c.iv;
        }
        return error.InvalidPromotion;
    }

    fn remapOperand(self: *Promoter, v: Value, want: WantKind) !Value {
        if (v.op) |producer| {
            if (self.getvar_of.get(producer)) |id| {
                const c = self.candPtr(id) orelse return error.InvalidPromotion;
                const base = switch (want) {
                    .d => try self.ensureD(c),
                    .iv => try self.ensureIv(c),
                    else => try self.ensureBits(c),
                };
                return base;
            }
            if (self.removed.get(producer)) |mapped| {
                return self.convertVal(mapped, want);
            }
        }
        return self.convertVal(v, want);
    }

    fn spillWritten(self: *Promoter) !void {
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (!c.written) continue;
            const bits = try self.ensureBits(c);
            _ = try self.newOp("xyo.setvar", &.{bits}, &.{}, &.{
                .{ .key = "id", .value = Attr.string(c.id) },
                .{ .key = "name", .value = Attr.string(c.name) },
            });
        }
    }
    fn reloadCandidates(self: *Promoter, also_nested_writes: bool) !void {
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            const in_nested = also_nested_writes and
                self.nested_writes.contains(id);
            if (!c.written and !in_nested) continue;
            const g = try self.newOp("xyo.getvar", &.{}, &.{Type.value()}, &.{
                .{ .key = "id", .value = Attr.string(c.id) },
                .{ .key = "name", .value = Attr.string(c.name) },
            });
            c.bits = g.result(0);
            c.d = .{};
            c.iv = .{};
        }
    }

    fn snapshot(self: *Promoter) !std.StringArrayHashMapUnmanaged(CandState) {
        var snap: std.StringArrayHashMapUnmanaged(CandState) = .empty;
        errdefer snap.deinit(self.m.alloc);
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            try snap.put(self.m.alloc, id, .{
                .bits = c.bits,
                .d = c.d,
                .iv = c.iv,
            });
        }
        return snap;
    }
    fn restore(self: *Promoter, snap: *const std.StringArrayHashMapUnmanaged(CandState)) void {
        for (self.order) |id| {
            const st = snap.get(id) orelse continue;
            const c = self.candPtr(id).?;
            c.bits = st.bits;
            c.d = st.d;
            c.iv = st.iv;
        }
    }

    fn compCount(c: *const LoopCandidate) usize {
        return if (c.kind == 'i') 1 else 2;
    }

    fn carriedOuts(self: *Promoter, outs: *std.ArrayList(Value)) !void {
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (c.kind == 'i') {
                try outs.append(self.m.alloc, try self.ensureIv(c));
            } else {
                try outs.append(self.m.alloc, try self.ensureBits(c));
                try outs.append(self.m.alloc, try self.ensureD(c));
            }
        }
    }

    fn wantForName(n: []const u8) WantKind {
        if (endsWith(n, ".f") and !std.mem.eql(u8, n, "xyo.cmp.f"))
            return .d;
        if (std.mem.eql(u8, n, "xyo.cmp.f")) return .d;
        if (nameInList(n, &.{
            "xyo.add",  "xyo.sub",    "xyo.mul",  "xyo.div",   "xyo.mod",
            "xyo.lt",   "xyo.gt",     "xyo.eq",   "xyo.round", "xyo.truthy",
            "xyo.not",  "xyo.and",    "xyo.or",   "xyo.band",  "xyo.bor",
            "xyo.bnot", "xyo.mathop", "xyo.join",
        })) return .bits;
        return .any;
    }

    fn rewriteBlock(self: *Promoter, blk: *Block, mode: RewriteMode) error{ OutOfMemory, InvalidPromotion }!void {
        _ = mode; // body/cond distinguished by terminator op names
        const alloc = self.m.alloc;
        const saved_block = self.cur_block;
        const saved_out = self.cur_out;
        const saved_removed = self.removed;
        const saved_getvar = self.getvar_of;
        const saved_transformed = self.transformed;
        defer {
            self.cur_block = saved_block;
            self.cur_out = saved_out;
            self.removed = saved_removed;
            self.getvar_of = saved_getvar;
            self.transformed = saved_transformed;
        }
        var out: std.ArrayList(*Op) = .empty;
        errdefer out.deinit(alloc);
        self.removed = .empty;
        self.getvar_of = .empty;
        self.transformed = .empty;
        self.cur_block = blk;
        self.cur_out = &out;
        defer {
            self.removed.deinit(alloc);
            self.getvar_of.deinit(alloc);
            self.transformed.deinit(alloc);
        }

        const src_ops = blk.ops.items;
        for (src_ops) |op| {
            const n = op.name;
            // Candidate getvar: fold to current carried value.
            if (nameIs(op, "xyo.getvar")) {
                const id = op.attrStr("id");
                if (self.candPtr(id) != null) {
                    try self.getvar_of.put(alloc, op, id);
                    continue;
                }
            }
            // Candidate setvar: update carried state, drop the op.
            if (nameIs(op, "xyo.setvar")) {
                const id = op.attrStr("id");
                if (self.candPtr(id)) |c| {
                    if (op.operands.items.len == 0) return error.InvalidPromotion;
                    if (c.kind == 'i') {
                        c.iv = try self.remapOperand(op.operands.items[0], .iv);
                        c.bits = .{};
                        c.d = .{};
                    } else {
                        c.bits = try self.remapOperand(op.operands.items[0], .bits);
                        c.d = .{};
                        c.iv = .{};
                    }
                    c.written = true;
                    continue;
                }
            }
            if (nameIs(op, "xyo.yield")) {
                var outs: std.ArrayList(Value) = .empty;
                defer outs.deinit(alloc);
                try self.carriedOuts(&outs);
                op.operands.deinit(alloc);
                op.operands = .empty;
                try op.operands.appendSlice(alloc, outs.items);
                try self.emitOp(op);
                continue;
            }
            if (nameIs(op, "xyo.condition")) {
                if (op.operands.items.len > 0)
                    op.operands.items[0] =
                        try self.remapOperand(op.operands.items[0], .any);
                var outs: std.ArrayList(Value) = .empty;
                defer outs.deinit(alloc);
                try self.carriedOuts(&outs);
                try op.operands.appendSlice(alloc, outs.items);
                try self.emitOp(op);
                continue;
            }
            if (nameIs(op, "xyo.if")) {
                try self.rewriteIf(op);
                continue;
            }
            if (nameIs(op, "xyo.loop_yield") or nameIs(op, "xyo.warp_yield")) {
                try self.spillWritten();
                for (op.operands.items) |*operand| {
                    operand.* = try self.remapOperand(operand.*, .bits);
                }
                try self.emitOp(op);
                try self.reloadCandidates(false);
                continue;
            }
            if (self.isNestedOp(op)) {
                try self.spillWritten();
                for (op.operands.items) |*operand| {
                    operand.* = try self.remapOperand(operand.*, .bits);
                }
                try self.emitOp(op);
                try self.reloadCandidates(true);
                continue;
            }
            if (nameIs(op, "xyo.to_num") and op.operands.items.len == 1) {
                const operand = op.operands.items[0];
                if (operand.type.eql(Type.f64())) {
                    try self.removed.put(alloc, op, operand);
                    continue;
                }
                if (operand.op) |producer| {
                    if (self.getvar_of.contains(producer) or
                        self.removed.contains(producer))
                    {
                        const dv = try self.remapOperand(operand, .d);
                        try self.removed.put(alloc, op, dv);
                        continue;
                    }
                }
            }
            if ((nameIs(op, "xyo.from_num") or nameIs(op, "xyo.box.f")) and
                op.operands.items.len == 1)
            {
                const operand = op.operands.items[0];
                if (operand.op) |producer| {
                    if (self.getvar_of.contains(producer) or
                        self.removed.contains(producer) or
                        self.transformed.contains(producer))
                    {
                        const dv = try self.remapOperand(operand, .d);
                        const bv = try self.bitsOfVal(dv);
                        try self.removed.put(alloc, op, bv);
                        continue;
                    }
                }
            }
            if (nameIs(op, "xyo.to_int") and op.operands.items.len == 1) {
                const operand = op.operands.items[0];
                if (operand.type.eql(Type.i32())) {
                    try self.removed.put(alloc, op, operand);
                    continue;
                }
                if (operand.op) |producer| {
                    if (self.getvar_of.contains(producer) or
                        self.removed.contains(producer))
                    {
                        const iv = try self.remapOperand(operand, .iv);
                        try self.removed.put(alloc, op, iv);
                        continue;
                    }
                }
            }
            if (nameIs(op, "xyo.round") and op.operands.items.len == 1 and
                self.int_loop)
            {
                var ranges = try self.currentRanges();
                defer ranges.deinit(alloc);
                if (intRangeOf(self.m, op.operands.items[0], &ranges, 0) != null) {
                    const iv = try self.remapOperand(op.operands.items[0], .iv);
                    try self.removed.put(alloc, op, iv);
                    try self.transformed.put(alloc, op, {});
                    continue;
                }
            }
            // Integer promotion of boxed arithmetic.
            const is_boxed_arith = nameInList(n, &.{
                "xyo.add", "xyo.sub", "xyo.mul", "xyo.div", "xyo.mod",
            });
            if (is_boxed_arith and self.int_loop and
                op.operands.items.len == 2)
            {
                var ranges = try self.currentRanges();
                defer ranges.deinit(alloc);
                if (intRangeOf(self.m, op.operands.items[0], &ranges, 0) != null and
                    intRangeOf(self.m, op.operands.items[1], &ranges, 0) != null)
                {
                    const a = try self.remapOperand(op.operands.items[0], .iv);
                    const b = try self.remapOperand(op.operands.items[1], .iv);
                    const new_name = try std.fmt.allocPrint(alloc, "{s}.i", .{n});
                    defer alloc.free(new_name);
                    try renameOp(alloc, op, new_name);
                    op.operands.items[0] = a;
                    op.operands.items[1] = b;
                    if (op.result_types.items.len > 0)
                        op.result_types.items[0] = Type.i32();
                    try self.transformed.put(alloc, op, {});
                    try self.emitOp(op);
                    continue;
                }
            }
            // Generic keep with remapped operands.
            const want = wantForName(n);
            const is_list_op = startsWith(n, "xyo.list.");
            for (op.operands.items, 0..) |operand, oi| {
                var w = want;
                if (is_list_op) {
                    w = .any;
                    if ((nameIs(op, "xyo.list.item.i") and oi == 1) or
                        (nameIs(op, "xyo.list.replace.i") and oi == 1))
                        w = .iv;
                    if (operand.op != null and
                        (self.getvar_of.contains(operand.op.?) or
                            self.removed.contains(operand.op.?)))
                    {
                        if (oi == 0) w = .bits;
                    }
                }
                if (nameIs(op, "xyo.setvar") and oi == 0) w = .bits;
                if (nameIs(op, "xyo.call")) w = .bits;
                if (nameIs(op, "func.return")) w = .bits;
                op.operands.items[oi] = try self.remapOperand(operand, w);
            }
            try self.emitOp(op);
        }
        blk.ops.deinit(alloc);
        blk.ops = out;
    }

    fn currentRanges(self: *Promoter) !std.StringArrayHashMapUnmanaged(IntRange) {
        var ranges: std.StringArrayHashMapUnmanaged(IntRange) = .empty;
        errdefer ranges.deinit(self.m.alloc);
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (c.is_int)
                try ranges.put(self.m.alloc, id, .{ .lo = c.int_lo, .hi = c.int_hi });
        }
        return ranges;
    }

    fn rewriteIf(self: *Promoter, op: *Op) error{ OutOfMemory, InvalidPromotion }!void {
        const alloc = self.m.alloc;
        if (op.operands.items.len == 0) return error.InvalidPromotion;
        if (op.regions.items.len != 2) return error.InvalidPromotion;
        op.operands.items[0] = try self.remapOperand(op.operands.items[0], .any);
        const then_blk = op.regions.items[0].blocks.items[0];
        const else_blk = op.regions.items[1].blocks.items[0];

        var snap0 = try self.snapshot();
        defer snap0.deinit(alloc);
        try self.rewriteBlock(then_blk, .if_branch);
        const then_yield = then_blk.lastOp() orelse return error.InvalidPromotion;
        const then_outs = try alloc.dupe(Value, then_yield.operands.items);
        defer alloc.free(then_outs);
        self.restore(&snap0);
        try self.rewriteBlock(else_blk, .if_branch);
        const else_yield = else_blk.lastOp() orelse return error.InvalidPromotion;
        const else_outs = try alloc.dupe(Value, else_yield.operands.items);
        defer alloc.free(else_outs);
        self.restore(&snap0);

        // Merge differing components through if results.
        const Differing = struct { cand_idx: usize, comp: usize, tv: Value, ev: Value };
        var differing: std.ArrayList(Differing) = .empty;
        defer differing.deinit(alloc);
        var cursor: usize = 0;
        for (self.order, 0..) |id, ci| {
            const c = self.candPtr(id).?;
            const cnt = compCount(c);
            var j: usize = 0;
            while (j < cnt) : (j += 1) {
                if (cursor >= then_outs.len or cursor >= else_outs.len)
                    return error.InvalidPromotion;
                const tv = then_outs[cursor];
                const ev = else_outs[cursor];
                cursor += 1;
                if (!tv.eql(ev))
                    try differing.append(alloc, .{
                        .cand_idx = ci,
                        .comp = j,
                        .tv = tv,
                        .ev = ev,
                    });
            }
        }
        then_yield.operands.deinit(alloc);
        then_yield.operands = .empty;
        else_yield.operands.deinit(alloc);
        else_yield.operands = .empty;
        for (differing.items) |d| {
            try then_yield.operands.append(alloc, d.tv);
            try else_yield.operands.append(alloc, d.ev);
            try op.result_types.append(alloc, d.tv.type);
        }
        try self.emitOp(op);
        // Apply merged states from if results.
        for (differing.items, 0..) |d, ri| {
            const id = self.order[d.cand_idx];
            const c = self.candPtr(id).?;
            const rv = op.result(ri);
            if (c.kind == 'i') {
                c.iv = rv;
            } else if (d.comp == 0) {
                c.bits = rv;
            } else {
                c.d = rv;
            }
        }
    }

    fn scanEntryConsts(self: *Promoter) !std.StringArrayHashMapUnmanaged(i64) {
        const alloc = self.m.alloc;
        var consts: std.StringArrayHashMapUnmanaged(i64) = .empty;
        errdefer consts.deinit(alloc);
        var i: usize = 0;
        while (i < self.loop_index and i < self.parent.ops.items.len) : (i += 1) {
            const op = self.parent.ops.items[i];
            if (nameIs(op, "xyo.setvar") and op.operands.items.len == 1) {
                var v: i64 = 0;
                if (intConstValue(op.operands.items[0], &v)) {
                    try consts.put(alloc, op.attrStr("id"), v);
                } else {
                    _ = consts.swapRemove(op.attrStr("id"));
                }
                continue;
            }
            const unknown = startsWith(op.name, "xyo.call") or
                startsWith(op.name, "xyo.compat") or
                startsWith(op.name, "xyo.direct") or
                ir.isRegionOp(op.name) or
                nameInList(op.name, &.{
                    "xyo.yield",     "xyo.loop_yield", "xyo.warp_yield",
                    "xyo.condition", "xyo.if",         "func.return",
                });
            if (unknown) consts.clearRetainingCapacity();
        }
        return consts;
    }

    fn analyzeIntLoop(self: *Promoter) !bool {
        const alloc = self.m.alloc;
        // Any candidate written by a nested loop disqualifies int.
        for (self.order) |id| {
            if (self.nested_writes.contains(id)) return false;
        }
        var consts = try self.scanEntryConsts();
        defer consts.deinit(alloc);
        var ranges: std.StringArrayHashMapUnmanaged(IntRange) = .empty;
        defer ranges.deinit(alloc);
        for (self.order) |id| {
            const entry = consts.get(id) orelse return false;
            const c = self.candPtr(id).?;
            c.int_entry = entry;
            try ranges.put(alloc, id, pointRange(entry));
        }
        // Collect writes (body + if branches).
        var writes: std.ArrayList(WriteItem) = .empty;
        defer writes.deinit(alloc);
        try collectWritesRec(self.body, &writes, alloc);
        // Fixpoint hull iteration.
        var iter: usize = 0;
        var changed = true;
        while (changed and iter < 128) : (iter += 1) {
            changed = false;
            for (writes.items) |w| {
                const r = intRangeOf(self.m, w.operand, &ranges, 0) orelse return false;
                const cur = ranges.get(w.id) orelse return false;
                const joined = hullRange(cur, r);
                if (!rangeInI32(joined)) return false;
                if (joined.lo != cur.lo or joined.hi != cur.hi) {
                    try ranges.put(alloc, w.id, joined);
                    changed = true;
                }
            }
        }
        if (changed) return false; // did not converge
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            const r = ranges.get(id).?;
            c.is_int = true;
            c.int_lo = r.lo;
            c.int_hi = r.hi;
        }
        return true;
    }

    fn collectWritesRec(
        blk: *Block,
        writes: *std.ArrayList(WriteItem),
        alloc: Allocator,
    ) Allocator.Error!void {
        for (blk.ops.items) |op| {
            if (nameIs(op, "xyo.setvar") and op.operands.items.len > 0) {
                try writes.append(alloc, .{
                    .id = op.attrStr("id"),
                    .operand = op.operands.items[0],
                });
            } else if (nameIs(op, "xyo.if")) {
                for (op.regions.items) |r| {
                    for (r.blocks.items) |child| {
                        try collectWritesRec(child, writes, alloc);
                    }
                }
            }
        }
    }

    fn insertBeforeLoop(self: *Promoter, op: *Op) !void {
        op.parent = self.parent;
        try self.parent.ops.insert(self.m.alloc, self.loop_index, op);
        self.loop_index += 1;
    }

    fn wireEntry(self: *Promoter, target_blocks: []const *Block) !void {
        const alloc = self.m.alloc;
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (c.kind == 'i') {
                const k_op = try self.m.createE("xyo.const.i", &.{}, &.{Type.i32()}, &.{
                    .{ .key = "v", .value = Attr.integer(c.int_entry) },
                });
                try self.insertBeforeLoop(k_op);
                const entry_iv = k_op.result(0);
                const fx = try self.m.createE("xyo.from_int", &.{entry_iv}, &.{Type.value()}, &.{});
                try self.insertBeforeLoop(fx);
                c.init_bits = fx.result(0);
                try self.loop.operands.append(alloc, entry_iv);
                try self.loop.result_types.append(alloc, Type.i32());
                for (target_blocks) |tb| {
                    const a = Value{
                        .block = tb,
                        .arg_index = @intCast(tb.args.items.len),
                        .type = Type.i32(),
                    };
                    try tb.args.append(alloc, a);
                    try self.m.block_arg_var.put(alloc, .{
                        .block = tb,
                        .arg_index = a.arg_index,
                    }, try self.m.dupeString(id));
                    if (tb == self.body) c.iv = a;
                }
            } else {
                const g = try self.m.createE("xyo.getvar", &.{}, &.{Type.value()}, &.{
                    .{ .key = "id", .value = Attr.string(c.id) },
                    .{ .key = "name", .value = Attr.string(c.name) },
                });
                try self.insertBeforeLoop(g);
                const t = try self.m.createE("xyo.to_num", &.{g.result(0)}, &.{Type.f64()}, &.{});
                try self.insertBeforeLoop(t);
                c.init_bits = g.result(0);
                try self.loop.operands.append(alloc, g.result(0));
                try self.loop.operands.append(alloc, t.result(0));
                try self.loop.result_types.append(alloc, Type.value());
                try self.loop.result_types.append(alloc, Type.f64());
                for (target_blocks) |tb| {
                    const abits = Value{
                        .block = tb,
                        .arg_index = @intCast(tb.args.items.len),
                        .type = Type.value(),
                    };
                    try tb.args.append(alloc, abits);
                    try self.m.block_arg_var.put(alloc, .{
                        .block = tb,
                        .arg_index = abits.arg_index,
                    }, try self.m.dupeString(id));
                    const ad = Value{
                        .block = tb,
                        .arg_index = @intCast(tb.args.items.len),
                        .type = Type.f64(),
                    };
                    try tb.args.append(alloc, ad);
                    try self.m.block_arg_var.put(alloc, .{
                        .block = tb,
                        .arg_index = ad.arg_index,
                    }, try self.m.dupeString(id));
                    if (tb == self.body) {
                        c.bits = abits;
                        c.d = ad;
                    }
                }
            }
        }
        if (self.int_loop) {
            var inner: std.StringHashMapUnmanaged(IntRange) = .empty;
            errdefer {
                var it = inner.iterator();
                while (it.next()) |e| alloc.free(e.key_ptr.*);
                inner.deinit(alloc);
            }
            for (self.order) |id| {
                const c = self.candPtr(id).?;
                try inner.put(alloc, try self.m.dupeString(id), .{
                    .lo = c.int_lo,
                    .hi = c.int_hi,
                });
            }
            try self.m.loop_int_ranges.put(alloc, self.loop, inner);
        }
    }

    fn resetCarriedToBody(self: *Promoter) void {
        // After rewriting cond, carried fields hold cond outs; the
        // body entry args are distinct Values but at the same
        // positions. Rebind fields to the body block args by
        // recomputing indexes: body args appended in wireEntry in
        // the same order, starting after any pre-existing args.
        // We stored nothing; recompute from the tail: the last
        // (total components) args of body are ours, in order.
        var total: usize = 0;
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            total += compCount(c);
        }
        if (total > self.body.args.items.len) return;
        const start = self.body.args.items.len - total;
        var cursor = start;
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (c.kind == 'i') {
                c.iv = self.body.args.items[cursor];
                c.bits = .{};
                c.d = .{};
                cursor += 1;
            } else {
                c.bits = self.body.args.items[cursor];
                c.d = self.body.args.items[cursor + 1];
                c.iv = .{};
                cursor += 2;
            }
        }
    }

    fn commit(self: *Promoter) !void {
        const alloc = self.m.alloc;
        var commit_ops: std.ArrayList(*Op) = .empty;
        defer commit_ops.deinit(alloc);
        var carried_idx: usize = 0;
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (c.kind == 'i') {
                const rv = self.loop.result(carried_idx);
                carried_idx += 1;
                if (!c.written) continue;
                const fx = try self.m.createE("xyo.from_int", &.{rv}, &.{Type.value()}, &.{});
                fx.parent = self.parent;
                try commit_ops.append(alloc, fx);
                const st = try self.m.createE("xyo.setvar", &.{fx.result(0)}, &.{}, &.{
                    .{ .key = "id", .value = Attr.string(c.id) },
                    .{ .key = "name", .value = Attr.string(c.name) },
                });
                st.parent = self.parent;
                try commit_ops.append(alloc, st);
            } else {
                const rv_bits = self.loop.result(carried_idx);
                carried_idx += 2;
                if (!c.written) continue;
                const st = try self.m.createE("xyo.setvar", &.{rv_bits}, &.{}, &.{
                    .{ .key = "id", .value = Attr.string(c.id) },
                    .{ .key = "name", .value = Attr.string(c.name) },
                });
                st.parent = self.parent;
                try commit_ops.append(alloc, st);
            }
        }
        const pos = self.loop_index + 1;
        for (commit_ops.items, 0..) |op, k| {
            try self.parent.ops.insert(alloc, pos + k, op);
        }
    }

    fn runRepeat(self: *Promoter) !void {
        var scan = Scan{};
        defer scan.deinit(self.m.alloc);
        if (!try scanBlock(self.body, &scan, 0, self.m.alloc, self.opts.nested_loop_promote))
            return;
        self.cands = scan.cands;
        scan.cands = .empty;
        self.nested_ops = scan.nested_ops;
        scan.nested_ops = .empty;
        self.nested_writes = scan.nested_writes;
        scan.nested_writes = .empty;
        if (self.cands.count() == 0) return;
        self.warp_loop = self.loop.attrInt("warp", 0) != 0;
        if (self.opts.promote_warp_only and !self.warp_loop) return;
        self.order = try self.m.alloc.alloc([]const u8, self.cands.count());
        {
            var it = self.cands.iterator();
            var i: usize = 0;
            while (it.next()) |e| : (i += 1) self.order[i] = e.key_ptr.*;
        }
        self.int_loop = try self.analyzeIntLoop();
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            c.kind = if (self.int_loop and c.is_int) 'i' else 'b';
        }
        try self.wireEntry(&.{self.body});
        try self.rewriteBlock(self.body, .loop_body);
        try self.commit();
        if (self.stats) |s| {
            s.promotedLoops += 1;
            s.promotedVars += @intCast(self.order.len);
            if (self.int_loop) s.intLoops += 1;
        }
    }

    fn runWhile(self: *Promoter) !void {
        const alloc = self.m.alloc;
        if (self.loop.regions.items.len != 2) return;
        const cond = self.loop.regions.items[0].blocks.items[0];
        const body = self.loop.regions.items[1].blocks.items[0];
        var scan = Scan{};
        defer scan.deinit(alloc);
        if (!try scanBlock(cond, &scan, 0, alloc, self.opts.nested_loop_promote))
            return;
        if (!try scanBlock(body, &scan, 0, alloc, self.opts.nested_loop_promote))
            return;
        self.cands = scan.cands;
        scan.cands = .empty;
        self.nested_ops = scan.nested_ops;
        scan.nested_ops = .empty;
        self.nested_writes = scan.nested_writes;
        scan.nested_writes = .empty;
        self.body = body;
        if (self.cands.count() == 0) return;
        self.warp_loop = self.loop.attrInt("warp", 0) != 0;
        if (self.opts.promote_warp_only and !self.warp_loop) return;
        self.order = try alloc.alloc([]const u8, self.cands.count());
        {
            var it = self.cands.iterator();
            var i: usize = 0;
            while (it.next()) |e| : (i += 1) self.order[i] = e.key_ptr.*;
        }
        self.int_loop = try self.analyzeIntLoop();
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            c.kind = if (self.int_loop and c.is_int) 'i' else 'b';
        }
        try self.wireEntry(&.{ cond, body });
        // cand fields currently point at body args (wireEntry set
        // them for tb == body); cond rewrite needs cond args.
        self.rebindCarried(cond);
        try self.rewriteBlock(cond, .loop_cond);
        self.resetCarriedToBody();
        try self.rewriteBlock(body, .loop_body);
        try self.commit();
        if (self.stats) |s| {
            s.promotedLoops += 1;
            s.promotedVars += @intCast(self.order.len);
            if (self.int_loop) s.intLoops += 1;
        }
    }

    fn rebindCarried(self: *Promoter, target: *Block) void {
        var total: usize = 0;
        for (self.order) |id| {
            total += compCount(self.candPtr(id).?);
        }
        if (total > target.args.items.len) return;
        var cursor = target.args.items.len - total;
        for (self.order) |id| {
            const c = self.candPtr(id).?;
            if (c.kind == 'i') {
                c.iv = target.args.items[cursor];
                c.bits = .{};
                c.d = .{};
                cursor += 1;
            } else {
                c.bits = target.args.items[cursor];
                c.d = target.args.items[cursor + 1];
                c.iv = .{};
                cursor += 2;
            }
        }
    }

    fn run(self: *Promoter) !void {
        if (nameIs(self.loop, "xyo.while")) {
            try self.runWhile();
        } else {
            try self.runRepeat();
        }
    }
};

const PromoteTarget = struct { parent: *Block, loop: *Op };

fn tryPromoteOne(
    m: *Module,
    target: PromoteTarget,
    nested_only: bool,
    opts: PassOptions,
    stats: ?*PassStats,
) !bool {
    const alloc = m.alloc;
    const loop = target.loop;
    const is_while = nameIs(loop, "xyo.while");
    if (loop.regions.items.len != (if (is_while) @as(usize, 2) else 1))
        return false;
    const region = loop.regions.items[if (is_while) 1 else 0];
    if (region.blocks.items.len != 1) return false;
    const body = region.blocks.items[0];
    const last = body.lastOp() orelse return false;
    if (!nameIs(last, "xyo.yield")) return false;
    if (nested_only and !try bodyHasPlainNestedLoop(body, alloc, opts.nested_loop_promote))
        return false;
    var index: usize = 0;
    var found = false;
    for (target.parent.ops.items, 0..) |o, k| {
        if (o == loop) {
            index = k;
            found = true;
            break;
        }
    }
    if (!found) return false;
    var p = Promoter{
        .m = m,
        .parent = target.parent,
        .loop_index = index,
        .loop = loop,
        .body = body,
        .cands = .empty,
        .order = &.{},
        .nested_ops = .empty,
        .nested_writes = .empty,
        .stats = stats,
        .opts = opts,
    };
    defer {
        p.cands.deinit(alloc);
        p.nested_ops.deinit(alloc);
        p.nested_writes.deinit(alloc);
        if (p.order.len > 0) alloc.free(p.order);
    }
    try p.run();
    return true;
}

/// Promote numeric variables in repeat/while loop bodies to
/// loop-carried SSA (direct form; see file header).
pub fn promoteNumericLoopVars(alloc: Allocator, m: *Module, stats: ?*PassStats) !void {
    _ = alloc;
    return promoteNumericLoopVarsWithOptions(m, stats, .{});
}

pub fn promoteNumericLoopVarsWithOptions(m: *Module, stats: ?*PassStats, opts: PassOptions) !void {
    const alloc = m.alloc;
    var targets: std.ArrayList(PromoteTarget) = .empty;
    defer targets.deinit(alloc);
    const blocks = try collectBlocks(m);
    defer alloc.free(blocks);
    for (blocks) |blk| {
        for (blk.ops.items) |op| {
            if (nameIs(op, "xyo.repeat") or nameIs(op, "xyo.while"))
                try targets.append(alloc, .{ .parent = blk, .loop = op });
        }
    }
    var done = try alloc.alloc(bool, targets.items.len);
    defer alloc.free(done);
    @memset(done, false);
    if (opts.nested_loop_promote) {
        for (targets.items, 0..) |t, i| {
            done[i] = try tryPromoteOne(m, t, true, opts, stats);
        }
    }
    var i = targets.items.len;
    while (i > 0) {
        i -= 1;
        if (done[i]) continue;
        _ = try tryPromoteOne(m, targets.items[i], false, opts, stats);
    }
}

pub const promote_numeric_loop_vars = promoteNumericLoopVars;

// ================================================================ const-loop folding ====

fn interpOp(op: *const Op) bool {
    return nameInList(op.name, &.{
        "xyo.const", "xyo.const.f64",  "xyo.getvar",     "xyo.setvar",
        "xyo.add",   "xyo.sub",        "xyo.mul",        "xyo.div",
        "xyo.mod",   "xyo.round",      "xyo.to_num",     "xyo.from_num",
        "xyo.lt",    "xyo.gt",         "xyo.eq",         "xyo.truthy",
        "xyo.and",   "xyo.or",         "xyo.not",        "xyo.select",
        "xyo.band",  "xyo.bor",        "xyo.bnot",       "xyo.cmp.f",
        "xyo.box.f", "xyo.boolval",    "xyo.num_ok",     "xyo.loop_yield",
        "xyo.yield", "xyo.warp_yield", "xyo.condition",  "xyo.for_each",
        "xyo.join",  "xyo.if",         "xyo.matpow.try",
    });
}

fn constLoopBody(op: *const Op) ?*Block {
    if (nameIs(op, "xyo.repeat") or nameIs(op, "xyo.for_each") or
        nameIs(op, "xyo.forever"))
    {
        if (op.regions.items.len == 0) return null;
        return op.regions.items[0].entry();
    }
    if (nameIs(op, "xyo.while")) {
        if (op.regions.items.len < 2) return null;
        return op.regions.items[1].entry();
    }
    return null;
}

fn staticallyWarpLoop(op: *const Op) bool {
    if (op.attrInt("warp", 0) != 0) return true;
    const body = constLoopBody(op) orelse return false;
    for (body.ops.items) |inner| {
        if (nameIs(inner, "xyo.warp_yield")) return true;
        if (nameIs(inner, "xyo.loop_yield") and inner.attrInt("warp", 0) != 0)
            return true;
    }
    return false;
}

fn scanInterpBody(
    blk: *Block,
    reads: *std.StringArrayHashMapUnmanaged(void),
    writes: *std.StringArrayHashMapUnmanaged(void),
    alloc: Allocator,
    depth: usize,
) Allocator.Error!bool {
    if (depth > 4) return false;
    for (blk.ops.items) |op| {
        if (nameIs(op, "xyo.if")) {
            if (op.regions.items.len != 2) return false;
            for (op.regions.items) |r| {
                if (r.blocks.items.len != 1) return false;
                if (!try scanInterpBody(r.blocks.items[0], reads, writes, alloc, depth + 1))
                    return false;
            }
            continue;
        }
        if (nameIs(op, "xyo.repeat") or nameIs(op, "xyo.while")) {
            if (!staticallyWarpLoop(op)) return false;
            if (op.regions.items.len == 0) return false;
            for (op.regions.items) |r| {
                if (r.blocks.items.len != 1) return false;
                if (!try scanInterpBody(r.blocks.items[0], reads, writes, alloc, depth + 1))
                    return false;
            }
            continue;
        }
        if (!interpOp(op)) return false;
        if (op.regions.items.len > 0) return false;
        if (nameIs(op, "xyo.getvar")) {
            try reads.put(alloc, op.attrStr("id"), {});
        } else if (nameIs(op, "xyo.setvar")) {
            if (op.operands.items.len == 0) return false;
            try writes.put(alloc, op.attrStr("id"), {});
        }
    }
    return true;
}

fn interpFiniteConst(v: Value, out: *f64) bool {
    const op = v.op orelse return false;
    var bits: u64 = 0;
    if (!constBits(op, &bits)) return false;
    const d = hx_to_num(bits);
    if (!std.math.isFinite(d)) return false;
    out.* = d;
    return true;
}

const ConstInterp = struct {
    alloc: Allocator,
    ok: bool = true,
    concat_bytes: u64 = 0,
    vars: std.StringArrayHashMapUnmanaged(u64) = .empty,

    fn has(self: *ConstInterp, id: []const u8) bool {
        return self.vars.contains(id);
    }
    fn get(self: *ConstInterp, id: []const u8) u64 {
        return self.vars.get(id) orelse {
            self.ok = false;
            return 0;
        };
    }
    fn set(self: *ConstInterp, id: []const u8, bits: u64) !void {
        try self.vars.put(self.alloc, id, bits);
    }

    fn evalArg(self: *ConstInterp, op: *Op, i: usize, depth: usize) u64 {
        if (i >= op.operands.items.len or op.operands.items[i].op == null) {
            self.ok = false;
            return 0;
        }
        return self.evalOpDepth(op.operands.items[i].op.?, depth + 1);
    }

    fn evalOp(self: *ConstInterp, op: *Op) u64 {
        return self.evalOpDepth(op, 0);
    }

    fn evalOpDepth(self: *ConstInterp, op: *Op, depth: usize) u64 {
        if (depth > 512) {
            self.ok = false;
            return 0;
        }
        const n = op.name;
        if (nameIs(op, "xyo.const")) {
            var bits: u64 = 0;
            if (!constBits(op, &bits)) {
                self.ok = false;
                return 0;
            }
            return bits;
        }
        if (nameIs(op, "xyo.const.f64")) {
            var d: f64 = 0;
            if (!constF64(op, &d)) {
                self.ok = false;
                return 0;
            }
            return hx_num(d);
        }
        if (nameIs(op, "xyo.getvar")) return self.get(op.attrStr("id"));
        if (nameIs(op, "xyo.add")) return hx_add(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth));
        if (nameIs(op, "xyo.sub")) return hx_sub(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth));
        if (nameIs(op, "xyo.mul")) return hx_mul(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth));
        if (nameIs(op, "xyo.div")) return hx_div(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth));
        if (nameIs(op, "xyo.mod")) return hx_mod(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth));
        if (nameIs(op, "xyo.round"))
            return hx_num(hx_round(hx_to_num(self.evalArg(op, 0, depth))));
        if (nameIs(op, "xyo.to_num"))
            return hx_num(hx_to_num(self.evalArg(op, 0, depth)));
        if (nameIs(op, "xyo.from_num"))
            return hx_num(hx_to_num(self.evalArg(op, 0, depth)));
        if (nameIs(op, "xyo.lt"))
            return if (hx_lt(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth)) != 0)
                ir.val.kTrue
            else
                ir.val.kFalse;
        if (nameIs(op, "xyo.gt"))
            return if (hx_gt(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth)) != 0)
                ir.val.kTrue
            else
                ir.val.kFalse;
        if (nameIs(op, "xyo.eq"))
            return if (hx_eq(self.evalArg(op, 0, depth), self.evalArg(op, 1, depth)) != 0)
                ir.val.kTrue
            else
                ir.val.kFalse;
        if (nameIs(op, "xyo.truthy"))
            return if (hx_truthy(self.evalArg(op, 0, depth)) != 0)
                ir.val.kTrue
            else
                ir.val.kFalse;
        if (nameInList(n, &.{ "xyo.and", "xyo.or", "xyo.not", "xyo.band", "xyo.bor", "xyo.bnot" })) {
            const a = hx_truthy(self.evalArg(op, 0, depth)) != 0;
            if (nameIs(op, "xyo.not") or nameIs(op, "xyo.bnot"))
                return if (a) ir.val.kFalse else ir.val.kTrue;
            const c = hx_truthy(self.evalArg(op, 1, depth)) != 0;
            const r = if (nameIs(op, "xyo.and") or nameIs(op, "xyo.band"))
                (a and c)
            else
                (a or c);
            return if (r) ir.val.kTrue else ir.val.kFalse;
        }
        if (nameIs(op, "xyo.select")) {
            const c = self.evalArg(op, 0, depth) == ir.val.kTrue;
            return if (c) self.evalArg(op, 1, depth) else self.evalArg(op, 2, depth);
        }
        if (nameIs(op, "xyo.cmp.f")) {
            const pred = op.attrInt("pred", 0);
            const a = hx_to_num(self.evalArg(op, 0, depth));
            const c = hx_to_num(self.evalArg(op, 1, depth));
            const r: bool = switch (pred) {
                0 => a < c,
                1 => a > c,
                2 => a <= c,
                3 => a >= c,
                4 => a == c,
                5 => a != c,
                else => {
                    self.ok = false;
                    return 0;
                },
            };
            return if (r) ir.val.kTrue else ir.val.kFalse;
        }
        if (nameIs(op, "xyo.box.f")) {
            const d = hx_to_num(self.evalArg(op, 0, depth));
            return hx_num(d);
        }
        if (nameIs(op, "xyo.boolval")) return self.evalArg(op, 0, depth);
        if (nameIs(op, "xyo.num_ok")) {
            const bits = self.evalArg(op, 0, depth);
            const d = hx_to_num(bits);
            const r = bits < ir.val.kNan and d == d;
            return if (r) ir.val.kTrue else ir.val.kFalse;
        }
        if (nameIs(op, "xyo.join")) {
            const a = self.evalArg(op, 0, depth);
            const b = self.evalArg(op, 1, depth);
            if (!self.ok) return 0;
            const r = hx_join(a, b);
            if (r == ir.val.kUndefined) {
                self.ok = false;
                return 0;
            }
            if (!ir.val.isStringBits(r)) {
                self.ok = false;
                return 0;
            }
            if (isOpaqueHeapString(r) and
                ir.getEvalHooks().int_literal_bits == null)
            {
                self.ok = false;
                return 0;
            }
            const len: u64 = 0;
            self.concat_bytes += len;
            if (len > (1 << 20) or self.concat_bytes > 2 * 1024 * 1024 * 1024) {
                self.ok = false;
                return 0;
            }
            return r;
        }
        if (nameIs(op, "xyo.matpow.try")) return ir.val.kFalse;
        if (nameInList(n, &.{ "xyo.loop_yield", "xyo.warp_yield", "xyo.yield", "xyo.condition" }))
            return 0;
        self.ok = false;
        return 0;
    }

    fn runBlock(self: *ConstInterp, blk: *Block, budget: *u64) !void {
        for (blk.ops.items) |op| {
            if (!self.ok) return;
            if (budget.* == 0) {
                self.ok = false;
                return;
            }
            budget.* -= 1;
            const n = op.name;
            if (nameIs(op, "xyo.if")) {
                if (op.regions.items.len != 2 or op.operands.items.len == 0 or
                    op.operands.items[0].op == null)
                {
                    self.ok = false;
                    return;
                }
                const go = self.evalOp(op.operands.items[0].op.?) == ir.val.kTrue;
                if (!self.ok) return;
                try self.runBlock(op.regions.items[if (go) 0 else 1].entry().?, budget);
                continue;
            }
            if (nameIs(op, "xyo.for_each")) {
                const fbody: ?*Block = if (op.regions.items.len == 0)
                    null
                else
                    op.regions.items[0].entry();
                var count: f64 = 0;
                if (fbody == null or op.operands.items.len == 0 or
                    !interpFiniteConst(op.operands.items[0], &count))
                {
                    self.ok = false;
                    return;
                }
                const id = op.attrStr("id");
                const lim = @ceil(count);
                var i: f64 = 1;
                while (i <= lim) : (i += 1) {
                    try self.set(id, hx_num(i));
                    try self.runBlock(fbody.?, budget);
                    if (!self.ok or budget.* == 0) {
                        self.ok = false;
                        return;
                    }
                }
                continue;
            }
            if (nameIs(op, "xyo.repeat")) {
                const body_blk: ?*Block = if (op.regions.items.len == 0)
                    null
                else
                    op.regions.items[0].entry();
                var c: f64 = 0;
                if (body_blk == null or op.operands.items.len == 0 or
                    !interpFiniteConst(op.operands.items[0], &c))
                {
                    self.ok = false;
                    return;
                }
                const trip = repeatTripCount(c);
                if (trip < 0) {
                    self.ok = false;
                    return;
                }
                var t: i64 = 0;
                while (t < trip and self.ok) : (t += 1) {
                    try self.runBlock(body_blk.?, budget);
                    if (budget.* == 0) {
                        self.ok = false;
                        return;
                    }
                }
                continue;
            }
            if (nameIs(op, "xyo.while")) {
                const cond: ?*Block = if (op.regions.items.len > 0)
                    op.regions.items[0].entry()
                else
                    null;
                const body_blk: ?*Block = if (op.regions.items.len > 1)
                    op.regions.items[1].entry()
                else
                    null;
                if (cond == null or body_blk == null) {
                    self.ok = false;
                    return;
                }
                while (true) {
                    try self.runBlock(cond.?, budget);
                    if (!self.ok) return;
                    const term = cond.?.lastOp() orelse {
                        self.ok = false;
                        return;
                    };
                    if (!nameIs(term, "xyo.condition") or
                        term.operands.items.len == 0 or
                        term.operands.items[0].op == null)
                    {
                        self.ok = false;
                        return;
                    }
                    const go = self.evalOp(term.operands.items[0].op.?) == ir.val.kTrue;
                    if (!self.ok) return;
                    if (!go) break;
                    try self.runBlock(body_blk.?, budget);
                    if (!self.ok or budget.* == 0) {
                        self.ok = false;
                        return;
                    }
                }
                continue;
            }
            if (nameIs(op, "xyo.setvar")) {
                if (op.operands.items.len == 0 or op.operands.items[0].op == null) {
                    self.ok = false;
                    return;
                }
                const v = self.evalOp(op.operands.items[0].op.?);
                if (!self.ok) return;
                try self.set(op.attrStr("id"), v);
                continue;
            }
            if (nameInList(n, &.{ "xyo.yield", "xyo.loop_yield", "xyo.warp_yield", "xyo.condition" }))
                continue;
            _ = self.evalOp(op);
        }
    }
};

fn copyVarMap(
    alloc: Allocator,
    src: *const std.StringArrayHashMapUnmanaged(u64),
) !std.StringArrayHashMapUnmanaged(u64) {
    var dst: std.StringArrayHashMapUnmanaged(u64) = .empty;
    errdefer dst.deinit(alloc);
    var it = src.iterator();
    while (it.next()) |e| try dst.put(alloc, e.key_ptr.*, e.value_ptr.*);
    return dst;
}

/// Compile-time evaluation of warp repeat/while/for_each loops whose
/// trip count and read variables are known constants. Returns the
/// number of folded loops.
pub fn foldConstantRepeatLoops(m: *Module) !u64 {
    const alloc = m.alloc;
    var folded: u64 = 0;
    const blocks = try collectBlocks(m);
    defer alloc.free(blocks);
    for (blocks) |top| {
        var known: std.StringArrayHashMapUnmanaged(u64) = .empty;
        defer known.deinit(alloc);
        var i: usize = 0;
        while (i < top.ops.items.len) {
            const op = top.ops.items[i];
            if (nameIs(op, "xyo.setvar") and op.operands.items.len > 0) {
                const id = op.attrStr("id");
                var bits: u64 = 0;
                if (op.operands.items[0].op != null and
                    nameIs(op.operands.items[0].op.?, "xyo.const") and
                    constBits(op.operands.items[0].op.?, &bits))
                {
                    try known.put(alloc, id, bits);
                } else {
                    _ = known.swapRemove(id);
                }
                i += 1;
                continue;
            }
            // matpow wrapper: matpow.try + if(thenEmpty) else { loop }
            if (nameIs(op, "xyo.matpow.try") and i + 1 < top.ops.items.len and
                nameIs(top.ops.items[i + 1], "xyo.if"))
            {
                const ifop = top.ops.items[i + 1];
                var th: ?*Block = null;
                var el: ?*Block = null;
                if (ifop.regions.items.len == 2) {
                    th = ifop.regions.items[0].entry();
                    el = ifop.regions.items[1].entry();
                }
                var then_empty = th != null;
                if (th) |t| {
                    for (t.ops.items) |o| {
                        if (!(nameIs(o, "xyo.yield") or
                            nameIs(o, "xyo.condition") or
                            nameIs(o, "func.return")))
                        {
                            then_empty = false;
                            break;
                        }
                    }
                }
                const consumes_try = ifop.operands.items.len >= 1 and
                    ifop.operands.items[0].op == op;
                if (el != null and then_empty and consumes_try) {
                    var wreads: std.StringArrayHashMapUnmanaged(void) = .empty;
                    defer wreads.deinit(alloc);
                    var writes: std.StringArrayHashMapUnmanaged(void) = .empty;
                    defer writes.deinit(alloc);
                    var handled = false;
                    if (try scanInterpBody(el.?, &wreads, &writes, alloc, 0)) {
                        var all_known = true;
                        var rit = wreads.iterator();
                        while (rit.next()) |e| {
                            if (!known.contains(e.key_ptr.*)) all_known = false;
                        }
                        if (all_known) {
                            var win = ConstInterp{
                                .alloc = alloc,
                                .vars = try copyVarMap(alloc, &known),
                            };
                            defer win.vars.deinit(alloc);
                            var wbudget: u64 = 4000000;
                            try win.runBlock(el.?, &wbudget);
                            var emit_ok = win.ok;
                            if (emit_ok) {
                                var wit = writes.iterator();
                                while (wit.next()) |e| {
                                    const vb = win.vars.get(e.key_ptr.*) orelse continue;
                                    if (ir.val.isNumberBits(vb) or
                                        ir.val.isBoolBits(vb))
                                        continue;
                                    if (canPinHeapString(vb)) continue;
                                    emit_ok = false;
                                    break;
                                }
                            }
                            if (emit_ok) {
                                var repl: std.ArrayList(*Op) = .empty;
                                defer repl.deinit(alloc);
                                var wit2 = writes.iterator();
                                while (wit2.next()) |e| {
                                    const cvb = win.vars.get(e.key_ptr.*) orelse continue;
                                    if (canPinHeapString(cvb))
                                        try m.pinned_strings.append(alloc, @ptrFromInt(heapStringPtr(cvb)));
                                    const c = try m.createE("xyo.const", &.{}, &.{Type.value()}, &.{
                                        .{ .key = "bits", .value = Attr.integer(@bitCast(cvb)) },
                                    });
                                    c.parent = top;
                                    const st = try m.createE("xyo.setvar", &.{c.result(0)}, &.{}, &.{
                                        .{ .key = "id", .value = Attr.string(e.key_ptr.*) },
                                        .{ .key = "name", .value = Attr.string(e.key_ptr.*) },
                                    });
                                    st.parent = top;
                                    try repl.append(alloc, c);
                                    try repl.append(alloc, st);
                                    try known.put(alloc, e.key_ptr.*, cvb);
                                }
                                _ = top.ops.orderedRemove(i);
                                _ = top.ops.orderedRemove(i);
                                for (repl.items, 0..) |rop, k| {
                                    try top.ops.insert(alloc, i + k, rop);
                                }
                                i += repl.items.len;
                                folded += 1;
                                handled = true;
                            }
                        }
                    }
                    if (!handled) {
                        known.clearRetainingCapacity();
                        i += 2;
                    }
                    continue;
                }
            }
            const harmless = ir.isPure(op.name) or ir.isReadOnly(op.name) or
                nameInList(op.name, &.{
                    "xyo.yield",     "xyo.loop_yield", "xyo.warp_yield",
                    "xyo.condition",
                }) or nameIs(op, "func.return");
            const is_loop = nameIs(op, "xyo.repeat") or
                nameIs(op, "xyo.while") or nameIs(op, "xyo.for_each");
            if (!is_loop or !staticallyWarpLoop(op) or
                op.regions.items.len == 0)
            {
                if (!harmless) known.clearRetainingCapacity();
                i += 1;
                continue;
            }
            const body_blk: ?*Block = if (nameIs(op, "xyo.repeat") or
                nameIs(op, "xyo.for_each"))
                op.regions.items[0].entry()
            else if (op.regions.items.len > 1)
                op.regions.items[1].entry()
            else
                null;
            if (body_blk == null) {
                known.clearRetainingCapacity();
                i += 1;
                continue;
            }
            var reads: std.StringArrayHashMapUnmanaged(void) = .empty;
            defer reads.deinit(alloc);
            var writes: std.StringArrayHashMapUnmanaged(void) = .empty;
            defer writes.deinit(alloc);
            const scan_ok = try scanInterpBody(body_blk.?, &reads, &writes, alloc, 0);
            if (nameIs(op, "xyo.for_each")) {
                _ = reads.swapRemove(op.attrStr("id"));
                if (op.attrStr("id").len > 0)
                    try writes.put(alloc, op.attrStr("id"), {});
            }
            if (!scan_ok) {
                known.clearRetainingCapacity();
                i += 1;
                continue;
            }
            if (nameIs(op, "xyo.while")) {
                const cond = op.regions.items[0].entry();
                if (cond == null or
                    !try scanInterpBody(cond.?, &reads, &writes, alloc, 0))
                {
                    known.clearRetainingCapacity();
                    i += 1;
                    continue;
                }
            }
            var all_known = true;
            {
                var rit = reads.iterator();
                while (rit.next()) |e| {
                    if (!known.contains(e.key_ptr.*)) all_known = false;
                }
            }
            if (!all_known) {
                known.clearRetainingCapacity();
                i += 1;
                continue;
            }
            var interp = ConstInterp{
                .alloc = alloc,
                .vars = try copyVarMap(alloc, &known),
            };
            defer interp.vars.deinit(alloc);
            var budget: u64 = 4000000;
            if (nameIs(op, "xyo.for_each")) {
                var count: f64 = 0;
                if (op.operands.items.len == 0 or
                    !interpFiniteConst(op.operands.items[0], &count))
                {
                    known.clearRetainingCapacity();
                    i += 1;
                    continue;
                }
                const lim = @ceil(count);
                if (lim < 0 or lim > 200000 or
                    @as(u64, @intFromFloat(lim)) *
                        @as(u64, @intCast(body_blk.?.ops.items.len + 1)) >
                        2000000)
                {
                    known.clearRetainingCapacity();
                    i += 1;
                    continue;
                }
                const vid = op.attrStr("id");
                var t: f64 = 1;
                while (t <= lim and interp.ok) : (t += 1.0) {
                    try interp.set(vid, hx_num(t));
                    try interp.runBlock(body_blk.?, &budget);
                }
            } else if (nameIs(op, "xyo.repeat")) {
                var count: f64 = 0;
                if (op.operands.items.len == 0 or
                    !interpFiniteConst(op.operands.items[0], &count))
                {
                    known.clearRetainingCapacity();
                    i += 1;
                    continue;
                }
                const trip = repeatTripCount(count);
                if (trip < 0 or trip > 200000 or
                    @as(u64, @intCast(trip)) *
                        @as(u64, @intCast(body_blk.?.ops.items.len + 1)) >
                        2000000)
                {
                    known.clearRetainingCapacity();
                    i += 1;
                    continue;
                }
                var t: i64 = 0;
                while (t < trip and interp.ok) : (t += 1) {
                    try interp.runBlock(body_blk.?, &budget);
                }
            } else {
                // while: interpret cond+body until false.
                const cond = op.regions.items[0].entry().?;
                const wbody = op.regions.items[1].entry().?;
                while (true) {
                    try interp.runBlock(cond, &budget);
                    if (!interp.ok) break;
                    const term = cond.lastOp() orelse {
                        interp.ok = false;
                        break;
                    };
                    if (!nameIs(term, "xyo.condition") or
                        term.operands.items.len == 0 or
                        term.operands.items[0].op == null)
                    {
                        interp.ok = false;
                        break;
                    }
                    const go = interp.evalOp(term.operands.items[0].op.?) == ir.val.kTrue;
                    if (!interp.ok) break;
                    if (!go) break;
                    try interp.runBlock(wbody, &budget);
                }
            }
            if (!interp.ok) {
                known.clearRetainingCapacity();
                i += 1;
                continue;
            }
            var emit_ok = true;
            {
                var wit = writes.iterator();
                while (wit.next()) |e| {
                    const vb = interp.vars.get(e.key_ptr.*) orelse continue;
                    if (ir.val.isNumberBits(vb) or ir.val.isBoolBits(vb))
                        continue;
                    if (canPinHeapString(vb)) continue;
                    emit_ok = false;
                }
            }
            if (!emit_ok) {
                known.clearRetainingCapacity();
                i += 1;
                continue;
            }
            var repl: std.ArrayList(*Op) = .empty;
            defer repl.deinit(alloc);
            {
                var wit = writes.iterator();
                while (wit.next()) |e| {
                    const cvb = interp.vars.get(e.key_ptr.*) orelse continue;
                    if (canPinHeapString(cvb))
                        try m.pinned_strings.append(alloc, @ptrFromInt(heapStringPtr(cvb)));
                    const c = try m.createE("xyo.const", &.{}, &.{Type.value()}, &.{
                        .{ .key = "bits", .value = Attr.integer(@bitCast(cvb)) },
                    });
                    c.parent = top;
                    const st = try m.createE("xyo.setvar", &.{c.result(0)}, &.{}, &.{
                        .{ .key = "id", .value = Attr.string(e.key_ptr.*) },
                        .{ .key = "name", .value = Attr.string(e.key_ptr.*) },
                    });
                    st.parent = top;
                    try repl.append(alloc, c);
                    try repl.append(alloc, st);
                    try known.put(alloc, e.key_ptr.*, cvb);
                }
            }
            _ = top.ops.orderedRemove(i);
            for (repl.items, 0..) |rop, k| {
                try top.ops.insert(alloc, i + k, rop);
            }
            i += repl.items.len;
            folded += 1;
        }
    }
    return folded;
}

// ================================================================ LICM for list search ====

fn isHoistLoopName(n: []const u8) bool {
    return nameInList(n, &.{
        "xyo.repeat",   "xyo.while", "xyo.repeat_until", "xyo.until",
        "xyo.for_each",
    });
}
fn isSearchName(n: []const u8) bool {
    return nameInList(n, &.{
        "xyo.list.contains", "xyo.list.itemnum", "xyo.list.itemnum.i",
    });
}
fn licmListId(v: Value) []const u8 {
    const op = v.op orelse return "";
    if (!nameIs(op, "xyo.list.ptr")) return "";
    return op.attrStr("id");
}

const LicmCtx = struct {
    inside: std.AutoHashMapUnmanaged(*Op, void),
    remat: std.AutoHashMapUnmanaged(*Op, Value),
};

/// Hoist loop-invariant list searches out of loops (atomic backend
/// only, requires `module.atomic_loop_backend`).
pub fn hoistInvariantListSearch(m: *Module) !u64 {
    if (!m.atomic_loop_backend) return 0;
    const alloc = m.alloc;
    var loops: std.ArrayList(*Op) = .empty;
    defer loops.deinit(alloc);
    {
        const blocks = try collectBlocks(m);
        defer alloc.free(blocks);
        for (blocks) |blk| {
            for (blk.ops.items) |op| {
                if (isHoistLoopName(op.name)) try loops.append(alloc, op);
            }
        }
    }
    var hoisted: u64 = 0;
    var li = loops.items.len;
    while (li > 0) {
        li -= 1;
        const loop = loops.items[li];
        const parent = loop.parent orelse continue;
        var inside: std.AutoHashMapUnmanaged(*Op, void) = .empty;
        defer inside.deinit(alloc);
        var searches: std.ArrayList(*Op) = .empty;
        defer searches.deinit(alloc);
        var written_lists: std.StringArrayHashMapUnmanaged(void) = .empty;
        defer written_lists.deinit(alloc);
        var unknown_list_write = false;
        var unknown_effect = false;
        // Scan loop regions recursively.
        var stack: std.ArrayList(*Block) = .empty;
        defer stack.deinit(alloc);
        for (loop.regions.items) |r| {
            for (r.blocks.items) |b| try stack.append(alloc, b);
        }
        while (stack.pop()) |blk| {
            for (blk.ops.items) |op| {
                try inside.put(alloc, op, {});
                const n = op.name;
                if (isSearchName(n) and op.operands.items.len >= 2 and
                    op.result_types.items.len == 1)
                    try searches.append(alloc, op);
                if (isListStoreName(n)) {
                    if (op.operands.items.len > 0) {
                        const id = licmListId(op.operands.items[0]);
                        if (id.len == 0) {
                            unknown_list_write = true;
                        } else {
                            try written_lists.put(alloc, id, {});
                        }
                    } else {
                        unknown_list_write = true;
                    }
                }
                if (nameInList(n, &.{
                    "xyo.call",   "xyo.compat.call", "xyo.compat.get",
                    "xyo.direct", "xyo.direct.get",  "xyo.parfor.try",
                }))
                    unknown_effect = true;
                for (op.regions.items) |r| {
                    for (r.blocks.items) |child| try stack.append(alloc, child);
                }
            }
        }
        if (unknown_effect or unknown_list_write or searches.items.len == 0)
            continue;
        var remat: std.AutoHashMapUnmanaged(*Op, Value) = .empty;
        defer remat.deinit(alloc);
        for (searches.items) |search| {
            if (written_lists.contains(licmListId(search.operands.items[0])))
                continue;
            const ptr = try licmMaterialize(m, parent, loop, &inside, &remat, search.operands.items[0]);
            if (!ptr.valid()) continue;
            const needle = try licmMaterialize(m, parent, loop, &inside, &remat, search.operands.items[1]);
            if (!needle.valid()) continue;
            const clone = try m.create(search.name, &.{ ptr, needle }, search.result_types.items, &search.attrs);
            const idx = indexOfOp(parent, loop);
            _ = try insertBefore(alloc, parent, idx, clone);
            replaceAllUses(m, search, 0, clone.result(0));
            if (search.parent) |sp| eraseFromBlock(alloc, sp, search);
            hoisted += 1;
        }
    }
    return hoisted;
}

fn indexOfOp(blk: *Block, op: *Op) usize {
    for (blk.ops.items, 0..) |o, i| {
        if (o == op) return i;
    }
    return blk.ops.items.len;
}

fn licmMaterialize(
    m: *Module,
    parent: *Block,
    loop: *Op,
    inside: *std.AutoHashMapUnmanaged(*Op, void),
    remat: *std.AutoHashMapUnmanaged(*Op, Value),
    v: Value,
) !Value {
    const alloc = m.alloc;
    const producer = v.op orelse return .{};
    if (!inside.contains(producer)) return v;
    if (remat.get(producer)) |r| return r;
    const n = producer.name;
    const cloneable = nameIs(producer, "xyo.list.ptr") or
        cseEligible(producer) or nameIs(producer, "xyo.cmp.f") or
        nameIs(producer, "xyo.cmp.guarded") or nameIs(producer, "xyo.box.f");
    if (!cloneable or producer.regions.items.len > 0) return .{};
    var operands: std.ArrayList(Value) = .empty;
    defer operands.deinit(alloc);
    for (producer.operands.items) |operand| {
        const rv = try licmMaterialize(m, parent, loop, inside, remat, operand);
        if (!rv.valid()) return .{};
        try operands.append(alloc, rv);
    }
    const cloned = try m.create(n, operands.items, producer.result_types.items, &producer.attrs);
    _ = try insertBefore(alloc, parent, indexOfOp(parent, loop), cloned);
    const outv = cloned.result(v.index);
    try remat.put(alloc, producer, outv);
    return outv;
}

// ================================================================ fuse numeric list reads ====

fn countOpUses(m: *Module, uses: *std.AutoHashMapUnmanaged(*Op, i32)) !void {
    const alloc = m.alloc;
    const ops = try m.collectOps();
    defer alloc.free(ops);
    for (ops) |op| {
        for (op.operands.items) |v| {
            if (v.op) |producer| {
                const cur = uses.get(producer) orelse 0;
                try uses.put(alloc, producer, cur + 1);
            }
        }
    }
}

/// Fuse `to_num(list.item(ptr, idx))` on numeric lists into
/// `xyo.list.item.num[.i]` (f64 result).
pub fn fuseNumericListToNum(m: *Module, enabled: bool) !u64 {
    if (!enabled) return 0;
    const alloc = m.alloc;
    var uses: std.AutoHashMapUnmanaged(*Op, i32) = .empty;
    defer uses.deinit(alloc);
    try countOpUses(m, &uses);
    var fused: u64 = 0;
    var to_erase: std.ArrayList(*Op) = .empty;
    defer to_erase.deinit(alloc);
    const blocks = try collectBlocks(m);
    defer alloc.free(blocks);
    // Post-order-ish scan: process region blocks first (collectBlocks
    // is preorder, so iterate in reverse to mimic C++ recursion).
    var bi = blocks.len;
    while (bi > 0) {
        bi -= 1;
        const blk = blocks[bi];
        for (blk.ops.items) |op| {
            if (!nameIs(op, "xyo.to_num") or op.operands.items.len != 1)
                continue;
            const src = op.operands.items[0].op orelse continue;
            const int_idx = nameIs(src, "xyo.list.item.i");
            const val_idx = nameIs(src, "xyo.list.item");
            if ((!int_idx and !val_idx) or src.operands.items.len != 2 or
                uses.get(src) != 1)
                continue;
            const lp = src.operands.items[0].op orelse continue;
            if (!nameIs(lp, "xyo.list.ptr") or lp.attrInt("numeric", 0) == 0)
                continue;
            try renameOp(alloc, op, if (int_idx) "xyo.list.item.num.i" else "xyo.list.item.num");
            op.operands.deinit(alloc);
            op.operands = .empty;
            try op.operands.appendSlice(alloc, src.operands.items);
            op.result_types.deinit(alloc);
            op.result_types = .empty;
            try op.result_types.append(alloc, Type.f64());
            try to_erase.append(alloc, src);
            fused += 1;
        }
    }
    if (to_erase.items.len > 0) {
        var dead: std.AutoHashMapUnmanaged(*Op, void) = .empty;
        defer dead.deinit(alloc);
        for (to_erase.items) |o| try dead.put(alloc, o, {});
        for (blocks) |blk| {
            var i = blk.ops.items.len;
            while (i > 0) {
                i -= 1;
                if (dead.contains(blk.ops.items[i])) {
                    blk.ops.items[i].parent = null;
                    _ = blk.ops.orderedRemove(i);
                }
            }
        }
    }
    return fused;
}

// ================================================================ promote numeric arith ====

const PromoteArith = struct {
    m: *Module,
    alloc: Allocator,
    uses: std.AutoHashMapUnmanaged(*Op, i32),
    rewritten: u64 = 0,
    opts: PassOptions,

    fn numericListPtr(v: Value) bool {
        const op = v.op orelse return false;
        return nameIs(op, "xyo.list.ptr") and op.attrInt("numeric", 0) != 0;
    }

    fn runBlock(self: *PromoteArith, blk: *Block) !void {
        const alloc = self.alloc;
        var f64_of: std.AutoHashMapUnmanaged(*Op, Value) = .empty;
        defer f64_of.deinit(alloc);
        var out: std.ArrayList(*Op) = .empty;
        defer out.deinit(alloc);
        for (blk.ops.items) |op| {
            for (op.regions.items) |r| {
                for (r.blocks.items) |child| try self.runBlock(child);
            }
            // toF64 closure as a method-like inline block via helper fn.
            if (nameInList(op.name, &.{
                "xyo.add", "xyo.sub", "xyo.mul", "xyo.div", "xyo.mod",
            }) and op.operands.items.len == 2) {
                const mark = out.items.len;
                var a: Value = .{};
                var c: Value = .{};
                const ok_a = try self.toF64(blk, &out, &f64_of, op.operands.items[0], &a);
                const ok_c = if (ok_a)
                    try self.toF64(blk, &out, &f64_of, op.operands.items[1], &c)
                else
                    false;
                if (ok_a and ok_c) {
                    const fname = try std.fmt.allocPrint(alloc, "{s}.f", .{op.name});
                    defer alloc.free(fname);
                    const f = try self.m.create(fname, &.{ a, c }, &.{Type.f64()}, null);
                    f.parent = blk;
                    try out.append(alloc, f);
                    try f64_of.put(alloc, op, f.result(0));
                    try renameOp(alloc, op, "xyo.box.f");
                    op.operands.deinit(alloc);
                    op.operands = .empty;
                    try op.operands.append(alloc, f.result(0));
                    op.result_types.deinit(alloc);
                    op.result_types = .empty;
                    try op.result_types.append(alloc, Type.value());
                    clearAttrMap(alloc, op);
                    self.rewritten += 1;
                    try out.append(alloc, op);
                    continue;
                }
                out.shrinkRetainingCapacity(mark);
            }
            if (nameIs(op, "xyo.cmp.guarded") and
                op.operands.items.len >= 4)
            {
                const mark = out.items.len;
                var a: Value = .{};
                var c: Value = .{};
                const ok_a = try self.toF64(blk, &out, &f64_of, op.operands.items[0], &a);
                const ok_c = if (ok_a)
                    try self.toF64(blk, &out, &f64_of, op.operands.items[1], &c)
                else
                    false;
                if (ok_a and ok_c) {
                    try renameOp(alloc, op, "xyo.cmp.f");
                    op.operands.deinit(alloc);
                    op.operands = .empty;
                    try op.operands.append(alloc, a);
                    try op.operands.append(alloc, c);
                    op.result_types.deinit(alloc);
                    op.result_types = .empty;
                    try op.result_types.append(alloc, Type.boolean());
                    self.rewritten += 1;
                    try out.append(alloc, op);
                    continue;
                }
                out.shrinkRetainingCapacity(mark);
            }
            if ((nameIs(op, "xyo.lt") or nameIs(op, "xyo.gt") or
                nameIs(op, "xyo.eq")) and op.operands.items.len == 2 and
                self.opts.cmp_guard)
            {
                const mark = out.items.len;
                var a: Value = .{};
                var c: Value = .{};
                const ok_a = try self.toF64(blk, &out, &f64_of, op.operands.items[0], &a);
                const ok_c = if (ok_a)
                    try self.toF64(blk, &out, &f64_of, op.operands.items[1], &c)
                else
                    false;
                if (ok_a and ok_c) {
                    const orig0 = op.operands.items[0];
                    const orig1 = op.operands.items[1];
                    const ab = try self.bitsForCmp(blk, &out, orig0, a);
                    const cb = try self.bitsForCmp(blk, &out, orig1, c);
                    const pred: i64 = if (nameIs(op, "xyo.lt")) 0 else if (nameIs(op, "xyo.gt")) 1 else 4;
                    try renameOp(alloc, op, "xyo.cmp.guarded");
                    op.operands.deinit(alloc);
                    op.operands = .empty;
                    try op.operands.appendSlice(alloc, &.{ ab, cb, a, c });
                    try setAttr(alloc, op, "pred", Attr.integer(pred));
                    self.rewritten += 1;
                    try out.append(alloc, op);
                    continue;
                }
                out.shrinkRetainingCapacity(mark);
            }
            try out.append(alloc, op);
        }
        blk.ops.deinit(alloc);
        blk.ops = out;
        // out ownership transferred; prevent defer double-free by
        // reinitializing the local (defer captures by value? it
        // captures the variable, so set empty).
        out = .empty;
    }

    fn bitsForCmp(
        self: *PromoteArith,
        blk: *Block,
        out: *std.ArrayList(*Op),
        orig: Value,
        fv: Value,
    ) !Value {
        const alloc = self.alloc;
        var need_box = !orig.type.eql(Type.value());
        if (!need_box and orig.op != null and
            orig.op.?.result_types.items.len > 0 and
            !orig.op.?.result_types.items[0].eql(Type.value()))
            need_box = true;
        if (need_box) {
            const bx = try self.m.create("xyo.box.f", &.{fv}, &.{Type.value()}, null);
            bx.parent = blk;
            try out.append(alloc, bx);
            return bx.result(0);
        }
        return orig;
    }

    fn toF64(
        self: *PromoteArith,
        blk: *Block,
        out: *std.ArrayList(*Op),
        f64_of: *std.AutoHashMapUnmanaged(*Op, Value),
        v: Value,
        outv: *Value,
    ) !bool {
        const alloc = self.alloc;
        const o = v.op orelse return false;
        if (v.type.eql(Type.f64())) {
            outv.* = v;
            return true;
        }
        if (f64_of.get(o)) |mapped| {
            outv.* = mapped;
            return true;
        }
        if (nameIs(o, "xyo.box.f") and o.operands.items.len > 0) {
            outv.* = o.operands.items[0];
            return true;
        }
        if (nameIs(o, "xyo.to_num")) {
            outv.* = o.result(0);
            return true;
        }
        if (nameIs(o, "xyo.const")) {
            const a = o.attr("bits") orelse return false;
            if (a.* != .int) return false;
            const cv_bits: u64 = @bitCast(a.int);
            if (!ir.val.isNumberBits(cv_bits)) return false;
            const d = ir.val.bitsToDoubleUnchecked(cv_bits);
            const c = try self.m.createE("xyo.const.f64", &.{}, &.{Type.f64()}, &.{
                .{ .key = "d", .value = Attr.real(d) },
            });
            c.parent = blk;
            try out.append(alloc, c);
            outv.* = c.result(0);
            return true;
        }
        if (nameIs(o, "xyo.getvar") and
            self.m.numeric_vars.contains(o.attrStr("id")))
        {
            const t = try self.m.create("xyo.to_num", &.{v}, &.{Type.f64()}, null);
            t.parent = blk;
            try out.append(alloc, t);
            outv.* = t.result(0);
            return true;
        }
        if ((nameIs(o, "xyo.list.item") or nameIs(o, "xyo.list.item.i")) and
            o.operands.items.len == 2 and numericListPtr(o.operands.items[0]) and
            self.uses.get(o) == 1)
        {
            try renameOp(alloc, o, if (nameIs(o, "xyo.list.item.i"))
                "xyo.list.item.num.i"
            else
                "xyo.list.item.num");
            o.result_types.deinit(alloc);
            o.result_types = .empty;
            try o.result_types.append(alloc, Type.f64());
            outv.* = o.result(0);
            return true;
        }
        return false;
    }
};

/// Promote proven-numeric boxed arithmetic/comparisons to f64 forms
/// outside promoted loops too. Returns rewrite count.
pub fn promoteNumericArith(m: *Module, opts: PassOptions) !u64 {
    var pa = PromoteArith{
        .m = m,
        .alloc = m.alloc,
        .uses = .empty,
        .opts = opts,
    };
    defer pa.uses.deinit(m.alloc);
    try countOpUses(m, &pa.uses);
    // Function-entry blocks are the roots (runBlock recurses into
    // regions), as in the C++ original.
    for (m.functions_.items) |*f| {
        if (f.body) |b| try pa.runBlock(b);
    }
    return pa.rewritten;
}

// ================================================================ pipeline ====

/// canonicalize -> cse -> dce -> const-loop fold -> promotion ->
/// list fusion -> LICM -> if-hoist -> canonicalize -> cse -> dce.
pub fn runStandardPipeline(alloc: Allocator, m: *Module, stats: ?*PassStats) !void {
    _ = alloc;
    return runStandardPipelineWithOptions(m, stats, .{});
}

pub fn runStandardPipelineWithOptions(m: *Module, stats: ?*PassStats, opts: PassOptions) !void {
    try canonicalize(m.alloc, m, stats);
    try cse(m.alloc, m, stats);
    try dce(m.alloc, m, stats);
    if (opts.fold_const_loops) {
        var folded_total: u64 = 0;
        var round: usize = 0;
        while (round < 4) : (round += 1) {
            const f = try foldConstantRepeatLoops(m);
            folded_total += f;
            if (f == 0) break;
            try canonicalize(m.alloc, m, stats);
            try cse(m.alloc, m, stats);
            try dce(m.alloc, m, stats);
        }
        if (stats) |s| s.folded += folded_total;
    }
    if (opts.promote)
        try promoteNumericLoopVarsWithOptions(m, stats, opts);
    _ = try fuseNumericListToNum(m, opts.fuse_numeric_list);
    _ = try promoteNumericArith(m, opts);
    _ = try hoistInvariantListSearch(m);
    if (opts.hoist_if_duplicates)
        try hoistIfDuplicates(m.alloc, m, stats);
    try canonicalize(m.alloc, m, stats);
    if (opts.post_cse)
        try cse(m.alloc, m, stats);
    try dce(m.alloc, m, stats);
}

pub const run_standard_pipeline = runStandardPipeline;
pub const hoist_if_duplicates = hoistIfDuplicates;

// ================================================================ tests ====

fn buildSimpleModule(m: *Module) !*Block {
    const f = try m.createFunction("main", &.{Type.ctx()}, &.{});
    return f.body.?;
}

test "canonicalize folds boxed add" {
    const alloc = std.testing.allocator;
    var m = Module.init(alloc);
    defer m.deinit();
    const body = try buildSimpleModule(&m);
    var b = ir.Builder.init(&m);
    b.setBlock(body);
    const one = try b.cstNum(1.0);
    const two = try b.cstNum(2.0);
    const s = try b.add(one, two);
    try b.createTerminator("func.return", &.{s}, &.{});
    var stats = PassStats{};
    try canonicalize(alloc, &m, &stats);
    try std.testing.expect(stats.folded >= 1);
    var found_const3 = false;
    for (body.ops.items) |op| {
        if (nameIs(op, "xyo.const")) {
            var bits: u64 = 0;
            if (constBits(op, &bits) and
                bits == ir.val.numCanonicalBits(3.0))
                found_const3 = true;
        }
    }
    try std.testing.expect(found_const3);
    var errors: std.ArrayList(ir.Diagnostic) = .empty;
    defer ir.freeDiagnostics(alloc, &errors);
    try std.testing.expect(ir.verify(&m, &errors));
}

test "cse removes duplicate pure op" {
    const alloc = std.testing.allocator;
    var m = Module.init(alloc);
    defer m.deinit();
    const body = try buildSimpleModule(&m);
    var b = ir.Builder.init(&m);
    b.setBlock(body);
    const one = try b.cstNum(1.0);
    const two = try b.cstNum(2.0);
    const s1 = try b.add(one, two);
    const s2 = try b.add(one, two);
    try b.createTerminator("func.return", &.{s1}, &.{});
    _ = s2;
    var stats = PassStats{};
    try cse(alloc, &m, &stats);
    try std.testing.expectEqual(@as(u64, 1), stats.cse);
}

test "promote repeat loop" {
    const alloc = std.testing.allocator;
    var m = Module.init(alloc);
    defer m.deinit();
    const body = try buildSimpleModule(&m);
    var b = ir.Builder.init(&m);
    b.setBlock(body);
    const zero = try b.cstNum(0.0);
    try b.setVar("x", "x", zero);
    const three = try b.cstNum(3.0);
    const loop = try b.createE("xyo.repeat", &.{three}, &.{}, &.{
        .{ .key = "warp", .value = Attr.integer(1) },
    });
    const region = try loop.addRegion(alloc);
    const lbody = try region.addBlock(alloc);
    var lb = ir.Builder.init(&m);
    lb.setBlock(lbody);
    const xv = try lb.getVar("x", "x");
    const one = try lb.cstNum(1.0);
    const nv = try lb.add(xv, one);
    try lb.setVar("x", "x", nv);
    try lb.createTerminator("xyo.yield", &.{}, &.{});
    try b.createTerminator("func.return", &.{}, &.{});
    var stats = PassStats{};
    try promoteNumericLoopVars(alloc, &m, &stats);
    try std.testing.expectEqual(@as(u64, 1), stats.promotedLoops);
    try std.testing.expect(lbody.args.items.len >= 2);
    var errors: std.ArrayList(ir.Diagnostic) = .empty;
    defer ir.freeDiagnostics(alloc, &errors);
    try std.testing.expect(ir.verify(&m, &errors));
}

test "fold constant repeat loop" {
    const alloc = std.testing.allocator;
    var m = Module.init(alloc);
    defer m.deinit();
    const body = try buildSimpleModule(&m);
    var b = ir.Builder.init(&m);
    b.setBlock(body);
    const zero = try b.cstNum(0.0);
    try b.setVar("x", "x", zero);
    const three = try b.cstNum(3.0);
    const loop = try b.createE("xyo.repeat", &.{three}, &.{}, &.{
        .{ .key = "warp", .value = Attr.integer(1) },
    });
    const region = try loop.addRegion(alloc);
    const lbody = try region.addBlock(alloc);
    var lb = ir.Builder.init(&m);
    lb.setBlock(lbody);
    const xv = try lb.getVar("x", "x");
    const one = try lb.cstNum(1.0);
    const nv = try lb.add(xv, one);
    try lb.setVar("x", "x", nv);
    try lb.createTerminator("xyo.yield", &.{}, &.{});
    try b.createTerminator("func.return", &.{}, &.{});
    const folded = try foldConstantRepeatLoops(&m);
    try std.testing.expectEqual(@as(u64, 1), folded);
    var has_repeat = false;
    for (body.ops.items) |op| {
        if (nameIs(op, "xyo.repeat")) has_repeat = true;
    }
    try std.testing.expect(!has_repeat);
}

test "inline small procedure" {
    const alloc = std.testing.allocator;
    var m = Module.init(alloc);
    defer m.deinit();
    // callee g: setvar y = arg0
    const g = try m.createFunction("g", &.{Type.value()}, &.{});
    var gb = ir.Builder.init(&m);
    gb.setBlock(g.body);
    const arg_op = try gb.createE("xyo.arg", &.{}, &.{Type.value()}, &.{
        .{ .key = "index", .value = Attr.integer(0) },
    });
    try gb.setVar("y", "y", arg_op.result(0));
    try gb.createTerminator("func.return", &.{}, &.{});
    const main_fn = try m.createFunction("main", &.{Type.ctx()}, &.{});
    var mb = ir.Builder.init(&m);
    mb.setBlock(main_fn.body);
    const c = try mb.cstNum(5.0);
    _ = try mb.createE("xyo.call", &.{c}, &.{}, &.{
        .{ .key = "callee", .value = Attr.string("g") },
    });
    try mb.createTerminator("func.return", &.{}, &.{});
    const n = try inlineSmallProcedures(alloc, &m);
    try std.testing.expectEqual(@as(u64, 1), n);
    var has_call = false;
    for (main_fn.body.?.ops.items) |op| {
        if (nameIs(op, "xyo.call")) has_call = true;
    }
    try std.testing.expect(!has_call);
}

test "standard pipeline smoke" {
    const alloc = std.testing.allocator;
    var m = Module.init(alloc);
    defer m.deinit();
    const body = try buildSimpleModule(&m);
    var b = ir.Builder.init(&m);
    b.setBlock(body);
    const one = try b.cstNum(1.0);
    const two = try b.cstNum(2.0);
    const s = try b.add(one, two);
    try b.createTerminator("func.return", &.{s}, &.{});
    var stats = PassStats{};
    try runStandardPipeline(alloc, &m, &stats);
    var errors: std.ArrayList(ir.Diagnostic) = .empty;
    defer ir.freeDiagnostics(alloc, &errors);
    try std.testing.expect(ir.verify(&m, &errors));
}
