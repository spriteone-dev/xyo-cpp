//! SB3 project model types.
//! Zig port of `packages/wasm/src/sb3/types.ts`.
//!
//! Mapping from the TypeScript interfaces:
//! - `string` becomes `[]const u8`, `number` becomes `f64`, and the
//!   `Record<string, T>` containers become insertion-ordered
//!   `std.array_hash_map.String(T)` maps (matching JS object iteration
//!   order and the precedent set by `xyo_mir.sb3_parser`).
//! - `unknown` / `readonly unknown[]` values become owned
//!   `xyo_mir.json.JsonValue` values (`JsonValue` below).
//! - `Uint8Array` becomes `[]const u8` (asset `data`) and
//!   `Uint8ClampedArray` becomes `[]u8` (`rgba`).
//! - Optional TS fields (`x?`, `y?`, `logicalWidth?`, ...) become
//!   Zig optionals.
//! - `Sb3Variable` (`[string, unknown]`) and `Sb3List`
//!   (`[string, readonly unknown[]]`) become structs with `name` /
//!   `value` (resp. `values`) fields; the variable/list id is the key
//!   in the target's map.
//!
//! `Sb3Comment` has no counterpart in the TS types (the TS parser
//! drops SB3 comments), but SB3 `project.json` carries a per-target
//! `comments` record, so the type is preserved here (and populated by
//! `parser.zig`) rather than discarding that data. Its `raw` field
//! keeps the full cloned JSON object (`{blockId, x, y, text}`).
//!
//! Ownership: every string, slice, map and `JsonValue` inside a
//! parsed project is owned by the project and allocated from the
//! allocator passed to the parser. Call `Sb3Project.deinit` to
//! release everything (it is correct with a plain allocator as well
//! as with an arena). The one shared reference is asset bytes:
//! `Sb3Costume.data` / `Sb3Sound.data` point at the slice stored in
//! `Sb3Project.assets` (mirroring the TS parser, where costume data
//! is the very `Uint8Array` held in the assets map), so the per-item
//! `deinit` methods deliberately do not free `data`; the project
//! `deinit` frees each asset exactly once through the assets map.
//! `deinit` methods assume parser-produced (duplicated) strings;
//! freeing caller-provided string literals is not supported.

const std = @import("std");
const xyo_mir = @import("xyo_mir");

pub const Allocator = std.mem.Allocator;

/// JSON value type used for every TS `unknown` slot.
pub const JsonValue = xyo_mir.json.JsonValue;
/// Alias matching `xyo_mir.json.Value`.
pub const Value = JsonValue;
/// JSON object map (`StringHashMap(JsonValue)`) payload type.
pub const JsonObject = xyo_mir.json.JsonObject;

/// Insertion-ordered string-keyed map, the Zig stand-in for a TS
/// `Record<string, T>` / `Map<string, T>`.
pub fn StringMap(comptime T: type) type {
    return std.array_hash_map.String(T);
}

/// `Record<string, readonly unknown[]>` (block inputs / fields).
pub const JsonArrayMap = StringMap([]JsonValue);

fn freeOwned(allocator: Allocator, s: []const u8) void {
    // Parser-produced strings are allocator duplications; empty
    // slices (including the `""` defaults) own no allocation.
    if (s.len > 0) allocator.free(@constCast(s));
}

fn deinitJsonArray(allocator: Allocator, arr: []JsonValue) void {
    for (arr) |*e| e.deinit(allocator);
    if (arr.len > 0) allocator.free(arr);
}

fn deinitJsonArrayMap(allocator: Allocator, map: *JsonArrayMap) void {
    var it = map.iterator();
    while (it.next()) |e| {
        freeOwned(allocator, e.key_ptr.*);
        deinitJsonArray(allocator, e.value_ptr.*);
    }
    map.deinit(allocator);
}

pub const Sb3Block = struct {
    id: []const u8 = "",
    opcode: []const u8 = "",
    next: ?[]const u8 = null,
    parent: ?[]const u8 = null,
    inputs: JsonArrayMap = .empty,
    fields: JsonArrayMap = .empty,
    shadow: bool = false,
    top_level: bool = false,
    /// Cloned mutation object (`Record<string, unknown>`), if any.
    mutation: ?JsonValue = null,
    x: ?f64 = null,
    y: ?f64 = null,

    pub fn getInput(self: *const Sb3Block, name: []const u8) ?[]const JsonValue {
        const v = self.inputs.get(name) orelse return null;
        return v;
    }

    pub fn getField(self: *const Sb3Block, name: []const u8) ?[]const JsonValue {
        const v = self.fields.get(name) orelse return null;
        return v;
    }

    pub fn deinit(self: *Sb3Block, allocator: Allocator) void {
        freeOwned(allocator, self.id);
        freeOwned(allocator, self.opcode);
        if (self.next) |v| freeOwned(allocator, v);
        if (self.parent) |v| freeOwned(allocator, v);
        deinitJsonArrayMap(allocator, &self.inputs);
        deinitJsonArrayMap(allocator, &self.fields);
        if (self.mutation) |*m| m.deinit(allocator);
        self.* = undefined;
    }
};

pub const Sb3Costume = struct {
    name: []const u8 = "",
    asset_id: []const u8 = "",
    md5ext: []const u8 = "",
    data_format: []const u8 = "",
    bitmap_resolution: f64 = 1,
    rotation_center_x: f64 = 0,
    rotation_center_y: f64 = 0,
    width: f64 = 0,
    height: f64 = 0,
    logical_width: ?f64 = null,
    logical_height: ?f64 = null,
    pixel_width: ?f64 = null,
    pixel_height: ?f64 = null,
    /// Rasterized RGBA pixels, when a rasterizer has attached them.
    /// The SB3 parser itself never sets this. Owned by the costume.
    rgba: ?[]u8 = null,
    /// Asset bytes, shared with `Sb3Project.assets` (see module
    /// docs); not freed by this struct's `deinit`.
    data: ?[]const u8 = null,

    pub fn deinit(self: *Sb3Costume, allocator: Allocator) void {
        freeOwned(allocator, self.name);
        freeOwned(allocator, self.asset_id);
        freeOwned(allocator, self.md5ext);
        freeOwned(allocator, self.data_format);
        if (self.rgba) |r| {
            if (r.len > 0) allocator.free(r);
        }
        self.* = undefined;
    }
};

pub const Sb3Sound = struct {
    name: []const u8 = "",
    asset_id: []const u8 = "",
    md5ext: []const u8 = "",
    data_format: []const u8 = "",
    rate: f64 = 0,
    sample_count: f64 = 0,
    /// Asset bytes, shared with `Sb3Project.assets`; not freed here.
    data: ?[]const u8 = null,

    pub fn deinit(self: *Sb3Sound, allocator: Allocator) void {
        freeOwned(allocator, self.name);
        freeOwned(allocator, self.asset_id);
        freeOwned(allocator, self.md5ext);
        freeOwned(allocator, self.data_format);
        self.* = undefined;
    }
};

/// TS `Sb3Variable = readonly [string, unknown]`; the id is the key
/// in `Sb3Target.variables`.
pub const Sb3Variable = struct {
    name: []const u8 = "",
    value: JsonValue = .null,

    pub fn deinit(self: *Sb3Variable, allocator: Allocator) void {
        freeOwned(allocator, self.name);
        self.value.deinit(allocator);
        self.* = undefined;
    }
};

/// TS `Sb3List = readonly [string, readonly unknown[]]`; the id is
/// the key in `Sb3Target.lists`.
pub const Sb3List = struct {
    name: []const u8 = "",
    values: []JsonValue = &.{},

    pub fn deinit(self: *Sb3List, allocator: Allocator) void {
        freeOwned(allocator, self.name);
        deinitJsonArray(allocator, self.values);
        self.* = undefined;
    }
};

/// One entry of a target's SB3 `comments` record:
/// `{ blockId, x, y, text }`. The id is also the map key. See the
/// module docs for why this type exists despite not appearing in
/// the TS sources.
pub const Sb3Comment = struct {
    id: []const u8 = "",
    block_id: ?[]const u8 = null,
    x: f64 = 0,
    y: f64 = 0,
    text: []const u8 = "",
    /// Full cloned JSON object, for fields beyond the typed ones.
    raw: JsonValue = .null,

    pub fn deinit(self: *Sb3Comment, allocator: Allocator) void {
        freeOwned(allocator, self.id);
        if (self.block_id) |v| freeOwned(allocator, v);
        freeOwned(allocator, self.text);
        self.raw.deinit(allocator);
        self.* = undefined;
    }
};

pub const Sb3Target = struct {
    name: []const u8 = "",
    is_stage: bool = false,
    variables: StringMap(Sb3Variable) = .empty,
    lists: StringMap(Sb3List) = .empty,
    broadcasts: StringMap([]const u8) = .empty,
    blocks: StringMap(Sb3Block) = .empty,
    comments: StringMap(Sb3Comment) = .empty,
    current_costume: f64 = 0,
    costumes: []Sb3Costume = &.{},
    sounds: []Sb3Sound = &.{},
    volume: f64 = 100,
    layer_order: f64 = 0,
    visible: bool = true,
    x: f64 = 0,
    y: f64 = 0,
    size: f64 = 100,
    direction: f64 = 90,
    draggable: bool = false,
    rotation_style: []const u8 = "all around",

    pub fn deinit(self: *Sb3Target, allocator: Allocator) void {
        freeOwned(allocator, self.name);
        {
            var it = self.variables.iterator();
            while (it.next()) |e| {
                freeOwned(allocator, e.key_ptr.*);
                e.value_ptr.deinit(allocator);
            }
            self.variables.deinit(allocator);
        }
        {
            var it = self.lists.iterator();
            while (it.next()) |e| {
                freeOwned(allocator, e.key_ptr.*);
                e.value_ptr.deinit(allocator);
            }
            self.lists.deinit(allocator);
        }
        {
            var it = self.broadcasts.iterator();
            while (it.next()) |e| {
                freeOwned(allocator, e.key_ptr.*);
                freeOwned(allocator, e.value_ptr.*);
            }
            self.broadcasts.deinit(allocator);
        }
        {
            var it = self.blocks.iterator();
            while (it.next()) |e| {
                freeOwned(allocator, e.key_ptr.*);
                e.value_ptr.deinit(allocator);
            }
            self.blocks.deinit(allocator);
        }
        {
            var it = self.comments.iterator();
            while (it.next()) |e| {
                freeOwned(allocator, e.key_ptr.*);
                e.value_ptr.deinit(allocator);
            }
            self.comments.deinit(allocator);
        }
        for (self.costumes) |*c| c.deinit(allocator);
        if (self.costumes.len > 0) allocator.free(self.costumes);
        for (self.sounds) |*s| s.deinit(allocator);
        if (self.sounds.len > 0) allocator.free(self.sounds);
        // Parser output always duplicates `rotation_style`
        // (including the `"all around"` fallback), so it is freed
        // here like every other owned string. A hand-built target
        // still carrying the literal default must duplicate it
        // before calling `deinit` (see module docs).
        freeOwned(allocator, self.rotation_style);
        self.* = undefined;
    }
};

pub const Sb3Monitor = struct {
    id: []const u8 = "",
    opcode: []const u8 = "",
    /// Cloned params object (`Record<string, unknown>`); an empty
    /// object when the JSON value is not a record.
    params: JsonValue = .null,
    sprite_name: ?[]const u8 = null,
    visible: bool = false,

    pub fn deinit(self: *Sb3Monitor, allocator: Allocator) void {
        freeOwned(allocator, self.id);
        freeOwned(allocator, self.opcode);
        self.params.deinit(allocator);
        if (self.sprite_name) |v| freeOwned(allocator, v);
        self.* = undefined;
    }
};

pub const Sb3Project = struct {
    targets: []Sb3Target = &.{},
    monitors: []Sb3Monitor = &.{},
    extensions: [][]const u8 = &.{},
    /// Every archive entry except `project.json`, keyed by entry
    /// name (TS `Map<string, Uint8Array>`).
    assets: StringMap([]u8) = .empty,

    pub fn getAsset(self: *const Sb3Project, name: []const u8) ?[]const u8 {
        const v = self.assets.get(name) orelse return null;
        return v;
    }

    pub fn deinit(self: *Sb3Project, allocator: Allocator) void {
        for (self.targets) |*t| t.deinit(allocator);
        if (self.targets.len > 0) allocator.free(self.targets);
        for (self.monitors) |*m| m.deinit(allocator);
        if (self.monitors.len > 0) allocator.free(self.monitors);
        for (self.extensions) |e| freeOwned(allocator, e);
        if (self.extensions.len > 0) allocator.free(self.extensions);
        {
            var it = self.assets.iterator();
            while (it.next()) |e| {
                freeOwned(allocator, e.key_ptr.*);
                if (e.value_ptr.len > 0) allocator.free(e.value_ptr.*);
            }
            self.assets.deinit(allocator);
        }
        self.* = undefined;
    }
};

// Short-name aliases, mirroring `xyo_mir.sb3_parser`'s convention.
pub const Block = Sb3Block;
pub const Costume = Sb3Costume;
pub const Sound = Sb3Sound;
pub const Variable = Sb3Variable;
pub const List = Sb3List;
pub const Comment = Sb3Comment;
pub const Target = Sb3Target;
pub const Monitor = Sb3Monitor;
pub const Project = Sb3Project;

test "default values and empty deinit" {
    const alloc = std.testing.allocator;
    var block: Sb3Block = .{};
    defer block.deinit(alloc);
    try std.testing.expectEqualStrings("", block.id);
    try std.testing.expectEqual(@as(usize, 0), block.inputs.count());
    try std.testing.expect(block.x == null and block.mutation == null);

    var project: Sb3Project = .{};
    defer project.deinit(alloc);
    try std.testing.expectEqual(@as(usize, 0), project.targets.len);
    try std.testing.expect(project.getAsset("missing") == null);

    var target: Sb3Target = .{};
    // Hand-built targets must duplicate the literal-default
    // rotation_style before deinit (parser output always does).
    target.rotation_style = try alloc.dupe(u8, target.rotation_style);
    target.deinit(alloc);
}
