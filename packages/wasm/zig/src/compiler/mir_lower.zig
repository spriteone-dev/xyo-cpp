//! MIR -> WASM direct lowering (Zig port of
//! `packages/wasm/src/compiler/mir-lower.ts`), consuming
//! `xyo_mir.Module` (`packages/xyo-mir/src/mir.zig`) directly in process.
//!
//! Lowers one warp, non-yielding MIR procedure (or script) into a frameless
//! native WASM function body + locals declaration, sharing the host linear
//! memory layout of the TypeScript compiler: stage variables are NaN-boxed
//! `i64` slots (`stageVarBase + slot*8`), lists are 16-byte headers
//! (`listHeaderBase + slot*16`: `+0` data ptr, `+4` len, `+8` cap, elements
//! are `i64` NaN-boxed values). Any unsupported op/shape returns `null` so
//! the caller can fall back to its standard direct/interpreter path.
//!
//! General-purpose optimizations over the TS original (no program-specific
//! pattern matching anywhere):
//!  * Scalar replacement: every MIR variable lives in a WASM local for the
//!    whole procedure (entry load once / exit store once). Write-only and
//!    must-define-before-read variables skip the entry load entirely.
//!  * Type/range driven unboxing: a closed-interval abstract interpretation
//!    (consts, affine induction in constant-trip repeats, bounded modulo,
//!    bounded while counters) is seeded from `VarFacts.int_range` /
//!    `ListFacts.elem_int_range` and from `TypeMask` integer/numeric proofs
//!    in `xyo_mir`. Proven values become unboxed `i32` locals (or saturating
//!    conversions at boundaries); everything else numeric becomes `f64`.
//!    Stage variables proven integer by their facts are promoted to `i32`
//!    locals even when read before written (entry value converted once).
//!  * No copy locals for constants and variable reads (values are pushed
//!    inline / read straight from the variable local), single-use pure
//!    expression trees are emitted inline at their sole use site when no
//!    intervening store can change their inputs, dead pure ops are never
//!    emitted (liveness from effectful roots), and both-operand-constant
//!    operations are folded at emission time with a few integer identities
//!    (`x+0`, `x*1`, `x*0`, ...).
//!  * Linear-scan local reuse: a materialized SSA local is returned to its
//!    type pool after its last textual use, except values used across a
//!    region boundary (live across a loop back-edge) which stay pinned.
//!  * Structured control: bottom-tested `block`/`loop`/`br_if` repeats
//!    (pre-guarded for zero trips), constant-trip repeats of 0/1 trips emit
//!    no loop machinery, constant conditions delete dead branches/loops,
//!    and the warp watchdog is skipped for loops whose statically proven
//!    total trip count is below the watchdog interval.
//!  * Constant modulo keeps the TS forms: `x & (d-1)` for powers of two,
//!    one conditional subtract when `x < 2d`, magic-multiply unsigned
//!    division otherwise (falling back to `i32.rem_u`), plus `i32.rem_s`
//!    semantics via the Scratch floored-modulo formula for the `f64` path.
//!  * Lists: inline push fast path when `len < cap` (direct 8-byte store at
//!    `data_ptr + len*8` plus `len` increment; `$listAdd` only on growth),
//!    a single unsigned bounds check (`(idx-1) <u len`) for both `i32` and
//!    `f64` indexes, and `f64.load` fast path for numeric-only /
//!    dense-numeric lists; dense-numeric lists with a proven integer
//!    element range lower to `i32` results.
//!
//! Pure Zig, `std` only, usable from `wasm32-freestanding`.

const std = @import("std");
const Allocator = std.mem.Allocator;

const xyo_mir_root = @import("xyo_mir");
pub const mir = xyo_mir_root.mir;

pub const MirModule = mir.Module;
pub const Range = mir.IntRange;
pub const ListFacts = mir.ListFacts;
pub const VarFacts = mir.VarFacts;

// ---------------------------------------------------------------------------
// WASM value types (byte values, mirroring encoder.ts `ValType`).
// ---------------------------------------------------------------------------

pub const WasmValType = enum(u8) {
    i32 = 0x7f,
    i64 = 0x7e,
    f32 = 0x7d,
    f64 = 0x7c,
    block_void = 0x40,

    pub fn byte(self: WasmValType) u8 {
        return @intFromEnum(self);
    }
};

pub const vt_i32: u8 = 0x7f;
pub const vt_i64: u8 = 0x7e;
pub const vt_f32: u8 = 0x7d;
pub const vt_f64: u8 = 0x7c;
pub const vt_void: u8 = 0x40;

// ---------------------------------------------------------------------------
// Public types (mirroring mir-lower.ts).
// ---------------------------------------------------------------------------

/// Lowering result: raw WASM local type bytes plus the function body
/// instruction bytes (without the trailing `end`/locals vec framing),
/// exactly like the TS `{ locals, body }` return value.
pub const Lowered = struct {
    locals: []u8,
    body: []u8,
};
pub const MirLoweredResult = Lowered;

pub fn freeLowered(allocator: Allocator, lowered: *Lowered) void {
    allocator.free(lowered.locals);
    allocator.free(lowered.body);
}

pub const MirMemoryVarRef = struct {
    slot: u32,
    isStage: bool,
};

pub const MirMemoryListRef = struct {
    slot: u32,
    numericOnly: bool,
};

pub const VarBinding = struct {
    scratch_id: []const u8,
    name: []const u8,
    ref: MirMemoryVarRef,
};

pub const ListBinding = struct {
    scratch_id: []const u8,
    name: []const u8,
    ref: MirMemoryListRef,
};

pub const ResolveVarFn = *const fn (ctx: *anyopaque, scratch_id: []const u8, name: []const u8) ?MirMemoryVarRef;
pub const ResolveListFn = *const fn (ctx: *anyopaque, scratch_id: []const u8, name: []const u8) ?MirMemoryListRef;

/// Mirrors TS `MirLowerContext`. Resolution order per variable/list:
/// exact `scratch_id` binding, then name binding, then the callback.
pub const MirLowerContext = struct {
    targetIndex: usize = 0,
    proccode: []const u8 = "",
    isWarp: bool = true,
    argCount: u32 = 0,
    stageVarBase: u32 = 0,
    listHeaderBase: u32 = 0,
    warpTickImportIdx: u32 = 0,
    listAddFuncIdx: u32 = 0,
    valToNumberFuncIdx: u32 = 0,
    numCanonicalFuncIdx: u32 = 0,
    /// Watchdog (`warpTick`) call interval in loop iterations; 0 disables.
    /// Ignored entirely when `isWarp` is false.
    watchdogInterval: u32 = 65535,
    resolveVarCtx: ?*anyopaque = null,
    resolveVarFn: ?ResolveVarFn = null,
    resolveListCtx: ?*anyopaque = null,
    resolveListFn: ?ResolveListFn = null,
    varBindings: []const VarBinding = &.{},
    listBindings: []const ListBinding = &.{},
};
pub const LowerContext = MirLowerContext;

fn resolveVar(ctx: *const MirLowerContext, scratch_id: []const u8, name: []const u8) ?MirMemoryVarRef {
    for (ctx.varBindings) |b| {
        if (std.mem.eql(u8, b.scratch_id, scratch_id)) return b.ref;
    }
    for (ctx.varBindings) |b| {
        if (std.mem.eql(u8, b.name, name)) return b.ref;
    }
    if (ctx.resolveVarFn) |f| {
        if (ctx.resolveVarCtx) |c| return f(c, scratch_id, name);
    }
    return null;
}

fn resolveList(ctx: *const MirLowerContext, scratch_id: []const u8, name: []const u8) ?MirMemoryListRef {
    for (ctx.listBindings) |b| {
        if (std.mem.eql(u8, b.scratch_id, scratch_id)) return b.ref;
    }
    for (ctx.listBindings) |b| {
        if (std.mem.eql(u8, b.name, name)) return b.ref;
    }
    if (ctx.resolveListFn) |f| {
        if (ctx.resolveListCtx) |c| return f(c, scratch_id, name);
    }
    return null;
}

// ---------------------------------------------------------------------------
// Small numeric helpers.
// ---------------------------------------------------------------------------

pub const i32_min: i64 = -2147483648;
pub const i32_max: i64 = 2147483647;

pub fn fitsI32Range(r: ?Range) bool {
    const x = r orelse return false;
    return x.min <= x.max and x.min >= i32_min and x.max <= i32_max;
}

/// Exact integer value of `v` when it is a finite whole number in i32 range.
pub fn exactI32(v: f64) ?i32 {
    if (!std.math.isFinite(v) or @trunc(v) != v) return null;
    if (v < @as(f64, -2147483648.0) or v > @as(f64, 2147483647.0)) return null;
    return @intFromFloat(v);
}

pub fn exactI64(v: f64) ?i64 {
    if (!std.math.isFinite(v) or @trunc(v) != v) return null;
    if (v < -9223372036854775808.0 or v >= 9223372036854775808.0) return null;
    return @intFromFloat(v);
}

/// Scratch floored modulo (`a - floor(a/b)*b`, NaN when `b == 0`).
pub fn scratchModF64(a: f64, b: f64) f64 {
    if (b == 0) return canonical_nan;
    return a - @floor(a / b) * b;
}

pub const canonical_nan: f64 = @bitCast(@as(u64, 0x7ff8_0000_0000_0000));

/// Trap-free Scratch repeat-count conversion: values `< 0.5` or above the
/// i32 range become 0, everything else rounds to nearest (`floor(v + 0.5)`).
pub fn repeatTripsFromF64(v: f64) i64 {
    if (!(v >= 0.5) or v > @as(f64, 2147483647.0)) return 0;
    return @intFromFloat(@floor(v + 0.5));
}

/// Magic-multiply unsigned division by a constant (TS `computeMagicDivU32`):
/// for `x <= maxDividend`, `((x * magic) >> shift)` (low 32 bits) equals
/// `x / divisor`. Returns null when the proof conditions do not hold.
pub const MagicDivU32 = struct {
    magic: u64,
    shift: u32,
};

pub fn computeMagicDivU32(divisor: u32, maxDividend: i64) ?MagicDivU32 {
    if (divisor < 2 or maxDividend < 0 or maxDividend > i32_max) return null;
    const D: u128 = divisor;
    const X: u128 = @intCast(maxDividend);
    // k = ceil(log2(divisor))
    var k: u32 = 0;
    var p: u128 = 1;
    while (p < D) : (p <<= 1) {
        k += 1;
    }
    const shift: u32 = 32 + k;
    if (shift >= 64) return null;
    const S: u128 = @as(u128, 1) << @intCast(shift);
    const M: u128 = (S + D - 1) / D;
    const E: u128 = M * D - S;
    if (M * X >= (@as(u128, 1) << 64)) return null;
    if (E * X >= S) return null;
    return .{ .magic = @intCast(M), .shift = shift };
}

fn maskIsIntOnly(m: mir.TypeMask) bool {
    return m.bits != 0 and (m.bits & ~mir.TypeMask.NUMBER_INT.bits) == 0;
}

fn maskIsNumericOnly(m: mir.TypeMask) bool {
    return m.bits != 0 and (m.bits & ~mir.TypeMask.NUMBER_OR_NAN.bits) == 0;
}

fn clampI32Range(lo: i128, hi: i128) ?Range {
    if (lo < i32_min or hi > i32_max or lo > hi) return null;
    return .{ .min = @intCast(lo), .max = @intCast(hi) };
}

fn rangeUnion(a: Range, b: Range) Range {
    return .{ .min = @min(a.min, b.min), .max = @max(a.max, b.max) };
}

fn rangeAdd(a: Range, b: Range) ?Range {
    return clampI32Range(@as(i128, a.min) + b.min, @as(i128, a.max) + b.max);
}

fn rangeSub(a: Range, b: Range) ?Range {
    return clampI32Range(@as(i128, a.min) - b.max, @as(i128, a.max) - b.min);
}

fn rangeMul(a: Range, b: Range) ?Range {
    const p0: i128 = @as(i128, a.min) * b.min;
    const p1: i128 = @as(i128, a.min) * b.max;
    const p2: i128 = @as(i128, a.max) * b.min;
    const p3: i128 = @as(i128, a.max) * b.max;
    return clampI32Range(@min(@min(p0, p1), @min(p2, p3)), @max(@max(p0, p1), @max(p2, p3)));
}

fn isqrtI64(x: i64) i64 {
    if (x <= 0) return 0;
    var r: i64 = @intFromFloat(@sqrt(@as(f64, @floatFromInt(x))));
    while ((@as(i128, r) + 1) * (r + 1) <= x) r += 1;
    while (@as(i128, r) * r > x) r -= 1;
    return r;
}

// ---------------------------------------------------------------------------
// LEB128 helpers (fixed buffers, no allocator).
// ---------------------------------------------------------------------------

pub const EncodedBytes = struct {
    bytes: [10]u8 = undefined,
    len: usize = 0,

    pub fn slice(self: *const EncodedBytes) []const u8 {
        return self.bytes[0..self.len];
    }
};

pub fn encodeUleb128(value: u64) EncodedBytes {
    var out = EncodedBytes{};
    var remaining = value;
    while (true) {
        var byte: u8 = @truncate(remaining & 0x7f);
        remaining >>= 7;
        if (remaining != 0) byte |= 0x80;
        out.bytes[out.len] = byte;
        out.len += 1;
        if (remaining == 0) break;
    }
    return out;
}

pub fn encodeSleb128(value: i64) EncodedBytes {
    var out = EncodedBytes{};
    var remaining: i64 = value;
    while (true) {
        var byte: u8 = @truncate(@as(u64, @bitCast(remaining)) & 0x7f);
        remaining >>= 7;
        const sign_bit_set = (byte & 0x40) != 0;
        if ((remaining == 0 and !sign_bit_set) or (remaining == -1 and sign_bit_set)) {
            out.bytes[out.len] = byte;
            out.len += 1;
            break;
        }
        byte |= 0x80;
        out.bytes[out.len] = byte;
        out.len += 1;
    }
    return out;
}

pub fn encodeF64Bytes(value: f64) [8]u8 {
    const bits: u64 = @bitCast(value);
    var out: [8]u8 = undefined;
    for (&out, 0..) |*b, i| {
        b.* = @truncate(bits >> @intCast(i * 8));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Analysis.
// ---------------------------------------------------------------------------

const LowerResult = error{ OutOfMemory, Unsupported };

const LowerKind = enum { i32, f64, bool };

const UseSite = struct {
    region: *const mir.Region,
    index: u32,
};

const ValueInfo = struct {
    id: mir.ValueId,
    def_node: ?*const mir.OpNode = null,
    def_region: *const mir.Region = &mir.empty_region,
    def_index: u32 = 0,
    mask: mir.TypeMask = .{},
    ty: mir.ValType = .any,
    range: ?Range = null,
    kind: LowerKind = .f64,
    kind_done: bool = false,
    live: bool = false,
    live_uses: u32 = 0,
    uses: std.ArrayList(UseSite) = .empty,
    pinned: bool = false,
    inline_tree: bool = false,
    materialized: bool = false,
    local: ?u32 = null,
    remaining: u32 = 0,
};

const VarEnv = std.AutoHashMap(mir.VarId, Range);
const VarSet = std.AutoHashMap(mir.VarId, void);

const Analyzer = struct {
    a: Allocator,
    target: *const mir.Target,

    used_vars: []mir.VarId = &.{},
    read_vars: VarSet = undefined,
    written_vars: []mir.VarId = &.{},
    used_lists: []mir.ListId = &.{},
    used_var_set: VarSet = undefined,
    written_var_set: VarSet = undefined,
    used_list_set: std.AutoHashMap(mir.ListId, void) = undefined,

    infos: std.ArrayList(ValueInfo) = .empty,
    info_by_id: std.AutoHashMap(mir.ValueId, usize) = undefined,

    val_ranges: std.AutoHashMap(mir.ValueId, Range) = undefined,
    const_values: std.AutoHashMap(mir.ValueId, f64) = undefined,
    widen_mod: bool = false,

    must_def_on_entry: VarSet = undefined,
    i32_vars: std.AutoHashMap(mir.VarId, Range) = undefined,

    fn init(a: Allocator, target: *const mir.Target) Analyzer {
        return .{
            .a = a,
            .target = target,
            .read_vars = VarSet.init(a),
            .used_var_set = VarSet.init(a),
            .written_var_set = VarSet.init(a),
            .used_list_set = std.AutoHashMap(mir.ListId, void).init(a),
            .info_by_id = std.AutoHashMap(mir.ValueId, usize).init(a),
            .val_ranges = std.AutoHashMap(mir.ValueId, Range).init(a),
            .const_values = std.AutoHashMap(mir.ValueId, f64).init(a),
            .must_def_on_entry = VarSet.init(a),
            .i32_vars = std.AutoHashMap(mir.VarId, Range).init(a),
        };
    }

    fn declForVar(self: *const Analyzer, id: mir.VarId) ?*const mir.VarDecl {
        for (self.target.variables) |*d| {
            if (d.id == id) return d;
        }
        return null;
    }

    fn declForList(self: *const Analyzer, id: mir.ListId) ?*const mir.ListDecl {
        for (self.target.lists) |*d| {
            if (d.id == id) return d;
        }
        return null;
    }

    fn infoIdx(self: *const Analyzer, id: mir.ValueId) ?usize {
        return self.info_by_id.get(id);
    }

    fn infoById(self: *const Analyzer, id: mir.ValueId) ?*ValueInfo {
        const idx = self.info_by_id.get(id) orelse return null;
        return &self.infos.items[idx];
    }
};

fn sortU32(items: []u32) void {
    // Insertion sort: variable/list counts per procedure are small.
    var i: usize = 1;
    while (i < items.len) : (i += 1) {
        var j = i;
        while (j > 0 and items[j - 1] > items[j]) : (j -= 1) {
            std.mem.swap(u32, &items[j - 1], &items[j]);
        }
    }
}

fn isSupportedKind(k: mir.OpKind) bool {
    return switch (k) {
        .const_f64,
        .const_i64,
        .const_bool,
        .var_get,
        .var_get_f64,
        .var_set,
        .var_set_f64,
        .f64_add,
        .f64_sub,
        .f64_mul,
        .f64_div,
        .f64_neg,
        .f64_abs,
        .f64_floor,
        .f64_ceil,
        .f64_sqrt,
        .f64_mod,
        .f64_eq,
        .f64_lt,
        .f64_gt,
        .sc_add,
        .sc_sub,
        .sc_mul,
        .sc_div,
        .sc_mod,
        .sc_eq,
        .sc_lt,
        .sc_gt,
        .bool_not,
        .bool_and,
        .bool_or,
        .cast_to_num,
        .cast_to_num_or_nan,
        .cast_to_bool,
        .list_get,
        .list_get_f64,
        .list_replace,
        .list_replace_f64,
        .list_push,
        .list_delete_all,
        .list_len,
        .ctrl_if,
        .ctrl_repeat,
        .ctrl_while,
        .ctrl_yield_values,
        => true,
        else => false,
    };
}

fn collectRegion(an: *Analyzer, region: *const mir.Region, depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    if (region.params.len > 0) return error.Unsupported;
    for (region.ops, 0..) |*node, idx| {
        const op = &node.op;
        if (!isSupportedKind(op.kind)) return error.Unsupported;
        switch (op.kind) {
            .var_get, .var_get_f64 => {
                try an.used_var_set.put(op.var_id, {});
                try an.read_vars.put(op.var_id, {});
            },
            .var_set, .var_set_f64 => {
                try an.used_var_set.put(op.var_id, {});
                try an.written_var_set.put(op.var_id, {});
            },
            .list_get, .list_get_f64, .list_replace, .list_replace_f64, .list_push, .list_delete_all, .list_len => {
                try an.used_list_set.put(op.list, {});
            },
            .ctrl_repeat => {
                if (op.init_args.len > 0) return error.Unsupported;
            },
            .ctrl_while => {
                if (op.init_args.len > 0) return error.Unsupported;
            },
            else => {},
        }
        if (node.results.len > 1) return error.Unsupported;
        if (node.results.len == 1) {
            const id = node.results[0].id;
            if (an.info_by_id.contains(id)) return error.Unsupported;
            const info_idx: usize = an.infos.items.len;
            try an.infos.append(an.a, .{
                .id = id,
                .def_node = node,
                .def_region = region,
                .def_index = @intCast(idx),
                .mask = node.results[0].mask,
                .ty = node.results[0].ty,
            });
            try an.info_by_id.put(id, info_idx);
        }
        switch (op.kind) {
            .ctrl_if => {
                try collectRegion(an, op.then_region, depth + 1);
                if (op.else_region) |er| try collectRegion(an, er, depth + 1);
            },
            .ctrl_repeat => try collectRegion(an, op.body, depth + 1),
            .ctrl_while => {
                try collectRegion(an, op.cond_region, depth + 1);
                try collectRegion(an, op.body_region, depth + 1);
            },
            else => {},
        }
    }
}

/// TS `findMustDefBeforeRead`: variables unconditionally written before any
/// read on every path through the start of the region.
fn mustDefBeforeRead(an: *Analyzer, region: *const mir.Region) LowerResult!VarSet {
    var def_before_read = VarSet.init(an.a);
    var read_first = VarSet.init(an.a);
    try scanMustDef(an, region, true, &def_before_read, &read_first, 0);
    return def_before_read;
}

fn scanMustDef(
    an: *Analyzer,
    region: *const mir.Region,
    unconditional: bool,
    def_before_read: *VarSet,
    read_first: *VarSet,
    depth: u32,
) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_get, .var_get_f64 => {
                if (!def_before_read.contains(op.var_id)) try read_first.put(op.var_id, {});
            },
            .var_set, .var_set_f64 => {
                if (unconditional and !read_first.contains(op.var_id)) {
                    try def_before_read.put(op.var_id, {});
                }
            },
            .ctrl_if => {
                try scanMustDef(an, op.then_region, false, def_before_read, read_first, depth + 1);
                if (op.else_region) |er| try scanMustDef(an, er, false, def_before_read, read_first, depth + 1);
            },
            .ctrl_repeat => try scanMustDef(an, op.body, false, def_before_read, read_first, depth + 1),
            .ctrl_while => {
                try scanMustDef(an, op.cond_region, false, def_before_read, read_first, depth + 1);
                try scanMustDef(an, op.body_region, false, def_before_read, read_first, depth + 1);
            },
            else => {},
        }
    }
}

// ----- Range / constant abstract interpretation (port of TS evalOp) -----

fn setValRange(an: *Analyzer, node: *const mir.OpNode, r: ?Range) LowerResult!void {
    if (node.results.len == 0) return;
    const id = node.results[0].id;
    if (fitsI32Range(r)) {
        try an.val_ranges.put(id, r.?);
    } else {
        _ = an.val_ranges.remove(id);
    }
}

fn envGet(env: *const VarEnv, v: mir.VarId) ?Range {
    return env.get(v);
}

fn envSet(env: *VarEnv, v: mir.VarId, r: ?Range) LowerResult!void {
    if (fitsI32Range(r)) {
        try env.put(v, r.?);
    } else {
        _ = env.remove(v);
    }
}

fn factsVarRange(an: *Analyzer, var_id: mir.VarId) ?Range {
    const decl = an.declForVar(var_id) orelse return null;
    if (decl.facts.is_cloud or decl.facts.is_monitored_slider) return null;
    if (!maskIsIntOnly(decl.facts.type_mask)) return null;
    const r = decl.facts.int_range orelse return null;
    if (!fitsI32Range(r)) return null;
    return r;
}

fn evalRegion(an: *Analyzer, region: *const mir.Region, env: *VarEnv, depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    for (region.ops) |*node| {
        try evalOp(an, node, env, depth);
    }
}

fn constStepOf(an: *Analyzer, id: mir.ValueId, by_id: *const std.AutoHashMap(mir.ValueId, *const mir.OpNode)) ?i64 {
    if (an.const_values.get(id)) |v| {
        if (exactI64(v)) |i| return i;
    }
    const node = by_id.get(id) orelse return null;
    return switch (node.op.kind) {
        .const_f64 => exactI64(node.op.f64_value),
        .const_i64 => node.op.i64_value,
        else => null,
    };
}

fn isVarGetOf(node: *const mir.OpNode, var_id: mir.VarId) bool {
    return (node.op.kind == .var_get or node.op.kind == .var_get_f64) and node.op.var_id == var_id;
}

fn countWritesRegion(an: *Analyzer, region: *const mir.Region, counts: *std.AutoHashMap(mir.VarId, u32), depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_set, .var_set_f64 => {
                const e = try counts.getOrPut(op.var_id);
                if (!e.found_existing) e.value_ptr.* = 0;
                e.value_ptr.* += 1;
            },
            .ctrl_if => {
                try countWritesRegion(an, op.then_region, counts, depth + 1);
                if (op.else_region) |er| try countWritesRegion(an, er, counts, depth + 1);
            },
            .ctrl_repeat => try countWritesRegion(an, op.body, counts, depth + 1),
            .ctrl_while => {
                try countWritesRegion(an, op.cond_region, counts, depth + 1);
                try countWritesRegion(an, op.body_region, counts, depth + 1);
            },
            else => {},
        }
    }
}

fn buildOpById(an: *Analyzer, region: *const mir.Region) LowerResult!std.AutoHashMap(mir.ValueId, *const mir.OpNode) {
    var map = std.AutoHashMap(mir.ValueId, *const mir.OpNode).init(an.a);
    for (region.ops) |*node| {
        if (node.results.len > 0) try map.put(node.results[0].id, node);
    }
    return map;
}

fn detectInductionSteps(an: *Analyzer, body: *const mir.Region, trips: i64) LowerResult!std.AutoHashMap(mir.VarId, i64) {
    _ = trips;
    var steps = std.AutoHashMap(mir.VarId, i64).init(an.a);
    var writes = std.AutoHashMap(mir.VarId, u32).init(an.a);
    try countWritesRegion(an, body, &writes, 0);
    const op_by_id = try buildOpById(an, body);

    const consider = struct {
        fn f(
            self: *Analyzer,
            node: *const mir.OpNode,
            by_id: *const std.AutoHashMap(mir.ValueId, *const mir.OpNode),
            writes_map: *const std.AutoHashMap(mir.VarId, u32),
            out: *std.AutoHashMap(mir.VarId, i64),
        ) LowerResult!void {
            const op = &node.op;
            if (op.kind != .var_set and op.kind != .var_set_f64) return;
            const vid = op.var_id;
            if ((writes_map.get(vid) orelse 0) != 1) return;
            const rhs = by_id.get(op.value) orelse return;
            if (rhs.op.kind != .f64_add and rhs.op.kind != .sc_add) return;
            const la = rhs.op.a;
            const lb = rhs.op.b;
            const op_a = by_id.get(la) orelse return;
            const op_b = by_id.get(lb) orelse return;
            if (isVarGetOf(op_a, vid)) {
                if (constStepOf(self, lb, by_id)) |step| try out.put(vid, step);
            } else if (isVarGetOf(op_b, vid)) {
                if (constStepOf(self, la, by_id)) |step| try out.put(vid, step);
            }
        }
    }.f;

    for (body.ops) |*node| {
        try consider(an, node, &op_by_id, &writes, &steps);
        if (node.op.kind == .ctrl_if and node.op.else_region == null) {
            var then_by_id = try op_by_id.clone();
            for (node.op.then_region.ops) |*top| {
                if (top.results.len > 0) try then_by_id.put(top.results[0].id, top);
            }
            for (node.op.then_region.ops) |*top| {
                try consider(an, top, &then_by_id, &writes, &steps);
            }
        }
    }
    return steps;
}

fn detectBoundedWhile(an: *Analyzer, cond_region: *const mir.Region, body_region: *const mir.Region, entry: *const VarEnv) LowerResult!std.AutoHashMap(mir.VarId, Range) {
    var out = std.AutoHashMap(mir.VarId, Range).init(an.a);
    const cond_by_id = try buildOpById(an, cond_region);
    const body_by_id = try buildOpById(an, body_region);
    for (cond_region.ops) |*cop| {
        if (cop.op.kind != .f64_gt) continue;
        const lhs = cond_by_id.get(cop.op.a) orelse continue;
        const rhs = cond_by_id.get(cop.op.b) orelse continue;
        if (lhs.op.kind != .f64_mul) continue;
        if (rhs.op.kind != .var_get and rhs.op.kind != .var_get_f64) continue;
        const om1 = cond_by_id.get(lhs.op.a) orelse continue;
        const om2 = cond_by_id.get(lhs.op.b) orelse continue;
        if (om1.op.kind != .var_get and om1.op.kind != .var_get_f64) continue;
        if (om2.op.kind != .var_get and om2.op.kind != .var_get_f64) continue;
        if (om1.op.var_id != om2.op.var_id) continue;
        const d_var = om1.op.var_id;
        const n_var = rhs.op.var_id;
        const d_init = entry.get(d_var) orelse continue;
        const n_range = entry.get(n_var) orelse continue;
        if (d_init.min < 1 or n_range.min < 0 or n_range.max > 1_000_000_000) continue;
        var d_writes: u32 = 0;
        var d_step_one = false;
        for (body_region.ops) |*bop| {
            if (bop.op.kind != .var_set and bop.op.kind != .var_set_f64) continue;
            if (bop.op.var_id != d_var) continue;
            d_writes += 1;
            const rhs_add = body_by_id.get(bop.op.value) orelse continue;
            if (rhs_add.op.kind != .f64_add and rhs_add.op.kind != .sc_add) continue;
            const oa = body_by_id.get(rhs_add.op.a) orelse continue;
            const step = constStepOf(an, rhs_add.op.b, &body_by_id);
            if (isVarGetOf(oa, d_var) and step != null and step.? == 1) d_step_one = true;
            const ob = body_by_id.get(rhs_add.op.b) orelse continue;
            const step_a = constStepOf(an, rhs_add.op.a, &body_by_id);
            if (isVarGetOf(ob, d_var) and step_a != null and step_a.? == 1) d_step_one = true;
        }
        if (d_writes == 1 and d_step_one) {
            const max_d = isqrtI64(n_range.max) + 2;
            try out.put(d_var, .{ .min = d_init.min, .max = @max(d_init.max, max_d) });
        }
    }
    return out;
}

fn evalOp(an: *Analyzer, node: *const mir.OpNode, env: *VarEnv, depth: u32) LowerResult!void {
    const op = &node.op;
    switch (op.kind) {
        .const_f64 => {
            if (node.results.len > 0) try an.const_values.put(node.results[0].id, op.f64_value);
            var cr: ?Range = null;
            if (exactI32(op.f64_value)) |iv| cr = .{ .min = iv, .max = iv };
            try setValRange(an, node, cr);
        },
        .const_i64 => {
            const nf: f64 = @floatFromInt(op.i64_value);
            if (node.results.len > 0) try an.const_values.put(node.results[0].id, nf);
            var r: ?Range = null;
            if (op.i64_value >= i32_min and op.i64_value <= i32_max) {
                r = .{ .min = op.i64_value, .max = op.i64_value };
            }
            try setValRange(an, node, r);
        },
        .const_bool => try setValRange(an, node, null),
        .var_get, .var_get_f64 => {
            try setValRange(an, node, envGet(env, op.var_id));
        },
        .var_set, .var_set_f64 => {
            const r = an.val_ranges.get(op.value);
            try envSet(env, op.var_id, if (fitsI32Range(r)) r else null);
        },
        .f64_add, .sc_add => {
            const a = an.val_ranges.get(op.a);
            const b = an.val_ranges.get(op.b);
            const r = if (fitsI32Range(a) and fitsI32Range(b)) rangeAdd(a.?, b.?) else null;
            try setValRange(an, node, r);
        },
        .f64_sub, .sc_sub => {
            const a = an.val_ranges.get(op.a);
            const b = an.val_ranges.get(op.b);
            const r = if (fitsI32Range(a) and fitsI32Range(b)) rangeSub(a.?, b.?) else null;
            try setValRange(an, node, r);
        },
        .f64_mul, .sc_mul => {
            const a = an.val_ranges.get(op.a);
            const b = an.val_ranges.get(op.b);
            const r = if (fitsI32Range(a) and fitsI32Range(b)) rangeMul(a.?, b.?) else null;
            try setValRange(an, node, r);
        },
        .f64_neg => {
            const a = an.val_ranges.get(op.a);
            const r = if (fitsI32Range(a)) clampI32Range(-@as(i128, a.?.max), -@as(i128, a.?.min)) else null;
            try setValRange(an, node, r);
        },
        .f64_abs => {
            const a = an.val_ranges.get(op.a);
            var r: ?Range = null;
            if (fitsI32Range(a)) {
                const rr = a.?;
                if (rr.min >= 0) {
                    r = rr;
                } else if (rr.max <= 0) {
                    r = .{ .min = -rr.max, .max = -rr.min };
                } else {
                    r = .{ .min = 0, .max = @max(rr.min, -rr.max) };
                }
                if (r != null and !fitsI32Range(r)) r = null;
            }
            try setValRange(an, node, r);
        },
        .f64_floor, .f64_ceil => {
            // Operands with a proven range here are integer-valued.
            const a = an.val_ranges.get(op.a);
            try setValRange(an, node, if (fitsI32Range(a)) a else null);
        },
        .f64_sqrt => {
            const a = an.val_ranges.get(op.a);
            var r: ?Range = null;
            if (fitsI32Range(a) and a.?.min >= 0) {
                const lo = isqrtI64(a.?.min);
                const hi = isqrtI64(a.?.max);
                if (lo * lo == a.?.min and hi * hi == a.?.max) r = .{ .min = lo, .max = hi };
            }
            try setValRange(an, node, r);
        },
        .sc_mod, .f64_mod => {
            const ar = an.val_ranges.get(op.a);
            const br = an.val_ranges.get(op.b);
            var r: ?Range = null;
            const b_const = an.const_values.get(op.b) orelse evalConstF64(an, op.b, 0);
            if (b_const) |bc| {
                if (exactI64(bc)) |bi| {
                    if (bi >= 1 and bi <= i32_max and fitsI32Range(ar)) {
                        const hi = if (an.widen_mod) bi - 1 else @min(bi - 1, if (ar.?.min >= 0) ar.?.max else bi - 1);
                        r = .{ .min = 0, .max = hi };
                    }
                }
            }
            if (r == null and fitsI32Range(ar) and fitsI32Range(br) and ar.?.min >= 0 and br.?.min >= 1) {
                r = .{ .min = 0, .max = @min(ar.?.max, br.?.max - 1) };
            }
            try setValRange(an, node, r);
        },
        .list_get, .list_get_f64 => {
            var r: ?Range = null;
            if (an.declForList(op.list)) |decl| {
                if (decl.facts.dense_numeric) {
                    if (decl.facts.elem_int_range) |er| {
                        if (fitsI32Range(er)) r = er;
                    }
                }
            }
            try setValRange(an, node, r);
        },
        .list_len => try setValRange(an, node, .{ .min = 0, .max = i32_max }),
        .cast_to_num, .cast_to_num_or_nan => {
            const a = an.val_ranges.get(op.a);
            try setValRange(an, node, if (fitsI32Range(a)) a else null);
        },
        .ctrl_if => {
            var then_env = try env.clone();
            var else_env = try env.clone();
            try evalRegion(an, op.then_region, &then_env, depth + 1);
            if (op.else_region) |er| try evalRegion(an, er, &else_env, depth + 1);
            for (an.used_vars) |vid| {
                const t = envGet(&then_env, vid);
                const e = envGet(&else_env, vid);
                const merged: ?Range = if (fitsI32Range(t) and fitsI32Range(e)) rangeUnion(t.?, e.?) else null;
                try envSet(env, vid, merged);
            }
        },
        .ctrl_repeat => {
            const count_const = an.const_values.get(op.count) orelse evalConstF64(an, op.count, 0);
            var trips: ?i64 = null;
            if (count_const) |cv| {
                if (exactI64(cv)) |ci| {
                    if (ci >= 0) trips = ci;
                }
            }
            const entry_env = try env.clone();
            var loop_env = try env.clone();
            var induction = std.AutoHashMap(mir.VarId, i64).init(an.a);
            if (trips) |t| {
                induction = try detectInductionSteps(an, op.body, t);
                var it = induction.iterator();
                while (it.next()) |entry| {
                    const vid = entry.key_ptr.*;
                    const step = entry.value_ptr.*;
                    const er = envGet(&entry_env, vid) orelse continue;
                    const end1: i128 = @as(i128, er.min) + @as(i128, step) * t;
                    const end2: i128 = @as(i128, er.max) + @as(i128, step) * t;
                    const lo = @min(@min(@as(i128, er.min), @as(i128, er.max)), @min(end1, end2));
                    const hi = @max(@max(@as(i128, er.min), @as(i128, er.max)), @max(end1, end2));
                    try envSet(&loop_env, vid, clampI32Range(lo, hi));
                }
            }
            const must_def_local = try mustDefBeforeRead(an, op.body);
            const prev_widen = an.widen_mod;
            var iter: u32 = 0;
            while (iter < 8) : (iter += 1) {
                if (iter >= 2) an.widen_mod = true;
                var before_env = try loop_env.clone();
                var trial_env = try loop_env.clone();
                try evalRegion(an, op.body, &trial_env, depth + 1);
                var changed = false;
                for (an.used_vars) |vid| {
                    if (induction.contains(vid)) continue;
                    const prev = envGet(&before_env, vid);
                    const next = envGet(&trial_env, vid);
                    var merged: ?Range = null;
                    if (fitsI32Range(prev) and fitsI32Range(next)) {
                        merged = rangeUnion(prev.?, next.?);
                    } else if (!fitsI32Range(prev) and fitsI32Range(next) and must_def_local.contains(vid)) {
                        merged = next;
                    }
                    const prev_now = envGet(&loop_env, vid);
                    const same = (prev_now == null and merged == null) or
                        (prev_now != null and merged != null and prev_now.?.min == merged.?.min and prev_now.?.max == merged.?.max);
                    if (!same) {
                        try envSet(&loop_env, vid, merged);
                        changed = true;
                        // Re-read predecessor snapshot for the next variable's
                        // comparison base (matches TS `before` map).
                        _ = &before_env;
                    }
                }
                _ = &before_env;
                if (!changed) break;
            }
            var final_env = try loop_env.clone();
            try evalRegion(an, op.body, &final_env, depth + 1);
            an.widen_mod = prev_widen;
            for (an.used_vars) |vid| {
                const prev = envGet(&loop_env, vid);
                const post = envGet(&final_env, vid);
                var merged: ?Range = null;
                if (fitsI32Range(prev) and fitsI32Range(post)) {
                    merged = rangeUnion(prev.?, post.?);
                } else if (!fitsI32Range(prev) and fitsI32Range(post) and must_def_local.contains(vid)) {
                    merged = post;
                }
                try envSet(env, vid, merged);
            }
        },
        .ctrl_while => {
            const entry_env = try env.clone();
            var loop_env = try env.clone();
            const bounded = try detectBoundedWhile(an, op.cond_region, op.body_region, &entry_env);
            var bit = bounded.iterator();
            while (bit.next()) |entry| {
                try envSet(&loop_env, entry.key_ptr.*, entry.value_ptr.*);
            }
            var iter: u32 = 0;
            while (iter < 6) : (iter += 1) {
                var trial_env = try loop_env.clone();
                try evalRegion(an, op.cond_region, &trial_env, depth + 1);
                try evalRegion(an, op.body_region, &trial_env, depth + 1);
                var changed = false;
                for (an.used_vars) |vid| {
                    if (bounded.contains(vid)) continue;
                    const prev = envGet(&loop_env, vid);
                    const next = envGet(&trial_env, vid);
                    const merged: ?Range = if (fitsI32Range(prev) and fitsI32Range(next)) rangeUnion(prev.?, next.?) else null;
                    const same = (prev == null and merged == null) or
                        (prev != null and merged != null and prev.?.min == merged.?.min and prev.?.max == merged.?.max);
                    if (!same) {
                        try envSet(&loop_env, vid, merged);
                        changed = true;
                    }
                }
                if (!changed) break;
            }
            var final_env = try loop_env.clone();
            try evalRegion(an, op.cond_region, &final_env, depth + 1);
            try evalRegion(an, op.body_region, &final_env, depth + 1);
            for (an.used_vars) |vid| {
                const prev = envGet(&loop_env, vid);
                const post = envGet(&final_env, vid);
                const merged: ?Range = if (fitsI32Range(prev) and fitsI32Range(post)) rangeUnion(prev.?, post.?) else null;
                try envSet(env, vid, merged);
            }
        },
        else => {
            // Comparisons, bool ops, casts to bool, list writes, div:
            // no integer range.
            try setValRange(an, node, null);
        },
    }
}

fn checkAllWritesI32Region(an: *Analyzer, region: *const mir.Region, out: *std.AutoHashMap(mir.VarId, bool), depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_set, .var_set_f64 => {
                if (!fitsI32Range(an.val_ranges.get(op.value))) {
                    try out.put(op.var_id, false);
                }
            },
            .ctrl_if => {
                try checkAllWritesI32Region(an, op.then_region, out, depth + 1);
                if (op.else_region) |er| try checkAllWritesI32Region(an, er, out, depth + 1);
            },
            .ctrl_repeat => try checkAllWritesI32Region(an, op.body, out, depth + 1),
            .ctrl_while => {
                try checkAllWritesI32Region(an, op.cond_region, out, depth + 1);
                try checkAllWritesI32Region(an, op.body_region, out, depth + 1);
            },
            else => {},
        }
    }
}

// ----- Constant evaluation over defs (emission-time folding) -----

fn evalConstF64(an: *Analyzer, id: mir.ValueId, depth: u32) ?f64 {
    if (depth > 32) return null;
    const info = an.infoById(id) orelse return null;
    const node = info.def_node orelse return null;
    const op = &node.op;
    return switch (op.kind) {
        .const_f64 => op.f64_value,
        .const_i64 => @floatFromInt(op.i64_value),
        .const_bool => if (op.bool_value) @as(f64, 1) else @as(f64, 0),
        .cast_to_num, .cast_to_num_or_nan => evalConstF64(an, op.a, depth + 1),
        .bool_not => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk if (a != 0) @as(f64, 0) else @as(f64, 1);
        },
        .bool_and => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            const b = evalConstF64(an, op.b, depth + 1) orelse break :blk null;
            break :blk if (a != 0 and b != 0) @as(f64, 1) else @as(f64, 0);
        },
        .bool_or => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            const b = evalConstF64(an, op.b, depth + 1) orelse break :blk null;
            break :blk if (a != 0 or b != 0) @as(f64, 1) else @as(f64, 0);
        },
        .cast_to_bool => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk if (a != 0 and a == a) @as(f64, 1) else @as(f64, 0);
        },
        .f64_neg => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk -a;
        },
        .f64_abs => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk @abs(a);
        },
        .f64_floor => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk @floor(a);
        },
        .f64_ceil => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk @ceil(a);
        },
        .f64_sqrt => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            break :blk @sqrt(a);
        },
        .f64_add,
        .sc_add,
        .f64_sub,
        .sc_sub,
        .f64_mul,
        .sc_mul,
        .f64_div,
        .sc_div,
        .sc_mod,
        .f64_mod,
        .f64_eq,
        .sc_eq,
        .f64_lt,
        .sc_lt,
        .f64_gt,
        .sc_gt,
        => blk: {
            const a = evalConstF64(an, op.a, depth + 1) orelse break :blk null;
            const b = evalConstF64(an, op.b, depth + 1) orelse break :blk null;
            break :blk switch (op.kind) {
                .f64_add, .sc_add => a + b,
                .f64_sub, .sc_sub => a - b,
                .f64_mul, .sc_mul => a * b,
                .f64_div, .sc_div => a / b,
                .sc_mod, .f64_mod => scratchModF64(a, b),
                .f64_eq, .sc_eq => if (a == b) @as(f64, 1) else @as(f64, 0),
                .f64_lt, .sc_lt => if (a < b) @as(f64, 1) else @as(f64, 0),
                .f64_gt, .sc_gt => if (a > b) @as(f64, 1) else @as(f64, 0),
                else => unreachable,
            };
        },
        else => null,
    };
}

// ----- Liveness -----

fn markOperandsOfDef(an: *Analyzer, node: *const mir.OpNode, depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    const op = &node.op;
    switch (op.kind) {
        .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_eq, .f64_lt, .f64_gt, .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_eq, .sc_lt, .sc_gt, .bool_and, .bool_or => {
            try markValue(an, op.a, depth + 1);
            try markValue(an, op.b, depth + 1);
        },
        .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt, .bool_not => {
            try markValue(an, op.a, depth + 1);
        },
        .list_get, .list_get_f64 => try markValue(an, op.index, depth + 1),
        .ctrl_if => try markValue(an, op.cond, depth + 1),
        .ctrl_repeat => try markValue(an, op.count, depth + 1),
        .ctrl_yield_values => {
            for (op.values) |v| try markValue(an, v, depth + 1);
        },
        else => {},
    }
}

fn markValue(an: *Analyzer, id: mir.ValueId, depth: u32) LowerResult!void {
    const info = an.infoById(id) orelse return error.Unsupported;
    if (info.live) return;
    info.live = true;
    if (info.def_node) |node| {
        try markOperandsOfDef(an, node, depth);
    }
}

fn markRegion(an: *Analyzer, region: *const mir.Region, depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    for (region.ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_set, .var_set_f64 => try markValue(an, op.value, depth + 1),
            .list_push => try markValue(an, op.value, depth + 1),
            .list_replace, .list_replace_f64 => {
                try markValue(an, op.index, depth + 1);
                try markValue(an, op.value, depth + 1);
            },
            .ctrl_if => {
                try markValue(an, op.cond, depth + 1);
                try markRegion(an, op.then_region, depth + 1);
                if (op.else_region) |er| try markRegion(an, er, depth + 1);
            },
            .ctrl_repeat => {
                try markValue(an, op.count, depth + 1);
                try markRegion(an, op.body, depth + 1);
            },
            .ctrl_while => {
                try markWhileCondRegion(an, op.cond_region, depth + 1);
                try markRegion(an, op.body_region, depth + 1);
            },
            else => {},
        }
    }
}

fn markWhileCondRegion(an: *Analyzer, region: *const mir.Region, depth: u32) LowerResult!void {
    if (region.ops.len == 0) return;
    var sliced = mir.Region{ .ops = region.ops[0 .. region.ops.len - 1] };
    try markRegion(an, &sliced, depth);
    const last = &region.ops[region.ops.len - 1].op;
    if (last.kind == .ctrl_yield_values) {
        for (last.values) |v| try markValue(an, v, depth + 1);
    }
}

fn recordUse(an: *Analyzer, id: mir.ValueId, region: *const mir.Region, index: u32) LowerResult!void {
    const info = an.infoById(id) orelse return error.Unsupported;
    info.live_uses += 1;
    try info.uses.append(an.a, .{ .region = region, .index = index });
}

fn countRegion(an: *Analyzer, region: *const mir.Region, depth: u32) LowerResult!void {
    if (depth > 512) return error.Unsupported;
    for (region.ops, 0..) |*node, idx| {
        const op = &node.op;
        const ii: u32 = @intCast(idx);
        switch (op.kind) {
            .var_set, .var_set_f64 => try recordUse(an, op.value, region, ii),
            .list_push => try recordUse(an, op.value, region, ii),
            .list_replace, .list_replace_f64 => {
                try recordUse(an, op.index, region, ii);
                try recordUse(an, op.value, region, ii);
            },
            .ctrl_if => {
                try recordUse(an, op.cond, region, ii);
                try countRegion(an, op.then_region, depth + 1);
                if (op.else_region) |er| try countRegion(an, er, depth + 1);
            },
            .ctrl_repeat => {
                try recordUse(an, op.count, region, ii);
                try countRegion(an, op.body, depth + 1);
            },
            .ctrl_while => {
                try countWhileCondRegion(an, op.cond_region, depth + 1);
                try countRegion(an, op.body_region, depth + 1);
            },
            else => {
                // Pure/result ops: count operands only when the result is live.
                if (node.results.len == 1) {
                    const info = an.infoById(node.results[0].id) orelse return error.Unsupported;
                    if (info.live) {
                        switch (op.kind) {
                            .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_eq, .f64_lt, .f64_gt, .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_eq, .sc_lt, .sc_gt, .bool_and, .bool_or => {
                                try recordUse(an, op.a, region, ii);
                                try recordUse(an, op.b, region, ii);
                            },
                            .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt, .bool_not => {
                                try recordUse(an, op.a, region, ii);
                            },
                            .list_get, .list_get_f64 => try recordUse(an, op.index, region, ii),
                            else => {},
                        }
                    }
                }
            },
        }
    }
}

fn countWhileCondRegion(an: *Analyzer, region: *const mir.Region, depth: u32) LowerResult!void {
    if (region.ops.len == 0) return;
    var sliced = mir.Region{ .ops = region.ops[0 .. region.ops.len - 1] };
    try countRegion(an, &sliced, depth);
    const last_node = &region.ops[region.ops.len - 1];
    if (last_node.op.kind == .ctrl_yield_values and last_node.op.values.len > 0) {
        try recordUse(an, last_node.op.values[0], region, @intCast(region.ops.len - 1));
    }
}

// ----- Value kinds -----

fn computeKind(an: *Analyzer, id: mir.ValueId, depth: u32) LowerResult!LowerKind {
    if (depth > 128) return error.Unsupported;
    const info = an.infoById(id) orelse return error.Unsupported;
    if (info.kind_done) return info.kind;
    const node = info.def_node orelse return error.Unsupported;
    const op = &node.op;
    const res_is_i32 = fitsI32Range(info.range);
    var kind: LowerKind = .f64;
    switch (op.kind) {
        .const_bool => kind = .bool,
        .const_f64, .const_i64 => kind = if (res_is_i32) .i32 else .f64,
        .var_get, .var_get_f64 => kind = if (an.i32_vars.contains(op.var_id)) .i32 else .f64,
        .cast_to_num, .cast_to_num_or_nan => {
            const ak = try computeKind(an, op.a, depth + 1);
            kind = if (ak == .bool) .i32 else ak;
        },
        .cast_to_bool, .bool_not, .bool_and, .bool_or, .f64_eq, .f64_lt, .f64_gt, .sc_eq, .sc_lt, .sc_gt => kind = .bool,
        .f64_add, .f64_sub, .f64_mul, .sc_add, .sc_sub, .sc_mul => {
            const ak = try computeKind(an, op.a, depth + 1);
            const bk = try computeKind(an, op.b, depth + 1);
            kind = if (res_is_i32 and ak == .i32 and bk == .i32) .i32 else .f64;
        },
        .f64_div, .sc_div => kind = .f64,
        .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt => {
            kind = if (res_is_i32) .i32 else .f64;
        },
        .sc_mod, .f64_mod => {
            kind = .f64;
            if (res_is_i32) {
                const ar = an.infoById(op.a).?.range;
                const br = an.infoById(op.b).?.range;
                const b_const = evalConstF64(an, op.b, 0);
                var ok = false;
                if (fitsI32Range(ar) and ar.?.min >= 0) {
                    if (b_const) |bc| {
                        if (exactI32(bc)) |bi| {
                            if (bi >= 1) ok = true;
                        }
                    }
                    if (!ok and fitsI32Range(br) and br.?.min >= 1) ok = true;
                }
                if (ok) kind = .i32;
            }
        },
        .list_get, .list_get_f64 => {
            kind = .f64;
            if (res_is_i32) {
                if (an.declForList(op.list)) |decl| {
                    if (decl.facts.dense_numeric) kind = .i32;
                }
            }
        },
        .list_len => kind = .i32,
        else => kind = .f64,
    }
    // Re-fetch: recursive calls above do not append infos, pointer is stable.
    const info2 = an.infoById(id).?;
    info2.kind = kind;
    info2.kind_done = true;
    return kind;
}

// ----- Inline-tree eligibility -----

fn isInlineableKind(k: mir.OpKind) bool {
    return switch (k) {
        .f64_add, .f64_sub, .f64_mul, .f64_div, .sc_add, .sc_sub, .sc_mul, .sc_div, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt, .f64_eq, .f64_lt, .f64_gt, .sc_eq, .sc_lt, .sc_gt, .bool_and, .bool_or, .bool_not, .cast_to_num, .cast_to_num_or_nan, .cast_to_bool => true,
        else => false,
    };
}

fn treeDepth(an: *Analyzer, id: mir.ValueId, depth: u32) u32 {
    if (depth > 32) return 33;
    const info = an.infoById(id) orelse return 0;
    const node = info.def_node orelse return 0;
    if (!isInlineableKind(node.op.kind)) return 0;
    const op = &node.op;
    var m: u32 = 0;
    switch (op.kind) {
        .f64_add, .f64_sub, .f64_mul, .f64_div, .sc_add, .sc_sub, .sc_mul, .sc_div, .f64_eq, .f64_lt, .f64_gt, .sc_eq, .sc_lt, .sc_gt, .bool_and, .bool_or => {
            m = @max(treeDepth(an, op.a, depth + 1), treeDepth(an, op.b, depth + 1));
        },
        else => {
            m = treeDepth(an, op.a, depth + 1);
        },
    }
    return m + 1;
}

fn collectReads(an: *Analyzer, id: mir.ValueId, vars: *VarSet, lists: *std.AutoHashMap(mir.ListId, void), visited: *std.AutoHashMap(mir.ValueId, void), depth: u32) LowerResult!void {
    if (depth > 32) return;
    if (visited.contains(id)) return;
    try visited.put(id, {});
    const info = an.infoById(id) orelse return;
    const node = info.def_node orelse return;
    const op = &node.op;
    switch (op.kind) {
        .var_get, .var_get_f64 => try vars.put(op.var_id, {}),
        .list_get, .list_get_f64 => try lists.put(op.list, {}),
        .f64_add, .f64_sub, .f64_mul, .f64_div, .sc_add, .sc_sub, .sc_mul, .sc_div, .f64_eq, .f64_lt, .f64_gt, .sc_eq, .sc_lt, .sc_gt, .bool_and, .bool_or => {
            try collectReads(an, op.a, vars, lists, visited, depth + 1);
            try collectReads(an, op.b, vars, lists, visited, depth + 1);
        },
        .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt, .bool_not => {
            try collectReads(an, op.a, vars, lists, visited, depth + 1);
        },
        else => {},
    }
}

fn opsWriteVarsOrLists(ops: []mir.OpNode, vars: *const VarSet, lists: *const std.AutoHashMap(mir.ListId, void), depth: u32) bool {
    if (depth > 512) return true;
    for (ops) |*node| {
        const op = &node.op;
        switch (op.kind) {
            .var_set, .var_set_f64 => {
                if (vars.contains(op.var_id)) return true;
            },
            .list_push, .list_delete_all, .list_replace, .list_replace_f64 => {
                if (lists.contains(op.list)) return true;
            },
            .ctrl_if => {
                if (opsWriteVarsOrLists(op.then_region.ops, vars, lists, depth + 1)) return true;
                if (op.else_region) |er| {
                    if (opsWriteVarsOrLists(er.ops, vars, lists, depth + 1)) return true;
                }
            },
            .ctrl_repeat => {
                if (opsWriteVarsOrLists(op.body.ops, vars, lists, depth + 1)) return true;
            },
            .ctrl_while => {
                if (opsWriteVarsOrLists(op.cond_region.ops, vars, lists, depth + 1)) return true;
                if (opsWriteVarsOrLists(op.body_region.ops, vars, lists, depth + 1)) return true;
            },
            else => {},
        }
    }
    return false;
}

fn computeInlineEligibility(an: *Analyzer) LowerResult!void {
    for (an.infos.items) |*info| {
        if (!info.live) continue;
        // Pinned: any use in a different region than the definition.
        for (info.uses.items) |u| {
            if (u.region != info.def_region) info.pinned = true;
        }
    }
    for (an.infos.items) |*info| {
        if (!info.live or info.live_uses != 1) continue;
        const node = info.def_node orelse continue;
        if (!isInlineableKind(node.op.kind)) continue;
        if (treeDepth(an, info.id, 0) > 24) continue;
        const site = info.uses.items[0];
        if (site.region != info.def_region) continue;
        if (site.index <= info.def_index) continue;
        var read_vars = VarSet.init(an.a);
        var read_lists = std.AutoHashMap(mir.ListId, void).init(an.a);
        var visited = std.AutoHashMap(mir.ValueId, void).init(an.a);
        try collectReads(an, info.id, &read_vars, &read_lists, &visited, 0);
        const region_ops = info.def_region.ops;
        const lo: usize = @intCast(info.def_index + 1);
        const hi: usize = @intCast(site.index);
        if (lo > hi or hi > region_ops.len) continue;
        if (opsWriteVarsOrLists(region_ops[lo..hi], &read_vars, &read_lists, 0)) continue;
        info.inline_tree = true;
    }
}

// ---------------------------------------------------------------------------
// Emission.
// ---------------------------------------------------------------------------

const op_unreachable: u8 = 0x00;
const op_block: u8 = 0x02;
const op_loop: u8 = 0x03;
const op_if: u8 = 0x04;
const op_else: u8 = 0x05;
const op_end: u8 = 0x0b;
const op_br: u8 = 0x0c;
const op_br_if: u8 = 0x0d;
const op_call: u8 = 0x10;
const op_drop: u8 = 0x1a;
const op_local_get: u8 = 0x20;
const op_local_set: u8 = 0x21;
const op_local_tee: u8 = 0x22;
const op_i32_load: u8 = 0x28;
const op_i64_load: u8 = 0x29;
const op_f64_load: u8 = 0x2b;
const op_i32_store: u8 = 0x36;
const op_i64_store: u8 = 0x37;
const op_i32_const: u8 = 0x41;
const op_i64_const: u8 = 0x42;
const op_f64_const: u8 = 0x44;
const op_i32_eqz: u8 = 0x45;
const op_i32_eq: u8 = 0x46;
const op_i32_ne: u8 = 0x47;
const op_i32_lt_s: u8 = 0x48;
const op_i32_lt_u: u8 = 0x49;
const op_i32_gt_s: u8 = 0x4a;
const op_i32_gt_u: u8 = 0x4b;
const op_i32_le_s: u8 = 0x4c;
const op_i32_le_u: u8 = 0x4d;
const op_i32_ge_s: u8 = 0x4e;
const op_i32_ge_u: u8 = 0x4f;
const op_i64_shr_u: u8 = 0x88;
const op_f64_eq: u8 = 0x61;
const op_f64_ne: u8 = 0x62;
const op_f64_lt: u8 = 0x63;
const op_f64_gt: u8 = 0x64;
const op_f64_le: u8 = 0x65;
const op_f64_ge: u8 = 0x66;
const op_i32_add: u8 = 0x6a;
const op_i32_sub: u8 = 0x6b;
const op_i32_mul: u8 = 0x6c;
const op_i32_rem_s: u8 = 0x6f;
const op_i32_rem_u: u8 = 0x70;
const op_i32_and: u8 = 0x71;
const op_i32_or: u8 = 0x72;
const op_i32_shl: u8 = 0x74;
const op_i64_mul: u8 = 0x7e;
const op_f64_abs: u8 = 0x99;
const op_f64_neg: u8 = 0x9a;
const op_f64_ceil: u8 = 0x9b;
const op_f64_floor: u8 = 0x9c;
const op_f64_sqrt: u8 = 0x9f;
const op_f64_add: u8 = 0xa0;
const op_f64_sub: u8 = 0xa1;
const op_f64_mul: u8 = 0xa2;
const op_f64_div: u8 = 0xa3;
const op_i32_wrap_i64: u8 = 0xa7;
const op_i32_trunc_f64_s: u8 = 0xaa;
const op_i64_extend_i32_s: u8 = 0xac;
const op_i64_extend_i32_u: u8 = 0xad;
const op_f64_convert_i32_s: u8 = 0xb7;
const op_f64_convert_i32_u: u8 = 0xb8;
const op_i64_reinterpret_f64: u8 = 0xbd;
const op_f64_reinterpret_i64: u8 = 0xbf;
const op_trunc_sat_prefix: u8 = 0xfc;
const op_trunc_sat_f64_s: u8 = 0x02;
const op_trunc_sat_f64_u: u8 = 0x03;

const VarEntry = struct {
    var_id: mir.VarId,
    addr: u32,
    local: u32,
    is_i32: bool,
};

const ListEntry = struct {
    list_id: mir.ListId,
    hdr: u32,
    numeric_only: bool,
    elem_numeric_direct: bool,
};

const Emitter = struct {
    a: Allocator,
    an: *Analyzer,
    ctx: *const MirLowerContext,
    locals: std.ArrayList(u8) = .empty,
    body: std.ArrayList(u8) = .empty,
    free_i32: std.ArrayList(u32) = .empty,
    free_f64: std.ArrayList(u32) = .empty,
    var_entries: std.ArrayList(VarEntry) = .empty,
    list_entries: std.ArrayList(ListEntry) = .empty,
    tick_local: ?u32 = null,
    tmp_i32: ?u32 = null,
    tmp_i64: ?u32 = null,
    tmp_f64: ?u32 = null,
    mod_tmp_a: ?u32 = null,
    mod_tmp_b: ?u32 = null,
    rem_locals: std.ArrayList(u32) = .empty,
    loop_depth: u32 = 0,

    fn byte(self: *Emitter, b: u8) LowerResult!void {
        try self.body.append(self.a, b);
    }

    fn bytes(self: *Emitter, bs: []const u8) LowerResult!void {
        try self.body.appendSlice(self.a, bs);
    }

    fn opU(self: *Emitter, opcode: u8, v: u32) LowerResult!void {
        try self.byte(opcode);
        const e = encodeUleb128(v);
        try self.bytes(e.slice());
    }

    fn opMem(self: *Emitter, opcode: u8, align_log2: u32, offset: u32) LowerResult!void {
        try self.byte(opcode);
        const ea = encodeUleb128(align_log2);
        try self.bytes(ea.slice());
        const eo = encodeUleb128(offset);
        try self.bytes(eo.slice());
    }

    fn pushI32Const(self: *Emitter, v: i32) LowerResult!void {
        try self.byte(op_i32_const);
        const e = encodeSleb128(v);
        try self.bytes(e.slice());
    }

    fn pushI64Const(self: *Emitter, v: i64) LowerResult!void {
        try self.byte(op_i64_const);
        const e = encodeSleb128(v);
        try self.bytes(e.slice());
    }

    fn pushF64Const(self: *Emitter, v: f64) LowerResult!void {
        try self.byte(op_f64_const);
        try self.bytes(&encodeF64Bytes(v));
    }

    fn localGet(self: *Emitter, idx: u32) LowerResult!void {
        try self.opU(op_local_get, idx);
    }

    fn localSet(self: *Emitter, idx: u32) LowerResult!void {
        try self.opU(op_local_set, idx);
    }

    fn localTee(self: *Emitter, idx: u32) LowerResult!void {
        try self.opU(op_local_tee, idx);
    }

    fn truncSatF64S(self: *Emitter) LowerResult!void {
        try self.byte(op_trunc_sat_prefix);
        try self.byte(op_trunc_sat_f64_s);
    }

    fn truncSatF64U(self: *Emitter) LowerResult!void {
        try self.byte(op_trunc_sat_prefix);
        try self.byte(op_trunc_sat_f64_u);
    }

    fn allocLocal(self: *Emitter, ty: u8) LowerResult!u32 {
        const idx: u32 = @intCast(self.locals.items.len);
        try self.locals.append(self.a, ty);
        return idx;
    }

    fn takeResultLocal(self: *Emitter, kind: LowerKind) LowerResult!u32 {
        if (kind == .f64) {
            if (self.free_f64.pop()) |idx| return idx;
            return self.allocLocal(vt_f64);
        }
        if (self.free_i32.pop()) |idx| return idx;
        return self.allocLocal(vt_i32);
    }

    fn ensureTick(self: *Emitter) LowerResult!u32 {
        if (self.tick_local) |v| return v;
        const v = try self.allocLocal(vt_i32);
        self.tick_local = v;
        return v;
    }

    fn ensureTmpI32(self: *Emitter) LowerResult!u32 {
        if (self.tmp_i32) |v| return v;
        const v = try self.allocLocal(vt_i32);
        self.tmp_i32 = v;
        return v;
    }

    fn ensureTmpI64(self: *Emitter) LowerResult!u32 {
        if (self.tmp_i64) |v| return v;
        const v = try self.allocLocal(vt_i64);
        self.tmp_i64 = v;
        return v;
    }

    fn ensureTmpF64(self: *Emitter) LowerResult!u32 {
        if (self.tmp_f64) |v| return v;
        const v = try self.allocLocal(vt_f64);
        self.tmp_f64 = v;
        return v;
    }

    fn ensureModTmpA(self: *Emitter) LowerResult!u32 {
        if (self.mod_tmp_a) |v| return v;
        const v = try self.allocLocal(vt_f64);
        self.mod_tmp_a = v;
        return v;
    }

    fn ensureModTmpB(self: *Emitter) LowerResult!u32 {
        if (self.mod_tmp_b) |v| return v;
        const v = try self.allocLocal(vt_f64);
        self.mod_tmp_b = v;
        return v;
    }

    fn remLocalForDepth(self: *Emitter) LowerResult!u32 {
        const depth: usize = self.loop_depth;
        while (self.rem_locals.items.len <= depth) {
            const v = try self.allocLocal(vt_i32);
            try self.rem_locals.append(self.a, v);
        }
        return self.rem_locals.items[depth];
    }

    fn varEntry(self: *Emitter, var_id: mir.VarId) ?*VarEntry {
        for (self.var_entries.items) |*e| {
            if (e.var_id == var_id) return e;
        }
        return null;
    }

    fn listEntry(self: *Emitter, list_id: mir.ListId) ?*ListEntry {
        for (self.list_entries.items) |*e| {
            if (e.list_id == list_id) return e;
        }
        return null;
    }

    fn infoOf(self: *Emitter, id: mir.ValueId) LowerResult!*ValueInfo {
        return self.an.infoById(id) orelse error.Unsupported;
    }

    fn consumeUse(self: *Emitter, info: *ValueInfo) LowerResult!void {
        info.remaining -%= 1;
        if (info.remaining == 0 and !info.pinned) {
            if (info.local) |loc| {
                if (info.kind == .f64) {
                    try self.free_f64.append(self.a, loc);
                } else {
                    try self.free_i32.append(self.a, loc);
                }
                info.local = null;
            }
        }
    }

    /// Emit NaN-boxed `i64` (on stack) -> `f64`. With `direct`, the tag
    /// check is skipped (value proven numeric by TypeMask facts).
    fn emitUnboxI64ToF64(self: *Emitter, direct: bool) LowerResult!void {
        if (direct) {
            try self.byte(op_f64_reinterpret_i64);
            return;
        }
        const tmp = try self.ensureTmpI64();
        try self.localTee(tmp);
        try self.pushI64Const(48);
        try self.byte(op_i64_shr_u);
        try self.byte(op_i32_wrap_i64);
        try self.pushI32Const(0xfff8);
        try self.byte(op_i32_and);
        try self.pushI32Const(0x7ff8);
        try self.byte(op_i32_ne);
        try self.byte(op_if);
        try self.byte(vt_f64);
        try self.localGet(tmp);
        try self.byte(op_f64_reinterpret_i64);
        try self.byte(op_else);
        try self.localGet(tmp);
        try self.opU(op_call, self.ctx.valToNumberFuncIdx);
        try self.byte(op_end);
    }

    fn pushConstResult(self: *Emitter, kind: LowerKind, v: f64) LowerResult!void {
        if (kind == .i32 or kind == .bool) {
            if (exactI32(v)) |iv| {
                try self.pushI32Const(iv);
                return;
            }
            if (kind == .bool) {
                try self.pushI32Const(if (v != 0) 1 else 0);
                return;
            }
            try self.pushF64Const(v);
            try self.truncSatF64S();
            return;
        }
        try self.pushF64Const(v);
    }

    fn emitValRaw(self: *Emitter, id: mir.ValueId) LowerResult!void {
        const info = try self.infoOf(id);
        const node = info.def_node orelse return error.Unsupported;
        const op = &node.op;
        switch (op.kind) {
            .const_f64 => {
                if (info.kind == .i32) {
                    const iv = exactI32(op.f64_value) orelse return error.Unsupported;
                    try self.pushI32Const(iv);
                } else {
                    try self.pushF64Const(op.f64_value);
                }
                return;
            },
            .const_i64 => {
                if (info.kind == .i32) {
                    if (op.i64_value < i32_min or op.i64_value > i32_max) return error.Unsupported;
                    try self.pushI32Const(@intCast(op.i64_value));
                } else {
                    try self.pushF64Const(@floatFromInt(op.i64_value));
                }
                return;
            },
            .const_bool => {
                try self.pushI32Const(if (op.bool_value) 1 else 0);
                return;
            },
            .var_get, .var_get_f64 => {
                const e = self.varEntry(op.var_id) orelse return error.Unsupported;
                try self.localGet(e.local);
                return;
            },
            else => {},
        }
        if (info.inline_tree) {
            try self.emitPureExpr(info, node);
            return;
        }
        if (info.materialized) {
            const loc = info.local orelse return error.Unsupported;
            try self.localGet(loc);
            try self.consumeUse(info);
            return;
        }
        return error.Unsupported;
    }

    fn emitValAsI32(self: *Emitter, id: mir.ValueId) LowerResult!void {
        const info = try self.infoOf(id);
        try self.emitValRaw(id);
        if (info.kind == .f64) try self.truncSatF64S();
    }

    fn emitValAsF64(self: *Emitter, id: mir.ValueId) LowerResult!void {
        const info = try self.infoOf(id);
        try self.emitValRaw(id);
        if (info.kind != .f64) try self.byte(op_f64_convert_i32_s);
    }

    fn emitWatchdog(self: *Emitter, bound: ?u64) LowerResult!void {
        if (!self.ctx.isWarp or self.ctx.watchdogInterval == 0) return;
        if (bound) |b| {
            if (b <= self.ctx.watchdogInterval) return;
        }
        const tick = try self.ensureTick();
        try self.localGet(tick);
        try self.pushI32Const(1);
        try self.byte(op_i32_add);
        try self.localTee(tick);
        try self.pushI32Const(@intCast(self.ctx.watchdogInterval));
        try self.byte(op_i32_and);
        try self.byte(op_i32_eqz);
        try self.byte(op_if);
        try self.byte(vt_void);
        try self.pushI32Const(0);
        try self.opU(op_call, self.ctx.warpTickImportIdx);
        try self.byte(op_end);
    }

    fn emitPureExpr(self: *Emitter, info: *ValueInfo, node: *const mir.OpNode) LowerResult!void {
        const op = &node.op;
        switch (op.kind) {
            .f64_add, .sc_add, .f64_sub, .sc_sub, .f64_mul, .sc_mul, .f64_div, .sc_div => {
                try self.emitBinaryArith(info, op);
            },
            .sc_mod, .f64_mod => {
                try self.emitMod(info, op);
            },
            .f64_eq, .sc_eq, .f64_lt, .sc_lt, .f64_gt, .sc_gt => {
                try self.emitCompare(info, op);
            },
            .bool_and => {
                const ac = evalConstF64(self.an, op.a, 0);
                const bc = evalConstF64(self.an, op.b, 0);
                if (ac) |v| {
                    if (v == 0) {
                        try self.pushI32Const(0);
                        return;
                    }
                }
                if (bc) |v| {
                    if (v == 0) {
                        try self.pushI32Const(0);
                        return;
                    }
                }
                if (ac) |v| {
                    if (v == 1) {
                        try self.emitValAsI32(op.b);
                        return;
                    }
                }
                if (bc) |v| {
                    if (v == 1) {
                        try self.emitValAsI32(op.a);
                        return;
                    }
                }
                try self.emitValAsI32(op.a);
                try self.emitValAsI32(op.b);
                try self.byte(op_i32_and);
            },
            .bool_or => {
                const ac = evalConstF64(self.an, op.a, 0);
                const bc = evalConstF64(self.an, op.b, 0);
                if (ac) |v| {
                    if (v != 0) {
                        try self.pushI32Const(1);
                        return;
                    }
                }
                if (bc) |v| {
                    if (v != 0) {
                        try self.pushI32Const(1);
                        return;
                    }
                }
                if (ac) |v| {
                    if (v == 0) {
                        try self.emitValAsI32(op.b);
                        return;
                    }
                }
                if (bc) |v| {
                    if (v == 0) {
                        try self.emitValAsI32(op.a);
                        return;
                    }
                }
                try self.emitValAsI32(op.a);
                try self.emitValAsI32(op.b);
                try self.byte(op_i32_or);
            },
            .bool_not => {
                if (evalConstF64(self.an, info.id, 0)) |v| {
                    try self.pushI32Const(if (v != 0) 0 else 1);
                    return;
                }
                try self.emitValAsI32(op.a);
                try self.byte(op_i32_eqz);
            },
            .f64_neg => {
                if (evalConstF64(self.an, info.id, 0)) |v| {
                    try self.pushConstResult(info.kind, v);
                    return;
                }
                const ak = (try self.infoOf(op.a)).kind;
                if (info.kind == .i32 and ak == .i32) {
                    try self.pushI32Const(0);
                    try self.emitValAsI32(op.a);
                    try self.byte(op_i32_sub);
                    return;
                }
                try self.emitValAsF64(op.a);
                try self.byte(op_f64_neg);
                if (info.kind == .i32) try self.truncSatF64S();
            },
            .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt => {
                if (evalConstF64(self.an, info.id, 0)) |v| {
                    try self.pushConstResult(info.kind, v);
                    return;
                }
                const ainfo = try self.infoOf(op.a);
                const ak = ainfo.kind;
                if ((op.kind == .f64_floor or op.kind == .f64_ceil) and ak == .i32 and info.kind == .i32) {
                    // Integer-valued operand: floor/ceil is identity.
                    try self.emitValRaw(op.a);
                    return;
                }
                if ((op.kind == .f64_floor or op.kind == .f64_ceil) and
                    (ainfo.range != null or maskIsIntOnly(ainfo.mask)))
                {
                    try self.emitValAsF64(op.a);
                    if (info.kind == .i32) try self.truncSatF64S();
                    return;
                }
                try self.emitValAsF64(op.a);
                try self.byte(switch (op.kind) {
                    .f64_abs => op_f64_abs,
                    .f64_floor => op_f64_floor,
                    .f64_ceil => op_f64_ceil,
                    .f64_sqrt => op_f64_sqrt,
                    else => unreachable,
                });
                if (info.kind == .i32) try self.truncSatF64S();
            },
            .cast_to_num, .cast_to_num_or_nan => {
                // Representation-identical alias (bool 0/1 stays i32).
                try self.emitValRaw(op.a);
            },
            .cast_to_bool => {
                if (evalConstF64(self.an, info.id, 0)) |v| {
                    try self.pushI32Const(if (v != 0) 1 else 0);
                    return;
                }
                const ainfo = try self.infoOf(op.a);
                if (ainfo.kind == .bool) {
                    try self.emitValRaw(op.a);
                    return;
                }
                const tmp = try self.ensureTmpF64();
                try self.emitValAsF64(op.a);
                try self.localSet(tmp);
                try self.localGet(tmp);
                try self.pushF64Const(0);
                try self.byte(op_f64_ne);
                try self.localGet(tmp);
                try self.localGet(tmp);
                try self.byte(op_f64_eq);
                try self.byte(op_i32_and);
            },
            else => return error.Unsupported,
        }
    }

    fn emitBinaryArith(self: *Emitter, info: *ValueInfo, op: *const mir.Op) LowerResult!void {
        const ac = evalConstF64(self.an, op.a, 0);
        const bc = evalConstF64(self.an, op.b, 0);
        if (ac) |av| {
            if (bc) |bv| {
                const r: f64 = switch (op.kind) {
                    .f64_add, .sc_add => av + bv,
                    .f64_sub, .sc_sub => av - bv,
                    .f64_mul, .sc_mul => av * bv,
                    .f64_div, .sc_div => av / bv,
                    else => unreachable,
                };
                try self.pushConstResult(info.kind, r);
                return;
            }
        }
        // Integer identities (only in proven-i32 mode).
        if (info.kind == .i32) {
            switch (op.kind) {
                .f64_add, .sc_add => {
                    if (bc) |v| {
                        if (v == 0) {
                            try self.emitValAsI32(op.a);
                            return;
                        }
                    }
                    if (ac) |v| {
                        if (v == 0) {
                            try self.emitValAsI32(op.b);
                            return;
                        }
                    }
                },
                .f64_sub, .sc_sub => {
                    if (bc) |v| {
                        if (v == 0) {
                            try self.emitValAsI32(op.a);
                            return;
                        }
                    }
                    if (ac) |v| {
                        if (v == 0) {
                            try self.pushI32Const(0);
                            try self.emitValAsI32(op.b);
                            try self.byte(op_i32_sub);
                            return;
                        }
                    }
                },
                .f64_mul, .sc_mul => {
                    if (bc) |v| {
                        if (v == 0) {
                            try self.pushI32Const(0);
                            return;
                        }
                        if (v == 1) {
                            try self.emitValAsI32(op.a);
                            return;
                        }
                    }
                    if (ac) |v| {
                        if (v == 0) {
                            try self.pushI32Const(0);
                            return;
                        }
                        if (v == 1) {
                            try self.emitValAsI32(op.b);
                            return;
                        }
                    }
                },
                else => {},
            }
        }
        if (info.kind == .i32 and op.kind != .f64_div and op.kind != .sc_div) {
            try self.emitValAsI32(op.a);
            try self.emitValAsI32(op.b);
            try self.byte(switch (op.kind) {
                .f64_add, .sc_add => op_i32_add,
                .f64_sub, .sc_sub => op_i32_sub,
                .f64_mul, .sc_mul => op_i32_mul,
                else => unreachable,
            });
            return;
        }
        try self.emitValAsF64(op.a);
        try self.emitValAsF64(op.b);
        try self.byte(switch (op.kind) {
            .f64_add, .sc_add => op_f64_add,
            .f64_sub, .sc_sub => op_f64_sub,
            .f64_mul, .sc_mul => op_f64_mul,
            .f64_div, .sc_div => op_f64_div,
            else => unreachable,
        });
    }

    fn emitCompare(self: *Emitter, info: *ValueInfo, op: *const mir.Op) LowerResult!void {
        _ = info;
        const ac = evalConstF64(self.an, op.a, 0);
        const bc = evalConstF64(self.an, op.b, 0);
        if (ac) |av| {
            if (bc) |bv| {
                const r: bool = switch (op.kind) {
                    .f64_eq, .sc_eq => av == bv,
                    .f64_lt, .sc_lt => av < bv,
                    .f64_gt, .sc_gt => av > bv,
                    else => unreachable,
                };
                try self.pushI32Const(if (r) 1 else 0);
                return;
            }
        }
        const ak = (try self.infoOf(op.a)).kind;
        const bk = (try self.infoOf(op.b)).kind;
        if (ak == .i32 and bk == .i32) {
            try self.emitValAsI32(op.a);
            try self.emitValAsI32(op.b);
            try self.byte(switch (op.kind) {
                .f64_eq, .sc_eq => op_i32_eq,
                .f64_lt, .sc_lt => op_i32_lt_s,
                .f64_gt, .sc_gt => op_i32_gt_s,
                else => unreachable,
            });
            return;
        }
        try self.emitValAsF64(op.a);
        try self.emitValAsF64(op.b);
        try self.byte(switch (op.kind) {
            .f64_eq, .sc_eq => op_f64_eq,
            .f64_lt, .sc_lt => op_f64_lt,
            .f64_gt, .sc_gt => op_f64_gt,
            else => unreachable,
        });
    }

    fn emitModF64Path(self: *Emitter, op: *const mir.Op) LowerResult!void {
        const tmp_a = try self.ensureModTmpA();
        if (evalConstF64(self.an, op.b, 0)) |bv| {
            if (bv == 0) {
                try self.pushF64Const(canonical_nan);
                return;
            }
            try self.emitValAsF64(op.a);
            try self.localSet(tmp_a);
            try self.localGet(tmp_a);
            try self.localGet(tmp_a);
            try self.pushF64Const(bv);
            try self.byte(op_f64_div);
            try self.byte(op_f64_floor);
            try self.pushF64Const(bv);
            try self.byte(op_f64_mul);
            try self.byte(op_f64_sub);
            return;
        }
        const tmp_b = try self.ensureModTmpB();
        try self.emitValAsF64(op.a);
        try self.localSet(tmp_a);
        try self.emitValAsF64(op.b);
        try self.localSet(tmp_b);
        try self.localGet(tmp_b);
        try self.pushF64Const(0);
        try self.byte(op_f64_eq);
        try self.byte(op_if);
        try self.byte(vt_f64);
        try self.pushF64Const(canonical_nan);
        try self.byte(op_else);
        try self.localGet(tmp_a);
        try self.localGet(tmp_a);
        try self.localGet(tmp_b);
        try self.byte(op_f64_div);
        try self.byte(op_f64_floor);
        try self.localGet(tmp_b);
        try self.byte(op_f64_mul);
        try self.byte(op_f64_sub);
        try self.byte(op_end);
    }

    fn emitMod(self: *Emitter, info: *ValueInfo, op: *const mir.Op) LowerResult!void {
        if (evalConstF64(self.an, info.id, 0)) |v| {
            try self.pushConstResult(info.kind, v);
            return;
        }
        if (info.kind == .i32) {
            const ar = (try self.infoOf(op.a)).range;
            const br = (try self.infoOf(op.b)).range;
            const b_const = evalConstF64(self.an, op.b, 0);
            if (fitsI32Range(ar) and ar.?.min >= 0) {
                if (b_const) |bc| {
                    if (exactI32(bc)) |bi| {
                        if (bi >= 1) {
                            const b: i32 = bi;
                            if (b == 1) {
                                try self.pushI32Const(0);
                                return;
                            }
                            if ((b & (b - 1)) == 0) {
                                try self.emitValAsI32(op.a);
                                try self.pushI32Const(b - 1);
                                try self.byte(op_i32_and);
                                return;
                            }
                            if (ar.?.max < @as(i64, 2) * b) {
                                const tmp = try self.ensureTmpI32();
                                try self.emitValAsI32(op.a);
                                try self.localTee(tmp);
                                try self.pushI32Const(b);
                                try self.byte(op_i32_ge_u);
                                try self.byte(op_if);
                                try self.byte(vt_i32);
                                try self.localGet(tmp);
                                try self.pushI32Const(b);
                                try self.byte(op_i32_sub);
                                try self.byte(op_else);
                                try self.localGet(tmp);
                                try self.byte(op_end);
                                return;
                            }
                            if (computeMagicDivU32(@intCast(b), ar.?.max)) |magic| {
                                const tmp = try self.ensureTmpI32();
                                try self.emitValAsI32(op.a);
                                try self.localTee(tmp);
                                try self.localGet(tmp);
                                try self.byte(op_i64_extend_i32_u);
                                try self.pushI64Const(@intCast(magic.magic));
                                try self.byte(op_i64_mul);
                                try self.pushI64Const(@intCast(magic.shift));
                                try self.byte(op_i64_shr_u);
                                try self.byte(op_i32_wrap_i64);
                                try self.pushI32Const(b);
                                try self.byte(op_i32_mul);
                                try self.byte(op_i32_sub);
                                return;
                            }
                            try self.emitValAsI32(op.a);
                            try self.pushI32Const(b);
                            try self.byte(op_i32_rem_u);
                            return;
                        }
                    }
                }
                if (fitsI32Range(br) and br.?.min >= 1) {
                    try self.emitValAsI32(op.a);
                    try self.emitValAsI32(op.b);
                    try self.byte(op_i32_rem_u);
                    return;
                }
            }
            // Defensive fallback (kind/range disagreement): f64 formula.
            try self.emitModF64Path(op);
            try self.truncSatF64S();
            return;
        }
        try self.emitModF64Path(op);
    }

    fn emitListValueBits(self: *Emitter, value_id: mir.ValueId) LowerResult!void {
        const vinfo = try self.infoOf(value_id);
        if (vinfo.kind == .f64) {
            try self.emitValRaw(value_id);
            try self.opU(op_call, self.ctx.numCanonicalFuncIdx);
        } else {
            try self.emitValAsF64(value_id);
            try self.byte(op_i64_reinterpret_f64);
        }
    }

    fn emitLoadElem(self: *Emitter, entry: *ListEntry, offset: u32) LowerResult!void {
        if (entry.numeric_only) {
            try self.opMem(op_f64_load, 3, offset);
            return;
        }
        try self.opMem(op_i64_load, 3, offset);
        try self.emitUnboxI64ToF64(entry.elem_numeric_direct);
    }

    fn emitListGet(self: *Emitter, info: *ValueInfo, op: *const mir.Op) LowerResult!void {
        const entry = self.listEntry(op.list) orelse return error.Unsupported;
        const hdr = entry.hdr;
        const idx_info = try self.infoOf(op.index);
        // The bounds-check `if` always produces f64 (element load/unbox);
        // i32-kind results are converted with trunc_sat after the `end`.
        const result_ty: u8 = vt_f64;
        if (idx_info.kind == .i32) {
            const tmp = try self.ensureTmpI32();
            try self.emitValAsI32(op.index);
            try self.pushI32Const(1);
            try self.byte(op_i32_sub);
            try self.localTee(tmp);
            try self.pushI32Const(@intCast(hdr));
            try self.opMem(op_i32_load, 2, 4);
            try self.byte(op_i32_lt_u);
            try self.byte(op_if);
            try self.byte(result_ty);
            try self.pushI32Const(@intCast(hdr));
            try self.opMem(op_i32_load, 2, 0);
            try self.localGet(tmp);
            try self.pushI32Const(3);
            try self.byte(op_i32_shl);
            try self.byte(op_i32_add);
            try self.emitLoadElem(entry, 0);
            try self.byte(op_else);
            try self.pushF64Const(0);
            try self.byte(op_end);
            if (info.kind == .i32) try self.truncSatF64S();
            return;
        }
        // f64 index path: single unsigned bounds check, identical in effect
        // to the old `1 <= idx < len+1` f64 test for any non-negative i32
        // len. `trunc_sat_u` truncates toward zero and saturates: NaN and
        // negative indexes become 0 (then `-1` wraps to a huge u32), indexes
        // >= 2^32 saturate to u32::MAX, so `(idx-1) <u len` rejects exactly
        // the out-of-range cases while reusing idx-1 as the element offset.
        const tmp = try self.ensureTmpI32();
        try self.emitValAsF64(op.index);
        try self.truncSatF64U();
        try self.pushI32Const(1);
        try self.byte(op_i32_sub);
        try self.localTee(tmp);
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 4);
        try self.byte(op_i32_lt_u);
        try self.byte(op_if);
        try self.byte(result_ty);
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 0);
        try self.localGet(tmp);
        try self.pushI32Const(3);
        try self.byte(op_i32_shl);
        try self.byte(op_i32_add);
        try self.emitLoadElem(entry, 0);
        try self.byte(op_else);
        try self.pushF64Const(0);
        try self.byte(op_end);
        if (info.kind == .i32) try self.truncSatF64S();
    }

    fn emitRegion(self: *Emitter, region: *const mir.Region, bound: ?u64) LowerResult!void {
        for (region.ops) |*node| {
            const op = &node.op;
            switch (op.kind) {
                .const_f64, .const_i64, .const_bool, .var_get, .var_get_f64 => {
                    // Produced on demand at use sites; never materialized.
                },
                .var_set, .var_set_f64 => {
                    const e = self.varEntry(op.var_id) orelse return error.Unsupported;
                    if (e.is_i32) {
                        try self.emitValAsI32(op.value);
                    } else {
                        try self.emitValAsF64(op.value);
                    }
                    try self.localSet(e.local);
                },
                .list_delete_all => {
                    const entry = self.listEntry(op.list) orelse return error.Unsupported;
                    try self.pushI32Const(@intCast(entry.hdr));
                    try self.pushI32Const(0);
                    try self.opMem(op_i32_store, 2, 4);
                },
                .list_push => {
                    try self.emitListPush(op);
                },
                .list_replace, .list_replace_f64 => {
                    try self.emitListReplace(op);
                },
                .list_get, .list_get_f64 => {
                    if (node.results.len == 1) {
                        const info = try self.infoOf(node.results[0].id);
                        if (info.live and info.materialized) {
                            try self.emitListGet(info, op);
                            const loc = try self.takeResultLocal(info.kind);
                            try self.localSet(loc);
                            info.local = loc;
                        }
                    }
                },
                .list_len => {
                    if (node.results.len == 1) {
                        const info = try self.infoOf(node.results[0].id);
                        if (info.live and info.materialized) {
                            const entry = self.listEntry(op.list) orelse return error.Unsupported;
                            try self.pushI32Const(@intCast(entry.hdr));
                            try self.opMem(op_i32_load, 2, 4);
                            const loc = try self.takeResultLocal(info.kind);
                            try self.localSet(loc);
                            info.local = loc;
                        }
                    }
                },
                .ctrl_if => {
                    try self.emitIf(op, bound);
                },
                .ctrl_repeat => {
                    try self.emitRepeat(op, bound);
                },
                .ctrl_while => {
                    try self.emitWhile(op, bound);
                },
                .ctrl_yield_values => {
                    // Standalone: no-op (while tail handled by slicing).
                },
                else => {
                    // Pure result ops.
                    if (node.results.len == 1) {
                        const info = try self.infoOf(node.results[0].id);
                        if (info.live and info.materialized) {
                            try self.emitPureExpr(info, node);
                            const loc = try self.takeResultLocal(info.kind);
                            try self.localSet(loc);
                            info.local = loc;
                        }
                        // Dead or inline-tree: emit nothing here.
                    }
                },
            }
        }
    }

    fn emitListPush(self: *Emitter, op: *const mir.Op) LowerResult!void {
        const entry = self.listEntry(op.list) orelse return error.Unsupported;
        const hdr = entry.hdr;
        try self.emitListValueBits(op.value);
        const tmp64 = try self.ensureTmpI64();
        try self.localSet(tmp64);
        const tmp32 = try self.ensureTmpI32();
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 4);
        try self.localTee(tmp32);
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 8);
        // Inline fast path iff len < cap (unsigned: len/cap are counts).
        // `$listAdd` (capacity growth) runs only when len >= cap.
        try self.byte(op_i32_lt_u);
        try self.byte(op_if);
        try self.byte(vt_void);
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 0);
        try self.localGet(tmp32);
        try self.pushI32Const(3);
        try self.byte(op_i32_shl);
        try self.byte(op_i32_add);
        try self.localGet(tmp64);
        try self.opMem(op_i64_store, 3, 0);
        try self.pushI32Const(@intCast(hdr));
        try self.localGet(tmp32);
        try self.pushI32Const(1);
        try self.byte(op_i32_add);
        try self.opMem(op_i32_store, 2, 4);
        try self.byte(op_else);
        try self.pushI32Const(@intCast(hdr));
        try self.localGet(tmp64);
        try self.opU(op_call, self.ctx.listAddFuncIdx);
        try self.byte(op_end);
    }

    fn emitListReplace(self: *Emitter, op: *const mir.Op) LowerResult!void {
        const entry = self.listEntry(op.list) orelse return error.Unsupported;
        const hdr = entry.hdr;
        const idx_info = try self.infoOf(op.index);
        if (idx_info.kind == .i32) {
            const tmp = try self.ensureTmpI32();
            try self.emitValAsI32(op.index);
            try self.pushI32Const(1);
            try self.byte(op_i32_sub);
            try self.localTee(tmp);
            try self.pushI32Const(@intCast(hdr));
            try self.opMem(op_i32_load, 2, 4);
            try self.byte(op_i32_lt_u);
            try self.byte(op_if);
            try self.byte(vt_void);
            try self.pushI32Const(@intCast(hdr));
            try self.opMem(op_i32_load, 2, 0);
            try self.localGet(tmp);
            try self.pushI32Const(3);
            try self.byte(op_i32_shl);
            try self.byte(op_i32_add);
            try self.emitListValueBits(op.value);
            try self.opMem(op_i64_store, 3, 0);
            try self.byte(op_end);
            return;
        }
        // f64 index: runtime semantics floor the index before bounds checks.
        const tmp = try self.ensureTmpF64();
        try self.emitValAsF64(op.index);
        try self.localTee(tmp);
        try self.byte(op_f64_floor);
        try self.localSet(tmp);
        try self.localGet(tmp);
        try self.pushF64Const(1);
        try self.byte(op_f64_ge);
        try self.localGet(tmp);
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 4);
        try self.byte(op_f64_convert_i32_u);
        try self.byte(op_f64_le);
        try self.byte(op_i32_and);
        try self.byte(op_if);
        try self.byte(vt_void);
        try self.pushI32Const(@intCast(hdr));
        try self.opMem(op_i32_load, 2, 0);
        try self.localGet(tmp);
        try self.truncSatF64S();
        try self.pushI32Const(1);
        try self.byte(op_i32_sub);
        try self.pushI32Const(3);
        try self.byte(op_i32_shl);
        try self.byte(op_i32_add);
        try self.emitListValueBits(op.value);
        try self.opMem(op_i64_store, 3, 0);
        try self.byte(op_end);
    }

    fn emitIf(self: *Emitter, op: *const mir.Op, bound: ?u64) LowerResult!void {
        if (evalConstF64(self.an, op.cond, 0)) |cv| {
            if (cv != 0) {
                try self.emitRegion(op.then_region, bound);
            } else if (op.else_region) |er| {
                try self.emitRegion(er, bound);
            }
            return;
        }
        try self.emitValAsI32(op.cond);
        try self.byte(op_if);
        try self.byte(vt_void);
        try self.emitRegion(op.then_region, bound);
        if (op.else_region) |er| {
            if (er.ops.len > 0) {
                try self.byte(op_else);
                try self.emitRegion(er, bound);
            }
        }
        try self.byte(op_end);
    }

    fn emitRepeatCountConversion(self: *Emitter, count_id: mir.ValueId) LowerResult!void {
        // Leaves a converted i32 trip count on the stack (TS semantics).
        const cinfo = try self.infoOf(count_id);
        if (cinfo.kind == .i32) {
            try self.emitValAsI32(count_id);
            return;
        }
        const tmp = try self.ensureTmpF64();
        try self.emitValAsF64(count_id);
        try self.localTee(tmp);
        try self.pushF64Const(0.5);
        try self.byte(op_f64_ge);
        try self.localGet(tmp);
        try self.pushF64Const(@floatFromInt(i32_max));
        try self.byte(op_f64_le);
        try self.byte(op_i32_and);
        try self.byte(op_if);
        try self.byte(vt_i32);
        try self.localGet(tmp);
        try self.pushF64Const(0.5);
        try self.byte(op_f64_add);
        try self.byte(op_f64_floor);
        try self.truncSatF64S();
        try self.byte(op_else);
        try self.pushI32Const(0);
        try self.byte(op_end);
    }

    fn mulBound(bound: ?u64, trips: i64) ?u64 {
        const b = bound orelse return null;
        const t: u64 = @intCast(trips);
        const r = @mulWithOverflow(b, t);
        if (r[1] != 0) return null;
        return r[0];
    }

    fn emitRepeat(self: *Emitter, op: *const mir.Op, bound: ?u64) LowerResult!void {
        var trips_known: ?i64 = null;
        if (evalConstF64(self.an, op.count, 0)) |cv| {
            trips_known = repeatTripsFromF64(cv);
        }
        if (trips_known) |t| {
            if (t == 0) return;
            if (t == 1) {
                try self.emitRegion(op.body, bound);
                return;
            }
        }
        const child_bound: ?u64 = if (trips_known) |t| mulBound(bound, t) else null;
        const total_bound = child_bound;
        const rem = try self.remLocalForDepth();
        try self.byte(op_block);
        try self.byte(vt_void);
        if (trips_known) |t| {
            try self.pushI32Const(@intCast(t));
            try self.localSet(rem);
        } else {
            try self.emitRepeatCountConversion(op.count);
            try self.localSet(rem);
            try self.localGet(rem);
            try self.byte(op_i32_eqz);
            try self.opU(op_br_if, 1);
        }
        try self.byte(op_loop);
        try self.byte(vt_void);
        self.loop_depth += 1;
        try self.emitRegion(op.body, child_bound);
        self.loop_depth -= 1;
        // rem--; watchdog; rem > 0 -> br_if 0 (bottom-tested loop)
        try self.localGet(rem);
        try self.pushI32Const(1);
        try self.byte(op_i32_sub);
        try self.localTee(rem);
        try self.emitWatchdog(total_bound);
        try self.pushI32Const(0);
        try self.byte(op_i32_gt_s);
        try self.opU(op_br_if, 0);
        try self.byte(op_end);
        try self.byte(op_end);
    }

    fn whileCondTailValue(region: *const mir.Region) ?mir.ValueId {
        if (region.ops.len == 0) return null;
        const last = &region.ops[region.ops.len - 1].op;
        if (last.kind != .ctrl_yield_values or last.values.len == 0) return null;
        return last.values[0];
    }

    fn condOnlyFeedsTail(an: *Analyzer, cond_region: *const mir.Region, tail: mir.ValueId) bool {
        // True when every def in the cond region is (transitively) an
        // operand of the tail value, so emitting the region is unnecessary
        // when the tail is a compile-time constant.
        var needed = std.AutoHashMap(mir.ValueId, void).init(an.a);
        var stack: std.ArrayList(mir.ValueId) = .empty;
        // Iterative DFS with an explicit stack (depth-limited by visited set).
        stack.append(an.a, tail) catch return false;
        while (stack.pop()) |id| {
            if (needed.contains(id)) continue;
            needed.put(id, {}) catch return false;
            const info = an.infoById(id) orelse continue;
            const node = info.def_node orelse continue;
            const op = &node.op;
            switch (op.kind) {
                .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod, .f64_eq, .f64_lt, .f64_gt, .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_eq, .sc_lt, .sc_gt, .bool_and, .bool_or => {
                    stack.append(an.a, op.a) catch return false;
                    stack.append(an.a, op.b) catch return false;
                },
                .cast_to_num, .cast_to_num_or_nan, .cast_to_bool, .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_sqrt, .bool_not => {
                    stack.append(an.a, op.a) catch return false;
                },
                .list_get, .list_get_f64 => {
                    stack.append(an.a, op.index) catch return false;
                },
                else => {},
            }
        }
        for (cond_region.ops) |*node| {
            if (node.results.len == 1) {
                if (!needed.contains(node.results[0].id)) return false;
            }
        }
        return true;
    }

    fn emitWhile(self: *Emitter, op: *const mir.Op, bound: ?u64) LowerResult!void {
        _ = bound;
        const tail = whileCondTailValue(op.cond_region) orelse return error.Unsupported;
        if (evalConstF64(self.an, tail, 0)) |cv| {
            if (condOnlyFeedsTail(self.an, op.cond_region, tail)) {
                if (cv == 0) return;
                // Constantly true: infinite loop with watchdog only.
                try self.byte(op_block);
                try self.byte(vt_void);
                try self.byte(op_loop);
                try self.byte(vt_void);
                try self.emitWatchdog(null);
                self.loop_depth += 1;
                try self.emitRegion(op.body_region, null);
                self.loop_depth -= 1;
                try self.opU(op_br, 0);
                try self.byte(op_end);
                try self.byte(op_end);
                return;
            }
        }
        var sliced = mir.Region{ .ops = op.cond_region.ops[0 .. op.cond_region.ops.len - 1] };
        try self.byte(op_block);
        try self.byte(vt_void);
        try self.byte(op_loop);
        try self.byte(vt_void);
        self.loop_depth += 1;
        try self.emitRegion(&sliced, null);
        try self.emitValAsI32(tail);
        try self.byte(op_i32_eqz);
        try self.opU(op_br_if, 1);
        try self.emitWatchdog(null);
        try self.emitRegion(op.body_region, null);
        self.loop_depth -= 1;
        try self.opU(op_br, 0);
        try self.byte(op_end);
        try self.byte(op_end);
    }
};

// ---------------------------------------------------------------------------
// Top-level lowering.
// ---------------------------------------------------------------------------

fn lowerBody(
    allocator: Allocator,
    target: *const mir.Target,
    body_region: *const mir.Region,
    ctx: *const MirLowerContext,
) error{OutOfMemory}!?Lowered {
    return lowerBodyImpl(allocator, target, body_region, ctx) catch |e| {
        if (e == error.Unsupported) return null;
        return error.OutOfMemory;
    };
}

fn lowerBodyImpl(
    allocator: Allocator,
    target: *const mir.Target,
    body_region: *const mir.Region,
    ctx: *const MirLowerContext,
) LowerResult!?Lowered {
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const a = arena.allocator();

    var an = Analyzer.init(a, target);
    collectRegion(&an, body_region, 0) catch |e| {
        if (e == error.Unsupported) return null;
        return e;
    };

    // Sorted used/written/list sets.
    {
        var uv: std.ArrayList(mir.VarId) = .empty;
        var uit = an.used_var_set.keyIterator();
        while (uit.next()) |k| try uv.append(a, k.*);
        sortU32(uv.items);
        an.used_vars = try uv.toOwnedSlice(a);

        var wv: std.ArrayList(mir.VarId) = .empty;
        var wit = an.written_var_set.keyIterator();
        while (wit.next()) |k| try wv.append(a, k.*);
        sortU32(wv.items);
        an.written_vars = try wv.toOwnedSlice(a);

        var ul: std.ArrayList(mir.ListId) = .empty;
        var ulit = an.used_list_set.keyIterator();
        while (ulit.next()) |k| try ul.append(a, k.*);
        sortU32(ul.items);
        an.used_lists = try ul.toOwnedSlice(a);
    }

    for (an.used_vars) |vid| {
        if (an.declForVar(vid) == null) return null;
    }
    for (an.used_lists) |lid| {
        if (an.declForList(lid) == null) return null;
    }

    an.must_def_on_entry = try mustDefBeforeRead(&an, body_region);

    // Range interpretation seeded from proven variable facts.
    var env = VarEnv.init(a);
    for (an.used_vars) |vid| {
        if (factsVarRange(&an, vid)) |r| {
            try env.put(vid, r);
        }
    }
    evalRegion(&an, body_region, &env, 0) catch |e| {
        if (e == error.Unsupported) return null;
        return e;
    };

    // i32 variable promotion (TS tier + facts tier).
    {
        var all_writes = std.AutoHashMap(mir.VarId, bool).init(a);
        for (an.used_vars) |vid| try all_writes.put(vid, true);
        try checkAllWritesI32Region(&an, body_region, &all_writes, 0);
        for (an.used_vars) |vid| {
            const end_range = env.get(vid);
            const writes_ok = all_writes.get(vid) orelse true;
            const tier1 = an.must_def_on_entry.contains(vid) and
                an.written_var_set.contains(vid) and writes_ok and fitsI32Range(end_range);
            var tier2 = false;
            var facts_range: ?Range = null;
            if (writes_ok) {
                if (an.declForVar(vid)) |decl| {
                    if (!decl.facts.is_cloud and !decl.facts.is_monitored_slider and
                        maskIsIntOnly(decl.facts.type_mask))
                    {
                        if (decl.facts.int_range) |fr| {
                            if (fitsI32Range(fr) and exactI32(decl.initial_number) != null) {
                                const iv = exactI32(decl.initial_number).?;
                                if (@as(i64, iv) >= fr.min and @as(i64, iv) <= fr.max) {
                                    tier2 = true;
                                    facts_range = fr;
                                }
                            }
                        }
                    }
                }
            }
            if (tier1) {
                try an.i32_vars.put(vid, end_range.?);
            } else if (tier2) {
                var r = facts_range.?;
                if (fitsI32Range(end_range)) {
                    r.min = @max(r.min, end_range.?.min);
                    r.max = @min(r.max, end_range.?.max);
                    if (r.min > r.max) r = facts_range.?;
                }
                try an.i32_vars.put(vid, r);
            }
        }
    }

    // Fill value ranges, compute kinds, liveness, inline eligibility.
    for (an.infos.items) |*info| {
        info.range = an.val_ranges.get(info.id);
    }
    for (an.infos.items) |*info| {
        _ = try computeKind(&an, info.id, 0);
    }
    markRegion(&an, body_region, 0) catch |e| {
        if (e == error.Unsupported) return null;
        return e;
    };
    // Validate every live value's def kind is emittable.
    for (an.infos.items) |*info| {
        if (info.live) {
            const node = info.def_node orelse return null;
            if (!isSupportedKind(node.op.kind)) return null;
            switch (node.op.kind) {
                .ctrl_if, .ctrl_repeat, .ctrl_while, .ctrl_yield_values => {
                    // A live result defined by a control op has no value
                    // representation in this lowering.
                    return null;
                },
                else => {},
            }
        }
    }
    countRegion(&an, body_region, 0) catch |e| {
        if (e == error.Unsupported) return null;
        return e;
    };
    try computeInlineEligibility(&an);
    for (an.infos.items) |*info| {
        if (!info.live) continue;
        info.remaining = info.live_uses;
        info.materialized = switch (info.def_node.?.op.kind) {
            .const_f64, .const_i64, .const_bool, .var_get, .var_get_f64 => false,
            else => !info.inline_tree,
        };
    }

    // ---- Emission ----
    var em = Emitter{
        .a = a,
        .an = &an,
        .ctx = ctx,
    };

    // Resolve variables (stage only, like TS) and lists; allocate locals.
    for (an.used_vars) |vid| {
        const decl = an.declForVar(vid).?;
        const ref = resolveVar(ctx, decl.scratch_id, decl.name) orelse return null;
        if (!ref.isStage) return null;
        const addr64: u64 = @as(u64, ctx.stageVarBase) + @as(u64, ref.slot) * 8;
        if (addr64 > std.math.maxInt(u32)) return null;
        const is_i32 = an.i32_vars.contains(vid);
        const loc = try em.allocLocal(if (is_i32) vt_i32 else vt_f64);
        try em.var_entries.append(a, .{
            .var_id = vid,
            .addr = @intCast(addr64),
            .local = loc,
            .is_i32 = is_i32,
        });
    }
    for (an.used_lists) |lid| {
        const decl = an.declForList(lid).?;
        const ref = resolveList(ctx, decl.scratch_id, decl.name) orelse return null;
        const hdr64: u64 = @as(u64, ctx.listHeaderBase) + @as(u64, ref.slot) * 16;
        if (hdr64 > std.math.maxInt(u32)) return null;
        try em.list_entries.append(a, .{
            .list_id = lid,
            .hdr = @intCast(hdr64),
            // `dense_numeric` facts prove every element numeric, so those
            // lists take the direct `f64.load` path exactly like lists the
            // binding marks `numericOnly`.
            .numeric_only = ref.numericOnly or decl.facts.dense_numeric,
            .elem_numeric_direct = maskIsNumericOnly(decl.facts.elem_mask),
        });
    }

    // Entry loads: only variables that may be read before a definite write.
    for (em.var_entries.items) |*e| {
        if (an.must_def_on_entry.contains(e.var_id)) continue;
        if (!an.read_vars.contains(e.var_id)) continue;
        const decl = an.declForVar(e.var_id).?;
        try em.pushI32Const(@intCast(e.addr));
        try em.opMem(op_i64_load, 3, 0);
        try em.emitUnboxI64ToF64(maskIsNumericOnly(decl.facts.type_mask));
        if (e.is_i32) try em.truncSatF64S();
        try em.localSet(e.local);
    }

    em.emitRegion(body_region, 1) catch |e| {
        if (e == error.Unsupported) return null;
        return e;
    };

    // Exit flush of written variables.
    for (an.written_vars) |vid| {
        const e = em.varEntry(vid) orelse return null;
        try em.pushI32Const(@intCast(e.addr));
        if (e.is_i32) {
            try em.localGet(e.local);
            try em.byte(op_f64_convert_i32_s);
            try em.byte(op_i64_reinterpret_f64);
        } else {
            try em.localGet(e.local);
            try em.opU(op_call, ctx.numCanonicalFuncIdx);
        }
        try em.opMem(op_i64_store, 3, 0);
    }

    return .{
        .locals = try allocator.dupe(u8, em.locals.items),
        .body = try allocator.dupe(u8, em.body.items),
    };
}

/// Core entry: lower a specific procedure of `target`.
pub fn tryLowerProcedure(
    allocator: Allocator,
    target: *const mir.Target,
    proc: *const mir.Procedure,
    ctx: *const MirLowerContext,
) !?Lowered {
    if (ctx.argCount != 0) return null;
    if (!proc.warp or proc.may_yield) return null;
    if (proc.effects.mayYield()) return null;
    if (proc.params.len != 0) return null;
    return lowerBody(allocator, target, &proc.body, ctx);
}

/// Lower a warp script body (same supported subset as procedures).
pub fn tryLowerScript(
    allocator: Allocator,
    target: *const mir.Target,
    script: *const mir.Script,
    ctx: *const MirLowerContext,
) !?Lowered {
    if (ctx.argCount != 0) return null;
    if (!script.warp or script.may_yield) return null;
    return lowerBody(allocator, target, &script.body, ctx);
}

/// TS `tryLowerMirDirectProcedure`: find the warp procedure whose proccode
/// string equals `ctx.proccode` in `module.targets[ctx.targetIndex]` and
/// lower it. Returns null (caller falls back) for any unsupported shape.
pub fn tryLowerMirDirectProcedure(
    allocator: Allocator,
    module: *const mir.Module,
    ctx: *const MirLowerContext,
) !?Lowered {
    if (ctx.argCount != 0) return null;
    if (ctx.targetIndex >= module.targets.len) return null;
    const target = &module.targets[ctx.targetIndex];
    for (target.procedures) |*proc| {
        if (std.mem.eql(u8, module.stringAt(proc.proccode), ctx.proccode)) {
            return tryLowerProcedure(allocator, target, proc, ctx);
        }
    }
    return null;
}

pub const try_lower_mir_direct_procedure = tryLowerMirDirectProcedure;
pub const tryLowerMirDirect = tryLowerMirDirectProcedure;

comptime {
    _ = tryLowerMirDirectProcedure;
    _ = tryLowerProcedure;
    _ = tryLowerScript;
}

// ---------------------------------------------------------------------------
// Tests.
// ---------------------------------------------------------------------------

fn tNode(a: Allocator, op: mir.Op, id: mir.ValueId, ty: mir.ValType, mask: u16) !mir.OpNode {
    return mir.OpNode.single(a, op, id, ty, .{ .bits = mask });
}

fn tVoid(op: mir.Op) mir.OpNode {
    return mir.OpNode.makeVoid(op);
}

fn tRegion(a: Allocator, ops: []mir.OpNode) !*mir.Region {
    const r = try a.create(mir.Region);
    r.* = .{ .ops = ops };
    return r;
}

const Ti32: mir.ValType = .i64;
const Tf64: mir.ValType = .f64;
const TAny: mir.ValType = .any;

fn buildArithModule(a: Allocator, iters: i64) !mir.Module {
    const body_ops = try a.alloc(mir.OpNode, 5);
    body_ops[0] = try tNode(a, mir.Op.constF64(0), 0, Tf64, 8);
    body_ops[1] = tVoid(mir.Op.varSetF64(0, 0));
    body_ops[2] = tVoid(mir.Op.varSetF64(1, 0));
    body_ops[3] = try tNode(a, mir.Op.constF64(@floatFromInt(iters)), 2, Tf64, 2);
    // Loop body (built separately below and patched in).
    const loop_ops = try a.alloc(mir.OpNode, 14);
    loop_ops[0] = try tNode(a, mir.Op.varGetF64(1), 3, Tf64, 8191);
    loop_ops[1] = try tNode(a, mir.Op.varGetF64(0), 4, Tf64, 8191);
    loop_ops[2] = try tNode(a, mir.Op.constF64(3), 5, Tf64, 2);
    loop_ops[3] = try tNode(a, mir.Op.f64Mul(4, 5), 6, Tf64, 8191);
    loop_ops[4] = try tNode(a, mir.Op.constF64(7), 7, Tf64, 2);
    loop_ops[5] = try tNode(a, mir.Op.f64Add(6, 7), 8, Tf64, 8191);
    loop_ops[6] = try tNode(a, mir.Op.constF64(97), 9, Tf64, 2);
    loop_ops[7] = try tNode(a, mir.Op.scMod(8, 9), 10, TAny, 8191);
    loop_ops[8] = try tNode(a, mir.Op.scAdd(3, 10), 11, TAny, 8191);
    loop_ops[9] = try tNode(a, mir.Op.constF64(1000000007), 12, Tf64, 2);
    loop_ops[10] = try tNode(a, mir.Op.scMod(11, 12), 13, TAny, 8191);
    loop_ops[11] = tVoid(mir.Op.varSet(1, 13));
    loop_ops[12] = try tNode(a, mir.Op.constF64(1), 14, Tf64, 2);
    loop_ops[13] = try tNode(a, mir.Op.varGetF64(0), 15, Tf64, 8191);
    const loop_body = try tRegion(a, loop_ops);
    // (remaining two loop ops appended via a second region splice: we instead
    // build the full loop body with 16 slots in the alloc above by using a
    // fresh slice — simpler: rebuild.)
    _ = loop_body;
    const full = try a.alloc(mir.OpNode, 16);
    @memcpy(full[0..14], loop_ops);
    full[14] = try tNode(a, mir.Op.f64Add(15, 14), 16, Tf64, 8191);
    full[15] = tVoid(mir.Op.varSetF64(0, 16));
    const body_region = try tRegion(a, full);
    body_ops[4] = tVoid(mir.Op.ctrlRepeat(2, &.{}, body_region));

    const vars = try a.alloc(mir.VarDecl, 2);
    vars[0] = .{ .id = 0, .scratch_id = "vi", .name = "i", .scope = .global, .initial_number = 0 };
    vars[1] = .{ .id = 1, .scratch_id = "vsum", .name = "sum", .scope = .global, .initial_number = 0 };
    const proc = mir.Procedure{
        .id = 0,
        .proccode = 0,
        .warp = true,
        .may_yield = false,
        .body = .{ .ops = body_ops },
    };
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = proc;
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{ .id = 0, .kind = .stage, .name = "Stage", .variables = vars, .procedures = procs };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    return .{ .name = "project", .strings = strings, .targets = targets };
}

fn testCtx() MirLowerContext {
    return .{
        .targetIndex = 0,
        .proccode = "bench",
        .isWarp = true,
        .argCount = 0,
        .stageVarBase = 1024,
        .listHeaderBase = 2048,
        .warpTickImportIdx = 0,
        .listAddFuncIdx = 1,
        .valToNumberFuncIdx = 2,
        .numCanonicalFuncIdx = 3,
    };
}

fn containsBytes(hay: []const u8, needle: []const u8) bool {
    if (needle.len == 0 or hay.len < needle.len) return needle.len == 0;
    var i: usize = 0;
    while (i + needle.len <= hay.len) : (i += 1) {
        if (std.mem.eql(u8, hay[i .. i + needle.len], needle)) return true;
    }
    return false;
}

fn countByte(hay: []const u8, b: u8) usize {
    var n: usize = 0;
    for (hay) |x| {
        if (x == b) n += 1;
    }
    return n;
}

/// Wrap a lowered procedure into a minimal valid WASM module for external
/// validation/execution: imports env.warpTick(i32)->(), env.listAdd(i32,i64)->(),
/// env.valToNumber(i64)->f64, env.numCanonical(f64)->i64; exports "proc"
/// (the lowered function) and "memory" (1 page).
fn buildTestModule(a: Allocator, lowered: *const Lowered) ![]u8 {
    var out: std.ArrayList(u8) = .empty;
    const put = struct {
        fn f(list: *std.ArrayList(u8), alloc: Allocator, bs: []const u8) !void {
            try list.appendSlice(alloc, bs);
        }
        fn u(list: *std.ArrayList(u8), alloc: Allocator, v: u64) !void {
            const e = encodeUleb128(v);
            try list.appendSlice(alloc, e.slice());
        }
        fn s(list: *std.ArrayList(u8), alloc: Allocator, bs: []const u8) !void {
            try u(list, alloc, bs.len);
            try list.appendSlice(alloc, bs);
        }
        fn sec(list: *std.ArrayList(u8), alloc: Allocator, id: u8, payload: []const u8) !void {
            try list.append(alloc, id);
            try u(list, alloc, payload.len);
            try list.appendSlice(alloc, payload);
        }
    }.f;
    const putU = struct {
        fn f(list: *std.ArrayList(u8), alloc: Allocator, v: u64) !void {
            const e = encodeUleb128(v);
            try list.appendSlice(alloc, e.slice());
        }
    }.f;
    try out.appendSlice(a, &.{ 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 });

    // Type section: 5 types.
    var types: std.ArrayList(u8) = .empty;
    try types.append(a, 5);
    try types.appendSlice(a, &.{ 0x60, 1, vt_i32, 0 }); // warpTick
    try types.appendSlice(a, &.{ 0x60, 2, vt_i32, vt_i64, 0 }); // listAdd
    try types.appendSlice(a, &.{ 0x60, 1, vt_i64, 1, vt_f64 }); // valToNumber
    try types.appendSlice(a, &.{ 0x60, 1, vt_f64, 1, vt_i64 }); // numCanonical
    try types.appendSlice(a, &.{ 0x60, 0, 0 }); // proc
    try put(&out, a, &.{1});
    try putU(&out, a, types.items.len);
    try out.appendSlice(a, types.items);

    // Import section.
    var imports: std.ArrayList(u8) = .empty;
    try imports.append(a, 4);
    const imp = struct {
        fn f(list: *std.ArrayList(u8), alloc: Allocator, name: []const u8, ty: u8) !void {
            const e = encodeUleb128(name.len);
            try list.append(alloc, @intCast(e.bytes[0]));
            try list.appendSlice(alloc, name);
            try list.append(alloc, 0);
            try list.append(alloc, ty);
        }
    }.f;
    // Import entries are (module, name, kind, typeidx); imp() above writes
    // only (name, kind, payload), so prepend the "env" module string.
    imports.clearRetainingCapacity();
    try imports.append(a, 4);
    const imp_env = struct {
        fn f(list: *std.ArrayList(u8), alloc: Allocator, name: []const u8, ty: u8) !void {
            try list.append(alloc, 3);
            try list.appendSlice(alloc, "env");
            const e = encodeUleb128(name.len);
            try list.append(alloc, @intCast(e.bytes[0]));
            try list.appendSlice(alloc, name);
            try list.append(alloc, 0);
            try list.append(alloc, ty);
        }
    }.f;
    try imp_env(&imports, a, "warpTick", 0);
    try imp_env(&imports, a, "listAdd", 1);
    try imp_env(&imports, a, "valToNumber", 2);
    try imp_env(&imports, a, "numCanonical", 3);
    try out.append(a, 2);
    try putU(&out, a, imports.items.len);
    try out.appendSlice(a, imports.items);

    // Function section: one defined func of type 4.
    try put(&out, a, &.{ 3, 2, 1, 4 });
    // Memory section: one memory, min 1 page.
    try put(&out, a, &.{ 5, 3, 1, 0, 1 });
    // Export section: "proc" func 4, "memory" mem 0.
    var exports: std.ArrayList(u8) = .empty;
    try exports.append(a, 2);
    try imp(&exports, a, "proc", 0); // name + kind placeholder replaced below
    // imp appended kind 0 (func export) and type byte as index; fix index 4:
    exports.items[exports.items.len - 1] = 4;
    {
        const e = encodeUleb128("memory".len);
        try exports.append(a, e.bytes[0]);
        try exports.appendSlice(a, "memory");
        try exports.append(a, 2);
        try exports.append(a, 0);
    }
    try out.append(a, 7);
    try putU(&out, a, exports.items.len);
    try out.appendSlice(a, exports.items);

    // Code section.
    var func_body: std.ArrayList(u8) = .empty;
    // Locals vec (group consecutive equal types).
    var groups: std.ArrayList(u8) = .empty;
    var gi: usize = 0;
    var ngroups: usize = 0;
    while (gi < lowered.locals.len) {
        const t = lowered.locals[gi];
        var cnt: usize = 0;
        while (gi < lowered.locals.len and lowered.locals[gi] == t) : (gi += 1) cnt += 1;
        ngroups += 1;
        const ec = encodeUleb128(cnt);
        try groups.appendSlice(a, ec.slice());
        try groups.append(a, t);
    }
    try func_body.append(a, @intCast(ngroups));
    try func_body.appendSlice(a, groups.items);
    try func_body.appendSlice(a, lowered.body);
    try func_body.append(a, op_end);

    var code: std.ArrayList(u8) = .empty;
    try code.append(a, 1);
    const eblen = encodeUleb128(func_body.items.len);
    try code.appendSlice(a, eblen.slice());
    try code.appendSlice(a, func_body.items);
    try out.append(a, 10);
    try putU(&out, a, code.items.len);
    try out.appendSlice(a, code.items);

    return out.toOwnedSlice(a);
}

fn writeTestWasm(path: []const u8, bytes: []const u8) void {
    // Test-only helper (native test runs write the generated module out for
    // external validation); failures are ignored.
    var threaded = std.Io.Threaded.init_single_threaded;
    const io = threaded.io();
    var f = std.Io.Dir.createFileAbsolute(io, path, .{ .truncate = true }) catch return;
    defer f.close(io);
    f.writeStreamingAll(io, bytes) catch {};
}

test "magic division matches unsigned division" {
    const cases = [_]struct { d: u32, max: i64 }{
        .{ .d = 97, .max = 150007 },
        .{ .d = 10, .max = 1_000_000 },
        .{ .d = 1000000007, .max = 1000000102 },
        .{ .d = 3, .max = i32_max },
        .{ .d = 65535, .max = 2_000_000_000 },
    };
    for (cases) |c| {
        const m = computeMagicDivU32(c.d, c.max) orelse continue;
        var x: i64 = 0;
        const step: i64 = @max(1, @divTrunc(c.max, 997));
        while (x <= c.max) : (x += step) {
            const xu: u128 = @intCast(x);
            const q64: u64 = @truncate((xu * m.magic) >> @intCast(m.shift));
            const expected: u64 = @intCast(@divTrunc(x, @as(i64, c.d)));
            try std.testing.expectEqual(expected, q64);
        }
    }
    try std.testing.expect(computeMagicDivU32(1, 100) == null);
    try std.testing.expect(computeMagicDivU32(0, 100) == null);
}

test "range helpers and scratch mod / repeat trips" {
    try std.testing.expect(fitsI32Range(.{ .min = -5, .max = 5 }));
    try std.testing.expect(!fitsI32Range(.{ .min = 0, .max = 3000000000 }));
    try std.testing.expectEqual(@as(f64, 1), scratchModF64(10, 3));
    try std.testing.expectEqual(@as(f64, 2), scratchModF64(-10, 3));
    try std.testing.expect(std.math.isNan(scratchModF64(10, 0)));
    try std.testing.expectEqual(@as(i64, 5), repeatTripsFromF64(5.4));
    try std.testing.expectEqual(@as(i64, 0), repeatTripsFromF64(0.4));
    try std.testing.expectEqual(@as(i64, 0), repeatTripsFromF64(-3));
    try std.testing.expectEqual(@as(i64, 0), repeatTripsFromF64(3e10));
}

test "lowers warp arithmetic loop (i32 promotion, mod paths)" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var module = try buildArithModule(a, 50000);
    var ctx = testCtx();
    ctx.varBindings = &.{
        .{ .scratch_id = "vi", .name = "i", .ref = .{ .slot = 0, .isStage = true } },
        .{ .scratch_id = "vsum", .name = "sum", .ref = .{ .slot = 1, .isStage = true } },
    };
    const lowered = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse {
        std.debug.print("arith lowering returned null\n", .{});
        return error.TestUnexpectedResult;
    };
    // Both i and sum proven i32 vars + rem + few temps; body must contain
    // magic/single-subtract mod machinery (rem_u = 0x70 may or may not be
    // present; magic uses i64.mul 0x7e for mod 97 expectation).
    try std.testing.expect(containsBytes(lowered.body, &.{op_i64_mul}));
    try std.testing.expect(lowered.locals.len <= 10);
    const wasm = try buildTestModule(a, &lowered);
    writeTestWasm("/tmp/opencode/mir_lower_arith.wasm", wasm);
}

test "constant folding and dead pure elimination" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    // x = (2 + 3) * 4 ; dead = 9 + 10 (unused)
    const ops = try a.alloc(mir.OpNode, 6);
    ops[0] = try tNode(a, mir.Op.constF64(2), 0, Tf64, 2);
    ops[1] = try tNode(a, mir.Op.constF64(3), 1, Tf64, 2);
    ops[2] = try tNode(a, mir.Op.f64Add(0, 1), 2, Tf64, 8191);
    ops[3] = try tNode(a, mir.Op.constF64(4), 3, Tf64, 2);
    ops[4] = try tNode(a, mir.Op.f64Mul(2, 3), 4, Tf64, 8191);
    ops[5] = tVoid(mir.Op.varSetF64(0, 4));
    const vars = try a.alloc(mir.VarDecl, 1);
    vars[0] = .{ .id = 0, .scratch_id = "vx", .name = "x", .initial_number = 0 };
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = .{ .id = 0, .proccode = 0, .warp = true, .body = .{ .ops = ops } };
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{ .id = 0, .kind = .stage, .name = "Stage", .variables = vars, .procedures = procs };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    var module = mir.Module{ .name = "p", .strings = strings, .targets = targets };
    const ctx = MirLowerContext{
        .targetIndex = 0,
        .proccode = "bench",
        .isWarp = true,
        .stageVarBase = 1024,
        .listHeaderBase = 2048,
        .warpTickImportIdx = 0,
        .listAddFuncIdx = 1,
        .valToNumberFuncIdx = 2,
        .numCanonicalFuncIdx = 3,
        .varBindings = &.{.{ .scratch_id = "vx", .name = "x", .ref = .{ .slot = 0, .isStage = true } }},
    };
    const lowered = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse return error.TestUnexpectedResult;
    // (2+3)*4 folded to a single i32.const 20 (0x41 0x14), converted to f64
    // for the f64 variable store. Only the var local exists.
    try std.testing.expect(containsBytes(lowered.body, &.{ op_i32_const, 20 }));
    try std.testing.expectEqual(@as(usize, 1), lowered.locals.len);
    // x is written once with a proven i32-range value before any read, so
    // it is promoted to an i32 local (tier-1 promotion).
    try std.testing.expectEqual(@as(u8, vt_i32), lowered.locals[0]);
    _ = &module;

    // Dead pure op: result unused -> not emitted at all.
    const ops2 = try a.alloc(mir.OpNode, 4);
    ops2[0] = try tNode(a, mir.Op.constF64(9), 0, Tf64, 2);
    ops2[1] = try tNode(a, mir.Op.constF64(10), 1, Tf64, 2);
    ops2[2] = try tNode(a, mir.Op.f64Add(0, 1), 2, Tf64, 8191);
    ops2[3] = tVoid(mir.Op.varSetF64(0, 1));
    procs[0].body.ops = ops2;
    const lowered2 = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse return error.TestUnexpectedResult;
    try std.testing.expect(!containsBytes(lowered2.body, &.{ op_f64_const, 9, 0, 0, 0, 0, 0, 0, 0x22 }));
}

test "repeat zero trips eliminates loop body" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    const inner = try a.alloc(mir.OpNode, 2);
    inner[0] = try tNode(a, mir.Op.constF64(99), 2, Tf64, 2);
    inner[1] = tVoid(mir.Op.varSetF64(0, 2));
    const inner_region = try tRegion(a, inner);
    const ops = try a.alloc(mir.OpNode, 3);
    ops[0] = try tNode(a, mir.Op.constF64(0), 0, Tf64, 8);
    ops[1] = try tNode(a, mir.Op.constF64(0), 1, Tf64, 8);
    ops[2] = tVoid(mir.Op.ctrlRepeat(1, &.{}, inner_region));
    const vars = try a.alloc(mir.VarDecl, 1);
    vars[0] = .{ .id = 0, .scratch_id = "vx", .name = "x", .initial_number = 0 };
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = .{ .id = 0, .proccode = 0, .warp = true, .body = .{ .ops = ops } };
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{ .id = 0, .kind = .stage, .name = "Stage", .variables = vars, .procedures = procs };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    var module = mir.Module{ .name = "p", .strings = strings, .targets = targets };
    const ctx = MirLowerContext{
        .targetIndex = 0,
        .proccode = "bench",
        .isWarp = true,
        .stageVarBase = 1024,
        .listHeaderBase = 2048,
        .warpTickImportIdx = 0,
        .listAddFuncIdx = 1,
        .valToNumberFuncIdx = 2,
        .numCanonicalFuncIdx = 3,
        .varBindings = &.{.{ .scratch_id = "vx", .name = "x", .ref = .{ .slot = 0, .isStage = true } }},
    };
    const lowered = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse return error.TestUnexpectedResult;
    const f99 = encodeF64Bytes(99);
    try std.testing.expect(!containsBytes(lowered.body, &f99));
    try std.testing.expect(!containsBytes(lowered.body, &.{ op_loop, vt_void }));
}

test "lowers list push/get warp procedure" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    // delete_all arr; i=1; sum=0; repeat(1000){ push(arr, i*2+1); sum += arr[i]; i+=1 }
    const loop_ops = try a.alloc(mir.OpNode, 11);
    loop_ops[0] = try tNode(a, mir.Op.varGetF64(0), 3, Tf64, 8191);
    loop_ops[1] = try tNode(a, mir.Op.constF64(2), 4, Tf64, 2);
    loop_ops[2] = try tNode(a, mir.Op.f64Mul(3, 4), 5, Tf64, 8191);
    loop_ops[3] = try tNode(a, mir.Op.constF64(1), 6, Tf64, 2);
    loop_ops[4] = try tNode(a, mir.Op.f64Add(5, 6), 7, Tf64, 8191);
    loop_ops[5] = tVoid(mir.Op.listPush(0, 7));
    loop_ops[6] = try tNode(a, mir.Op.varGetF64(0), 8, Tf64, 8191);
    loop_ops[7] = try tNode(a, mir.Op.listGet(0, 8), 9, TAny, 8191);
    loop_ops[8] = try tNode(a, mir.Op.varGetF64(1), 10, Tf64, 8191);
    loop_ops[9] = try tNode(a, mir.Op.scAdd(10, 9), 11, TAny, 8191);
    loop_ops[10] = tVoid(mir.Op.varSet(1, 11));
    // i += 1 appended (second alloc splice like arith fixture)
    const full = try a.alloc(mir.OpNode, 14);
    @memcpy(full[0..11], loop_ops);
    full[11] = try tNode(a, mir.Op.varGetF64(0), 12, Tf64, 8191);
    full[12] = try tNode(a, mir.Op.f64Add(12, 6), 13, Tf64, 8191);
    full[13] = tVoid(mir.Op.varSetF64(0, 13));
    const loop_region = try tRegion(a, full);

    const ops = try a.alloc(mir.OpNode, 7);
    ops[0] = tVoid(mir.Op.listDeleteAll(0));
    ops[1] = try tNode(a, mir.Op.constF64(1), 0, Tf64, 2);
    ops[2] = tVoid(mir.Op.varSetF64(0, 0));
    ops[3] = try tNode(a, mir.Op.constF64(0), 1, Tf64, 8);
    ops[4] = tVoid(mir.Op.varSetF64(1, 1));
    ops[5] = try tNode(a, mir.Op.constF64(1000), 2, Tf64, 2);
    ops[6] = tVoid(mir.Op.ctrlRepeat(2, &.{}, loop_region));

    const vars = try a.alloc(mir.VarDecl, 2);
    vars[0] = .{ .id = 0, .scratch_id = "vi", .name = "i", .initial_number = 0 };
    vars[1] = .{ .id = 1, .scratch_id = "vsum", .name = "sum", .initial_number = 0 };
    const lists = try a.alloc(mir.ListDecl, 1);
    lists[0] = .{ .id = 0, .scratch_id = "larr", .name = "arr" };
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = .{ .id = 0, .proccode = 0, .warp = true, .body = .{ .ops = ops } };
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{
        .id = 0,
        .kind = .stage,
        .name = "Stage",
        .variables = vars,
        .lists = lists,
        .procedures = procs,
    };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    var module = mir.Module{ .name = "p", .strings = strings, .targets = targets };
    const ctx = MirLowerContext{
        .targetIndex = 0,
        .proccode = "bench",
        .isWarp = true,
        .stageVarBase = 1024,
        .listHeaderBase = 2048,
        .warpTickImportIdx = 0,
        .listAddFuncIdx = 1,
        .valToNumberFuncIdx = 2,
        .numCanonicalFuncIdx = 3,
        .varBindings = &.{
            .{ .scratch_id = "vi", .name = "i", .ref = .{ .slot = 0, .isStage = true } },
            .{ .scratch_id = "vsum", .name = "sum", .ref = .{ .slot = 1, .isStage = true } },
        },
        .listBindings = &.{.{ .scratch_id = "larr", .name = "arr", .ref = .{ .slot = 0, .numericOnly = false } }},
    };
    const lowered = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse return error.TestUnexpectedResult;
    const wasm = try buildTestModule(a, &lowered);
    writeTestWasm("/tmp/opencode/mir_lower_list.wasm", wasm);
    _ = &module;
}

test "fractional entry value preserved (read before write)" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    // y = x; x = 5  (x starts at 1.5 in the harness memory)
    const ops = try a.alloc(mir.OpNode, 4);
    ops[0] = try tNode(a, mir.Op.varGetF64(0), 0, Tf64, 8191);
    ops[1] = tVoid(mir.Op.varSetF64(1, 0));
    ops[2] = try tNode(a, mir.Op.constF64(5), 1, Tf64, 2);
    ops[3] = tVoid(mir.Op.varSetF64(0, 1));
    const vars = try a.alloc(mir.VarDecl, 2);
    vars[0] = .{ .id = 0, .scratch_id = "vx", .name = "x", .initial_number = 1.5 };
    vars[1] = .{ .id = 1, .scratch_id = "vy", .name = "y", .initial_number = 0 };
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = .{ .id = 0, .proccode = 0, .warp = true, .body = .{ .ops = ops } };
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{ .id = 0, .kind = .stage, .name = "Stage", .variables = vars, .procedures = procs };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    var module = mir.Module{ .name = "p", .strings = strings, .targets = targets };
    const ctx = MirLowerContext{
        .targetIndex = 0,
        .proccode = "bench",
        .isWarp = true,
        .stageVarBase = 1024,
        .listHeaderBase = 2048,
        .warpTickImportIdx = 0,
        .listAddFuncIdx = 1,
        .valToNumberFuncIdx = 2,
        .numCanonicalFuncIdx = 3,
        .varBindings = &.{
            .{ .scratch_id = "vx", .name = "x", .ref = .{ .slot = 0, .isStage = true } },
            .{ .scratch_id = "vy", .name = "y", .ref = .{ .slot = 1, .isStage = true } },
        },
    };
    const lowered = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse return error.TestUnexpectedResult;
    // x is read before any write, so it must be an f64 local loaded at entry
    // (i64.load of the stage slot appears in the body).
    try std.testing.expect(containsBytes(lowered.body, &.{ op_i64_load, 3, 0 }));
    const wasm = try buildTestModule(a, &lowered);
    writeTestWasm("/tmp/opencode/mir_lower_frac.wasm", wasm);
    _ = &module;
}

test "dense numeric list_get lowers to i32 result" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    // x = arr[1] with dense-numeric facts -> i32 result via trunc_sat.
    const ops = try a.alloc(mir.OpNode, 3);
    ops[0] = try tNode(a, mir.Op.constF64(1), 0, Tf64, 2);
    ops[1] = try tNode(a, mir.Op.listGet(0, 0), 1, TAny, 8191);
    ops[2] = tVoid(mir.Op.varSet(0, 1));
    const vars = try a.alloc(mir.VarDecl, 1);
    vars[0] = .{ .id = 0, .scratch_id = "vx", .name = "x", .initial_number = 0 };
    const lists = try a.alloc(mir.ListDecl, 1);
    lists[0] = .{
        .id = 0,
        .scratch_id = "larr",
        .name = "arr",
        .facts = .{
            .elem_mask = mir.TypeMask.NUMBER_INT,
            .elem_int_range = .{ .min = 0, .max = 1000 },
            .dense_numeric = true,
        },
    };
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = .{ .id = 0, .proccode = 0, .warp = true, .body = .{ .ops = ops } };
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{
        .id = 0,
        .kind = .stage,
        .name = "Stage",
        .variables = vars,
        .lists = lists,
        .procedures = procs,
    };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    var module = mir.Module{ .name = "p", .strings = strings, .targets = targets };
    const ctx = MirLowerContext{
        .targetIndex = 0,
        .proccode = "bench",
        .isWarp = true,
        .stageVarBase = 1024,
        .listHeaderBase = 2048,
        .warpTickImportIdx = 0,
        .listAddFuncIdx = 1,
        .valToNumberFuncIdx = 2,
        .numCanonicalFuncIdx = 3,
        .varBindings = &.{.{ .scratch_id = "vx", .name = "x", .ref = .{ .slot = 0, .isStage = true } }},
        // Binding does not claim numericOnly: the dense_numeric facts alone
        // must select the direct f64.load element path.
        .listBindings = &.{.{ .scratch_id = "larr", .name = "arr", .ref = .{ .slot = 0, .numericOnly = false } }},
    };
    const lowered = (try tryLowerMirDirectProcedure(a, &module, &ctx)) orelse return error.TestUnexpectedResult;
    // trunc_sat_f64_s (0xFC 0x02) converts the f64 element to the i32 result.
    try std.testing.expect(containsBytes(lowered.body, &.{ op_trunc_sat_prefix, op_trunc_sat_f64_s }));
    try std.testing.expect(containsBytes(lowered.body, &.{ op_f64_load, 3, 0 }));
    try std.testing.expect(!containsBytes(lowered.body, &.{ op_i64_load, 3, 0 }));
    const wasm = try buildTestModule(a, &lowered);
    writeTestWasm("/tmp/opencode/mir_lower_dense.wasm", wasm);
    _ = &module;
}

test "unsupported op falls back to null" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    const ops = try a.alloc(mir.OpNode, 1);
    ops[0] = try tNode(a, mir.Op.constStr(0), 0, .str, 0x0e00);
    const procs = try a.alloc(mir.Procedure, 1);
    procs[0] = .{ .id = 0, .proccode = 0, .warp = true, .body = .{ .ops = ops } };
    const targets = try a.alloc(mir.Target, 1);
    targets[0] = .{ .id = 0, .kind = .stage, .name = "Stage", .procedures = procs };
    const strings = try a.alloc([]const u8, 1);
    strings[0] = "bench";
    var module = mir.Module{ .name = "p", .strings = strings, .targets = targets };
    const ctx = testCtx();
    const lowered = try tryLowerMirDirectProcedure(a, &module, &ctx);
    try std.testing.expect(lowered == null);
}
