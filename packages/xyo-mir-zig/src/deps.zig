//! Script-to-script memory dependency analysis (port of C++ `xyo_mir/deps.{hpp,cpp}`,
//! itself a port of Rust `src/analysis/deps.rs`).
//!
//! For every script we collect the read/write memory keys it (transitively)
//! touches, whether it may spawn/stop threads, whether it contains unknown
//! ops, and whether it must stay on the main thread.  From Bernstein's
//! conditions we build the undirected conflict graph, its connected
//! components (the parallel groups) and the directed event-spawn edges
//! (broadcast / backdrop switch / clone).
//!
//! Sibling modules (real `xyo-mir-zig` shapes): `mir.zig` provides
//! `Module{targets,strings}` with `stringAt`, `Target{id,variables,lists,
//! procedures,scripts}`, `Script{id,hat,body}`, `Procedure{id,body}`,
//! `Region{params,ops}`, `OpNode{op,results,effects}`, `Op` with snake_case
//! fields (`kind`, `str_value`, `var_id`, `list`, `lhs`, `rhs`, `dst`,
//! `src`, `proc_id`, `args`, `host_op`, `opcode`, `name_id`, and `*Region`
//! fields `body`, `then_region`, `else_region` (optional), `cond_region`,
//! `body_region`), snake_case `OpKind` tags, `HatKind{kind,value}` with
//! `kindName()`/`hasValue()`, and `VariableScope{.global,.sprite}`.
//! `OpNode.effects` is `types.EffectMask` (`.bits`, `.intersects`,
//! `.isPure`, `SPAWNS_OR_STOPS`).  `host_ops.zig` provides `HostOp`
//! (CamelCase tags) and `hostOpName`.  `json.zig` provides `JsonValue`
//! (tags `null`, `bool`, `number`, `string` ([]u8, owned), `array`,
//! `object` (`StringHashMap(JsonValue)` with owned keys)).
//!
//! Ownership: every allocation comes from the caller-supplied allocator.
//! Strings inside summaries/edges are borrowed from the module (hat
//! values, interned strings) or from slices handed to `pushNote`; the
//! allocator/module must outlive the graph.  Free with
//! `DependencyGraph.deinit`.

const std = @import("std");
const mir = @import("mir.zig");
const json = @import("json.zig");
const host_ops = @import("host_ops.zig");
const flow_graph = @import("flow_graph.zig");
const cfg_type_hint = @import("cfg_type_hint.zig");

/// Flow-graph types re-exported here (C++ `xyo::mir::analysis` bundles
/// deps + flow graph + cfg type hints in one namespace; the package
/// root mirrors that with `pub const analysis = deps`).
pub const FlowGraph = flow_graph.FlowGraph;
pub const FlowNode = flow_graph.FlowNode;
pub const FlowNodeKind = flow_graph.FlowNodeKind;
pub const BlockNavInfo = flow_graph.BlockNavInfo;
pub const BlockLookupFn = flow_graph.BlockLookupFn;
pub const BlockLookupFnPlain = flow_graph.BlockLookupFnPlain;
pub const buildFlowGraphFromLookup = flow_graph.buildFlowGraphFromLookup;
pub const buildFlowGraphFromLookupPlain = flow_graph.buildFlowGraphFromLookupPlain;
pub const build_flow_graph_from_lookup = flow_graph.buildFlowGraphFromLookup;
pub const build_flow_graph_from_lookup_plain = flow_graph.buildFlowGraphFromLookupPlain;
pub const cfgNumericShadowWorthAnalyzing = cfg_type_hint.cfgNumericShadowWorthAnalyzing;
pub const cfg_numeric_shadow_worth_analyzing = cfg_type_hint.cfgNumericShadowWorthAnalyzing;

pub const Allocator = std.mem.Allocator;
pub const ValueId = u32;
pub const VarId = u32;
pub const ListId = u32;
pub const ProcId = u32;

/// EffectMask.SPAWNS_OR_STOPS (types.hpp / types.zig).
pub const spawns_or_stops_bit: u16 = 0x0080;

// ---------------------------------------------------------------------------
// Enums and their serde names
// ---------------------------------------------------------------------------

/// Fine-grained per-target attribute key (Rust `TargetField`).
pub const TargetField = enum {
    x,
    y,
    dir,
    size,
    visible,
    rot_style,
    costume,
    effect,
    layer,
    bubble,
    drag,
    volume,
    sfx,
};

pub fn targetFieldName(field: TargetField) []const u8 {
    return switch (field) {
        .x => "x",
        .y => "y",
        .dir => "dir",
        .size => "size",
        .visible => "visible",
        .rot_style => "rot_style",
        .costume => "costume",
        .effect => "effect",
        .layer => "layer",
        .bubble => "bubble",
        .drag => "drag",
        .volume => "volume",
        .sfx => "sfx",
    };
}

pub fn targetFieldFromName(name: []const u8) ?TargetField {
    if (std.mem.eql(u8, name, "x")) return .x;
    if (std.mem.eql(u8, name, "y")) return .y;
    if (std.mem.eql(u8, name, "dir")) return .dir;
    if (std.mem.eql(u8, name, "size")) return .size;
    if (std.mem.eql(u8, name, "visible")) return .visible;
    if (std.mem.eql(u8, name, "rot_style")) return .rot_style;
    if (std.mem.eql(u8, name, "costume")) return .costume;
    if (std.mem.eql(u8, name, "effect")) return .effect;
    if (std.mem.eql(u8, name, "layer")) return .layer;
    if (std.mem.eql(u8, name, "bubble")) return .bubble;
    if (std.mem.eql(u8, name, "drag")) return .drag;
    if (std.mem.eql(u8, name, "volume")) return .volume;
    if (std.mem.eql(u8, name, "sfx")) return .sfx;
    return null;
}

/// Runtime-wide shared state key (Rust `GlobalKey`).
pub const GlobalKey = enum {
    io,
    timer,
    monitor,
    say,
    audio,
    counter,
    backdrop,
    pen,
};

pub fn globalKeyName(key: GlobalKey) []const u8 {
    return switch (key) {
        .io => "io",
        .timer => "timer",
        .monitor => "monitor",
        .say => "say",
        .audio => "audio",
        .counter => "counter",
        .backdrop => "backdrop",
        .pen => "pen",
    };
}

pub fn globalKeyFromName(name: []const u8) ?GlobalKey {
    if (std.mem.eql(u8, name, "io")) return .io;
    if (std.mem.eql(u8, name, "timer")) return .timer;
    if (std.mem.eql(u8, name, "monitor")) return .monitor;
    if (std.mem.eql(u8, name, "say")) return .say;
    if (std.mem.eql(u8, name, "audio")) return .audio;
    if (std.mem.eql(u8, name, "counter")) return .counter;
    if (std.mem.eql(u8, name, "backdrop")) return .backdrop;
    if (std.mem.eql(u8, name, "pen")) return .pen;
    return null;
}

/// Why a script cannot go to a worker (Rust `AccessNoteKind`).
pub const AccessNoteKind = enum {
    unknown,
    spawn,
    main_thread,
    var_dynamic,
};

pub fn accessNoteKindName(kind: AccessNoteKind) []const u8 {
    return switch (kind) {
        .unknown => "unknown",
        .spawn => "spawn",
        .main_thread => "main_thread",
        .var_dynamic => "var_dynamic",
    };
}

pub fn accessNoteKindFromName(name: []const u8) ?AccessNoteKind {
    if (std.mem.eql(u8, name, "unknown")) return .unknown;
    if (std.mem.eql(u8, name, "spawn")) return .spawn;
    if (std.mem.eql(u8, name, "main_thread")) return .main_thread;
    if (std.mem.eql(u8, name, "var_dynamic")) return .var_dynamic;
    return null;
}

// ---------------------------------------------------------------------------
// Memory keys
// ---------------------------------------------------------------------------

/// A memory resource tracked for conflict detection.  Global-scope
/// variables/lists are normalized to `target_id = 0` by the analysis.
///
/// Ordering matches Rust's derived `Ord`: kind (Var < List < Field <
/// Global), then target_id, then var_id / list_id / field / key.  Only the
/// fields meaningful for `kind` participate; constructors zero the rest
/// (mirroring the C++ struct), so `hash` can mix every field.
pub const MemKey = struct {
    pub const Kind = enum(u8) {
        @"var",
        list,
        field,
        global,
    };

    kind: Kind = .@"var",
    target_id: u32 = 0,
    /// var_id for `.var`, list_id for `.list`; unused (0) otherwise.
    id: u32 = 0,
    field: TargetField = .x,
    key: GlobalKey = .io,

    pub fn varKey(target_id: u32, var_id: VarId) MemKey {
        return .{ .kind = .@"var", .target_id = target_id, .id = var_id };
    }

    pub fn listKey(target_id: u32, list_id: ListId) MemKey {
        return .{ .kind = .list, .target_id = target_id, .id = list_id };
    }

    pub fn makeField(target_id: u32, f: TargetField) MemKey {
        return .{ .kind = .field, .target_id = target_id, .field = f };
    }

    pub fn global(g: GlobalKey) MemKey {
        return .{ .kind = .global, .key = g };
    }

    /// Rust/C++-style constructor aliases (package test/spec names).
    pub fn variable(target_id: u32, var_id: VarId) MemKey {
        return varKey(target_id, var_id);
    }

    pub fn list(target_id: u32, list_id: ListId) MemKey {
        return listKey(target_id, list_id);
    }

    pub fn make_field(target_id: u32, f: TargetField) MemKey {
        return makeField(target_id, f);
    }

    pub fn less_than(self: MemKey, other: MemKey) bool {
        return self.order(other) == .lt;
    }

    pub fn eql(a: MemKey, b: MemKey) bool {
        if (a.kind != b.kind) return false;
        return switch (a.kind) {
            .@"var", .list => a.target_id == b.target_id and a.id == b.id,
            .field => a.target_id == b.target_id and a.field == b.field,
            .global => a.key == b.key,
        };
    }

    pub fn order(a: MemKey, b: MemKey) std.math.Order {
        const ka = @intFromEnum(a.kind);
        const kb = @intFromEnum(b.kind);
        if (ka != kb) return std.math.order(ka, kb);
        return switch (a.kind) {
            .@"var", .list => order2(a.target_id, b.target_id, a.id, b.id),
            .field => order2(a.target_id, b.target_id, @as(u32, @intFromEnum(a.field)), @as(u32, @intFromEnum(b.field))),
            .global => std.math.order(@as(u32, @intFromEnum(a.key)), @as(u32, @intFromEnum(b.key))),
        };
    }

    fn order2(a1: u32, b1: u32, a2: u32, b2: u32) std.math.Order {
        if (a1 != b1) return std.math.order(a1, b1);
        return std.math.order(a2, b2);
    }

    /// C++ `MemKeyHash`: mix kind/target/id/field/key in that order.
    pub fn hash(self: MemKey) u64 {
        var h: u64 = @as(u64, @intFromEnum(self.kind)) +% 0x9e3779b97f4a7c15;
        const mix = struct {
            fn mix(hp: *u64, v: u64) void {
                hp.* ^= v +% 0x9e3779b97f4a7c15 +% (hp.* << 6) +% (hp.* >> 2);
            }
        }.mix;
        mix(&h, self.target_id);
        mix(&h, self.id);
        mix(&h, @as(u64, @intFromEnum(self.field)));
        mix(&h, @as(u64, @intFromEnum(self.key)));
        return h;
    }
};

pub fn memKeyKindName(kind: MemKey.Kind) []const u8 {
    return switch (kind) {
        .@"var" => "var",
        .list => "list",
        .field => "field",
        .global => "global",
    };
}

pub fn memKeyHash(key: MemKey) u64 {
    return key.hash();
}

/// Sorted, duplicate-free `MemKey` slices (order: `MemKey.order`), the
/// Zig stand-in for C++ `std::set<MemKey>`.
pub fn memKeySliceLowerBound(keys: []const MemKey, key: MemKey) usize {
    var lo: usize = 0;
    var hi: usize = keys.len;
    while (lo < hi) {
        const mid = lo + (hi - lo) / 2;
        if (keys[mid].order(key) == .lt) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

pub fn memKeySliceContains(keys: []const MemKey, key: MemKey) bool {
    const i = memKeySliceLowerBound(keys, key);
    return i < keys.len and keys[i].eql(key);
}

pub fn memKeySliceInsert(alloc: Allocator, keys: *[]MemKey, key: MemKey) !void {
    const i = memKeySliceLowerBound(keys.*, key);
    if (i < keys.*.len and keys.*[i].eql(key)) return;
    const out = try alloc.alloc(MemKey, keys.*.len + 1);
    @memcpy(out[0..i], keys.*[0..i]);
    out[i] = key;
    @memcpy(out[i + 1 ..], keys.*[i..]);
    alloc.free(keys.*);
    keys.* = out;
}

pub fn memKeySliceEql(a: []const MemKey, b: []const MemKey) bool {
    if (a.len != b.len) return false;
    for (a, b) |x, y| {
        if (!x.eql(y)) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Per-script summary
// ---------------------------------------------------------------------------

/// Diagnostic note explaining why a script is not worker-safe.
pub const AccessNote = struct {
    kind: AccessNoteKind = .unknown,
    op: []const u8 = "",
    detail: []const u8 = "",

    pub fn eql(a: AccessNote, b: AccessNote) bool {
        return a.kind == b.kind and std.mem.eql(u8, a.op, b.op) and
            std.mem.eql(u8, a.detail, b.detail);
    }
};

/// Static access summary for one script (procedure calls included
/// transitively).  `reads`/`writes` are sorted, duplicate-free slices.
pub const ScriptSummary = struct {
    target_id: u32 = 0,
    script_id: u32 = 0,
    hat: mir.HatKind = .{},
    reads: []MemKey = &.{},
    writes: []MemKey = &.{},
    spawns_or_stops: bool = false,
    has_unknown: bool = false,
    var_dynamic: bool = false,
    main_thread: bool = false,
    notes: []AccessNote = &.{},

    pub fn deinit(self: *ScriptSummary, alloc: Allocator) void {
        alloc.free(self.reads);
        alloc.free(self.writes);
        alloc.free(self.notes);
        self.* = .{};
    }

    /// Does not change the scheduler topology and runs no unknown op.
    pub fn safe(self: *const ScriptSummary) bool {
        return !self.spawns_or_stops and !self.has_unknown;
    }

    /// Safe to run on a worker thread instead of the main thread.
    pub fn workerSafe(self: *const ScriptSummary) bool {
        return self.safe() and !self.main_thread;
    }
    pub fn worker_safe(self: *const ScriptSummary) bool {
        return self.workerSafe();
    }

    /// Bernstein conditions: (W1 ∩ W2) ∪ (W1 ∩ R2) ∪ (R1 ∩ W2) ≠ ∅.
    /// Read-read pairs never conflict.
    pub fn conflictsMemory(self: *const ScriptSummary, other: *const ScriptSummary) bool {
        for (self.writes) |w| {
            if (memKeySliceContains(other.writes, w) or memKeySliceContains(other.reads, w)) return true;
        }
        for (self.reads) |r| {
            if (memKeySliceContains(other.writes, r)) return true;
        }
        return false;
    }
    pub fn conflicts_memory(self: *const ScriptSummary, other: *const ScriptSummary) bool {
        return self.conflictsMemory(other);
    }

    /// Append a diagnostic note (max 8, deduplicated by (kind, op)).
    pub fn pushNote(self: *ScriptSummary, alloc: Allocator, kind: AccessNoteKind, op: []const u8, detail: []const u8) !void {
        if (self.notes.len >= 8) return;
        for (self.notes) |n| {
            if (n.kind == kind and std.mem.eql(u8, n.op, op)) return;
        }
        const out = try alloc.alloc(AccessNote, self.notes.len + 1);
        @memcpy(out[0..self.notes.len], self.notes);
        out[self.notes.len] = .{ .kind = kind, .op = op, .detail = detail };
        alloc.free(self.notes);
        self.notes = out;
    }
    pub fn push_note(self: *ScriptSummary, alloc: Allocator, kind: AccessNoteKind, op: []const u8, detail: []const u8) !void {
        return self.pushNote(alloc, kind, op, detail);
    }

    pub fn eql(self: *const ScriptSummary, other: *const ScriptSummary) bool {
        if (self.target_id != other.target_id or self.script_id != other.script_id) return false;
        if (self.hat.kind != other.hat.kind or !std.mem.eql(u8, self.hat.value, other.hat.value)) return false;
        if (!memKeySliceEql(self.reads, other.reads) or !memKeySliceEql(self.writes, other.writes)) return false;
        if (self.spawns_or_stops != other.spawns_or_stops or
            self.has_unknown != other.has_unknown or
            self.var_dynamic != other.var_dynamic or
            self.main_thread != other.main_thread) return false;
        if (self.notes.len != other.notes.len) return false;
        for (self.notes, other.notes) |a, b| {
            if (!a.eql(b)) return false;
        }
        return true;
    }
};

// ---------------------------------------------------------------------------
// Graph edges / whole graph
// ---------------------------------------------------------------------------

/// Which hat another script starts (Rust `SpawnKind`).
pub const SpawnKind = struct {
    pub const Kind = enum {
        broadcast,
        backdrop_switch,
        clone,
    };

    kind: Kind = .clone,
    /// Broadcast/backdrop name; empty for clone.
    value: []const u8 = "",

    pub fn broadcast(name: []const u8) SpawnKind {
        return .{ .kind = .broadcast, .value = name };
    }

    pub fn backdrop_switch(name: []const u8) SpawnKind {
        return .{ .kind = .backdrop_switch, .value = name };
    }

    pub fn clone() SpawnKind {
        return .{};
    }

    pub fn kindName(self: SpawnKind) []const u8 {
        return spawnKindName(self.kind);
    }

    pub fn eql(a: SpawnKind, b: SpawnKind) bool {
        return a.kind == b.kind and std.mem.eql(u8, a.value, b.value);
    }
};

pub fn spawnKindName(kind: SpawnKind.Kind) []const u8 {
    return switch (kind) {
        .broadcast => "broadcast",
        .backdrop_switch => "backdrop_switch",
        .clone => "clone",
    };
}

pub fn spawnKindFromName(name: []const u8) ?SpawnKind.Kind {
    if (std.mem.eql(u8, name, "broadcast")) return .broadcast;
    if (std.mem.eql(u8, name, "backdrop_switch")) return .backdrop_switch;
    if (std.mem.eql(u8, name, "clone")) return .clone;
    return null;
}

/// Directed edge: script `a` starts script `b`'s hat.
pub const SpawnEdge = struct {
    a: usize = 0,
    b: usize = 0,
    kind: SpawnKind = .{},

    pub fn eql(x: SpawnEdge, y: SpawnEdge) bool {
        return x.a == y.a and x.b == y.b and x.kind.eql(y.kind);
    }
};

/// Undirected conflict edge (a < b) plus the memory keys causing it.
/// `keys` is the Bernstein intersection in `MemKey` order (empty when the
/// conflict is only because a script is unsafe).
pub const ConflictEdge = struct {
    a: usize = 0,
    b: usize = 0,
    keys: []MemKey = &.{},

    pub fn deinit(self: *ConflictEdge, alloc: Allocator) void {
        alloc.free(self.keys);
    }

    pub fn eql(a: ConflictEdge, b: ConflictEdge) bool {
        if (a.a != b.a or a.b != b.b or a.keys.len != b.keys.len) return false;
        for (a.keys, b.keys) |x, y| {
            if (!x.eql(y)) return false;
        }
        return true;
    }
};

/// The module's script dependency/conflict/spawn graph.
pub const DependencyGraph = struct {
    scripts: []ScriptSummary = &.{},
    /// Undirected conflict edges (a < b).
    conflicts: []ConflictEdge = &.{},
    /// Connected components of `scripts` (groups are mutually independent).
    parallel_groups: [][]usize = &.{},
    /// Directed event-start edges (broadcast / backdrop switch / clone).
    spawn_edges: []SpawnEdge = &.{},

    pub fn deinit(self: *DependencyGraph, alloc: Allocator) void {
        for (self.scripts) |*s| s.deinit(alloc);
        alloc.free(self.scripts);
        for (self.conflicts) |*e| e.deinit(alloc);
        alloc.free(self.conflicts);
        for (self.parallel_groups) |g| alloc.free(g);
        alloc.free(self.parallel_groups);
        alloc.free(self.spawn_edges);
        self.* = .{};
    }

    pub fn eql(a: *const DependencyGraph, b: *const DependencyGraph) bool {
        if (a.scripts.len != b.scripts.len or a.conflicts.len != b.conflicts.len or
            a.parallel_groups.len != b.parallel_groups.len or
            a.spawn_edges.len != b.spawn_edges.len) return false;
        for (a.scripts, b.scripts) |x, y| {
            if (!x.eql(&y)) return false;
        }
        for (a.conflicts, b.conflicts) |x, y| {
            if (!x.eql(y)) return false;
        }
        for (a.parallel_groups, b.parallel_groups) |x, y| {
            if (!std.mem.eql(usize, x, y)) return false;
        }
        for (a.spawn_edges, b.spawn_edges) |x, y| {
            if (!x.eql(y)) return false;
        }
        return true;
    }

    /// Graphviz DOT (scripts, conflict edges, spawn edges).
    pub fn toDot(self: *const DependencyGraph, alloc: Allocator) ![]u8 {
        var out: std.ArrayList(u8) = .empty;
        defer out.deinit(alloc);
        try out.appendSlice(alloc, "graph dependencies {\n");
        for (self.scripts, 0..) |*s, i| {
            const tag: []const u8 = if (s.workerSafe()) "worker" else if (s.safe()) "main" else "serial";
            try appendFmt(alloc, &out, "  {d} [label=\"t{d}:s{d} ({s})\"];\n", .{ i, s.target_id, s.script_id, tag });
        }
        for (self.conflicts) |e| {
            try appendFmt(alloc, &out, "  {d} -- {d};\n", .{ e.a, e.b });
        }
        for (self.spawn_edges) |edge| {
            const owned = edge.kind.kind != .clone;
            const lbl: []const u8 = switch (edge.kind.kind) {
                .broadcast => try std.fmt.allocPrint(alloc, "broadcast:{s}", .{edge.kind.value}),
                .backdrop_switch => try std.fmt.allocPrint(alloc, "backdrop:{s}", .{edge.kind.value}),
                .clone => "clone",
            };
            defer if (owned) alloc.free(lbl);
            try appendFmt(alloc, &out, "  {d} -- {d} [style=dashed, label=\"{s}\"];\n", .{ edge.a, edge.b, lbl });
        }
        try out.appendSlice(alloc, "}\n");
        return out.toOwnedSlice(alloc);
    }

    pub fn to_dot(self: *const DependencyGraph, alloc: Allocator) ![]u8 {
        return self.toDot(alloc);
    }
};

fn appendFmt(alloc: Allocator, out: *std.ArrayList(u8), comptime fmt: []const u8, args: anytype) !void {
    const piece = try std.fmt.allocPrint(alloc, fmt, args);
    defer alloc.free(piece);
    try out.appendSlice(alloc, piece);
}

// ---------------------------------------------------------------------------
// JSON conversion (Rust serde shape; conflict keys are not serialized:
// conflicts are [a, b] pairs, empty notes / spawn_edges are omitted)
// ---------------------------------------------------------------------------

fn numberJson(v: f64) json.JsonValue {
    return .{ .number = v };
}

fn stringJsonAlloc(alloc: Allocator, s: []const u8) !json.JsonValue {
    return .{ .string = try alloc.dupe(u8, s) };
}

fn boolJson(b: bool) json.JsonValue {
    return .{ .bool = b };
}

const JsonEntry = struct {
    key: []const u8,
    value: json.JsonValue,
};

fn objectJson(alloc: Allocator, entries: *std.ArrayList(JsonEntry)) !json.JsonValue {
    var map = json.JsonObject.init(alloc);
    errdefer {
        var it = map.iterator();
        while (it.next()) |kv| {
            alloc.free(kv.key_ptr.*);
            kv.value_ptr.deinit(alloc);
        }
        map.deinit();
    }
    for (entries.items) |e| {
        const k = try alloc.dupe(u8, e.key);
        map.put(k, e.value) catch |err| {
            alloc.free(k);
            return err;
        };
    }
    return .{ .object = map };
}

fn arrayJson(alloc: Allocator, items: *std.ArrayList(json.JsonValue)) !json.JsonValue {
    return .{ .array = try items.toOwnedSlice(alloc) };
}

pub fn memKeyToJson(alloc: Allocator, key: MemKey) !json.JsonValue {
    var o: std.ArrayList(JsonEntry) = .empty;
    errdefer o.deinit(alloc);
    try o.append(alloc, .{ .key = "kind", .value = try stringJsonAlloc(alloc, memKeyKindName(key.kind)) });
    switch (key.kind) {
        .@"var" => {
            try o.append(alloc, .{ .key = "target_id", .value = numberJson(@floatFromInt(key.target_id)) });
            try o.append(alloc, .{ .key = "var_id", .value = numberJson(@floatFromInt(key.id)) });
        },
        .list => {
            try o.append(alloc, .{ .key = "target_id", .value = numberJson(@floatFromInt(key.target_id)) });
            try o.append(alloc, .{ .key = "list_id", .value = numberJson(@floatFromInt(key.id)) });
        },
        .field => {
            try o.append(alloc, .{ .key = "target_id", .value = numberJson(@floatFromInt(key.target_id)) });
            try o.append(alloc, .{ .key = "field", .value = try stringJsonAlloc(alloc, targetFieldName(key.field)) });
        },
        .global => {
            try o.append(alloc, .{ .key = "key", .value = try stringJsonAlloc(alloc, globalKeyName(key.key)) });
        },
    }
    return objectJson(alloc, &o);
}

pub fn spawnKindToJson(alloc: Allocator, kind: SpawnKind) !json.JsonValue {
    var o: std.ArrayList(JsonEntry) = .empty;
    errdefer o.deinit(alloc);
    try o.append(alloc, .{ .key = "kind", .value = try stringJsonAlloc(alloc, spawnKindName(kind.kind)) });
    switch (kind.kind) {
        .broadcast, .backdrop_switch => {
            try o.append(alloc, .{ .key = "value", .value = try stringJsonAlloc(alloc, kind.value) });
        },
        .clone => {},
    }
    return objectJson(alloc, &o);
}

fn hatToJson(alloc: Allocator, hat: mir.HatKind) !json.JsonValue {
    var o: std.ArrayList(JsonEntry) = .empty;
    errdefer o.deinit(alloc);
    try o.append(alloc, .{ .key = "kind", .value = try stringJsonAlloc(alloc, hat.kindName()) });
    if (hat.hasValue()) {
        try o.append(alloc, .{ .key = "value", .value = try stringJsonAlloc(alloc, hat.value) });
    }
    return objectJson(alloc, &o);
}

fn memKeySliceToJson(alloc: Allocator, keys: []const MemKey) !json.JsonValue {
    var arr: std.ArrayList(json.JsonValue) = .empty;
    errdefer arr.deinit(alloc);
    for (keys) |k| {
        try arr.append(alloc, try memKeyToJson(alloc, k));
    }
    return arrayJson(alloc, &arr);
}

fn spawnEdgeToJson(alloc: Allocator, edge: SpawnEdge) !json.JsonValue {
    var o: std.ArrayList(JsonEntry) = .empty;
    errdefer o.deinit(alloc);
    try o.append(alloc, .{ .key = "from_script", .value = numberJson(@floatFromInt(edge.a)) });
    try o.append(alloc, .{ .key = "to_script", .value = numberJson(@floatFromInt(edge.b)) });
    try o.append(alloc, .{ .key = "kind", .value = try spawnKindToJson(alloc, edge.kind) });
    return objectJson(alloc, &o);
}

/// Rust serde (`xyo-mir deps`) JSON shape for the whole graph.
pub fn dependencyGraphToJson(alloc: Allocator, graph: *const DependencyGraph) !json.JsonValue {
    var root: std.ArrayList(JsonEntry) = .empty;
    errdefer root.deinit(alloc);

    var scripts: std.ArrayList(json.JsonValue) = .empty;
    errdefer scripts.deinit(alloc);
    for (graph.scripts) |*s| {
        var o: std.ArrayList(JsonEntry) = .empty;
        errdefer o.deinit(alloc);
        try o.append(alloc, .{ .key = "target_id", .value = numberJson(@floatFromInt(s.target_id)) });
        try o.append(alloc, .{ .key = "script_id", .value = numberJson(@floatFromInt(s.script_id)) });
        try o.append(alloc, .{ .key = "hat", .value = try hatToJson(alloc, s.hat) });
        try o.append(alloc, .{ .key = "reads", .value = try memKeySliceToJson(alloc, s.reads) });
        try o.append(alloc, .{ .key = "writes", .value = try memKeySliceToJson(alloc, s.writes) });
        try o.append(alloc, .{ .key = "spawns_or_stops", .value = boolJson(s.spawns_or_stops) });
        try o.append(alloc, .{ .key = "has_unknown", .value = boolJson(s.has_unknown) });
        try o.append(alloc, .{ .key = "var_dynamic", .value = boolJson(s.var_dynamic) });
        try o.append(alloc, .{ .key = "main_thread", .value = boolJson(s.main_thread) });
        if (s.notes.len > 0) {
            var notes: std.ArrayList(json.JsonValue) = .empty;
            errdefer notes.deinit(alloc);
            for (s.notes) |n| {
                var no: std.ArrayList(JsonEntry) = .empty;
                errdefer no.deinit(alloc);
                try no.append(alloc, .{ .key = "kind", .value = try stringJsonAlloc(alloc, accessNoteKindName(n.kind)) });
                try no.append(alloc, .{ .key = "op", .value = try stringJsonAlloc(alloc, n.op) });
                try no.append(alloc, .{ .key = "detail", .value = try stringJsonAlloc(alloc, n.detail) });
                try notes.append(alloc, try objectJson(alloc, &no));
            }
            try o.append(alloc, .{ .key = "notes", .value = try arrayJson(alloc, &notes) });
        }
        try scripts.append(alloc, try objectJson(alloc, &o));
    }
    try root.append(alloc, .{ .key = "scripts", .value = try arrayJson(alloc, &scripts) });

    var conflicts: std.ArrayList(json.JsonValue) = .empty;
    errdefer conflicts.deinit(alloc);
    for (graph.conflicts) |e| {
        var pair: std.ArrayList(json.JsonValue) = .empty;
        errdefer pair.deinit(alloc);
        try pair.append(alloc, numberJson(@floatFromInt(e.a)));
        try pair.append(alloc, numberJson(@floatFromInt(e.b)));
        try conflicts.append(alloc, try arrayJson(alloc, &pair));
    }
    try root.append(alloc, .{ .key = "conflicts", .value = try arrayJson(alloc, &conflicts) });

    var groups: std.ArrayList(json.JsonValue) = .empty;
    errdefer groups.deinit(alloc);
    for (graph.parallel_groups) |g| {
        var ga: std.ArrayList(json.JsonValue) = .empty;
        errdefer ga.deinit(alloc);
        for (g) |v| try ga.append(alloc, numberJson(@floatFromInt(v)));
        try groups.append(alloc, try arrayJson(alloc, &ga));
    }
    try root.append(alloc, .{ .key = "parallel_groups", .value = try arrayJson(alloc, &groups) });

    if (graph.spawn_edges.len > 0) {
        var edges: std.ArrayList(json.JsonValue) = .empty;
        errdefer edges.deinit(alloc);
        for (graph.spawn_edges) |e| {
            try edges.append(alloc, try spawnEdgeToJson(alloc, e));
        }
        try root.append(alloc, .{ .key = "spawn_edges", .value = try arrayJson(alloc, &edges) });
    }

    return objectJson(alloc, &root);
}

// ---------------------------------------------------------------------------
// Analysis
// ---------------------------------------------------------------------------

const SpawnIntent = struct {
    broadcasts: std.StringHashMap(void),
    backdrops: std.StringHashMap(void),
    clones_target: bool = false,

    fn init(alloc: Allocator) SpawnIntent {
        return .{
            .broadcasts = std.StringHashMap(void).init(alloc),
            .backdrops = std.StringHashMap(void).init(alloc),
        };
    }

    fn deinit(self: *SpawnIntent) void {
        self.broadcasts.deinit();
        self.backdrops.deinit();
    }
};

fn varKeyForTarget(target: *const mir.Target, var_id: VarId) MemKey {
    var tid: u32 = target.id;
    for (target.variables) |v| {
        if (v.id == var_id) {
            tid = if (v.scope == .global) 0 else target.id;
            break;
        }
    }
    return MemKey.varKey(tid, var_id);
}

fn listKeyForTarget(target: *const mir.Target, list_id: ListId) MemKey {
    var tid: u32 = target.id;
    for (target.lists) |l| {
        if (l.id == list_id) {
            tid = if (l.scope == .global) 0 else target.id;
            break;
        }
    }
    return MemKey.listKey(tid, list_id);
}

fn readField(alloc: Allocator, summary: *ScriptSummary, tid: u32, f: TargetField) !void {
    try memKeySliceInsert(alloc, &summary.reads, MemKey.makeField(tid, f));
}

fn writeField(alloc: Allocator, summary: *ScriptSummary, tid: u32, op: host_ops.HostOp, f: TargetField) !void {
    try memKeySliceInsert(alloc, &summary.writes, MemKey.makeField(tid, f));
    summary.main_thread = true;
    try summary.pushNote(alloc, .main_thread, host_ops.hostOpName(op), "mutates target visual/renderer field");
}

fn readGlobal(alloc: Allocator, summary: *ScriptSummary, key: GlobalKey) !void {
    try memKeySliceInsert(alloc, &summary.reads, MemKey.global(key));
}

fn writeGlobal(alloc: Allocator, summary: *ScriptSummary, key: GlobalKey) !void {
    try memKeySliceInsert(alloc, &summary.writes, MemKey.global(key));
}

fn recordHostOp(
    alloc: Allocator,
    tid: u32,
    op: host_ops.HostOp,
    args: []const ValueId,
    summary: *ScriptSummary,
    intent: *SpawnIntent,
    const_strings: *const std.AutoHashMap(ValueId, []const u8),
) !void {
    const op_name = host_ops.hostOpName(op);
    switch (op) {
        // Motion
        .MotionMoveSteps => {
            try readField(alloc, summary, tid, .dir);
            try writeField(alloc, summary, tid, op, .x);
            try writeField(alloc, summary, tid, op, .y);
        },
        .MotionTurnRight, .MotionTurnLeft, .MotionPointInDirection => {
            try writeField(alloc, summary, tid, op, .dir);
        },
        .MotionPointTowards => {
            try readField(alloc, summary, tid, .x);
            try readField(alloc, summary, tid, .y);
            try readGlobal(alloc, summary, .io);
            try writeField(alloc, summary, tid, op, .dir);
        },
        .MotionGoto, .MotionGlideTo => {
            try readGlobal(alloc, summary, .io);
            try writeField(alloc, summary, tid, op, .x);
            try writeField(alloc, summary, tid, op, .y);
        },
        .MotionGotoXY, .MotionGlideSecsToXY => {
            try writeField(alloc, summary, tid, op, .x);
            try writeField(alloc, summary, tid, op, .y);
        },
        .MotionChangeXBy, .MotionSetX => {
            try writeField(alloc, summary, tid, op, .x);
        },
        .MotionChangeYBy, .MotionSetY => {
            try writeField(alloc, summary, tid, op, .y);
        },
        .MotionIfOnEdgeBounce => {
            try readField(alloc, summary, tid, .rot_style);
            try writeField(alloc, summary, tid, op, .x);
            try writeField(alloc, summary, tid, op, .y);
            try writeField(alloc, summary, tid, op, .dir);
        },
        .MotionSetRotationStyle => {
            try writeField(alloc, summary, tid, op, .rot_style);
        },
        .MotionXPosition => try readField(alloc, summary, tid, .x),
        .MotionYPosition => try readField(alloc, summary, tid, .y),
        .MotionDirection => try readField(alloc, summary, tid, .dir),

        // Looks
        .LooksSay, .LooksSayForSecs, .LooksThink, .LooksThinkForSecs => {
            try writeField(alloc, summary, tid, op, .bubble);
            try writeGlobal(alloc, summary, .say);
        },
        .LooksSwitchCostumeTo, .LooksNextCostume => {
            try writeField(alloc, summary, tid, op, .costume);
        },
        .LooksSwitchBackdropTo, .LooksSwitchBackdropToAndWait => {
            try writeGlobal(alloc, summary, .backdrop);
            summary.spawns_or_stops = true;
            try summary.pushNote(alloc, .spawn, op_name, "switches backdrop and starts backdrop hats");
            if (args.len > 0) {
                if (const_strings.get(args[0])) |s| try intent.backdrops.put(s, {});
            }
        },
        .LooksNextBackdrop => {
            try writeGlobal(alloc, summary, .backdrop);
            summary.spawns_or_stops = true;
            try summary.pushNote(alloc, .spawn, op_name, "advances backdrop and starts backdrop hats");
        },
        .LooksChangeSizeBy, .LooksSetSizeTo => {
            try writeField(alloc, summary, tid, op, .size);
        },
        .LooksChangeEffectBy, .LooksSetEffectTo, .LooksClearGraphicEffects => {
            try writeField(alloc, summary, tid, op, .effect);
        },
        .LooksShow, .LooksHide => {
            try writeField(alloc, summary, tid, op, .visible);
        },
        .LooksGotoFrontBack, .LooksGoForwardBackwardLayers => {
            try writeField(alloc, summary, tid, op, .layer);
            summary.spawns_or_stops = true;
            try summary.pushNote(alloc, .spawn, op_name, "reorders global drawable layers");
        },
        .LooksCostumeNumberName => try readField(alloc, summary, tid, .costume),
        .LooksBackdropNumberName => try readGlobal(alloc, summary, .backdrop),
        .LooksSize => try readField(alloc, summary, tid, .size),

        // Sound
        .SoundPlay, .SoundPlayUntilDone, .SoundStopAllSounds => {
            try writeGlobal(alloc, summary, .audio);
            summary.main_thread = true;
            try summary.pushNote(alloc, .main_thread, op_name, "audio engine call");
        },
        .SoundChangeEffectBy, .SoundSetEffectTo, .SoundClearEffects => {
            try writeField(alloc, summary, tid, op, .sfx);
        },
        .SoundChangeVolumeBy, .SoundSetVolumeTo => {
            try writeField(alloc, summary, tid, op, .volume);
        },
        .SoundVolume => try readField(alloc, summary, tid, .volume),

        // Event
        .EventBroadcast, .EventBroadcastAndWait => {
            summary.spawns_or_stops = true;
            try summary.pushNote(alloc, .spawn, op_name, "spawns broadcast hats");
            if (args.len > 0) {
                if (const_strings.get(args[0])) |s| try intent.broadcasts.put(s, {});
            }
        },

        // Control
        .ControlCreateCloneOf => {
            summary.spawns_or_stops = true;
            try summary.pushNote(alloc, .spawn, op_name, "spawns clone target");
            intent.clones_target = true;
        },
        .ControlGetCounter => try readGlobal(alloc, summary, .counter),
        .ControlIncrCounter, .ControlClearCounter => {
            try writeGlobal(alloc, summary, .counter);
        },

        // Sensing
        .SensingTouchingObject, .SensingTouchingColor, .SensingColorIsTouchingColor => {
            try readField(alloc, summary, tid, .x);
            try readField(alloc, summary, tid, .y);
            try readGlobal(alloc, summary, .io);
            summary.main_thread = true;
            try summary.pushNote(alloc, .main_thread, op_name, "renderer hit-test requires main thread");
        },
        .SensingDistanceTo => {
            try readField(alloc, summary, tid, .x);
            try readField(alloc, summary, tid, .y);
            try readGlobal(alloc, summary, .io);
        },
        .SensingAskAndWait => {
            try writeGlobal(alloc, summary, .io);
            summary.main_thread = true;
            try summary.pushNote(alloc, .main_thread, op_name, "interactive prompt");
        },
        .SensingAnswer, .SensingKeyPressed, .SensingMouseDown, .SensingMouseX, .SensingMouseY, .SensingLoudness, .SensingLoud, .SensingCurrent, .SensingDaysSince2000, .SensingUsername => {
            try readGlobal(alloc, summary, .io);
        },
        .SensingSetDragMode => try writeField(alloc, summary, tid, op, .drag),
        .SensingTimer => try readGlobal(alloc, summary, .timer),
        .SensingResetTimer => try writeGlobal(alloc, summary, .timer),
        .SensingOf => {
            summary.var_dynamic = true;
            summary.has_unknown = true;
            try summary.pushNote(alloc, .var_dynamic, op_name, "dynamic cross-target property/variable lookup");
        },

        // Data UI monitors
        .DataShowVariable, .DataHideVariable, .DataShowList, .DataHideList => {
            try writeGlobal(alloc, summary, .monitor);
            summary.spawns_or_stops = true;
            try summary.pushNote(alloc, .spawn, op_name, "mutates monitor list");
        },

        // Pen
        .PenClear, .PenStamp, .PenDown, .PenUp, .PenSetColorToColor, .PenChangeColorParamBy, .PenSetColorParamTo, .PenChangeSizeBy, .PenSetSizeTo, .PenSetHueLegacy, .PenChangeHueLegacy, .PenSetShadeLegacy, .PenChangeShadeLegacy => {
            try writeGlobal(alloc, summary, .pen);
            summary.main_thread = true;
            try summary.pushNote(alloc, .main_thread, op_name, "pen canvas mutation");
        },
    }
}

fn walkRegion(
    alloc: Allocator,
    module: *const mir.Module,
    target: *const mir.Target,
    region: *const mir.Region,
    summary: *ScriptSummary,
    intent: *SpawnIntent,
    visited_procs: *std.AutoHashMap(ProcId, void),
    const_strings: *std.AutoHashMap(ValueId, []const u8),
) !void {
    const tid = target.id;
    for (region.ops) |*node| {
        const op = node.op;
        switch (op.kind) {
            .const_str => {
                if (node.results.len > 0) {
                    try const_strings.put(node.results[0].id, module.stringAt(op.str_value));
                }
            },
            .var_get, .var_get_f64 => {
                try memKeySliceInsert(alloc, &summary.reads, varKeyForTarget(target, op.var_id));
            },
            .var_set, .var_set_f64 => {
                try memKeySliceInsert(alloc, &summary.writes, varKeyForTarget(target, op.var_id));
            },
            .list_get, .list_get_f64, .list_len, .list_index_of, .list_contains, .list_contents => {
                try memKeySliceInsert(alloc, &summary.reads, listKeyForTarget(target, op.list));
            },
            .list_replace, .list_replace_f64, .list_push, .list_insert, .list_delete, .list_delete_all => {
                try memKeySliceInsert(alloc, &summary.writes, listKeyForTarget(target, op.list));
            },
            .list_zip => {
                try memKeySliceInsert(alloc, &summary.reads, listKeyForTarget(target, op.lhs));
                try memKeySliceInsert(alloc, &summary.reads, listKeyForTarget(target, op.rhs));
                try memKeySliceInsert(alloc, &summary.writes, listKeyForTarget(target, op.dst));
            },
            .list_map_scalar => {
                try memKeySliceInsert(alloc, &summary.reads, listKeyForTarget(target, op.src));
                try memKeySliceInsert(alloc, &summary.writes, listKeyForTarget(target, op.dst));
            },
            .sc_random => {
                try memKeySliceInsert(alloc, &summary.reads, MemKey.global(.io));
            },
            .ctrl_if => {
                try walkRegion(alloc, module, target, op.then_region, summary, intent, visited_procs, const_strings);
                if (op.else_region) |else_region| {
                    try walkRegion(alloc, module, target, else_region, summary, intent, visited_procs, const_strings);
                }
            },
            .ctrl_repeat, .ctrl_forever => {
                try walkRegion(alloc, module, target, op.body, summary, intent, visited_procs, const_strings);
            },
            .ctrl_for_each => {
                try memKeySliceInsert(alloc, &summary.writes, varKeyForTarget(target, op.var_id));
                try walkRegion(alloc, module, target, op.body, summary, intent, visited_procs, const_strings);
            },
            .ctrl_while => {
                try walkRegion(alloc, module, target, op.cond_region, summary, intent, visited_procs, const_strings);
                try walkRegion(alloc, module, target, op.body_region, summary, intent, visited_procs, const_strings);
            },
            .ctrl_call => {
                var proc: ?*const mir.Procedure = null;
                for (target.procedures) |*p| {
                    if (p.id == op.proc_id) {
                        proc = p;
                        break;
                    }
                }
                if (proc == null and op.proc_id < target.procedures.len) {
                    proc = &target.procedures[op.proc_id];
                }
                if (proc) |p| {
                    if (!visited_procs.contains(p.id)) {
                        try visited_procs.put(p.id, {});
                        try walkRegion(alloc, module, target, &p.body, summary, intent, visited_procs, const_strings);
                    }
                } else {
                    summary.has_unknown = true;
                    const detail = try std.fmt.allocPrint(alloc, "unresolved procedure @{d}", .{op.proc_id});
                    try summary.pushNote(alloc, .unknown, "ctrl.call", detail);
                }
            },
            .ctrl_stop => {
                summary.spawns_or_stops = true;
                try summary.pushNote(alloc, .spawn, "ctrl.stop", "stops thread(s)");
            },
            .host => {
                try recordHostOp(alloc, tid, op.host_op, op.args, summary, intent, const_strings);
            },
            .ext_call => {
                const op_name = module.stringAt(op.opcode);
                if (node.effects.intersects(mir.EffectMask.SPAWNS_OR_STOPS)) {
                    summary.spawns_or_stops = true;
                    try summary.pushNote(alloc, .spawn, op_name, "extension op spawns/stops threads");
                }
                if (!node.effects.isPure()) {
                    summary.has_unknown = true;
                    try summary.pushNote(alloc, .unknown, op_name, "impure extension op treated conservatively");
                }
            },
            .host_call => {
                summary.has_unknown = true;
                try summary.pushNote(alloc, .unknown, module.stringAt(op.name_id), "untyped host.call");
            },
            else => {},
        }
    }
}

/// Bernstein intersection keys (MemKey order).
fn conflictKeys(alloc: Allocator, a: *const ScriptSummary, b: *const ScriptSummary) ![]MemKey {
    var keys: []MemKey = &.{};
    errdefer alloc.free(keys);
    for (a.writes) |w| {
        if (memKeySliceContains(b.writes, w) or memKeySliceContains(b.reads, w)) {
            try memKeySliceInsert(alloc, &keys, w);
        }
    }
    for (a.reads) |r| {
        if (memKeySliceContains(b.writes, r)) try memKeySliceInsert(alloc, &keys, r);
    }
    return keys;
}

/// Port of Rust `analyze_dependencies`.
pub fn analyzeDependencies(alloc: Allocator, module: *const mir.Module) !DependencyGraph {
    var scripts: std.ArrayList(ScriptSummary) = .empty;
    errdefer {
        for (scripts.items) |*s| s.deinit(alloc);
        scripts.deinit(alloc);
    }
    var intents: std.ArrayList(SpawnIntent) = .empty;
    defer {
        for (intents.items) |*intent| intent.deinit();
        intents.deinit(alloc);
    }

    for (module.targets) |*target| {
        for (target.scripts) |*script| {
            var summary: ScriptSummary = .{
                .target_id = target.id,
                .script_id = script.id,
                .hat = script.hat,
            };
            var intent = SpawnIntent.init(alloc);
            var visited_procs = std.AutoHashMap(ProcId, void).init(alloc);
            defer visited_procs.deinit();
            var const_strings = std.AutoHashMap(ValueId, []const u8).init(alloc);
            defer const_strings.deinit();
            walkRegion(alloc, module, target, &script.body, &summary, &intent, &visited_procs, &const_strings) catch |e| {
                summary.deinit(alloc);
                intent.deinit();
                return e;
            };
            scripts.append(alloc, summary) catch |e| {
                summary.deinit(alloc);
                intent.deinit();
                return e;
            };
            // `summary` now lives in the list (its arrays were moved);
            // `intent` moves into the list next — the list owns its maps
            // from here on, so only the failure path frees them.
            intents.append(alloc, intent) catch |e| {
                intent.deinit();
                return e;
            };
        }
    }

    const n = scripts.items.len;
    var conflicts: std.ArrayList(ConflictEdge) = .empty;
    errdefer {
        for (conflicts.items) |*e| e.deinit(alloc);
        conflicts.deinit(alloc);
    }
    var uf = try UnionFind.init(alloc, n);
    defer uf.deinit(alloc);
    for (0..n) |i| {
        for (i + 1..n) |j| {
            const conflict = !scripts.items[i].safe() or !scripts.items[j].safe() or
                scripts.items[i].conflictsMemory(&scripts.items[j]);
            if (conflict) {
                try conflicts.append(alloc, .{
                    .a = i,
                    .b = j,
                    .keys = try conflictKeys(alloc, &scripts.items[i], &scripts.items[j]),
                });
                uf.unite(i, j);
            }
        }
    }

    const parallel_groups = try uf.components(alloc);
    errdefer {
        for (parallel_groups) |g| alloc.free(g);
        alloc.free(parallel_groups);
    }

    var spawn_edges: std.ArrayList(SpawnEdge) = .empty;
    errdefer spawn_edges.deinit(alloc);
    for (intents.items, 0..) |*intent, from_idx| {
        const from_tid = scripts.items[from_idx].target_id;
        for (scripts.items, 0..) |*target_script, to_idx| {
            switch (target_script.hat.kind) {
                .broadcast => {
                    if (intent.broadcasts.contains(target_script.hat.value)) {
                        try spawn_edges.append(alloc, .{
                            .a = from_idx,
                            .b = to_idx,
                            .kind = SpawnKind.broadcast(target_script.hat.value),
                        });
                    }
                },
                .backdrop_switch => {
                    if (intent.backdrops.contains(target_script.hat.value)) {
                        try spawn_edges.append(alloc, .{
                            .a = from_idx,
                            .b = to_idx,
                            .kind = SpawnKind.backdrop_switch(target_script.hat.value),
                        });
                    }
                },
                .clone_start => {
                    if (intent.clones_target and target_script.target_id == from_tid) {
                        try spawn_edges.append(alloc, .{
                            .a = from_idx,
                            .b = to_idx,
                            .kind = SpawnKind.clone(),
                        });
                    }
                },
                else => {},
            }
        }
    }

    return .{
        .scripts = try scripts.toOwnedSlice(alloc),
        .conflicts = try conflicts.toOwnedSlice(alloc),
        .parallel_groups = parallel_groups,
        .spawn_edges = try spawn_edges.toOwnedSlice(alloc),
    };
}

// ---------------------------------------------------------------------------
// Generic graph parts (also reused by xyo-cpp's deps)
// ---------------------------------------------------------------------------

/// Union-Find.  `unite` attaches the larger root under the smaller one, so
/// roots are deterministic.
pub const UnionFind = struct {
    parent: std.ArrayList(usize) = .empty,

    pub fn init(alloc: Allocator, n: usize) !UnionFind {
        var uf: UnionFind = .{};
        errdefer uf.deinit(alloc);
        for (0..n) |i| try uf.parent.append(alloc, i);
        return uf;
    }

    pub fn deinit(self: *UnionFind, alloc: Allocator) void {
        self.parent.deinit(alloc);
    }

    pub fn resize(self: *UnionFind, alloc: Allocator, n: usize) !void {
        try self.parent.resize(alloc, n);
        for (self.parent.items, 0..) |*p, i| p.* = i;
    }

    pub fn size(self: *const UnionFind) usize {
        return self.parent.items.len;
    }

    pub fn empty(self: *const UnionFind) bool {
        return self.parent.items.len == 0;
    }

    pub fn find(self: *UnionFind, x: usize) usize {
        if (x >= self.parent.items.len) return x;
        var root = x;
        while (self.parent.items[root] != root) root = self.parent.items[root];
        var cur = x;
        while (self.parent.items[cur] != cur) {
            const next = self.parent.items[cur];
            self.parent.items[cur] = root;
            cur = next;
        }
        return root;
    }

    pub fn unite(self: *UnionFind, a: usize, b: usize) void {
        if (a >= self.parent.items.len or b >= self.parent.items.len) return;
        const ra = self.find(a);
        const rb = self.find(b);
        if (ra != rb) {
            if (ra < rb) {
                self.parent.items[rb] = ra;
            } else {
                self.parent.items[ra] = rb;
            }
        }
    }

    pub fn merge(self: *UnionFind, a: usize, b: usize) void {
        self.unite(a, b);
    }

    pub fn join(self: *UnionFind, a: usize, b: usize) void {
        self.unite(a, b);
    }

    pub fn same(self: *UnionFind, a: usize, b: usize) bool {
        return self.find(a) == self.find(b);
    }

    /// Current components, elements and components both in ascending order.
    pub fn components(self: *UnionFind, alloc: Allocator) ![][]usize {
        var by_root = std.AutoHashMap(usize, usize).init(alloc);
        defer by_root.deinit();
        var groups: std.ArrayList(std.ArrayList(usize)) = .empty;
        errdefer {
            for (groups.items) |*g| g.deinit(alloc);
            groups.deinit(alloc);
        }
        for (0..self.parent.items.len) |i| {
            const root = self.find(i);
            const entry = try by_root.getOrPut(root);
            if (!entry.found_existing) {
                entry.value_ptr.* = groups.items.len;
                try groups.append(alloc, .empty);
            }
            try groups.items[entry.value_ptr.*].append(alloc, i);
        }
        // Elements were appended in increasing i order; sort components by
        // their first element to mirror the C++ comparator.
        std.mem.sort(std.ArrayList(usize), groups.items, {}, struct {
            fn lt(_: void, a: std.ArrayList(usize), b: std.ArrayList(usize)) bool {
                const af: usize = if (a.items.len == 0) 0 else a.items[0];
                const bf: usize = if (b.items.len == 0) 0 else b.items[0];
                return af < bf;
            }
        }.lt);
        var out: std.ArrayList([]usize) = .empty;
        errdefer {
            for (out.items) |g| alloc.free(g);
            out.deinit(alloc);
        }
        for (groups.items) |*g| {
            std.mem.sort(usize, g.items, {}, struct {
                fn lt(_: void, a: usize, b: usize) bool {
                    return a < b;
                }
            }.lt);
            try out.append(alloc, try g.toOwnedSlice(alloc));
        }
        groups.deinit(alloc);
        return out.toOwnedSlice(alloc);
    }
};

/// Symmetric undirected conflict graph; `adj[i]` is ascending, no self-edges.
pub const ConflictGraph = struct {
    n: usize = 0,
    adj: [][]usize = &.{},

    pub fn deinit(self: *ConflictGraph, alloc: Allocator) void {
        for (self.adj) |row| alloc.free(row);
        alloc.free(self.adj);
        self.* = .{};
    }

    /// Connected components (ascending within and between components).
    pub fn groups(self: *const ConflictGraph, alloc: Allocator) ![][]usize {
        var uf = try UnionFind.init(alloc, self.n);
        defer uf.deinit(alloc);
        const limit = @min(self.adj.len, self.n);
        for (0..limit) |i| {
            for (self.adj[i]) |j| uf.unite(i, j);
        }
        return uf.components(alloc);
    }

    pub fn conflicts(self: *const ConflictGraph, a: usize, b: usize) bool {
        if (a >= self.adj.len) return false;
        for (self.adj[a]) |v| {
            if (v == b) return true;
        }
        return false;
    }

    pub fn conflictsWith(self: *const ConflictGraph, a: usize, b: usize) bool {
        return self.conflicts(a, b);
    }
};

/// Ascending helper matching `std.sort.asc(usize)` semantics.
fn ascUsize(_: void, a: usize, b: usize) bool {
    return a < b;
}

/// Build a conflict graph from a predicate over pairs `i < j`
/// (the predicate also receives the caller context pointer).
pub fn build_conflict_graph(
    alloc: Allocator,
    n: usize,
    ctx: *anyopaque,
    conflicts_fn: *const fn (*anyopaque, usize, usize) bool,
) !ConflictGraph {
    var graph: ConflictGraph = .{ .n = n };
    errdefer graph.deinit(alloc);
    graph.adj = try alloc.alloc([]usize, n);
    for (graph.adj) |*row| row.* = &.{};
    var rows: std.ArrayList(std.ArrayList(usize)) = .empty;
    defer {
        for (rows.items) |*r| r.deinit(alloc);
        rows.deinit(alloc);
    }
    for (0..n) |_| try rows.append(alloc, .empty);
    for (0..n) |i| {
        for (i + 1..n) |j| {
            if (conflicts_fn(ctx, i, j)) {
                try rows.items[i].append(alloc, j);
                try rows.items[j].append(alloc, i);
            }
        }
    }
    for (rows.items) |*row| {
        std.mem.sort(usize, row.items, {}, ascUsize);
        var w: usize = 0;
        for (row.items) |v| {
            if (w == 0 or row.items[w - 1] != v) {
                row.items[w] = v;
                w += 1;
            }
        }
        row.shrinkRetainingCapacity(w);
    }
    for (graph.adj, rows.items) |*row, *src| {
        row.* = try src.toOwnedSlice(alloc);
    }
    return graph;
}

/// `build_conflict_graph` with a context-free predicate.
pub fn buildConflictGraph(
    alloc: Allocator,
    n: usize,
    conflicts_fn: *const fn (usize, usize) bool,
) !ConflictGraph {
    const Adapter = struct {
        fn call(ctx: *anyopaque, i: usize, j: usize) bool {
            const f: *const fn (usize, usize) bool = @ptrCast(ctx);
            return f(i, j);
        }
    };
    const ctx: *anyopaque = @ptrCast(@constCast(conflicts_fn));
    return build_conflict_graph(alloc, n, ctx, Adapter.call);
}

/// Graphviz DOT.  Label is `names[i]` when present and non-empty, else the
/// vertex number.  Edges are emitted once for `i < j`.
pub fn conflictGraphToDot(alloc: Allocator, graph: *const ConflictGraph, names: []const []const u8) ![]u8 {
    var out: std.ArrayList(u8) = .empty;
    defer out.deinit(alloc);
    try out.appendSlice(alloc, "graph dependencies {\n");
    for (0..graph.n) |i| {
        var label_buf: [32]u8 = undefined;
        const label_num = std.fmt.bufPrint(&label_buf, "{d}", .{i}) catch unreachable;
        const label: []const u8 = if (i < names.len and names[i].len > 0) names[i] else label_num;
        try appendFmt(alloc, &out, "  {d} [label=\"{s}\"];\n", .{ i, label });
    }
    const limit = @min(graph.n, graph.adj.len);
    for (0..limit) |i| {
        for (graph.adj[i]) |j| {
            if (j <= i or j >= graph.n) continue;
            try appendFmt(alloc, &out, "  {d} -- {d};\n", .{ i, j });
        }
    }
    try out.appendSlice(alloc, "}\n");
    return out.toOwnedSlice(alloc);
}

/// One labeled edge for `conflictGraphToLabeledDigraphDot`.
pub const LabeledEdge = struct {
    a: usize,
    b: usize,
};

fn escapeDotLabel(alloc: Allocator, s: []const u8) ![]u8 {
    var out: std.ArrayList(u8) = .empty;
    errdefer out.deinit(alloc);
    for (s) |c| {
        if (c == '"' or c == '\\') try out.append(alloc, '\\');
        try out.append(alloc, c);
    }
    return out.toOwnedSlice(alloc);
}

/// Graphviz DOT (labeled digraph form, `xyo analyze --dot` compatible).
pub fn conflictGraphToLabeledDigraphDot(
    alloc: Allocator,
    graph: *const ConflictGraph,
    names: []const []const u8,
    edges: []const LabeledEdge,
    edge_labels: []const []const u8,
    graph_name: []const u8,
) ![]u8 {
    var out: std.ArrayList(u8) = .empty;
    defer out.deinit(alloc);
    try appendFmt(alloc, &out, "digraph {s} {{\n", .{graph_name});
    for (0..graph.n) |i| {
        const owned_label = if (i >= names.len or names[i].len == 0)
            try std.fmt.allocPrint(alloc, "t{d}", .{i})
        else
            null;
        defer if (owned_label) |o| alloc.free(o);
        const label = owned_label orelse names[i];
        const esc = try escapeDotLabel(alloc, label);
        defer alloc.free(esc);
        try appendFmt(alloc, &out, "  n{d} [label=\"{s}\"];\n", .{ i, esc });
    }
    for (edges, 0..) |e, k| {
        if (k < edge_labels.len and edge_labels[k].len > 0) {
            const esc = try escapeDotLabel(alloc, edge_labels[k]);
            defer alloc.free(esc);
            try appendFmt(alloc, &out, "  n{d} -> n{d} [dir=none, label=\"{s}\"];\n", .{ e.a, e.b, esc });
        } else {
            try appendFmt(alloc, &out, "  n{d} -> n{d} [dir=none];\n", .{ e.a, e.b });
        }
    }
    try out.appendSlice(alloc, "}\n");
    return out.toOwnedSlice(alloc);
}

/// `conflictGraphToLabeledDigraphDot` with the default graph name "deps".
pub fn conflictGraphToLabeledDigraphDotDefault(
    alloc: Allocator,
    graph: *const ConflictGraph,
    names: []const []const u8,
    edges: []const LabeledEdge,
    edge_labels: []const []const u8,
) ![]u8 {
    return conflictGraphToLabeledDigraphDot(alloc, graph, names, edges, edge_labels, "deps");
}

// Snake-case aliases (C++ names).
pub const analyze_dependencies = analyzeDependencies;
pub const mem_key_to_json = memKeyToJson;
pub const spawn_kind_to_json = spawnKindToJson;
pub const dependency_graph_to_json = dependencyGraphToJson;
pub const conflict_graph_to_dot = conflictGraphToDot;
pub const conflict_graph_to_labeled_digraph_dot = conflictGraphToLabeledDigraphDot;
pub const conflict_graph_to_labeled_digraph_dot_default = conflictGraphToLabeledDigraphDotDefault;
pub const target_field_name = targetFieldName;
pub const target_field_from_name = targetFieldFromName;
pub const global_key_name = globalKeyName;
pub const global_key_from_name = globalKeyFromName;
pub const mem_key_kind_name = memKeyKindName;
pub const mem_key_hash = memKeyHash;
pub const access_note_kind_name = accessNoteKindName;
pub const access_note_kind_from_name = accessNoteKindFromName;
pub const spawn_kind_name = spawnKindName;
pub const spawn_kind_from_name = spawnKindFromName;
