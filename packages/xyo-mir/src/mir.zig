//! xyo-mir: structured SSA IR model (Schema v2), ported from C++
//! `packages/xyo-mir/include/xyo_mir/mir.hpp` + `src/mir.cpp`.
//!
//! Schema (matching the other modules in this package that consume mir.zig):
//! flat `Op` with snake_case `OpKind` tags and payload fields, child regions
//! as `*Region` (`body`, `then_region`, `else_region: ?*Region`,
//! `cond_region`, `body_region`), `Region { params, ops }`, snake_case field
//! names throughout (`var_id`, `f64_value`, `init_args`, `return_value`,
//! `schema_version`, `scratch_id`, `return_type`, ...).
//!
//! Sibling APIs assumed:
//! - `types.zig`: `ValType`, `TypeMask { bits: u16 }`,
//!   `EffectMask { bits: u16 }`, `IntRange { min, max }`,
//!   `VarFacts { type_mask, int_range, is_cloud, is_monitored_slider }`,
//!   `ListFacts { elem_mask, elem_int_range, fixed_length, dense_numeric }`,
//!   `valTypeName(ValType) []const u8`, `valTypeFromName([]const u8) ?ValType`.
//! - `host_ops.zig`: `HostOp`, `hostOpEffects`, `hostOpSerdeName`,
//!   `hostOpFromName`, `hostOpResultType`, ... (mirroring the C++ header;
//!   re-exported below because consumers call e.g. `mir.hostOpResultType`).
//! - `json.zig`: `JsonValue` DOM (re-exported; module (de)serialization uses
//!   it instead of a local copy).
//!
//! Ownership: slices stored by `Op` factories are borrowed (the caller
//! transfers the backing array); decoded arrays are allocator-owned;
//! `*Region` children point at caller-owned regions (factories take them
//! directly, mirroring the C++ `Box<Region>`). The default region fields
//! point at the shared `empty_region` singleton — treat it as read-only.
//! Strings inside decoded modules are borrowed from the source `JsonValue`.

const std = @import("std");
const Allocator = std.mem.Allocator;

pub const types = @import("types.zig");
pub const host_ops = @import("host_ops.zig");
pub const json = @import("json.zig");

pub const ValType = types.ValType;
pub const TypeMask = types.TypeMask;
pub const EffectMask = types.EffectMask;
pub const IntRange = types.IntRange;
pub const VarFacts = types.VarFacts;
pub const ListFacts = types.ListFacts;
pub const HostOp = host_ops.HostOp;
pub const JsonValue = json.JsonValue;

pub const hostOpName = host_ops.hostOpName;
pub const hostOpSerdeName = host_ops.hostOpSerdeName;
pub const hostOpFromName = host_ops.hostOpFromName;
pub const hostOpResultType = host_ops.hostOpResultType;
pub const hostOpMayYield = host_ops.hostOpMayYield;
pub const hostOpEffects = host_ops.hostOpEffects;
pub const allHostOps = host_ops.allHostOps;

// ---------- IDs ----------

pub const ValueId = u32;
pub const VarId = u32;
pub const ListId = u32;
pub const ProcId = u32;
pub const StrId = u32;
pub const StringId = u32;
pub const BroadcastId = u32;

// ---------- enums with serde names ----------

pub const VariableScope = enum {
    global,
    sprite,
    pub const local = VariableScope.sprite;
};

pub fn variableScopeName(s: VariableScope) []const u8 {
    return switch (s) {
        .global => "global",
        .sprite => "sprite",
    };
}

pub fn variableScopeFromName(s: []const u8) ?VariableScope {
    if (std.mem.eql(u8, s, "global")) return .global;
    if (std.mem.eql(u8, s, "sprite") or std.mem.eql(u8, s, "local")) return .sprite;
    return null;
}

pub const TargetKind = enum { stage, sprite };

pub fn targetKindName(k: TargetKind) []const u8 {
    return switch (k) {
        .stage => "stage",
        .sprite => "sprite",
    };
}

pub fn targetKindFromName(s: []const u8) ?TargetKind {
    if (std.mem.eql(u8, s, "stage")) return .stage;
    if (std.mem.eql(u8, s, "sprite")) return .sprite;
    return null;
}

pub const StopKind = enum { this_script, other_scripts_in_sprite, all, delete_clone };

pub fn stopKindName(k: StopKind) []const u8 {
    return switch (k) {
        .this_script => "this_script",
        .other_scripts_in_sprite => "other_scripts_in_sprite",
        .all => "all",
        .delete_clone => "delete_clone",
    };
}

pub fn stopKindFromName(s: []const u8) ?StopKind {
    if (std.mem.eql(u8, s, "this_script")) return .this_script;
    if (std.mem.eql(u8, s, "other_scripts_in_sprite")) return .other_scripts_in_sprite;
    if (std.mem.eql(u8, s, "all")) return .all;
    if (std.mem.eql(u8, s, "delete_clone")) return .delete_clone;
    return null;
}

pub const ListBinOp = enum { add, sub, mul, div };

pub fn listBinOpName(op: ListBinOp) []const u8 {
    return switch (op) {
        .add => "add",
        .sub => "sub",
        .mul => "mul",
        .div => "div",
    };
}

pub fn listBinOpFromName(s: []const u8) ?ListBinOp {
    if (std.mem.eql(u8, s, "add")) return .add;
    if (std.mem.eql(u8, s, "sub")) return .sub;
    if (std.mem.eql(u8, s, "mul")) return .mul;
    if (std.mem.eql(u8, s, "div")) return .div;
    return null;
}

pub const PollOp = enum { wait_secs, glide, broadcast_and_wait, ask_and_wait, play_sound_until_done };

pub fn pollOpName(op: PollOp) []const u8 {
    return switch (op) {
        .wait_secs => "wait_secs",
        .glide => "glide",
        .broadcast_and_wait => "broadcast_and_wait",
        .ask_and_wait => "ask_and_wait",
        .play_sound_until_done => "play_sound_until_done",
    };
}

pub fn pollOpFromName(s: []const u8) ?PollOp {
    if (std.mem.eql(u8, s, "wait_secs")) return .wait_secs;
    if (std.mem.eql(u8, s, "glide")) return .glide;
    if (std.mem.eql(u8, s, "broadcast_and_wait")) return .broadcast_and_wait;
    if (std.mem.eql(u8, s, "ask_and_wait")) return .ask_and_wait;
    if (std.mem.eql(u8, s, "play_sound_until_done")) return .play_sound_until_done;
    return null;
}

/// Hat kind (tagged: `{"kind": ..., "value": ...}` in serde).
pub const HatKind = struct {
    pub const Kind = enum {
        green_flag,
        key_pressed,
        sprite_clicked,
        stage_clicked,
        backdrop_switch,
        broadcast,
        when_greater_than,
        clone_start,
        unknown,
    };

    kind: Kind = .green_flag,
    value: []const u8 = "",

    pub fn green_flag() HatKind {
        return .{};
    }
    pub fn key_pressed(v: []const u8) HatKind {
        return .{ .kind = .key_pressed, .value = v };
    }
    pub fn sprite_clicked() HatKind {
        return .{ .kind = .sprite_clicked };
    }
    pub fn stage_clicked() HatKind {
        return .{ .kind = .stage_clicked };
    }
    pub fn backdrop_switch(v: []const u8) HatKind {
        return .{ .kind = .backdrop_switch, .value = v };
    }
    pub fn broadcast(v: []const u8) HatKind {
        return .{ .kind = .broadcast, .value = v };
    }
    pub fn when_greater_than(v: []const u8) HatKind {
        return .{ .kind = .when_greater_than, .value = v };
    }
    pub fn clone_start() HatKind {
        return .{ .kind = .clone_start };
    }
    pub fn unknown(v: []const u8) HatKind {
        return .{ .kind = .unknown, .value = v };
    }

    pub fn hasValue(self: HatKind) bool {
        return switch (self.kind) {
            .key_pressed, .backdrop_switch, .broadcast, .when_greater_than, .unknown => true,
            else => false,
        };
    }
    pub fn kindName(self: HatKind) []const u8 {
        return hatKindName(self.kind);
    }
    pub fn eql(self: HatKind, other: HatKind) bool {
        return self.kind == other.kind and std.mem.eql(u8, self.value, other.value);
    }
};

pub fn hatKindName(k: HatKind.Kind) []const u8 {
    return switch (k) {
        .green_flag => "green_flag",
        .key_pressed => "key_pressed",
        .sprite_clicked => "sprite_clicked",
        .stage_clicked => "stage_clicked",
        .backdrop_switch => "backdrop_switch",
        .broadcast => "broadcast",
        .when_greater_than => "when_greater_than",
        .clone_start => "clone_start",
        .unknown => "unknown",
    };
}

pub fn hatKindFromName(s: []const u8) ?HatKind.Kind {
    if (std.mem.eql(u8, s, "green_flag")) return .green_flag;
    if (std.mem.eql(u8, s, "key_pressed")) return .key_pressed;
    if (std.mem.eql(u8, s, "sprite_clicked")) return .sprite_clicked;
    if (std.mem.eql(u8, s, "stage_clicked")) return .stage_clicked;
    if (std.mem.eql(u8, s, "backdrop_switch")) return .backdrop_switch;
    if (std.mem.eql(u8, s, "broadcast")) return .broadcast;
    if (std.mem.eql(u8, s, "when_greater_than")) return .when_greater_than;
    if (std.mem.eql(u8, s, "clone_start")) return .clone_start;
    if (std.mem.eql(u8, s, "unknown")) return .unknown;
    return null;
}

/// Scheduler yield kind. Serde: bare string, except `wait_poll` which is
/// externally tagged `{"wait_poll": <poll>}`.
pub const YieldKind = struct {
    pub const Kind = enum { loop, warp_check, tick, recursive_call, wait_poll };

    kind: Kind = .loop,
    poll: PollOp = .wait_secs,

    pub fn loop() YieldKind {
        return .{};
    }
    pub fn warp_check() YieldKind {
        return .{ .kind = .warp_check };
    }
    pub fn tick() YieldKind {
        return .{ .kind = .tick };
    }
    pub fn recursive_call() YieldKind {
        return .{ .kind = .recursive_call };
    }
    pub fn wait_poll(p: PollOp) YieldKind {
        return .{ .kind = .wait_poll, .poll = p };
    }

    pub fn kindName(self: YieldKind) []const u8 {
        return yieldKindName(self.kind);
    }
    pub fn eql(self: YieldKind, other: YieldKind) bool {
        return self.kind == other.kind and self.poll == other.poll;
    }
};

pub fn yieldKindName(k: YieldKind.Kind) []const u8 {
    return switch (k) {
        .loop => "loop",
        .warp_check => "warp_check",
        .tick => "tick",
        .recursive_call => "recursive_call",
        .wait_poll => "wait_poll",
    };
}

// ---------- Op kinds (89) ----------

pub const OpKind = enum {
    const_f64,
    const_i64,
    const_bool,
    const_str,
    cast_to_num,
    cast_to_num_or_nan,
    cast_to_bool,
    cast_to_str,
    cast_box,
    sc_add,
    sc_sub,
    sc_mul,
    sc_div,
    sc_mod,
    sc_eq,
    sc_lt,
    sc_gt,
    sc_join,
    sc_letter_of,
    sc_str_len,
    sc_str_contains,
    sc_random,
    f64_add,
    f64_sub,
    f64_mul,
    f64_div,
    f64_mod,
    f64_neg,
    f64_abs,
    f64_floor,
    f64_ceil,
    f64_round,
    f64_sqrt,
    f64_sin,
    f64_cos,
    f64_tan,
    f64_asin,
    f64_acos,
    f64_atan,
    f64_ln,
    f64_log10,
    f64_exp,
    f64_pow10,
    f64_eq,
    f64_lt,
    f64_gt,
    i64_add,
    i64_sub,
    i64_mul,
    i64_eq,
    i64_lt,
    i64_gt,
    i64_to_f64,
    f64_to_i64,
    bool_not,
    bool_and,
    bool_or,
    var_get,
    var_set,
    var_get_f64,
    var_set_f64,
    list_get,
    list_get_f64,
    list_replace,
    list_replace_f64,
    list_push,
    list_insert,
    list_delete,
    list_delete_all,
    list_len,
    list_index_of,
    list_contains,
    list_contents,
    list_zip,
    list_map_scalar,
    ctrl_if,
    ctrl_repeat,
    ctrl_for_each,
    ctrl_while,
    ctrl_forever,
    ctrl_yield_values,
    ctrl_continue,
    ctrl_call,
    ctrl_return,
    ctrl_stop,
    yield,
    host,
    ext_call,
    host_call,
};

pub const kOpKindCount: u32 = 89;

/// serde snake_case names, parallel to `OpKind` (order must match exactly;
/// for snake_case tags this equals `@tagName`).
pub const op_kind_serde_names: [89][]const u8 = .{
    "const_f64",         "const_i64",          "const_bool",      "const_str",
    "cast_to_num",       "cast_to_num_or_nan", "cast_to_bool",    "cast_to_str",
    "cast_box",          "sc_add",             "sc_sub",          "sc_mul",
    "sc_div",            "sc_mod",             "sc_eq",           "sc_lt",
    "sc_gt",             "sc_join",            "sc_letter_of",    "sc_str_len",
    "sc_str_contains",   "sc_random",          "f64_add",         "f64_sub",
    "f64_mul",           "f64_div",            "f64_mod",         "f64_neg",
    "f64_abs",           "f64_floor",          "f64_ceil",        "f64_round",
    "f64_sqrt",          "f64_sin",            "f64_cos",         "f64_tan",
    "f64_asin",          "f64_acos",           "f64_atan",        "f64_ln",
    "f64_log10",         "f64_exp",            "f64_pow10",       "f64_eq",
    "f64_lt",            "f64_gt",             "i64_add",         "i64_sub",
    "i64_mul",           "i64_eq",             "i64_lt",          "i64_gt",
    "i64_to_f64",        "f64_to_i64",         "bool_not",        "bool_and",
    "bool_or",           "var_get",            "var_set",         "var_get_f64",
    "var_set_f64",       "list_get",           "list_get_f64",    "list_replace",
    "list_replace_f64",  "list_push",          "list_insert",     "list_delete",
    "list_delete_all",   "list_len",           "list_index_of",   "list_contains",
    "list_contents",     "list_zip",           "list_map_scalar", "ctrl_if",
    "ctrl_repeat",       "ctrl_for_each",      "ctrl_while",      "ctrl_forever",
    "ctrl_yield_values", "ctrl_continue",      "ctrl_call",       "ctrl_return",
    "ctrl_stop",         "yield",              "host",            "ext_call",
    "host_call",
};

pub fn opKindSerdeName(kind: OpKind) []const u8 {
    return op_kind_serde_names[@intFromEnum(kind)];
}

pub fn opKindFromSerdeName(name: []const u8) ?OpKind {
    for (op_kind_serde_names, 0..) |n, i| {
        if (std.mem.eql(u8, name, n)) return @enumFromInt(i);
    }
    return null;
}

// ---------- SourceRef ----------

pub const SourceRef = struct {
    target: []const u8 = "",
    block_id: []const u8 = "",
    opcode: []const u8 = "",

    pub fn eql(self: SourceRef, other: SourceRef) bool {
        return std.mem.eql(u8, self.target, other.target) and
            std.mem.eql(u8, self.block_id, other.block_id) and
            std.mem.eql(u8, self.opcode, other.opcode);
    }
};
pub const SourceSpan = SourceRef;

// ---------- Region / OpNode (declared before Op for the singleton) ----------

/// Shared empty region used as the default child-region pointer. Read-only.
pub var empty_region: Region = .{};

pub const BlockParam = struct {
    id: ValueId = 0,
    ty: ValType = types.valTypeFromName("any") orelse unreachable,
    mask: TypeMask = .{},

    pub fn eql(self: BlockParam, other: BlockParam) bool {
        return self.id == other.id and self.ty == other.ty and self.mask.bits == other.mask.bits;
    }
};

pub const OpResult = struct {
    id: ValueId = 0,
    ty: ValType = types.valTypeFromName("any") orelse unreachable,
    mask: TypeMask = .{},

    pub fn eql(self: OpResult, other: OpResult) bool {
        return self.id == other.id and self.ty == other.ty and self.mask.bits == other.mask.bits;
    }
};

pub const Region = struct {
    params: []BlockParam = &.{},
    ops: []OpNode = &.{},

    pub fn clone(self: *const Region, allocator: Allocator) Allocator.Error!Region {
        const params = try allocator.dupe(BlockParam, self.params);
        const ops = try allocator.alloc(OpNode, self.ops.len);
        errdefer allocator.free(ops);
        for (self.ops, 0..) |*n, i| ops[i] = try n.clone(allocator);
        return .{ .params = params, .ops = ops };
    }

    pub fn eql(self: *const Region, other: *const Region) bool {
        if (self.params.len != other.params.len) return false;
        for (self.params, other.params) |x, y| {
            if (!x.eql(y)) return false;
        }
        if (self.ops.len != other.ops.len) return false;
        for (self.ops, other.ops) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        return true;
    }
};

pub const OpNode = struct {
    op: Op = .{},
    results: []OpResult = &.{},
    effects: EffectMask = .{},
    source: ?SourceRef = null,

    pub fn make(o: Op, res: []OpResult) OpNode {
        return .{ .op = o, .results = res, .effects = o.defaultEffects() };
    }
    pub fn single(allocator: Allocator, o: Op, id: ValueId, ty: ValType, mask: TypeMask) !OpNode {
        const res = try allocator.alloc(OpResult, 1);
        res[0] = .{ .id = id, .ty = ty, .mask = mask };
        return make(o, res);
    }
    pub fn makeVoid(o: Op) OpNode {
        return make(o, &.{});
    }
    pub fn voidNode(o: Op) OpNode {
        return makeVoid(o);
    }

    pub fn withSource(self: OpNode, src: ?SourceRef) OpNode {
        var copy = self;
        copy.source = src;
        return copy;
    }

    pub fn clone(self: *const OpNode, allocator: Allocator) Allocator.Error!OpNode {
        var out = self.*;
        out.op = try self.op.clone(allocator);
        out.results = try allocator.dupe(OpResult, self.results);
        if (self.source) |s| {
            out.source = .{
                .target = try allocator.dupe(u8, s.target),
                .block_id = try allocator.dupe(u8, s.block_id),
                .opcode = try allocator.dupe(u8, s.opcode),
            };
        }
        return out;
    }

    pub fn eql(self: *const OpNode, other: *const OpNode) bool {
        if (!self.op.eql(&other.op)) return false;
        if (self.results.len != other.results.len) return false;
        for (self.results, other.results) |x, y| {
            if (!x.eql(y)) return false;
        }
        if (self.effects.bits != other.effects.bits) return false;
        if ((self.source == null) != (other.source == null)) return false;
        if (self.source) |s| {
            if (!s.eql(other.source.?)) return false;
        }
        return true;
    }
};

/// C++ `Box<Region>` remnant: regions are caller-owned `*Region` in Zig.
pub const BoxRegion = Region;
pub fn cloneRegion(allocator: Allocator, region: *const Region) Allocator.Error!Region {
    return region.clone(allocator);
}

// ---------- Op ----------

pub const StrPair = struct { first: StrId, second: StrId };

/// Tagged flat SSA op: `kind` + dedicated payload fields (unused fields stay
/// at their defaults). Nested regions are `*Region` (see file header).
pub const Op = struct {
    pub const Kind = OpKind;

    kind: OpKind = .const_f64,

    // constant payloads
    f64_value: f64 = 0.0,
    i64_value: i64 = 0,
    bool_value: bool = false,
    str_value: StrId = 0,

    // generic operands (unary: a; binary: a, b)
    a: ValueId = 0,
    b: ValueId = 0,

    // variable / list named fields; C++ `var` is spelled `var_id` in Zig
    var_id: VarId = 0,
    value: ValueId = 0,
    list: ListId = 0,
    index: ValueId = 0,
    item: ValueId = 0,

    // list_zip / list_map_scalar
    dst: ListId = 0,
    lhs: ListId = 0,
    rhs: ListId = 0,
    src: ListId = 0,
    list_bin_op: ListBinOp = .add,
    len: ValueId = 0,
    scalar: ValueId = 0,

    // control
    cond: ValueId = 0,
    count: ValueId = 0,
    init_args: []ValueId = &.{},
    body: *Region = &empty_region,
    then_region: *Region = &empty_region,
    else_region: ?*Region = null,
    cond_region: *Region = &empty_region,
    body_region: *Region = &empty_region,
    values: []ValueId = &.{},
    proc_id: ProcId = 0,
    args: []ValueId = &.{},
    return_value: ?ValueId = null,
    stop_kind: StopKind = .this_script,
    yield_kind: YieldKind = .{},

    // host / ext_call / host_call
    host_op: HostOp = .MotionMoveSteps,
    opcode: StrId = 0,
    name_id: StrId = 0,
    fields: []StrPair = &.{},

    // --- factories ---
    pub fn unary(k: OpKind, x: ValueId) Op {
        return .{ .kind = k, .a = x };
    }
    pub fn binary(k: OpKind, x: ValueId, y: ValueId) Op {
        return .{ .kind = k, .a = x, .b = y };
    }

    pub fn constF64(v: f64) Op {
        return .{ .kind = .const_f64, .f64_value = v };
    }
    pub fn constI64(v: i64) Op {
        return .{ .kind = .const_i64, .i64_value = v };
    }
    pub fn constBool(v: bool) Op {
        return .{ .kind = .const_bool, .bool_value = v };
    }
    pub fn constStr(v: StrId) Op {
        return .{ .kind = .const_str, .str_value = v };
    }

    pub fn castToNum(x: ValueId) Op {
        return unary(.cast_to_num, x);
    }
    pub fn castToNumOrNan(x: ValueId) Op {
        return unary(.cast_to_num_or_nan, x);
    }
    pub fn castToBool(x: ValueId) Op {
        return unary(.cast_to_bool, x);
    }
    pub fn castToStr(x: ValueId) Op {
        return unary(.cast_to_str, x);
    }
    pub fn castBox(x: ValueId) Op {
        return unary(.cast_box, x);
    }

    pub fn scAdd(x: ValueId, y: ValueId) Op {
        return binary(.sc_add, x, y);
    }
    pub fn scSub(x: ValueId, y: ValueId) Op {
        return binary(.sc_sub, x, y);
    }
    pub fn scMul(x: ValueId, y: ValueId) Op {
        return binary(.sc_mul, x, y);
    }
    pub fn scDiv(x: ValueId, y: ValueId) Op {
        return binary(.sc_div, x, y);
    }
    pub fn scMod(x: ValueId, y: ValueId) Op {
        return binary(.sc_mod, x, y);
    }
    pub fn scEq(x: ValueId, y: ValueId) Op {
        return binary(.sc_eq, x, y);
    }
    pub fn scLt(x: ValueId, y: ValueId) Op {
        return binary(.sc_lt, x, y);
    }
    pub fn scGt(x: ValueId, y: ValueId) Op {
        return binary(.sc_gt, x, y);
    }
    pub fn scJoin(x: ValueId, y: ValueId) Op {
        return binary(.sc_join, x, y);
    }
    pub fn scLetterOf(x: ValueId, y: ValueId) Op {
        return binary(.sc_letter_of, x, y);
    }
    pub fn scStrLen(x: ValueId) Op {
        return unary(.sc_str_len, x);
    }
    pub fn scStrContains(x: ValueId, y: ValueId) Op {
        return binary(.sc_str_contains, x, y);
    }
    pub fn scRandom(x: ValueId, y: ValueId) Op {
        return binary(.sc_random, x, y);
    }

    pub fn f64Add(x: ValueId, y: ValueId) Op {
        return binary(.f64_add, x, y);
    }
    pub fn f64Sub(x: ValueId, y: ValueId) Op {
        return binary(.f64_sub, x, y);
    }
    pub fn f64Mul(x: ValueId, y: ValueId) Op {
        return binary(.f64_mul, x, y);
    }
    pub fn f64Div(x: ValueId, y: ValueId) Op {
        return binary(.f64_div, x, y);
    }
    pub fn f64Mod(x: ValueId, y: ValueId) Op {
        return binary(.f64_mod, x, y);
    }
    pub fn f64Neg(x: ValueId) Op {
        return unary(.f64_neg, x);
    }
    pub fn f64Abs(x: ValueId) Op {
        return unary(.f64_abs, x);
    }
    pub fn f64Floor(x: ValueId) Op {
        return unary(.f64_floor, x);
    }
    pub fn f64Ceil(x: ValueId) Op {
        return unary(.f64_ceil, x);
    }
    pub fn f64Round(x: ValueId) Op {
        return unary(.f64_round, x);
    }
    pub fn f64Sqrt(x: ValueId) Op {
        return unary(.f64_sqrt, x);
    }
    pub fn f64Sin(x: ValueId) Op {
        return unary(.f64_sin, x);
    }
    pub fn f64Cos(x: ValueId) Op {
        return unary(.f64_cos, x);
    }
    pub fn f64Tan(x: ValueId) Op {
        return unary(.f64_tan, x);
    }
    pub fn f64Asin(x: ValueId) Op {
        return unary(.f64_asin, x);
    }
    pub fn f64Acos(x: ValueId) Op {
        return unary(.f64_acos, x);
    }
    pub fn f64Atan(x: ValueId) Op {
        return unary(.f64_atan, x);
    }
    pub fn f64Ln(x: ValueId) Op {
        return unary(.f64_ln, x);
    }
    pub fn f64Log10(x: ValueId) Op {
        return unary(.f64_log10, x);
    }
    pub fn f64Exp(x: ValueId) Op {
        return unary(.f64_exp, x);
    }
    pub fn f64Pow10(x: ValueId) Op {
        return unary(.f64_pow10, x);
    }
    pub fn f64Eq(x: ValueId, y: ValueId) Op {
        return binary(.f64_eq, x, y);
    }
    pub fn f64Lt(x: ValueId, y: ValueId) Op {
        return binary(.f64_lt, x, y);
    }
    pub fn f64Gt(x: ValueId, y: ValueId) Op {
        return binary(.f64_gt, x, y);
    }

    pub fn i64Add(x: ValueId, y: ValueId) Op {
        return binary(.i64_add, x, y);
    }
    pub fn i64Sub(x: ValueId, y: ValueId) Op {
        return binary(.i64_sub, x, y);
    }
    pub fn i64Mul(x: ValueId, y: ValueId) Op {
        return binary(.i64_mul, x, y);
    }
    pub fn i64Eq(x: ValueId, y: ValueId) Op {
        return binary(.i64_eq, x, y);
    }
    pub fn i64Lt(x: ValueId, y: ValueId) Op {
        return binary(.i64_lt, x, y);
    }
    pub fn i64Gt(x: ValueId, y: ValueId) Op {
        return binary(.i64_gt, x, y);
    }
    pub fn i64ToF64(x: ValueId) Op {
        return unary(.i64_to_f64, x);
    }
    pub fn f64ToI64(x: ValueId) Op {
        return unary(.f64_to_i64, x);
    }

    pub fn boolNot(x: ValueId) Op {
        return unary(.bool_not, x);
    }
    pub fn boolAnd(x: ValueId, y: ValueId) Op {
        return binary(.bool_and, x, y);
    }
    pub fn boolOr(x: ValueId, y: ValueId) Op {
        return binary(.bool_or, x, y);
    }

    pub fn varGet(v: VarId) Op {
        return .{ .kind = .var_get, .var_id = v };
    }
    pub fn varGetF64(v: VarId) Op {
        return .{ .kind = .var_get_f64, .var_id = v };
    }
    pub fn varSet(v: VarId, val: ValueId) Op {
        return .{ .kind = .var_set, .var_id = v, .value = val };
    }
    pub fn varSetF64(v: VarId, val: ValueId) Op {
        return .{ .kind = .var_set_f64, .var_id = v, .value = val };
    }

    pub fn listGet(l: ListId, idx: ValueId) Op {
        return .{ .kind = .list_get, .list = l, .index = idx };
    }
    pub fn listGetF64(l: ListId, idx: ValueId) Op {
        return .{ .kind = .list_get_f64, .list = l, .index = idx };
    }
    pub fn listReplace(l: ListId, idx: ValueId, val: ValueId) Op {
        return .{ .kind = .list_replace, .list = l, .index = idx, .value = val };
    }
    pub fn listReplaceF64(l: ListId, idx: ValueId, val: ValueId) Op {
        return .{ .kind = .list_replace_f64, .list = l, .index = idx, .value = val };
    }
    pub fn listPush(l: ListId, val: ValueId) Op {
        return .{ .kind = .list_push, .list = l, .value = val };
    }
    pub fn listInsert(l: ListId, idx: ValueId, val: ValueId) Op {
        return .{ .kind = .list_insert, .list = l, .index = idx, .value = val };
    }
    pub fn listDelete(l: ListId, idx: ValueId) Op {
        return .{ .kind = .list_delete, .list = l, .index = idx };
    }
    pub fn listDeleteAll(l: ListId) Op {
        return .{ .kind = .list_delete_all, .list = l };
    }
    pub fn listLen(l: ListId) Op {
        return .{ .kind = .list_len, .list = l };
    }
    pub fn listIndexOf(l: ListId, it: ValueId) Op {
        return .{ .kind = .list_index_of, .list = l, .item = it };
    }
    pub fn listContains(l: ListId, it: ValueId) Op {
        return .{ .kind = .list_contains, .list = l, .item = it };
    }
    pub fn listContents(l: ListId) Op {
        return .{ .kind = .list_contents, .list = l };
    }

    pub fn listZip(d: ListId, l: ListId, r: ListId, bop: ListBinOp, length: ValueId) Op {
        return .{ .kind = .list_zip, .dst = d, .lhs = l, .rhs = r, .list_bin_op = bop, .len = length };
    }
    pub fn listMapScalar(d: ListId, s: ListId, scal: ValueId, bop: ListBinOp, length: ValueId) Op {
        return .{ .kind = .list_map_scalar, .dst = d, .src = s, .scalar = scal, .list_bin_op = bop, .len = length };
    }

    pub fn ctrlIf(c: ValueId, then_region: *Region) Op {
        return .{ .kind = .ctrl_if, .cond = c, .then_region = then_region };
    }
    pub fn ctrlIfElse(c: ValueId, then_region: *Region, else_region: ?*Region) Op {
        return .{ .kind = .ctrl_if, .cond = c, .then_region = then_region, .else_region = else_region };
    }
    pub fn ctrlRepeat(cnt: ValueId, init_args: []ValueId, body_region: *Region) Op {
        return .{ .kind = .ctrl_repeat, .count = cnt, .init_args = init_args, .body = body_region };
    }
    pub fn ctrlForEach(v: VarId, cnt: ValueId, init_args: []ValueId, body_region: *Region) Op {
        return .{ .kind = .ctrl_for_each, .var_id = v, .count = cnt, .init_args = init_args, .body = body_region };
    }
    pub fn ctrlWhile(init_args: []ValueId, cond_region: *Region, body_region: *Region) Op {
        return .{ .kind = .ctrl_while, .init_args = init_args, .cond_region = cond_region, .body_region = body_region };
    }
    pub fn ctrlForever(init_args: []ValueId, body_region: *Region) Op {
        return .{ .kind = .ctrl_forever, .init_args = init_args, .body = body_region };
    }
    pub fn ctrlYieldValues(vals: []ValueId) Op {
        return .{ .kind = .ctrl_yield_values, .values = vals };
    }
    pub fn ctrlContinue(vals: []ValueId) Op {
        return .{ .kind = .ctrl_continue, .values = vals };
    }
    pub fn ctrlCall(p: ProcId, call_args: []ValueId) Op {
        return .{ .kind = .ctrl_call, .proc_id = p, .args = call_args };
    }
    pub fn ctrlReturn(v: ?ValueId) Op {
        return .{ .kind = .ctrl_return, .return_value = v };
    }
    pub fn ctrlReturnValue(v: ValueId) Op {
        return .{ .kind = .ctrl_return, .return_value = v };
    }
    pub fn ctrlStop(k: StopKind) Op {
        return .{ .kind = .ctrl_stop, .stop_kind = k };
    }

    pub fn makeYield(y: YieldKind) Op {
        return .{ .kind = .yield, .yield_kind = y };
    }
    pub fn yieldOp(y: YieldKind) Op {
        return makeYield(y);
    }

    pub fn host(h: HostOp, host_args: []ValueId) Op {
        return .{ .kind = .host, .host_op = h, .args = host_args };
    }
    pub fn extCall(code: StrId, call_args: []ValueId) Op {
        return .{ .kind = .ext_call, .opcode = code, .args = call_args };
    }
    pub fn extCallFields(code: StrId, call_args: []ValueId, ext_fields: []StrPair) Op {
        return .{ .kind = .ext_call, .opcode = code, .args = call_args, .fields = ext_fields };
    }
    pub fn hostCall(name: StrId, call_args: []ValueId) Op {
        return .{ .kind = .host_call, .name_id = name, .args = call_args };
    }

    pub fn defaultEffects(self: *const Op) EffectMask {
        return opDefaultEffects(self);
    }
    pub fn uses(self: *const Op, allocator: Allocator) Allocator.Error![]ValueId {
        return opUses(allocator, self);
    }
    pub fn directUses(self: *const Op, allocator: Allocator) Allocator.Error![]ValueId {
        return opDirectUses(allocator, self);
    }

    /// Deep clone (slices duplicated; child regions cloned into fresh
    /// allocator-owned `*Region`s).
    pub fn clone(self: *const Op, allocator: Allocator) Allocator.Error!Op {
        var out = self.*;
        out.init_args = try allocator.dupe(ValueId, self.init_args);
        out.values = try allocator.dupe(ValueId, self.values);
        out.args = try allocator.dupe(ValueId, self.args);
        out.fields = try allocator.dupe(StrPair, self.fields);
        out.body = try cloneRegionPtr(allocator, self.body);
        out.then_region = try cloneRegionPtr(allocator, self.then_region);
        if (self.else_region) |er| out.else_region = try cloneRegionPtr(allocator, er);
        out.cond_region = try cloneRegionPtr(allocator, self.cond_region);
        out.body_region = try cloneRegionPtr(allocator, self.body_region);
        return out;
    }

    pub fn eql(self: *const Op, other: *const Op) bool {
        if (self.kind != other.kind) return false;
        if (self.f64_value != other.f64_value) return false;
        if (self.i64_value != other.i64_value or self.bool_value != other.bool_value) return false;
        if (self.str_value != other.str_value or self.a != other.a or self.b != other.b) return false;
        if (self.var_id != other.var_id or self.value != other.value) return false;
        if (self.list != other.list or self.index != other.index or self.item != other.item) return false;
        if (self.dst != other.dst or self.lhs != other.lhs or self.rhs != other.rhs) return false;
        if (self.src != other.src or self.list_bin_op != other.list_bin_op) return false;
        if (self.len != other.len or self.scalar != other.scalar) return false;
        if (self.cond != other.cond or self.count != other.count) return false;
        if (!std.mem.eql(ValueId, self.init_args, other.init_args)) return false;
        if (!self.body.eql(other.body) or !self.then_region.eql(other.then_region)) return false;
        if ((self.else_region == null) != (other.else_region == null)) return false;
        if (self.else_region) |er| {
            if (!er.eql(other.else_region.?)) return false;
        }
        if (!self.cond_region.eql(other.cond_region) or !self.body_region.eql(other.body_region)) return false;
        if (!std.mem.eql(ValueId, self.values, other.values)) return false;
        if (self.proc_id != other.proc_id) return false;
        if (!std.mem.eql(ValueId, self.args, other.args)) return false;
        if ((self.return_value == null) != (other.return_value == null)) return false;
        if (self.return_value) |rv| {
            if (rv != other.return_value.?) return false;
        }
        if (self.stop_kind != other.stop_kind or !self.yield_kind.eql(other.yield_kind)) return false;
        if (self.host_op != other.host_op or self.opcode != other.opcode) return false;
        if (self.name_id != other.name_id) return false;
        if (self.fields.len != other.fields.len) return false;
        for (self.fields, other.fields) |x, y| {
            if (x.first != y.first or x.second != y.second) return false;
        }
        return true;
    }
};

fn cloneRegionPtr(allocator: Allocator, region: *const Region) Allocator.Error!*Region {
    const ptr = try allocator.create(Region);
    errdefer allocator.destroy(ptr);
    ptr.* = try region.clone(allocator);
    return ptr;
}

// ---------- declarations ----------

pub const ScratchMetadata = struct {
    monitors: []JsonValue = &.{},
    extensions: []const []const u8 = &.{},
    meta: JsonValue = .null,

    pub fn eql(self: *const ScratchMetadata, other: *const ScratchMetadata) bool {
        if (self.monitors.len != other.monitors.len) return false;
        for (self.monitors, other.monitors) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        return strsEql(self.extensions, other.extensions) and self.meta.eql(&other.meta);
    }
};

pub const BroadcastDecl = struct {
    id: u32 = 0,
    name: StrId = 0,

    pub fn eql(self: *const BroadcastDecl, other: *const BroadcastDecl) bool {
        return self.id == other.id and self.name == other.name;
    }
};

pub const VarDecl = struct {
    id: VarId = 0,
    scratch_id: []const u8 = "",
    name: []const u8 = "",
    scope: VariableScope = .global,
    initial_number: f64 = 0.0,
    facts: VarFacts = .{},

    pub fn eql(self: *const VarDecl, other: *const VarDecl) bool {
        return self.id == other.id and
            std.mem.eql(u8, self.scratch_id, other.scratch_id) and
            std.mem.eql(u8, self.name, other.name) and
            self.scope == other.scope and
            self.initial_number == other.initial_number and
            varFactsEql(&self.facts, &other.facts);
    }
};

pub const ListDecl = struct {
    id: ListId = 0,
    scratch_id: []const u8 = "",
    name: []const u8 = "",
    scope: VariableScope = .global,
    initial_numbers: []f64 = &.{},
    facts: ListFacts = .{},

    pub fn eql(self: *const ListDecl, other: *const ListDecl) bool {
        return self.id == other.id and
            std.mem.eql(u8, self.scratch_id, other.scratch_id) and
            std.mem.eql(u8, self.name, other.name) and
            self.scope == other.scope and
            std.mem.eql(f64, self.initial_numbers, other.initial_numbers) and
            listFactsEql(&self.facts, &other.facts);
    }
};

pub const Script = struct {
    id: u32 = 0,
    hat: HatKind = .{},
    restart_existing: bool = false,
    edge_activated: bool = false,
    single_spawn: bool = false,
    warp: bool = false,
    may_yield: bool = false,
    body: Region = .{},
    source: ?SourceRef = null,

    pub fn eql(self: *const Script, other: *const Script) bool {
        if (self.id != other.id or !self.hat.eql(other.hat)) return false;
        if (self.restart_existing != other.restart_existing or self.edge_activated != other.edge_activated) return false;
        if (self.single_spawn != other.single_spawn or self.warp != other.warp or self.may_yield != other.may_yield) return false;
        if (!self.body.eql(&other.body)) return false;
        if ((self.source == null) != (other.source == null)) return false;
        if (self.source) |s| return s.eql(other.source.?);
        return true;
    }
};

pub const Procedure = struct {
    id: ProcId = 0,
    proccode: StrId = 0,
    warp: bool = false,
    may_yield: bool = false,
    is_recursive: bool = false,
    params: []BlockParam = &.{},
    return_type: ?ValType = null,
    effects: EffectMask = .{},
    body: Region = .{},

    pub fn eql(self: *const Procedure, other: *const Procedure) bool {
        if (self.id != other.id or self.proccode != other.proccode) return false;
        if (self.warp != other.warp or self.may_yield != other.may_yield or self.is_recursive != other.is_recursive) return false;
        if (self.params.len != other.params.len) return false;
        for (self.params, other.params) |x, y| {
            if (!x.eql(y)) return false;
        }
        if ((self.return_type == null) != (other.return_type == null)) return false;
        if (self.return_type) |t| {
            if (t != other.return_type.?) return false;
        }
        return self.effects.bits == other.effects.bits and self.body.eql(&other.body);
    }
};

pub const Target = struct {
    id: u32 = 0,
    kind: TargetKind = .sprite,
    name: []const u8 = "",
    variables: []VarDecl = &.{},
    lists: []ListDecl = &.{},
    procedures: []Procedure = &.{},
    scripts: []Script = &.{},

    pub fn eql(self: *const Target, other: *const Target) bool {
        if (self.id != other.id or self.kind != other.kind) return false;
        if (!std.mem.eql(u8, self.name, other.name)) return false;
        if (self.variables.len != other.variables.len) return false;
        for (self.variables, other.variables) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        if (self.lists.len != other.lists.len) return false;
        for (self.lists, other.lists) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        if (self.procedures.len != other.procedures.len) return false;
        for (self.procedures, other.procedures) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        if (self.scripts.len != other.scripts.len) return false;
        for (self.scripts, other.scripts) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        return true;
    }
};

pub const Module = struct {
    schema_version: u32 = 2,
    name: []const u8 = "",
    features: []const []const u8 = &.{},
    strings: []const []const u8 = &.{},
    broadcasts: []BroadcastDecl = &.{},
    targets: []Target = &.{},
    scratch_meta: ?ScratchMetadata = null,

    pub fn empty(module_name: []const u8) Module {
        return .{ .schema_version = 2, .name = module_name };
    }

    pub fn internString(self: *Module, allocator: Allocator, s: []const u8) !StrId {
        for (self.strings, 0..) |existing, i| {
            if (std.mem.eql(u8, existing, s)) return @intCast(i);
        }
        const id: StrId = @intCast(self.strings.len);
        try appendSlice(allocator, []const u8, &self.strings, s);
        return id;
    }
    pub fn intern_string(self: *Module, allocator: Allocator, s: []const u8) !StrId {
        return self.internString(allocator, s);
    }
    pub fn internStr(self: *Module, allocator: Allocator, s: []const u8) !StrId {
        return self.internString(allocator, s);
    }

    pub fn stringAt(self: *const Module, id: StrId) []const u8 {
        if (id < self.strings.len) return self.strings[id];
        return "<invalid-str>";
    }
    pub fn getString(self: *const Module, id: StrId) []const u8 {
        return self.stringAt(id);
    }
    pub fn strAt(self: *const Module, id: StrId) []const u8 {
        return self.stringAt(id);
    }

    pub fn addFeature(self: *Module, allocator: Allocator, feat: []const u8) !void {
        for (self.features) |f| {
            if (std.mem.eql(u8, f, feat)) return;
        }
        try appendSlice(allocator, []const u8, &self.features, feat);
    }
    pub fn add_feature(self: *Module, allocator: Allocator, feat: []const u8) !void {
        return self.addFeature(allocator, feat);
    }

    pub fn eql(self: *const Module, other: *const Module) bool {
        if (self.schema_version != other.schema_version) return false;
        if (!std.mem.eql(u8, self.name, other.name)) return false;
        if (!strsEql(self.features, other.features)) return false;
        if (!strsEql(self.strings, other.strings)) return false;
        if (self.broadcasts.len != other.broadcasts.len) return false;
        for (self.broadcasts, other.broadcasts) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        if (self.targets.len != other.targets.len) return false;
        for (self.targets, other.targets) |*x, *y| {
            if (!x.eql(y)) return false;
        }
        if ((self.scratch_meta == null) != (other.scratch_meta == null)) return false;
        if (self.scratch_meta) |*m| return m.eql(&other.scratch_meta.?);
        return true;
    }
};

fn strsEql(a: []const []const u8, b: []const []const u8) bool {
    if (a.len != b.len) return false;
    for (a, b) |x, y| {
        if (!std.mem.eql(u8, x, y)) return false;
    }
    return true;
}

fn intRangeEql(a: ?IntRange, b: ?IntRange) bool {
    if ((a == null) != (b == null)) return false;
    if (a) |x| {
        const y = b.?;
        return x.min == y.min and x.max == y.max;
    }
    return true;
}

fn varFactsEql(a: *const VarFacts, b: *const VarFacts) bool {
    return a.type_mask.bits == b.type_mask.bits and intRangeEql(a.int_range, b.int_range) and
        a.is_cloud == b.is_cloud and a.is_monitored_slider == b.is_monitored_slider;
}

fn listFactsEql(a: *const ListFacts, b: *const ListFacts) bool {
    return a.elem_mask.bits == b.elem_mask.bits and intRangeEql(a.elem_int_range, b.elem_int_range) and
        optU32Eql(a.fixed_length, b.fixed_length) and a.dense_numeric == b.dense_numeric;
}

fn optU32Eql(a: ?u32, b: ?u32) bool {
    if ((a == null) != (b == null)) return false;
    if (a) |x| return x == b.?;
    return true;
}

fn appendSlice(allocator: Allocator, comptime T: type, slice: *[]const T, item: T) !void {
    var list: std.ArrayList(T) = .empty;
    defer list.deinit(allocator);
    try list.appendSlice(allocator, slice.*);
    try list.append(allocator, item);
    slice.* = try list.toOwnedSlice(allocator);
}

// ---------- effects / uses / remap ----------

// EffectMask bit values (mirror types.hpp; only `.bits` is assumed).
const effect_pure: u16 = 0x0000;
const effect_reads_var: u16 = 0x0001;
const effect_writes_var: u16 = 0x0002;
const effect_reads_list: u16 = 0x0004;
const effect_writes_list: u16 = 0x0008;
const effect_reads_host: u16 = 0x0010;
const effect_may_yield: u16 = 0x0040;
const effect_spawns_or_stops: u16 = 0x0080;
const effect_all: u16 = 0x00FF;

fn eff(bits: u16) EffectMask {
    return .{ .bits = bits };
}

pub fn opDefaultEffects(op: *const Op) EffectMask {
    return switch (op.kind) {
        .const_f64,
        .const_i64,
        .const_bool,
        .const_str,
        .cast_to_num,
        .cast_to_num_or_nan,
        .cast_to_bool,
        .cast_to_str,
        .cast_box,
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
        .sc_str_len,
        .sc_str_contains,
        .f64_add,
        .f64_sub,
        .f64_mul,
        .f64_div,
        .f64_mod,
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
        .f64_eq,
        .f64_lt,
        .f64_gt,
        .i64_add,
        .i64_sub,
        .i64_mul,
        .i64_eq,
        .i64_lt,
        .i64_gt,
        .i64_to_f64,
        .f64_to_i64,
        .bool_not,
        .bool_and,
        .bool_or,
        .ctrl_yield_values,
        .ctrl_continue,
        .ctrl_return,
        => eff(effect_pure),
        .sc_random => eff(effect_reads_host),
        .var_get, .var_get_f64 => eff(effect_reads_var),
        .var_set, .var_set_f64 => eff(effect_writes_var),
        .list_get, .list_get_f64, .list_len, .list_index_of, .list_contains, .list_contents => eff(effect_reads_list),
        .list_replace, .list_replace_f64, .list_push, .list_insert, .list_delete, .list_delete_all => eff(effect_writes_list),
        .list_zip, .list_map_scalar => eff(effect_reads_list | effect_writes_list),
        .yield => eff(effect_may_yield),
        .ctrl_stop => eff(effect_spawns_or_stops),
        .host => host_ops.hostOpEffects(op.host_op),
        .ctrl_if => blk: {
            var e = regionEffects(op.then_region);
            if (op.else_region) |er| e.bits |= regionEffects(er).bits;
            break :blk e;
        },
        .ctrl_repeat, .ctrl_forever => regionEffects(op.body),
        .ctrl_for_each => blk: {
            var e = regionEffects(op.body);
            e.bits |= effect_writes_var;
            break :blk e;
        },
        .ctrl_while => blk: {
            var e = regionEffects(op.cond_region);
            e.bits |= regionEffects(op.body_region).bits;
            break :blk e;
        },
        .ctrl_call, .ext_call, .host_call => eff(effect_all),
    };
}

pub fn regionEffects(region: *const Region) EffectMask {
    var mask = eff(effect_pure);
    for (region.ops) |*node| mask.bits |= node.effects.bits;
    return mask;
}

fn collectDirectUses(allocator: Allocator, op: *const Op, out: *std.ArrayList(ValueId)) Allocator.Error!void {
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
        => try out.append(allocator, op.a),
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
            try out.append(allocator, op.a);
            try out.append(allocator, op.b);
        },
        .var_set, .var_set_f64, .list_push => try out.append(allocator, op.value),
        .list_get, .list_get_f64, .list_delete => try out.append(allocator, op.index),
        .list_replace, .list_replace_f64, .list_insert => {
            try out.append(allocator, op.index);
            try out.append(allocator, op.value);
        },
        .list_index_of, .list_contains => try out.append(allocator, op.item),
        .list_zip => try out.append(allocator, op.len),
        .list_map_scalar => {
            try out.append(allocator, op.scalar);
            try out.append(allocator, op.len);
        },
        .ctrl_if => try out.append(allocator, op.cond),
        .ctrl_repeat, .ctrl_for_each => {
            try out.append(allocator, op.count);
            for (op.init_args) |v| try out.append(allocator, v);
        },
        .ctrl_while, .ctrl_forever => {
            for (op.init_args) |v| try out.append(allocator, v);
        },
        .ctrl_yield_values, .ctrl_continue => {
            for (op.values) |v| try out.append(allocator, v);
        },
        .ctrl_call, .host, .ext_call, .host_call => {
            for (op.args) |v| try out.append(allocator, v);
        },
        .ctrl_return => {
            if (op.return_value) |v| try out.append(allocator, v);
        },
        else => {},
    }
}

pub fn opDirectUses(allocator: Allocator, op: *const Op) Allocator.Error![]ValueId {
    var out: std.ArrayList(ValueId) = .empty;
    defer out.deinit(allocator);
    try collectDirectUses(allocator, op, &out);
    return out.toOwnedSlice(allocator);
}

fn collectRegionUses(allocator: Allocator, region: *const Region, out: *std.ArrayList(ValueId)) Allocator.Error!void {
    for (region.ops) |*node| {
        const u = try opUses(allocator, &node.op);
        defer allocator.free(u);
        try out.appendSlice(allocator, u);
    }
}

pub fn opUses(allocator: Allocator, op: *const Op) Allocator.Error![]ValueId {
    var out: std.ArrayList(ValueId) = .empty;
    defer out.deinit(allocator);
    try collectDirectUses(allocator, op, &out);
    switch (op.kind) {
        .ctrl_if => {
            try collectRegionUses(allocator, op.then_region, &out);
            if (op.else_region) |er| try collectRegionUses(allocator, er, &out);
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
            try collectRegionUses(allocator, op.body, &out);
        },
        .ctrl_while => {
            try collectRegionUses(allocator, op.cond_region, &out);
            try collectRegionUses(allocator, op.body_region, &out);
        },
        else => {},
    }
    return out.toOwnedSlice(allocator);
}

pub fn regionUses(allocator: Allocator, region: *const Region) Allocator.Error![]ValueId {
    var out: std.ArrayList(ValueId) = .empty;
    defer out.deinit(allocator);
    try collectRegionUses(allocator, region, &out);
    return out.toOwnedSlice(allocator);
}

pub const RemapFn = *const fn (ValueId) ValueId;

fn remapDirect(op: *Op, f: RemapFn) void {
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
        => op.a = f(op.a),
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
            op.a = f(op.a);
            op.b = f(op.b);
        },
        .var_set, .var_set_f64, .list_push => op.value = f(op.value),
        .list_get, .list_get_f64, .list_delete => op.index = f(op.index),
        .list_replace, .list_replace_f64, .list_insert => {
            op.index = f(op.index);
            op.value = f(op.value);
        },
        .list_index_of, .list_contains => op.item = f(op.item),
        .list_zip => op.len = f(op.len),
        .list_map_scalar => {
            op.scalar = f(op.scalar);
            op.len = f(op.len);
        },
        .ctrl_if => op.cond = f(op.cond),
        .ctrl_repeat, .ctrl_for_each => {
            op.count = f(op.count);
            for (op.init_args) |*v| v.* = f(v.*);
        },
        .ctrl_while, .ctrl_forever => {
            for (op.init_args) |*v| v.* = f(v.*);
        },
        .ctrl_yield_values, .ctrl_continue => {
            for (op.values) |*v| v.* = f(v.*);
        },
        .ctrl_call, .host, .ext_call, .host_call => {
            for (op.args) |*v| v.* = f(v.*);
        },
        .ctrl_return => {
            if (op.return_value) |*v| v.* = f(v.*);
        },
        else => {},
    }
}

pub fn remapOpUses(op: *Op, f: RemapFn) void {
    remapDirect(op, f);
    switch (op.kind) {
        .ctrl_if => {
            remapRegionUses(op.then_region, f);
            if (op.else_region) |er| remapRegionUses(er, f);
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => remapRegionUses(op.body, f),
        .ctrl_while => {
            remapRegionUses(op.cond_region, f);
            remapRegionUses(op.body_region, f);
        },
        else => {},
    }
}

/// Map-based remap (C++ `unordered_map` overload). Unmapped ids pass through.
pub fn remapOpUsesWithMap(op: *Op, mapping: *const std.AutoHashMap(ValueId, ValueId)) void {
    remapDirectMap(op, mapping);
    switch (op.kind) {
        .ctrl_if => {
            remapRegionWalk(op.then_region, mapping);
            if (op.else_region) |er| remapRegionWalk(er, mapping);
        },
        .ctrl_repeat, .ctrl_forever, .ctrl_for_each => remapRegionWalk(op.body, mapping),
        .ctrl_while => {
            remapRegionWalk(op.cond_region, mapping);
            remapRegionWalk(op.body_region, mapping);
        },
        else => {},
    }
}

fn remapRegionWalk(region: *Region, mapping: *const std.AutoHashMap(ValueId, ValueId)) void {
    for (region.ops) |*node| remapOpUsesWithMap(&node.op, mapping);
}

fn remapDirectMap(op: *Op, mapping: *const std.AutoHashMap(ValueId, ValueId)) void {
    const f = struct {
        fn apply(map: *const std.AutoHashMap(ValueId, ValueId), v: ValueId) ValueId {
            return map.get(v) orelse v;
        }
    }.apply;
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
        => op.a = f(mapping, op.a),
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
            op.a = f(mapping, op.a);
            op.b = f(mapping, op.b);
        },
        .var_set, .var_set_f64, .list_push => op.value = f(mapping, op.value),
        .list_get, .list_get_f64, .list_delete => op.index = f(mapping, op.index),
        .list_replace, .list_replace_f64, .list_insert => {
            op.index = f(mapping, op.index);
            op.value = f(mapping, op.value);
        },
        .list_index_of, .list_contains => op.item = f(mapping, op.item),
        .list_zip => op.len = f(mapping, op.len),
        .list_map_scalar => {
            op.scalar = f(mapping, op.scalar);
            op.len = f(mapping, op.len);
        },
        .ctrl_if => op.cond = f(mapping, op.cond),
        .ctrl_repeat, .ctrl_for_each => {
            op.count = f(mapping, op.count);
            for (op.init_args) |*v| v.* = f(mapping, v.*);
        },
        .ctrl_while, .ctrl_forever => {
            for (op.init_args) |*v| v.* = f(mapping, v.*);
        },
        .ctrl_yield_values, .ctrl_continue => {
            for (op.values) |*v| v.* = f(mapping, v.*);
        },
        .ctrl_call, .host, .ext_call, .host_call => {
            for (op.args) |*v| v.* = f(mapping, v.*);
        },
        .ctrl_return => {
            if (op.return_value) |*v| v.* = f(mapping, v.*);
        },
        else => {},
    }
}

pub fn remapRegionUses(region: *Region, f: RemapFn) void {
    for (region.ops) |*node| remapOpUses(&node.op, f);
}

// ---------- JSON encode (Schema v2, via json.zig) ----------

const ObjBuilder = struct {
    allocator: Allocator,
    map: json.JsonObject,

    fn init(allocator: Allocator) ObjBuilder {
        return .{ .allocator = allocator, .map = json.JsonObject.init(allocator) };
    }
    fn set(self: *ObjBuilder, key: []const u8, value: JsonValue) !void {
        try self.map.put(try self.allocator.dupe(u8, key), value);
    }
    fn build(self: *const ObjBuilder) JsonValue {
        return .{ .object = self.map };
    }
};

fn jU32(v: u32) JsonValue {
    return .{ .number = @floatFromInt(v) };
}
fn jMask(m: TypeMask) JsonValue {
    return jU32(m.bits);
}
fn jEffect(m: EffectMask) JsonValue {
    return jU32(m.bits);
}
fn jValType(allocator: Allocator, t: ValType) Allocator.Error!JsonValue {
    return .{ .string = try allocator.dupe(u8, types.valTypeName(t)) };
}
fn jStr(allocator: Allocator, s: []const u8) Allocator.Error!JsonValue {
    return .{ .string = try allocator.dupe(u8, s) };
}
fn jValueIds(allocator: Allocator, ids: []const ValueId) Allocator.Error!JsonValue {
    const arr = try allocator.alloc(JsonValue, ids.len);
    for (ids, 0..) |id, i| arr[i] = jU32(id);
    return .{ .array = arr };
}
fn jStrings(allocator: Allocator, items: []const []const u8) Allocator.Error!JsonValue {
    const arr = try allocator.alloc(JsonValue, items.len);
    for (items, 0..) |s, i| arr[i] = try jStr(allocator, s);
    return .{ .array = arr };
}

fn sourceJson(allocator: Allocator, s: SourceRef) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("target", try jStr(allocator, s.target));
    try o.set("block_id", try jStr(allocator, s.block_id));
    try o.set("opcode", try jStr(allocator, s.opcode));
    return o.build();
}

fn intRangeJson(allocator: Allocator, r: IntRange) Allocator.Error!JsonValue {
    const arr = try allocator.alloc(JsonValue, 2);
    arr[0] = .{ .number = @floatFromInt(r.min) };
    arr[1] = .{ .number = @floatFromInt(r.max) };
    return .{ .array = arr };
}

fn valFactsToJson(allocator: Allocator, f: *const VarFacts) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("type_mask", jMask(f.type_mask));
    if (f.int_range) |r| try o.set("int_range", try intRangeJson(allocator, r));
    try o.set("is_cloud", .{ .bool = f.is_cloud });
    try o.set("is_monitored_slider", .{ .bool = f.is_monitored_slider });
    return o.build();
}

fn listFactsToJson(allocator: Allocator, f: *const ListFacts) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("elem_mask", jMask(f.elem_mask));
    if (f.elem_int_range) |r| try o.set("elem_int_range", try intRangeJson(allocator, r));
    if (f.fixed_length) |n| try o.set("fixed_length", jU32(n));
    try o.set("dense_numeric", .{ .bool = f.dense_numeric });
    return o.build();
}

fn blockParamToJson(allocator: Allocator, p: *const BlockParam) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("id", jU32(p.id));
    try o.set("ty", try jValType(allocator, p.ty));
    try o.set("mask", jMask(p.mask));
    return o.build();
}

fn opResultToJson(allocator: Allocator, r: *const OpResult) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("id", jU32(r.id));
    try o.set("ty", try jValType(allocator, r.ty));
    try o.set("mask", jMask(r.mask));
    return o.build();
}

fn yieldKindJson(allocator: Allocator, y: YieldKind) Allocator.Error!JsonValue {
    if (y.kind == .wait_poll) {
        var o = ObjBuilder.init(allocator);
        try o.set("wait_poll", try jStr(allocator, pollOpName(y.poll)));
        return o.build();
    }
    return jStr(allocator, yieldKindName(y.kind));
}

fn opNodeToJson(allocator: Allocator, node: *const OpNode) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("op", try opToJson(allocator, &node.op));
    if (node.results.len > 0) {
        const arr = try allocator.alloc(JsonValue, node.results.len);
        for (node.results, 0..) |*r, i| arr[i] = try opResultToJson(allocator, r);
        try o.set("results", .{ .array = arr });
    }
    try o.set("effects", jEffect(node.effects));
    if (node.source) |s| try o.set("source", try sourceJson(allocator, s));
    return o.build();
}

fn regionToJson(allocator: Allocator, region: *const Region) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    if (region.params.len > 0) {
        const arr = try allocator.alloc(JsonValue, region.params.len);
        for (region.params, 0..) |*p, i| arr[i] = try blockParamToJson(allocator, p);
        try o.set("params", .{ .array = arr });
    }
    const ops = try allocator.alloc(JsonValue, region.ops.len);
    for (region.ops, 0..) |*n, i| ops[i] = try opNodeToJson(allocator, n);
    try o.set("ops", .{ .array = ops });
    return o.build();
}

fn hatToJson(allocator: Allocator, hat: HatKind) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("kind", try jStr(allocator, hatKindName(hat.kind)));
    if (hat.hasValue()) try o.set("value", try jStr(allocator, hat.value));
    return o.build();
}

fn opToJson(allocator: Allocator, op: *const Op) Allocator.Error!JsonValue {
    var out = ObjBuilder.init(allocator);
    try out.set("op", try jStr(allocator, opKindSerdeName(op.kind)));
    const data: JsonValue = switch (op.kind) {
        .const_f64 => .{ .number = op.f64_value },
        .const_i64 => .{ .number = @floatFromInt(op.i64_value) },
        .const_bool => .{ .bool = op.bool_value },
        .const_str => jU32(op.str_value),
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
        => jU32(op.a),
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
        => blk: {
            const arr = try allocator.alloc(JsonValue, 2);
            arr[0] = jU32(op.a);
            arr[1] = jU32(op.b);
            break :blk .{ .array = arr };
        },
        .var_get, .var_get_f64 => jU32(op.var_id),
        .var_set, .var_set_f64 => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("var", jU32(op.var_id));
            try d.set("value", jU32(op.value));
            break :blk d.build();
        },
        .list_get, .list_get_f64 => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            try d.set("index", jU32(op.index));
            break :blk d.build();
        },
        .list_replace, .list_replace_f64 => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            try d.set("index", jU32(op.index));
            try d.set("value", jU32(op.value));
            break :blk d.build();
        },
        .list_push => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            try d.set("value", jU32(op.value));
            break :blk d.build();
        },
        .list_insert => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            try d.set("index", jU32(op.index));
            try d.set("value", jU32(op.value));
            break :blk d.build();
        },
        .list_delete => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            try d.set("index", jU32(op.index));
            break :blk d.build();
        },
        .list_delete_all => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            break :blk d.build();
        },
        .list_len, .list_contents => jU32(op.list),
        .list_index_of, .list_contains => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("list", jU32(op.list));
            try d.set("item", jU32(op.item));
            break :blk d.build();
        },
        .list_zip => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("dst", jU32(op.dst));
            try d.set("lhs", jU32(op.lhs));
            try d.set("rhs", jU32(op.rhs));
            try d.set("op", try jStr(allocator, listBinOpName(op.list_bin_op)));
            try d.set("len", jU32(op.len));
            break :blk d.build();
        },
        .list_map_scalar => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("dst", jU32(op.dst));
            try d.set("src", jU32(op.src));
            try d.set("scalar", jU32(op.scalar));
            try d.set("op", try jStr(allocator, listBinOpName(op.list_bin_op)));
            try d.set("len", jU32(op.len));
            break :blk d.build();
        },
        .ctrl_if => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("cond", jU32(op.cond));
            try d.set("then_region", try regionToJson(allocator, op.then_region));
            if (op.else_region) |er| {
                try d.set("else_region", try regionToJson(allocator, er));
            } else {
                try d.set("else_region", .null);
            }
            break :blk d.build();
        },
        .ctrl_repeat => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("count", jU32(op.count));
            try d.set("init_args", try jValueIds(allocator, op.init_args));
            try d.set("body", try regionToJson(allocator, op.body));
            break :blk d.build();
        },
        .ctrl_for_each => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("var", jU32(op.var_id));
            try d.set("count", jU32(op.count));
            try d.set("init_args", try jValueIds(allocator, op.init_args));
            try d.set("body", try regionToJson(allocator, op.body));
            break :blk d.build();
        },
        .ctrl_while => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("init_args", try jValueIds(allocator, op.init_args));
            try d.set("cond_region", try regionToJson(allocator, op.cond_region));
            try d.set("body_region", try regionToJson(allocator, op.body_region));
            break :blk d.build();
        },
        .ctrl_forever => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("init_args", try jValueIds(allocator, op.init_args));
            try d.set("body", try regionToJson(allocator, op.body));
            break :blk d.build();
        },
        .ctrl_yield_values, .ctrl_continue => try jValueIds(allocator, op.values),
        .ctrl_call => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("proc_id", jU32(op.proc_id));
            try d.set("args", try jValueIds(allocator, op.args));
            break :blk d.build();
        },
        .ctrl_return => if (op.return_value) |rv| jU32(rv) else JsonValue.null,
        .ctrl_stop => try jStr(allocator, stopKindName(op.stop_kind)),
        .yield => try yieldKindJson(allocator, op.yield_kind),
        .host => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("op", try jStr(allocator, host_ops.hostOpSerdeName(op.host_op)));
            try d.set("args", try jValueIds(allocator, op.args));
            break :blk d.build();
        },
        .ext_call => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("opcode", jU32(op.opcode));
            try d.set("args", try jValueIds(allocator, op.args));
            if (op.fields.len > 0) {
                const arr = try allocator.alloc(JsonValue, op.fields.len);
                for (op.fields, 0..) |pr, i| {
                    const item = try allocator.alloc(JsonValue, 2);
                    item[0] = jU32(pr.first);
                    item[1] = jU32(pr.second);
                    arr[i] = .{ .array = item };
                }
                try d.set("fields", .{ .array = arr });
            }
            break :blk d.build();
        },
        .host_call => blk: {
            var d = ObjBuilder.init(allocator);
            try d.set("name", jU32(op.name_id));
            try d.set("args", try jValueIds(allocator, op.args));
            break :blk d.build();
        },
    };
    try out.set("data", data);
    return out.build();
}

pub fn moduleToJson(allocator: Allocator, module: *const Module) Allocator.Error!JsonValue {
    var o = ObjBuilder.init(allocator);
    try o.set("schema_version", jU32(module.schema_version));
    try o.set("name", try jStr(allocator, module.name));
    if (module.features.len > 0) try o.set("features", try jStrings(allocator, module.features));
    try o.set("strings", try jStrings(allocator, module.strings));
    if (module.broadcasts.len > 0) {
        const arr = try allocator.alloc(JsonValue, module.broadcasts.len);
        for (module.broadcasts, 0..) |*b, i| {
            var bo = ObjBuilder.init(allocator);
            try bo.set("id", jU32(b.id));
            try bo.set("name", jU32(b.name));
            arr[i] = bo.build();
        }
        try o.set("broadcasts", .{ .array = arr });
    }
    {
        const arr = try allocator.alloc(JsonValue, module.targets.len);
        for (module.targets, 0..) |*t, ti| {
            var to = ObjBuilder.init(allocator);
            try to.set("id", jU32(t.id));
            try to.set("kind", try jStr(allocator, targetKindName(t.kind)));
            try to.set("name", try jStr(allocator, t.name));
            {
                const vars = try allocator.alloc(JsonValue, t.variables.len);
                for (t.variables, 0..) |*v, i| {
                    var vo = ObjBuilder.init(allocator);
                    try vo.set("id", jU32(v.id));
                    try vo.set("scratch_id", try jStr(allocator, v.scratch_id));
                    try vo.set("name", try jStr(allocator, v.name));
                    try vo.set("scope", try jStr(allocator, variableScopeName(v.scope)));
                    try vo.set("initial_number", .{ .number = v.initial_number });
                    try vo.set("facts", try valFactsToJson(allocator, &v.facts));
                    vars[i] = vo.build();
                }
                try to.set("variables", .{ .array = vars });
            }
            {
                const lists = try allocator.alloc(JsonValue, t.lists.len);
                for (t.lists, 0..) |*l, i| {
                    var lo = ObjBuilder.init(allocator);
                    try lo.set("id", jU32(l.id));
                    try lo.set("scratch_id", try jStr(allocator, l.scratch_id));
                    try lo.set("name", try jStr(allocator, l.name));
                    try lo.set("scope", try jStr(allocator, variableScopeName(l.scope)));
                    const nums = try allocator.alloc(JsonValue, l.initial_numbers.len);
                    for (l.initial_numbers, 0..) |d, j| nums[j] = .{ .number = d };
                    try lo.set("initial_numbers", .{ .array = nums });
                    try lo.set("facts", try listFactsToJson(allocator, &l.facts));
                    lists[i] = lo.build();
                }
                try to.set("lists", .{ .array = lists });
            }
            if (t.procedures.len > 0) {
                const procs = try allocator.alloc(JsonValue, t.procedures.len);
                for (t.procedures, 0..) |*p, i| {
                    var po = ObjBuilder.init(allocator);
                    try po.set("id", jU32(p.id));
                    try po.set("proccode", jU32(p.proccode));
                    try po.set("warp", .{ .bool = p.warp });
                    try po.set("may_yield", .{ .bool = p.may_yield });
                    try po.set("is_recursive", .{ .bool = p.is_recursive });
                    const params = try allocator.alloc(JsonValue, p.params.len);
                    for (p.params, 0..) |*bp, j| params[j] = try blockParamToJson(allocator, bp);
                    try po.set("params", .{ .array = params });
                    if (p.return_type) |rt| try po.set("return_type", try jValType(allocator, rt));
                    try po.set("effects", jEffect(p.effects));
                    try po.set("body", try regionToJson(allocator, &p.body));
                    procs[i] = po.build();
                }
                try to.set("procedures", .{ .array = procs });
            }
            {
                const scripts = try allocator.alloc(JsonValue, t.scripts.len);
                for (t.scripts, 0..) |*s, i| {
                    var so = ObjBuilder.init(allocator);
                    try so.set("id", jU32(s.id));
                    try so.set("hat", try hatToJson(allocator, s.hat));
                    try so.set("restart_existing", .{ .bool = s.restart_existing });
                    try so.set("edge_activated", .{ .bool = s.edge_activated });
                    try so.set("single_spawn", .{ .bool = s.single_spawn });
                    try so.set("warp", .{ .bool = s.warp });
                    try so.set("may_yield", .{ .bool = s.may_yield });
                    try so.set("body", try regionToJson(allocator, &s.body));
                    if (s.source) |src| try so.set("source", try sourceJson(allocator, src));
                    scripts[i] = so.build();
                }
                try to.set("scripts", .{ .array = scripts });
            }
            arr[ti] = to.build();
        }
        try o.set("targets", .{ .array = arr });
    }
    if (module.scratch_meta) |*meta| {
        var mo = ObjBuilder.init(allocator);
        if (meta.monitors.len > 0) try mo.set("monitors", .{ .array = try allocator.dupe(JsonValue, meta.monitors) });
        if (meta.extensions.len > 0) try mo.set("extensions", try jStrings(allocator, meta.extensions));
        if (!meta.meta.isNull()) try mo.set("meta", meta.meta);
        try o.set("scratch_meta", mo.build());
    }
    return o.build();
}

pub fn toJson(allocator: Allocator, module: *const Module) Allocator.Error!JsonValue {
    return moduleToJson(allocator, module);
}

// ---------- JSON decode (Schema v2) ----------

pub const DecodeError = error{ InvalidJson, OutOfMemory };

const Ctx = struct {
    allocator: Allocator,
    err_msg: []const u8 = "",

    fn fail(self: *Ctx, msg: []const u8) DecodeError {
        if (self.err_msg.len == 0) self.err_msg = msg;
        return error.InvalidJson;
    }
    fn failFmt(self: *Ctx, comptime fmt: []const u8, args: anytype) DecodeError {
        if (self.err_msg.len == 0) {
            self.err_msg = std.fmt.allocPrint(self.allocator, fmt, args) catch "invalid json";
        }
        return error.InvalidJson;
    }
};

fn fieldOf(obj: *const JsonValue, snake: []const u8, camel: ?[]const u8) ?*const JsonValue {
    if (obj.getPtr(snake)) |v| return v;
    if (camel) |c| {
        if (obj.getPtr(c)) |v| return v;
    }
    return null;
}

fn decU32(ctx: *Ctx, v: *const JsonValue) DecodeError!u32 {
    if (!v.isNumber()) return ctx.fail("expected number");
    const d = v.asNumber();
    if (d < 0.0 or d > 4294967295.0 or @trunc(d) != d) return ctx.fail("u32 out of range");
    return @intFromFloat(d);
}
fn decI64(ctx: *Ctx, v: *const JsonValue) DecodeError!i64 {
    if (!v.isNumber()) return ctx.fail("expected number");
    const d = v.asNumber();
    if (d < -9223372036854775808.0 or d > 9223372036854775807.0 or @trunc(d) != d) {
        return ctx.fail("i64 out of range");
    }
    return @intFromFloat(d);
}
fn decF64(ctx: *Ctx, v: *const JsonValue) DecodeError!f64 {
    if (!v.isNumber()) return ctx.fail("expected number");
    return v.asNumber();
}
fn decBool(ctx: *Ctx, v: *const JsonValue) DecodeError!bool {
    if (!v.isBool()) return ctx.fail("expected bool");
    return v.asBool();
}
fn decStr(ctx: *Ctx, v: *const JsonValue) DecodeError![]const u8 {
    if (!v.isString()) return ctx.fail("expected string");
    return v.asString();
}
fn decValType(ctx: *Ctx, v: *const JsonValue) DecodeError!ValType {
    const s = try decStr(ctx, v);
    return types.valTypeFromName(s) orelse return ctx.failFmt("unknown val type: {s}", .{s});
}
fn decMask(ctx: *Ctx, v: *const JsonValue) DecodeError!TypeMask {
    const n = try decU32(ctx, v);
    return .{ .bits = @intCast(n & 0xFFFF) };
}
fn decEffect(ctx: *Ctx, v: *const JsonValue) DecodeError!EffectMask {
    const n = try decU32(ctx, v);
    return .{ .bits = @intCast(n & 0xFFFF) };
}
fn decU32Arr(ctx: *Ctx, v: *const JsonValue) DecodeError![]ValueId {
    if (!v.isArray()) return ctx.fail("expected array");
    const a = v.asArray();
    const out = try ctx.allocator.alloc(ValueId, a.len);
    errdefer ctx.allocator.free(out);
    for (a, 0..) |*e, i| out[i] = try decU32(ctx, e);
    return out;
}
fn decIntRange(ctx: *Ctx, v: *const JsonValue) DecodeError!IntRange {
    if (!v.isArray()) return ctx.fail("expected [min,max]");
    const a = v.asArray();
    if (a.len != 2) return ctx.fail("expected [min,max]");
    return .{ .min = try decI64(ctx, &a[0]), .max = try decI64(ctx, &a[1]) };
}

fn decSource(ctx: *Ctx, v: *const JsonValue, out: *SourceRef) DecodeError!void {
    if (!v.isObject()) return ctx.fail("source must be object");
    if (fieldOf(v, "target", null)) |f| out.target = try decStr(ctx, f);
    if (fieldOf(v, "block_id", "blockId")) |f| out.block_id = try decStr(ctx, f);
    if (fieldOf(v, "opcode", null)) |f| out.opcode = try decStr(ctx, f);
}

fn decVarFacts(ctx: *Ctx, v: *const JsonValue, out: *VarFacts) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("var facts must be object");
    if (fieldOf(v, "type_mask", "typeMask")) |f| out.type_mask = try decMask(ctx, f);
    if (fieldOf(v, "int_range", "intRange")) |f| {
        if (!f.isNull()) out.int_range = try decIntRange(ctx, f);
    }
    if (fieldOf(v, "is_cloud", "isCloud")) |f| out.is_cloud = try decBool(ctx, f);
    if (fieldOf(v, "is_monitored_slider", "isMonitoredSlider")) |f| out.is_monitored_slider = try decBool(ctx, f);
}

fn decListFacts(ctx: *Ctx, v: *const JsonValue, out: *ListFacts) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("list facts must be object");
    if (fieldOf(v, "elem_mask", "elemMask")) |f| out.elem_mask = try decMask(ctx, f);
    if (fieldOf(v, "elem_int_range", "elemIntRange")) |f| {
        if (!f.isNull()) out.elem_int_range = try decIntRange(ctx, f);
    }
    if (fieldOf(v, "fixed_length", "fixedLength")) |f| {
        if (!f.isNull()) out.fixed_length = try decU32(ctx, f);
    }
    if (fieldOf(v, "dense_numeric", "denseNumeric")) |f| out.dense_numeric = try decBool(ctx, f);
}

fn decBlockParam(ctx: *Ctx, v: *const JsonValue, out: *BlockParam) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("block param must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "ty", null)) |f| out.ty = try decValType(ctx, f);
    if (fieldOf(v, "mask", null)) |f| out.mask = try decMask(ctx, f);
}

fn decOpResult(ctx: *Ctx, v: *const JsonValue, out: *OpResult) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("op result must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "ty", null)) |f| out.ty = try decValType(ctx, f);
    if (fieldOf(v, "mask", null)) |f| out.mask = try decMask(ctx, f);
}

fn decHat(ctx: *Ctx, v: *const JsonValue) DecodeError!HatKind {
    if (v.isString()) {
        const s = v.asString();
        const k = hatKindFromName(s) orelse return ctx.failFmt("unknown hat kind: {s}", .{s});
        return .{ .kind = k };
    }
    if (!v.isObject()) return ctx.fail("hat must be object|string");
    if (v.has("kind")) {
        const ks = try decStr(ctx, v.getPtr("kind").?);
        const k = hatKindFromName(ks) orelse return ctx.failFmt("unknown hat kind: {s}", .{ks});
        var out = HatKind{ .kind = k };
        if (v.getPtr("value")) |val| out.value = try decStr(ctx, val);
        return out;
    }
    if (v.size() == 1) {
        var it = v.asObject().iterator();
        const kv = it.next().?;
        const k = hatKindFromName(kv.key_ptr.*) orelse return ctx.fail("unknown hat kind");
        var out = HatKind{ .kind = k };
        if (!kv.value_ptr.isNull()) out.value = try decStr(ctx, kv.value_ptr);
        return out;
    }
    return ctx.fail("invalid hat");
}

fn decYieldKind(ctx: *Ctx, v: *const JsonValue) DecodeError!YieldKind {
    if (v.isString()) {
        const s = v.asString();
        if (std.mem.eql(u8, s, "loop")) return .loop();
        if (std.mem.eql(u8, s, "warp_check")) return .warp_check();
        if (std.mem.eql(u8, s, "tick")) return .tick();
        if (std.mem.eql(u8, s, "recursive_call")) return .recursive_call();
        return ctx.failFmt("unknown yield kind: {s}", .{s});
    }
    if (v.isObject() and v.has("wait_poll")) {
        const ps = try decStr(ctx, v.getPtr("wait_poll").?);
        const p = pollOpFromName(ps) orelse return ctx.failFmt("unknown poll op: {s}", .{ps});
        return .wait_poll(p);
    }
    if (v.isObject() and v.has("kind")) {
        const ks = try decStr(ctx, v.getPtr("kind").?);
        if (std.mem.eql(u8, ks, "wait_poll")) {
            var p: PollOp = .wait_secs;
            if (fieldOf(v, "poll", "value")) |pf| {
                const ps = try decStr(ctx, pf);
                p = pollOpFromName(ps) orelse return ctx.failFmt("unknown poll op: {s}", .{ps});
            }
            return .wait_poll(p);
        }
        var tmp: JsonValue = .{ .string = @constCast(ks) };
        return decYieldKind(ctx, &tmp);
    }
    return ctx.fail("invalid yield kind");
}

fn decRegion(ctx: *Ctx, v: *const JsonValue) DecodeError!Region {
    if (!v.isObject()) return ctx.fail("region must be object");
    var region: Region = .{};
    if (fieldOf(v, "params", null)) |f| {
        if (!f.isArray()) return ctx.fail("region.params must be array");
        var list: std.ArrayList(BlockParam) = .empty;
        defer list.deinit(ctx.allocator);
        for (f.asArray()) |*e| {
            var p: BlockParam = .{};
            try decBlockParam(ctx, e, &p);
            try list.append(ctx.allocator, p);
        }
        region.params = try list.toOwnedSlice(ctx.allocator);
    }
    if (fieldOf(v, "ops", null)) |f| {
        if (!f.isArray()) return ctx.fail("region.ops must be array");
        var list: std.ArrayList(OpNode) = .empty;
        defer list.deinit(ctx.allocator);
        for (f.asArray()) |*e| try list.append(ctx.allocator, try decOpNode(ctx, e));
        region.ops = try list.toOwnedSlice(ctx.allocator);
    }
    return region;
}

fn reqU32(ctx: *Ctx, data: *const JsonValue, key: []const u8, op_name: []const u8) DecodeError!u32 {
    const f = fieldOf(data, key, null) orelse return ctx.failFmt("missing field {s} in {s}", .{ key, op_name });
    return decU32(ctx, f);
}
fn optU32Arr(ctx: *Ctx, data: *const JsonValue, key: []const u8) DecodeError![]ValueId {
    const f = fieldOf(data, key, null) orelse return &.{};
    return decU32Arr(ctx, f);
}
fn reqRegion(ctx: *Ctx, data: *const JsonValue, key: []const u8, op_name: []const u8) DecodeError!*Region {
    const f = fieldOf(data, key, null) orelse return ctx.failFmt("missing region {s} in {s}", .{ key, op_name });
    const region = try ctx.allocator.create(Region);
    errdefer ctx.allocator.destroy(region);
    region.* = try decRegion(ctx, f);
    return region;
}
fn needObj(ctx: *Ctx, data: *const JsonValue, op_name: []const u8) DecodeError!void {
    if (!data.isObject()) return ctx.failFmt("op data must be object for {s}", .{op_name});
}

fn singleEntry(v: *const JsonValue) ?struct { key: []const u8, value: *const JsonValue } {
    var it = v.asObject().iterator();
    const kv = it.next() orelse return null;
    return .{ .key = kv.key_ptr.*, .value = kv.value_ptr };
}

fn decOp(ctx: *Ctx, v: *const JsonValue) DecodeError!Op {
    if (!v.isObject()) return ctx.fail("op must be object");
    var name: []const u8 = "";
    var data: JsonValue = .null;
    if (v.has("op")) {
        name = try decStr(ctx, v.getPtr("op").?);
        if (v.getPtr("data")) |d| data = d.*;
    } else if (v.size() == 1) {
        const e = singleEntry(v).?;
        name = e.key;
        data = e.value.*;
    } else {
        return ctx.fail("op must have \"op\" tag");
    }
    const kind = opKindFromSerdeName(name) orelse return ctx.failFmt("unknown op: {s}", .{name});
    var op: Op = .{ .kind = kind };
    const d = &data;

    switch (kind) {
        .const_f64 => op.f64_value = try decF64(ctx, d),
        .const_i64 => op.i64_value = try decI64(ctx, d),
        .const_bool => op.bool_value = try decBool(ctx, d),
        .const_str => op.str_value = try decU32(ctx, d),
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
        => {
            if (d.isArray()) {
                const a = d.asArray();
                if (a.len != 1) return ctx.fail("unary op data must be [a]");
                op.a = try decU32(ctx, &a[0]);
            } else {
                op.a = try decU32(ctx, d);
            }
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
            if (!d.isArray() or d.asArray().len != 2) {
                return ctx.failFmt("binary op data must be [a,b] for {s}", .{name});
            }
            const a = d.asArray();
            op.a = try decU32(ctx, &a[0]);
            op.b = try decU32(ctx, &a[1]);
        },
        .var_get, .var_get_f64 => op.var_id = try decU32(ctx, d),
        .var_set, .var_set_f64 => {
            try needObj(ctx, d, name);
            op.var_id = try reqU32(ctx, d, "var", name);
            op.value = try reqU32(ctx, d, "value", name);
        },
        .list_get, .list_get_f64 => {
            try needObj(ctx, d, name);
            op.list = try reqU32(ctx, d, "list", name);
            op.index = try reqU32(ctx, d, "index", name);
        },
        .list_replace, .list_replace_f64 => {
            try needObj(ctx, d, name);
            op.list = try reqU32(ctx, d, "list", name);
            op.index = try reqU32(ctx, d, "index", name);
            op.value = try reqU32(ctx, d, "value", name);
        },
        .list_push => {
            try needObj(ctx, d, name);
            op.list = try reqU32(ctx, d, "list", name);
            op.value = try reqU32(ctx, d, "value", name);
        },
        .list_insert => {
            try needObj(ctx, d, name);
            op.list = try reqU32(ctx, d, "list", name);
            op.index = try reqU32(ctx, d, "index", name);
            op.value = try reqU32(ctx, d, "value", name);
        },
        .list_delete => {
            try needObj(ctx, d, name);
            op.list = try reqU32(ctx, d, "list", name);
            op.index = try reqU32(ctx, d, "index", name);
        },
        .list_delete_all, .list_len, .list_contents => {
            if (d.isNumber()) {
                op.list = try decU32(ctx, d);
            } else {
                try needObj(ctx, d, name);
                op.list = try reqU32(ctx, d, "list", name);
            }
        },
        .list_index_of, .list_contains => {
            try needObj(ctx, d, name);
            op.list = try reqU32(ctx, d, "list", name);
            op.item = try reqU32(ctx, d, "item", name);
        },
        .list_zip => {
            try needObj(ctx, d, name);
            if (fieldOf(d, "op", null)) |f| {
                const s = try decStr(ctx, f);
                op.list_bin_op = listBinOpFromName(s) orelse return ctx.failFmt("unknown list binop: {s}", .{s});
            }
            op.dst = try reqU32(ctx, d, "dst", name);
            op.lhs = try reqU32(ctx, d, "lhs", name);
            op.rhs = try reqU32(ctx, d, "rhs", name);
            op.len = try reqU32(ctx, d, "len", name);
        },
        .list_map_scalar => {
            try needObj(ctx, d, name);
            if (fieldOf(d, "op", null)) |f| {
                const s = try decStr(ctx, f);
                op.list_bin_op = listBinOpFromName(s) orelse return ctx.failFmt("unknown list binop: {s}", .{s});
            }
            op.dst = try reqU32(ctx, d, "dst", name);
            op.src = try reqU32(ctx, d, "src", name);
            op.scalar = try reqU32(ctx, d, "scalar", name);
            op.len = try reqU32(ctx, d, "len", name);
        },
        .ctrl_if => {
            try needObj(ctx, d, name);
            op.cond = try reqU32(ctx, d, "cond", name);
            op.then_region = try reqRegion(ctx, d, "then_region", name);
            if (fieldOf(d, "else_region", null)) |f| {
                if (!f.isNull()) op.else_region = try reqRegion(ctx, d, "else_region", name);
            }
        },
        .ctrl_repeat => {
            try needObj(ctx, d, name);
            op.count = try reqU32(ctx, d, "count", name);
            op.init_args = try optU32Arr(ctx, d, "init_args");
            op.body = try reqRegion(ctx, d, "body", name);
        },
        .ctrl_for_each => {
            try needObj(ctx, d, name);
            op.var_id = try reqU32(ctx, d, "var", name);
            op.count = try reqU32(ctx, d, "count", name);
            op.init_args = try optU32Arr(ctx, d, "init_args");
            op.body = try reqRegion(ctx, d, "body", name);
        },
        .ctrl_while => {
            try needObj(ctx, d, name);
            op.init_args = try optU32Arr(ctx, d, "init_args");
            op.cond_region = try reqRegion(ctx, d, "cond_region", name);
            op.body_region = try reqRegion(ctx, d, "body_region", name);
        },
        .ctrl_forever => {
            try needObj(ctx, d, name);
            op.init_args = try optU32Arr(ctx, d, "init_args");
            op.body = try reqRegion(ctx, d, "body", name);
        },
        .ctrl_yield_values, .ctrl_continue => op.values = try decU32Arr(ctx, d),
        .ctrl_call => {
            try needObj(ctx, d, name);
            op.proc_id = try reqU32(ctx, d, "proc_id", name);
            op.args = try optU32Arr(ctx, d, "args");
        },
        .ctrl_return => {
            if (!d.isNull()) op.return_value = try decU32(ctx, d);
        },
        .ctrl_stop => {
            const s = try decStr(ctx, d);
            op.stop_kind = stopKindFromName(s) orelse return ctx.failFmt("unknown stop kind: {s}", .{s});
        },
        .yield => op.yield_kind = try decYieldKind(ctx, d),
        .host => {
            try needObj(ctx, d, name);
            const f = fieldOf(d, "op", null) orelse return ctx.fail("host op missing \"op\"");
            const s = try decStr(ctx, f);
            op.host_op = host_ops.hostOpFromName(s) orelse return ctx.failFmt("unknown host op: {s}", .{s});
            op.args = try optU32Arr(ctx, d, "args");
        },
        .ext_call => {
            try needObj(ctx, d, name);
            op.opcode = try reqU32(ctx, d, "opcode", name);
            op.args = try optU32Arr(ctx, d, "args");
            if (fieldOf(d, "fields", null)) |f| {
                if (!f.isArray()) return ctx.fail("ext fields must be array");
                const a = f.asArray();
                const fields = try ctx.allocator.alloc(StrPair, a.len);
                errdefer ctx.allocator.free(fields);
                for (a, 0..) |*e, i| {
                    if (!e.isArray() or e.asArray().len != 2) return ctx.fail("ext field must be [k,v]");
                    fields[i] = .{ .first = try decU32(ctx, &e.asArray()[0]), .second = try decU32(ctx, &e.asArray()[1]) };
                }
                op.fields = fields;
            }
        },
        .host_call => {
            try needObj(ctx, d, name);
            op.name_id = try reqU32(ctx, d, "name", name);
            op.args = try optU32Arr(ctx, d, "args");
        },
    }
    return op;
}

fn decOpNode(ctx: *Ctx, v: *const JsonValue) DecodeError!OpNode {
    if (!v.isObject()) return ctx.fail("op node must be object");
    const f = fieldOf(v, "op", null) orelse return ctx.fail("op node missing \"op\"");
    var node: OpNode = .{};
    node.op = try decOp(ctx, f);
    if (fieldOf(v, "results", null)) |r| {
        if (!r.isArray()) return ctx.fail("results must be array");
        const a = r.asArray();
        const results = try ctx.allocator.alloc(OpResult, a.len);
        errdefer ctx.allocator.free(results);
        for (a, 0..) |*e, i| try decOpResult(ctx, e, &results[i]);
        node.results = results;
    }
    node.effects = .{};
    if (fieldOf(v, "effects", null)) |e| {
        if (!e.isNull()) node.effects = try decEffect(ctx, e);
    }
    node.source = null;
    if (fieldOf(v, "source", null)) |s| {
        if (!s.isNull()) {
            var src: SourceRef = .{};
            try decSource(ctx, s, &src);
            node.source = src;
        }
    }
    return node;
}

fn decVarDecl(ctx: *Ctx, v: *const JsonValue, out: *VarDecl) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("var decl must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "scratch_id", "scratchId")) |f| out.scratch_id = try decStr(ctx, f);
    if (fieldOf(v, "name", null)) |f| out.name = try decStr(ctx, f);
    if (fieldOf(v, "scope", null)) |f| {
        const s = try decStr(ctx, f);
        out.scope = variableScopeFromName(s) orelse return ctx.failFmt("unknown scope: {s}", .{s});
    }
    if (fieldOf(v, "initial_number", "initialNumber")) |f| out.initial_number = try decF64(ctx, f);
    if (fieldOf(v, "facts", null)) |f| try decVarFacts(ctx, f, &out.facts);
}

fn decListDecl(ctx: *Ctx, v: *const JsonValue, out: *ListDecl) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("list decl must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "scratch_id", "scratchId")) |f| out.scratch_id = try decStr(ctx, f);
    if (fieldOf(v, "name", null)) |f| out.name = try decStr(ctx, f);
    if (fieldOf(v, "scope", null)) |f| {
        const s = try decStr(ctx, f);
        out.scope = variableScopeFromName(s) orelse return ctx.failFmt("unknown scope: {s}", .{s});
    }
    if (fieldOf(v, "initial_numbers", "initialNumbers")) |f| {
        if (!f.isArray()) return ctx.fail("initial_numbers must be array");
        const a = f.asArray();
        const nums = try ctx.allocator.alloc(f64, a.len);
        errdefer ctx.allocator.free(nums);
        for (a, 0..) |*e, i| nums[i] = try decF64(ctx, e);
        out.initial_numbers = nums;
    }
    if (fieldOf(v, "facts", null)) |f| try decListFacts(ctx, f, &out.facts);
}

fn decScript(ctx: *Ctx, v: *const JsonValue, out: *Script) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("script must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "hat", null)) |f| out.hat = try decHat(ctx, f);
    if (fieldOf(v, "restart_existing", "restartExisting")) |f| out.restart_existing = try decBool(ctx, f);
    if (fieldOf(v, "edge_activated", "edgeActivated")) |f| out.edge_activated = try decBool(ctx, f);
    if (fieldOf(v, "single_spawn", "singleSpawn")) |f| out.single_spawn = try decBool(ctx, f);
    if (fieldOf(v, "warp", null)) |f| out.warp = try decBool(ctx, f);
    if (fieldOf(v, "may_yield", "mayYield")) |f| out.may_yield = try decBool(ctx, f);
    if (fieldOf(v, "body", null)) |f| out.body = try decRegion(ctx, f);
    out.source = null;
    if (fieldOf(v, "source", null)) |f| {
        if (!f.isNull()) {
            var s: SourceRef = .{};
            try decSource(ctx, f, &s);
            out.source = s;
        }
    }
}

fn decProcedure(ctx: *Ctx, v: *const JsonValue, out: *Procedure) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("procedure must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "proccode", null)) |f| out.proccode = try decU32(ctx, f);
    if (fieldOf(v, "warp", null)) |f| out.warp = try decBool(ctx, f);
    if (fieldOf(v, "may_yield", "mayYield")) |f| out.may_yield = try decBool(ctx, f);
    if (fieldOf(v, "is_recursive", "isRecursive")) |f| out.is_recursive = try decBool(ctx, f);
    if (fieldOf(v, "params", null)) |f| {
        if (!f.isArray()) return ctx.fail("procedure.params must be array");
        const a = f.asArray();
        const params = try ctx.allocator.alloc(BlockParam, a.len);
        errdefer ctx.allocator.free(params);
        for (a, 0..) |*e, i| try decBlockParam(ctx, e, &params[i]);
        out.params = params;
    }
    out.return_type = null;
    if (fieldOf(v, "return_type", "returnType")) |f| {
        if (!f.isNull()) out.return_type = try decValType(ctx, f);
    }
    if (fieldOf(v, "effects", null)) |f| out.effects = try decEffect(ctx, f);
    if (fieldOf(v, "body", null)) |f| out.body = try decRegion(ctx, f);
}

fn decTarget(ctx: *Ctx, v: *const JsonValue, out: *Target) DecodeError!void {
    out.* = .{};
    if (!v.isObject()) return ctx.fail("target must be object");
    if (fieldOf(v, "id", null)) |f| out.id = try decU32(ctx, f);
    if (fieldOf(v, "kind", null)) |f| {
        const s = try decStr(ctx, f);
        out.kind = targetKindFromName(s) orelse return ctx.failFmt("unknown target kind: {s}", .{s});
    }
    if (fieldOf(v, "name", null)) |f| out.name = try decStr(ctx, f);
    if (fieldOf(v, "variables", null)) |f| {
        if (!f.isArray()) return ctx.fail("variables must be array");
        const a = f.asArray();
        const vars = try ctx.allocator.alloc(VarDecl, a.len);
        errdefer ctx.allocator.free(vars);
        for (a, 0..) |*e, i| try decVarDecl(ctx, e, &vars[i]);
        out.variables = vars;
    }
    if (fieldOf(v, "lists", null)) |f| {
        if (!f.isArray()) return ctx.fail("lists must be array");
        const a = f.asArray();
        const lists = try ctx.allocator.alloc(ListDecl, a.len);
        errdefer ctx.allocator.free(lists);
        for (a, 0..) |*e, i| try decListDecl(ctx, e, &lists[i]);
        out.lists = lists;
    }
    if (fieldOf(v, "procedures", null)) |f| {
        if (!f.isArray()) return ctx.fail("procedures must be array");
        const a = f.asArray();
        const procs = try ctx.allocator.alloc(Procedure, a.len);
        errdefer ctx.allocator.free(procs);
        for (a, 0..) |*e, i| try decProcedure(ctx, e, &procs[i]);
        out.procedures = procs;
    }
    if (fieldOf(v, "scripts", null)) |f| {
        if (!f.isArray()) return ctx.fail("scripts must be array");
        const a = f.asArray();
        const scripts = try ctx.allocator.alloc(Script, a.len);
        errdefer ctx.allocator.free(scripts);
        for (a, 0..) |*e, i| try decScript(ctx, e, &scripts[i]);
        out.scripts = scripts;
    }
}

fn decodeModule(ctx: *Ctx, json_value: *const JsonValue) DecodeError!Module {
    if (!json_value.isObject()) return ctx.fail("module must be object");
    var m: Module = .{};
    if (fieldOf(json_value, "schema_version", "schemaVersion")) |f| m.schema_version = try decU32(ctx, f);
    if (fieldOf(json_value, "name", null)) |f| m.name = try decStr(ctx, f);
    if (fieldOf(json_value, "features", null)) |f| {
        if (!f.isArray()) return ctx.fail("features must be array");
        const a = f.asArray();
        const feats = try ctx.allocator.alloc([]const u8, a.len);
        errdefer ctx.allocator.free(feats);
        for (a, 0..) |*e, i| feats[i] = try decStr(ctx, e);
        m.features = feats;
    }
    if (fieldOf(json_value, "strings", null)) |f| {
        if (!f.isArray()) return ctx.fail("strings must be array");
        const a = f.asArray();
        const strs = try ctx.allocator.alloc([]const u8, a.len);
        errdefer ctx.allocator.free(strs);
        for (a, 0..) |*e, i| strs[i] = try decStr(ctx, e);
        m.strings = strs;
    }
    if (fieldOf(json_value, "broadcasts", null)) |f| {
        if (!f.isArray()) return ctx.fail("broadcasts must be array");
        const a = f.asArray();
        const bcs = try ctx.allocator.alloc(BroadcastDecl, a.len);
        errdefer ctx.allocator.free(bcs);
        for (a, 0..) |*e, i| {
            bcs[i] = .{};
            if (!e.isObject()) return ctx.fail("broadcast must be object");
            if (fieldOf(e, "id", null)) |bf| bcs[i].id = try decU32(ctx, bf);
            if (fieldOf(e, "name", null)) |bf| bcs[i].name = try decU32(ctx, bf);
        }
        m.broadcasts = bcs;
    }
    if (fieldOf(json_value, "targets", null)) |f| {
        if (!f.isArray()) return ctx.fail("targets must be array");
        const a = f.asArray();
        const targets = try ctx.allocator.alloc(Target, a.len);
        errdefer ctx.allocator.free(targets);
        for (a, 0..) |*e, i| try decTarget(ctx, e, &targets[i]);
        m.targets = targets;
    }
    if (fieldOf(json_value, "scratch_meta", "scratchMeta")) |f| {
        if (!f.isNull()) {
            if (!f.isObject()) return ctx.fail("scratch_meta must be object");
            var meta: ScratchMetadata = .{};
            if (fieldOf(f, "monitors", null)) |mf| {
                if (!mf.isArray()) return ctx.fail("monitors must be array");
                meta.monitors = try ctx.allocator.dupe(JsonValue, mf.asArray());
            }
            if (fieldOf(f, "extensions", null)) |mf| {
                if (!mf.isArray()) return ctx.fail("extensions must be array");
                const a = mf.asArray();
                const exts = try ctx.allocator.alloc([]const u8, a.len);
                errdefer ctx.allocator.free(exts);
                for (a, 0..) |*e, i| exts[i] = try decStr(ctx, e);
                meta.extensions = exts;
            }
            if (fieldOf(f, "meta", null)) |mf| meta.meta = mf.*;
            m.scratch_meta = meta;
        }
    }
    return m;
}

pub fn moduleFromJson(allocator: Allocator, json_value: JsonValue) DecodeError!Module {
    var ctx = Ctx{ .allocator = allocator };
    return decodeModule(&ctx, &json_value);
}

/// Bool/out-param form mirroring the C++ overload; on failure `err_msg`
/// receives the first failure message (allocator-owned or a literal).
pub fn moduleFromJsonOut(allocator: Allocator, json_value: JsonValue, out: *Module, err_msg: *[]const u8) bool {
    var ctx = Ctx{ .allocator = allocator };
    out.* = decodeModule(&ctx, &json_value) catch {
        err_msg.* = ctx.err_msg;
        return false;
    };
    err_msg.* = "";
    return true;
}

pub fn moduleFromJsonOptional(allocator: Allocator, json_value: JsonValue) ?Module {
    return moduleFromJson(allocator, json_value) catch null;
}

// ---------- tests ----------

const testing = std.testing;

test "op kind serde names round-trip (89)" {
    try testing.expectEqual(@as(usize, 89), std.meta.fields(OpKind).len);
    try testing.expectEqual(@as(usize, 89), op_kind_serde_names.len);
    try testing.expectEqual(@as(u32, 89), kOpKindCount);
    inline for (std.meta.fields(OpKind)) |field| {
        const kind: OpKind = @enumFromInt(field.value);
        try testing.expectEqual(kind, opKindFromSerdeName(opKindSerdeName(kind)).?);
        try testing.expectEqualStrings(field.name, opKindSerdeName(kind));
    }
    try testing.expect(opKindFromSerdeName("nope") == null);
}

test "op factories and default effects" {
    try testing.expectEqual(@as(u16, 0), Op.constF64(1.5).defaultEffects().bits);
    try testing.expectEqual(@as(u16, 0x0002), Op.varSet(0, 1).defaultEffects().bits);
    try testing.expectEqual(@as(u16, 0x0010), Op.scRandom(1, 2).defaultEffects().bits);
    try testing.expectEqual(@as(u16, 0x0040), Op.makeYield(.loop()).defaultEffects().bits);
    try testing.expectEqual(@as(u16, 0x000C), Op.listZip(0, 1, 2, .add, 3).defaultEffects().bits);
    try testing.expectEqual(@as(u16, 0x00FF), Op.ctrlCall(0, &.{}).defaultEffects().bits);

    var body_ops = [_]OpNode{OpNode.makeVoid(Op.varSet(0, 1))};
    var body: Region = .{ .ops = &body_ops };
    const rep = Op.ctrlRepeat(5, &.{}, &body);
    try testing.expectEqual(@as(u16, 0x0002), rep.defaultEffects().bits);
    const fe = Op.ctrlForEach(0, 5, &.{}, &body);
    try testing.expectEqual(@as(u16, 0x0002), fe.defaultEffects().bits);
}

test "direct uses and remap" {
    const alloc = testing.allocator;
    const add = Op.scAdd(1, 2);
    const du = try add.directUses(alloc);
    defer alloc.free(du);
    try testing.expectEqualSlices(ValueId, &.{ 1, 2 }, du);

    var call_args = [_]ValueId{ 7, 8 };
    var call = Op.ctrlCall(0, &call_args);
    const plus_one = struct {
        fn f(v: ValueId) ValueId {
            return v + 1;
        }
    }.f;
    remapOpUses(&call, plus_one);
    try testing.expectEqual(@as(ValueId, 8), call.args[0]);
    try testing.expectEqual(@as(ValueId, 9), call.args[1]);

    var inner_ops = [_]OpNode{OpNode.makeVoid(Op.varSet(0, 42))};
    var inner: Region = .{ .ops = &inner_ops };
    var init_args = [_]ValueId{9};
    const nested = Op.ctrlRepeat(3, &init_args, &inner);
    const uses = try nested.uses(alloc);
    defer alloc.free(uses);
    try testing.expectEqualSlices(ValueId, &.{ 3, 9, 42 }, uses);
}

test "module intern and json round-trip" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var module = Module.empty("roundtrip");
    try testing.expectEqual(@as(StrId, 0), try module.internString(alloc, "hello"));
    try testing.expectEqual(@as(StrId, 0), try module.internString(alloc, "hello"));
    try testing.expectEqualStrings("hello", module.stringAt(0));
    try testing.expectEqualStrings("<invalid-str>", module.stringAt(99));
    try module.addFeature(alloc, "feat");
    try module.addFeature(alloc, "feat");
    try testing.expectEqual(@as(usize, 1), module.features.len);

    const node = try OpNode.single(alloc, Op.constF64(3.25), 1, types.valTypeFromName("f64").?, .{});
    var script_ops = [_]OpNode{node};
    var scripts = [_]Script{.{
        .id = 0,
        .hat = .green_flag(),
        .body = .{ .ops = &script_ops },
    }};
    const target = Target{
        .id = 0,
        .kind = .sprite,
        .name = "Sprite1",
        .scripts = &scripts,
    };
    module.targets = try alloc.dupe(Target, &.{target});

    const json_value = try moduleToJson(alloc, &module);
    const decoded = try moduleFromJson(alloc, json_value);
    try testing.expectEqual(module.schema_version, decoded.schema_version);
    try testing.expectEqualStrings(module.name, decoded.name);
    try testing.expectEqual(module.features.len, decoded.features.len);
    try testing.expectEqual(module.strings.len, decoded.strings.len);
    try testing.expectEqual(module.targets.len, decoded.targets.len);
    try testing.expectEqual(module.targets[0].id, decoded.targets[0].id);
    try testing.expectEqual(module.targets[0].kind, decoded.targets[0].kind);
    try testing.expectEqual(module.targets[0].variables.len, decoded.targets[0].variables.len);
    try testing.expectEqual(module.targets[0].lists.len, decoded.targets[0].lists.len);
    try testing.expectEqual(module.targets[0].procedures.len, decoded.targets[0].procedures.len);
    try testing.expectEqual(module.targets[0].scripts.len, decoded.targets[0].scripts.len);
    try testing.expect(module.targets[0].scripts[0].eql(&decoded.targets[0].scripts[0]));
    try testing.expect(module.targets[0].eql(&decoded.targets[0]));
    try testing.expect(module.eql(&decoded));
    try testing.expectEqual(@as(u32, 2), decoded.schema_version);
    try testing.expectEqualStrings("Sprite1", decoded.targets[0].name);
    try testing.expectEqual(@as(usize, 1), decoded.targets[0].scripts.len);
}

test "hat and yield kind names" {
    try testing.expectEqualStrings("key_pressed", HatKind.key_pressed("a").kindName());
    try testing.expect(HatKind.key_pressed("a").hasValue());
    try testing.expect(!HatKind.green_flag().hasValue());
    try testing.expectEqual(HatKind.Kind.broadcast, hatKindFromName("broadcast").?);
    try testing.expectEqualStrings("wait_poll", YieldKind.wait_poll(.glide).kindName());
    try testing.expectEqual(PollOp.glide, pollOpFromName("glide").?);
    try testing.expectEqual(StopKind.delete_clone, stopKindFromName("delete_clone").?);
}

test "op eql and clone" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var inner_ops = [_]OpNode{OpNode.makeVoid(Op.f64Add(1, 2))};
    var inner: Region = .{ .ops = &inner_ops };
    var init_args = [_]ValueId{ 1, 2 };
    const orig = Op.ctrlRepeat(3, &init_args, &inner);
    try testing.expect(orig.eql(&orig));
    const cloned = try orig.clone(alloc);
    try testing.expect(orig.eql(&cloned));
    var mutated = cloned;
    mutated.count = 4;
    try testing.expect(!orig.eql(&mutated));
}
