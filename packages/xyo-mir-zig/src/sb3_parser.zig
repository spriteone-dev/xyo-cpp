//! xyo-mir: SB3 (project.json) structured parser.
//! Port of `packages/xyo-mir/include/xyo_mir/sb3_parser.hpp` and
//! `packages/xyo-mir/src/sb3_parser.cpp`, covering both the Rust
//! `src/parser/sb3.rs` and the xyo-cpp `src/load/sb3.cpp` rules.
//! Builds a typed AST only; nothing is executed.
//!
//! Sibling modules used:
//! - json.zig: `JsonValue` (aliased `Value`) with `is*`/`as*` accessors,
//!   `get(key) *const JsonValue`, `has`, `at`, `arrayRef`, plus
//!   `parse(allocator, text)` and `stringify(allocator, *const Value)`.
//!   `.object` is a managed `JsonObject` and `.string` is `[]u8`.
//!   All direct tag construction is centralized in the `json*`
//!   helpers below (also used by sb2_parser.zig and lower_sb3.zig).
//! - cast.zig: `numberToString(allocator, f64) ![]u8` (JS formatting).
//! - zip.zig: `ZipReader` with `open(allocator, data)`,
//!   `find(name) ?*const ZipEntry`, `extract(allocator, entry)`.
//! - sb2_parser.zig: SB2 delegation (parseSb2Json and friends).
//!
//! Ownership: every allocation (AST containers, duplicated strings,
//! deep-copied JSON values) comes from the supplied allocator and is
//! intentionally leaked into it, like `std.json.parseFromSliceLeaky`;
//! use an arena allocator for a project's lifetime. The resulting
//! `Project` does not borrow from the input `Value` or bytes: strings
//! and JSON are deep-copied, so the input may be freed after parsing.

const std = @import("std");
const builtin = @import("builtin");
const json = @import("json.zig");
const zip = @import("zip.zig");
const cast = @import("cast.zig");
const sb2 = @import("sb2_parser.zig");

const Allocator = std.mem.Allocator;

/// Parse errors. `errorMessage` returns the exact C++ message text.
pub const Error = error{
    InvalidJson,
    RootNotObject,
    MissingTargets,
    EmptyInput,
    ZipOpenFailed,
    ProjectJsonNotFound,
    ProjectJsonExtractFailed,
    FileOpenFailed,
    FileReadFailed,
    NotSb2Project,
    Sb2RootNotObject,
    Sb2NoStage,
} || Allocator.Error;

pub fn errorMessage(err: Error) []const u8 {
    return switch (err) {
        error.InvalidJson => "invalid project.json",
        error.RootNotObject => "project.json parse failed: root is not an object",
        error.MissingTargets => "project.json missing targets array",
        error.EmptyInput => "empty input",
        error.ZipOpenFailed => "zip open failed",
        error.ProjectJsonNotFound => "project.json not found in .sb3 archive",
        error.ProjectJsonExtractFailed => "project.json extract failed",
        error.FileOpenFailed => "failed to open file",
        error.FileReadFailed => "failed to read file",
        error.NotSb2Project => "sb2: not an SB2 project.json (no objName/children, or has targets)",
        error.Sb2RootNotObject => "sb2: project.json root is not an object",
        error.Sb2NoStage => "sb2: no stage",
        error.OutOfMemory => "out of memory",
    };
}

pub const Mutation = struct {
    proccode: []const u8 = "",
    warp: bool = false,
    argument_ids: []const []const u8 = &.{},
    argument_names: []const []const u8 = &.{},
    argument_defaults: []const []const u8 = &.{},
    tag_name: []const u8 = "",
    has_next: bool = false,
    raw: json.Value = .null,
};

pub const Block = struct {
    id: []const u8,
    opcode: []const u8 = "",
    next: ?[]const u8 = null,
    parent: ?[]const u8 = null,
    // SB3 JSON as-is: inputs are [info-code, blockId, shadowId?] arrays,
    // fields are [value, id?] arrays.
    inputs: std.array_hash_map.String(json.Value) = .empty,
    fields: std.array_hash_map.String(json.Value) = .empty,
    shadow: bool = false,
    top_level: bool = false,
    x: f64 = 0,
    y: f64 = 0,
    mutation: ?Mutation = null,
    // Scratch top-level variable/list reporter blocks appear in blocks
    // as JSON arrays [12, name, id, x, y] (data_variable) /
    // [13, name, id, x, y] (data_listcontents). The original array is
    // kept (is_top_level_array / top_level_array) while opcode/fields
    // are also restored as primitives (sb3.cpp deserializeInputDesc /
    // directPrimitive correspondence).
    is_top_level_array: bool = false,
    top_level_array: []const json.Value = &.{},
};

pub const Variable = struct {
    id: []const u8,
    name: []const u8,
    value: json.Value = .null,
    is_cloud: bool = false,
};

pub const List = struct {
    id: []const u8,
    name: []const u8,
    values: []const json.Value = &.{},
};

pub const Costume = struct {
    name: []const u8 = "",
    asset_id: []const u8 = "",
    data_format: []const u8 = "",
    md5ext: []const u8 = "",
    bitmap_resolution: f64 = 1.0,
    rotation_center_x: f64 = 0,
    rotation_center_y: f64 = 0,
};

pub const Sound = struct {
    name: []const u8 = "",
    asset_id: []const u8 = "",
    data_format: []const u8 = "",
    md5ext: []const u8 = "",
    rate: f64 = 0,
    sample_count: f64 = 0,
};

pub const Target = struct {
    is_stage: bool = false,
    name: []const u8 = "",
    variables: []const Variable = &.{},
    lists: []const List = &.{},
    broadcasts: std.array_hash_map.String([]const u8) = .empty, // id -> name
    blocks: std.array_hash_map.String(Block) = .empty,
    comments: std.array_hash_map.String(json.Value) = .empty, // id -> {blockId, x, y, text}
    current_costume: i32 = 0,
    costumes: []const Costume = &.{},
    sounds: []const Sound = &.{},
    volume: f64 = 100,
    layer_order: i32 = 0,
    x: f64 = 0,
    y: f64 = 0,
    size: f64 = 100,
    direction: f64 = 90,
    visible: bool = true,
    draggable: bool = false,
    rotation_style: []const u8 = "all around",
    tempo: f64 = 60,
    video_transparency: f64 = 50,
    video_state: []const u8 = "on",
    text_to_speech_language: []const u8 = "",
};

/// TurboWarp project options, read from the JSON on a comment line
/// ending in ` // _twconfig_` (stage or sprite comments; first config
/// comment found wins, as in xyo-cpp sb3.cpp applyTwProjectOptions).
pub const TwOptions = struct {
    framerate: ?f64 = null,
    turbo: ?bool = null,
    width: ?i32 = null,
    height: ?i32 = null,
    hqpen: ?bool = null,
    remove_limits: ?bool = null,
    interpolation: ?bool = null,
    infinite_clones: ?bool = null,
    fencing: ?bool = null,
    misc_limits: ?bool = null,
    max_clones: ?f64 = null,
};

pub const Project = struct {
    name: []const u8 = "project",
    targets: []const Target = &.{},
    monitors: []const json.Value = &.{},
    extensions: []const []const u8 = &.{},
    extension_urls: json.Value = .null,
    extension_storage: json.Value = .null,
    meta: json.Value = .null,
    tw_options: TwOptions = .{},
    raw_json: json.Value = .null,
};

/// C++-name aliases.
pub const Sb3Mutation = Mutation;
pub const Sb3Block = Block;
pub const Sb3Variable = Variable;
pub const Sb3List = List;
pub const Sb3Costume = Costume;
pub const Sb3Sound = Sound;
pub const Sb3Target = Target;
pub const Sb3TwOptions = TwOptions;
pub const Sb3Project = Project;

// ---------------------------------------------------------------------
// JSON construction helpers (single adaptation point for json.zig tag
// names; also used by sb2_parser.zig).

pub fn jsonBool(b: bool) json.Value {
    return .{ .bool = b };
}

pub fn jsonNumber(n: f64) json.Value {
    return .{ .number = n };
}

/// The json.zig string payload is `[]u8`; callers must not mutate
/// string bytes through a JsonValue (renames replace whole values),
/// so wrapping a borrowed/static slice with @constCast is safe here.
pub fn jsonString(s: []const u8) json.Value {
    return .{ .string = @constCast(s) };
}

/// Empty JSON object (managed map; initialized with `gpa`).
pub fn newJsonObject(gpa: Allocator) json.Value {
    return .{ .object = json.JsonObject.init(gpa) };
}

pub fn jsonObjectPut(obj: *json.Value, key: []const u8, val: json.Value) Allocator.Error!void {
    return obj.object.put(key, val);
}

/// Array Value holding a copy of `items`.
pub fn makeJsonArray(gpa: Allocator, items: []const json.Value) Allocator.Error!json.Value {
    return .{ .array = try gpa.dupe(json.Value, items) };
}

/// Deep copy of a JSON value (strings and containers duplicated).
pub fn cloneJsonValue(gpa: Allocator, v: json.Value) Error!json.Value {
    if (v.isNull()) return .null;
    if (v.isBool()) return .{ .bool = v.asBool() };
    if (v.isNumber()) return .{ .number = v.asNumber() };
    if (v.isString()) return .{ .string = try dupBytes(gpa, v.asString()) };
    if (v.isArray()) {
        var list = std.ArrayList(json.Value).empty;
        for (v.asArray()) |e| try list.append(gpa, try cloneJsonValue(gpa, e));
        return .{ .array = try list.toOwnedSlice(gpa) };
    }
    if (v.isObject()) {
        var map = json.JsonObject.init(gpa);
        var obj = v.asObject().*; // managed-map copy sharing entries
        var it = obj.iterator();
        while (it.next()) |e| {
            try map.put(try dupBytes(gpa, e.key_ptr.*), try cloneJsonValue(gpa, e.value_ptr.*));
        }
        return .{ .object = map };
    }
    unreachable;
}

/// Parse JSON text, returning null on any parse failure (C++
/// `jsonParse` returns null on failure). OutOfMemory propagates.
pub fn parseJsonOrNull(gpa: Allocator, text: []const u8) Allocator.Error!?json.Value {
    return json.parse(gpa, text) catch |e| switch (e) {
        error.OutOfMemory => return error.OutOfMemory,
        else => return null,
    };
}

// ---------------------------------------------------------------------
// Internal helpers.

pub fn dupBytes(gpa: Allocator, s: []const u8) Allocator.Error![]u8 {
    return gpa.dupe(u8, s);
}

/// Saturating f64 -> i32 with truncation (C++ `(int)double` intent;
/// NaN becomes 0 instead of UB).
pub fn f64ToI32(n: f64) i32 {
    if (std.math.isNan(n)) return 0;
    const clamped = std.math.clamp(n, -2147483648.0, 2147483647.0);
    return @intFromFloat(clamped);
}

/// Saturating f64 -> i64 with truncation (NaN becomes 0).
pub fn f64ToI64(n: f64) i64 {
    if (std.math.isNan(n)) return 0;
    if (n >= 9223372036854775808.0) return std.math.maxInt(i64);
    if (n <= -9223372036854775808.0) return std.math.minInt(i64);
    return @intFromFloat(n);
}

fn strOr(obj: json.Value, key: []const u8, fallback: []const u8) []const u8 {
    const v = obj.get(key);
    return if (v.isString()) v.asString() else fallback;
}

fn numOr(obj: json.Value, key: []const u8, fallback: f64) f64 {
    const v = obj.get(key);
    return if (v.isNumber()) v.asNumber() else fallback;
}

/// sb3.cpp asBool equivalent (non-bool is false).
fn boolOr(obj: json.Value, key: []const u8) bool {
    return obj.get(key).asBool();
}

/// Mutation warp/hasnext arrive as bool or the string "true".
fn boolOrTrueString(v: json.Value) bool {
    if (v.isBool()) return v.asBool();
    if (v.isString()) return std.mem.eql(u8, v.asString(), "true");
    return false;
}

fn jsonScalarToString(gpa: Allocator, v: json.Value) Allocator.Error![]const u8 {
    if (v.isString()) return v.asString();
    if (v.isNumber()) return cast.numberToString(gpa, v.asNumber());
    if (v.isBool()) return if (v.asBool()) "true" else "false";
    return json.stringify(gpa, &v);
}

/// argumentids/argumentnames/argumentdefaults arrive as JSON-text
/// arrays ("argumentids": "[\"input0\"]"); real arrays are accepted too.
fn mutationStringArray(gpa: Allocator, mut: json.Value, key: []const u8) Error![]const []const u8 {
    var out = std.ArrayList([]const u8).empty;
    const v = mut.get(key);
    var parsed: ?json.Value = null;
    const arr: ?[]const json.Value = blk: {
        if (v.isString()) {
            parsed = try parseJsonOrNull(gpa, v.asString());
            if (parsed) |p| {
                if (p.isArray()) break :blk p.asArray();
            }
            break :blk null;
        } else if (v.isArray()) {
            break :blk v.asArray();
        } else {
            break :blk null;
        }
    };
    if (arr) |a| {
        for (a) |e| try out.append(gpa, try dupBytes(gpa, try jsonScalarToString(gpa, e)));
    }
    return out.toOwnedSlice(gpa);
}

fn parseMutation(gpa: Allocator, m: json.Value) Error!Mutation {
    var mut: Mutation = .{};
    mut.raw = try cloneJsonValue(gpa, m);
    mut.proccode = try dupBytes(gpa, strOr(m, "proccode", ""));
    mut.warp = boolOrTrueString(m.get("warp").*);
    mut.argument_ids = try mutationStringArray(gpa, m, "argumentids");
    mut.argument_names = try mutationStringArray(gpa, m, "argumentnames");
    mut.argument_defaults = try mutationStringArray(gpa, m, "argumentdefaults");
    mut.tag_name = try dupBytes(gpa, strOr(m, "tagName", "mutation"));
    if (mut.tag_name.len == 0) mut.tag_name = "mutation";
    // The control_stop hasnext correction in sb3.cpp is runtime-side
    // compat; here only the stored value is read.
    mut.has_next = boolOrTrueString(m.get("hasnext").*);
    return mut;
}

const PrimitiveInfo = struct { opcode: []const u8, field_name: []const u8 };

/// Primitive type code -> (opcode, fieldName); the table from
/// sb3.cpp deserializeInputDesc / directPrimitive.
fn primitiveInfo(code: f64) ?PrimitiveInfo {
    return switch (f64ToI32(code)) {
        4 => .{ .opcode = "math_number", .field_name = "NUM" },
        5 => .{ .opcode = "math_positive_number", .field_name = "NUM" },
        6 => .{ .opcode = "math_whole_number", .field_name = "NUM" },
        7 => .{ .opcode = "math_integer", .field_name = "NUM" },
        8 => .{ .opcode = "math_angle", .field_name = "NUM" },
        9 => .{ .opcode = "colour_picker", .field_name = "COLOUR" },
        10 => .{ .opcode = "text", .field_name = "TEXT" },
        11 => .{ .opcode = "event_broadcast_menu", .field_name = "BROADCAST_OPTION" },
        12 => .{ .opcode = "data_variable", .field_name = "VARIABLE" },
        13 => .{ .opcode = "data_listcontents", .field_name = "LIST" },
        else => null,
    };
}

fn cloneValueArray(gpa: Allocator, arr: []const json.Value) Error![]const json.Value {
    var list = std.ArrayList(json.Value).empty;
    for (arr) |e| try list.append(gpa, try cloneJsonValue(gpa, e));
    return list.toOwnedSlice(gpa);
}

fn parseArrayBlock(gpa: Allocator, id: []const u8, arr: []const json.Value) Error!Block {
    var b: Block = .{ .id = try dupBytes(gpa, id) };
    b.is_top_level_array = true;
    b.top_level_array = try cloneValueArray(gpa, arr);
    if (arr.len == 0) return b;
    const info = primitiveInfo(arr[0].asNumber()) orelse return b;
    b.opcode = info.opcode;
    if (arr.len > 1) {
        var field = std.ArrayList(json.Value).empty;
        try field.append(gpa, try cloneJsonValue(gpa, arr[1]));
        if (arr.len > 2 and arr[2].isString()) {
            try field.append(gpa, try cloneJsonValue(gpa, arr[2]));
        }
        try b.fields.put(gpa, info.field_name, .{ .array = try field.toOwnedSlice(gpa) });
    }
    // Legacy VAR/LIST top-level placement [code, name, id, x, y].
    const code = f64ToI32(arr[0].asNumber());
    if ((code == 12 or code == 13) and arr.len > 3) {
        b.top_level = true;
        b.x = arr[3].asNumber();
        b.y = if (arr.len > 4) arr[4].asNumber() else 0;
    }
    return b;
}

fn parseObjectBlock(gpa: Allocator, id: []const u8, obj: json.Value) Error!Block {
    var b: Block = .{ .id = try dupBytes(gpa, id) };
    b.opcode = try dupBytes(gpa, strOr(obj, "opcode", ""));
    if (obj.get("next").isString()) b.next = try dupBytes(gpa, obj.get("next").asString());
    if (obj.get("parent").isString()) b.parent = try dupBytes(gpa, obj.get("parent").asString());
    b.shadow = boolOr(obj, "shadow");
    b.top_level = boolOr(obj, "topLevel");
    b.x = numOr(obj, "x", 0);
    b.y = numOr(obj, "y", 0);
    if (obj.get("inputs").isObject()) {
        var inputs = obj.get("inputs").asObject().*;
        var it = inputs.iterator();
        while (it.next()) |e| {
            try b.inputs.put(gpa, try dupBytes(gpa, e.key_ptr.*), try cloneJsonValue(gpa, e.value_ptr.*));
        }
    }
    if (obj.get("fields").isObject()) {
        var fields = obj.get("fields").asObject().*;
        var it = fields.iterator();
        while (it.next()) |e| {
            try b.fields.put(gpa, try dupBytes(gpa, e.key_ptr.*), try cloneJsonValue(gpa, e.value_ptr.*));
        }
    }
    if (obj.get("mutation").isObject()) {
        b.mutation = try parseMutation(gpa, obj.get("mutation").*);
    }
    return b;
}

fn parseCostume(gpa: Allocator, c: json.Value) Error!Costume {
    var out: Costume = .{};
    out.name = try dupBytes(gpa, strOr(c, "name", ""));
    out.asset_id = try dupBytes(gpa, strOr(c, "assetId", ""));
    out.data_format = try dupBytes(gpa, strOr(c, "dataFormat", ""));
    if (out.data_format.len == 0) out.data_format = "png";
    out.md5ext = if (c.has("md5ext"))
        try dupBytes(gpa, c.get("md5ext").asString())
    else
        try std.mem.concat(gpa, u8, &.{ out.asset_id, ".", out.data_format });
    out.bitmap_resolution = if (c.get("bitmapResolution").isNumber())
        c.get("bitmapResolution").asNumber()
    else
        1.0;
    out.rotation_center_x = numOr(c, "rotationCenterX", 0);
    out.rotation_center_y = numOr(c, "rotationCenterY", 0);
    return out;
}

fn parseSound(gpa: Allocator, s: json.Value) Error!Sound {
    var out: Sound = .{};
    out.name = try dupBytes(gpa, strOr(s, "name", ""));
    out.asset_id = try dupBytes(gpa, strOr(s, "assetId", ""));
    out.data_format = try dupBytes(gpa, strOr(s, "dataFormat", ""));
    out.md5ext = try dupBytes(gpa, strOr(s, "md5ext", ""));
    if (out.md5ext.len == 0) {
        out.md5ext = try std.mem.concat(gpa, u8, &.{ out.asset_id, ".", out.data_format });
    }
    out.rate = numOr(s, "rate", 0);
    out.sample_count = numOr(s, "sampleCount", 0);
    return out;
}

fn parseTarget(gpa: Allocator, t: json.Value) Error!Target {
    var out: Target = .{};
    out.is_stage = boolOr(t, "isStage");
    out.name = try dupBytes(gpa, if (t.get("name").isString()) t.get("name").asString() else "Target");

    if (t.get("variables").isObject()) {
        var vars = std.ArrayList(Variable).empty;
        var variables = t.get("variables").asObject().*;
        var it = variables.iterator();
        while (it.next()) |e| {
            const entry = e.value_ptr.*;
            if (!entry.isArray()) continue;
            const a = entry.asArray();
            try vars.append(gpa, .{
                .id = try dupBytes(gpa, e.key_ptr.*),
                .name = try dupBytes(gpa, if (a.len > 0 and a[0].isString()) a[0].asString() else ""),
                .value = if (a.len > 1) try cloneJsonValue(gpa, a[1]) else jsonNumber(0),
                .is_cloud = a.len > 2 and a[2].isBool() and a[2].asBool(),
            });
        }
        out.variables = try vars.toOwnedSlice(gpa);
    }
    if (t.get("lists").isObject()) {
        var lists = std.ArrayList(List).empty;
        var lists_obj = t.get("lists").asObject().*;
        var it = lists_obj.iterator();
        while (it.next()) |e| {
            const entry = e.value_ptr.*;
            if (!entry.isArray()) continue;
            const a = entry.asArray();
            try lists.append(gpa, .{
                .id = try dupBytes(gpa, e.key_ptr.*),
                .name = try dupBytes(gpa, if (a.len > 0 and a[0].isString()) a[0].asString() else ""),
                .values = if (a.len > 1 and a[1].isArray()) try cloneValueArray(gpa, a[1].asArray()) else &.{},
            });
        }
        out.lists = try lists.toOwnedSlice(gpa);
    }
    if (t.get("broadcasts").isObject()) {
        var broadcasts = t.get("broadcasts").asObject().*;
        var it = broadcasts.iterator();
        while (it.next()) |e| {
            if (e.value_ptr.isString()) {
                try out.broadcasts.put(gpa, try dupBytes(gpa, e.key_ptr.*), try dupBytes(gpa, e.value_ptr.asString()));
            }
        }
    }
    if (t.get("blocks").isObject()) {
        var blocks = t.get("blocks").asObject().*;
        var it = blocks.iterator();
        while (it.next()) |e| {
            const v = e.value_ptr.*;
            if (v.isArray()) {
                try out.blocks.put(gpa, try dupBytes(gpa, e.key_ptr.*), try parseArrayBlock(gpa, e.key_ptr.*, v.asArray()));
            } else if (v.isObject()) {
                try out.blocks.put(gpa, try dupBytes(gpa, e.key_ptr.*), try parseObjectBlock(gpa, e.key_ptr.*, v));
            }
        }
    }
    if (t.get("comments").isObject()) {
        var comments = t.get("comments").asObject().*;
        var it = comments.iterator();
        while (it.next()) |e| {
            try out.comments.put(gpa, try dupBytes(gpa, e.key_ptr.*), try cloneJsonValue(gpa, e.value_ptr.*));
        }
    }

    if (t.get("costumes").isArray()) {
        var costumes = std.ArrayList(Costume).empty;
        for (t.get("costumes").asArray()) |c| {
            if (c.isObject()) try costumes.append(gpa, try parseCostume(gpa, c));
        }
        out.costumes = try costumes.toOwnedSlice(gpa);
    }
    if (t.get("sounds").isArray()) {
        var sounds = std.ArrayList(Sound).empty;
        for (t.get("sounds").asArray()) |s| {
            if (s.isObject()) try sounds.append(gpa, try parseSound(gpa, s));
        }
        out.sounds = try sounds.toOwnedSlice(gpa);
    }

    out.volume = numOr(t, "volume", 100);
    out.layer_order = f64ToI32(numOr(t, "layerOrder", 0));
    out.x = numOr(t, "x", 0);
    out.y = numOr(t, "y", 0);
    out.size = numOr(t, "size", 100);
    out.direction = numOr(t, "direction", 90);
    out.visible = if (t.has("visible")) t.get("visible").asBool() else true;
    out.draggable = boolOr(t, "draggable");
    if (t.get("rotationStyle").isString()) {
        out.rotation_style = try dupBytes(gpa, t.get("rotationStyle").asString());
    }
    out.current_costume = f64ToI32(numOr(t, "currentCostume", 0));
    out.tempo = numOr(t, "tempo", 60);
    out.video_transparency = numOr(t, "videoTransparency", 50);
    if (t.get("videoState").isString()) {
        out.video_state = try dupBytes(gpa, t.get("videoState").asString());
    }
    out.text_to_speech_language = try dupBytes(gpa, strOr(t, "textToSpeechLanguage", ""));
    return out;
}

/// C `strtod`-style leading-prefix parse (optNum in parseTwOptions).
fn strtodPrefix(s: []const u8) f64 {
    var i: usize = 0;
    while (i < s.len and (s[i] == ' ' or s[i] == '\t' or s[i] == '\r' or s[i] == '\n')) i += 1;
    const start = i;
    var negative = false;
    if (i < s.len and (s[i] == '+' or s[i] == '-')) {
        negative = s[i] == '-';
        i += 1;
    }
    const rest = s[i..];
    if (rest.len >= 3 and std.ascii.eqlIgnoreCase(rest[0..3], "inf")) {
        return if (negative) -std.math.inf(f64) else std.math.inf(f64);
    }
    var any_digit = false;
    while (i < s.len and std.ascii.isDigit(s[i])) {
        i += 1;
        any_digit = true;
    }
    if (i < s.len and s[i] == '.') {
        i += 1;
        while (i < s.len and std.ascii.isDigit(s[i])) {
            i += 1;
            any_digit = true;
        }
    }
    if (!any_digit) return 0;
    if (i < s.len and (s[i] == 'e' or s[i] == 'E')) {
        var j = i + 1;
        if (j < s.len and (s[j] == '+' or s[j] == '-')) j += 1;
        var exp_digit = false;
        while (j < s.len and std.ascii.isDigit(s[j])) {
            j += 1;
            exp_digit = true;
        }
        if (exp_digit) i = j;
    }
    return std.fmt.parseFloat(f64, s[start..i]) catch 0;
}

// TurboWarp project options; same rule as sb3.cpp applyTwProjectOptions
// (comment line ending in " // _twconfig_", first match only).
fn parseTwOptions(gpa: Allocator, targets: []const Target) Error!TwOptions {
    var out: TwOptions = .{};
    const magic = " // _twconfig_";
    for (targets) |*target| {
        var comments_it = target.comments.iterator();
        while (comments_it.next()) |ce| {
            const comment = ce.value_ptr.*;
            if (!comment.isObject()) continue;
            const text = comment.get("text").asString();
            if (text.len == 0) continue;
            if (std.mem.indexOf(u8, text, magic) == null) continue;
            var json_text: []const u8 = "";
            var pos: usize = 0;
            while (pos <= text.len) {
                const nl = std.mem.indexOfScalarPos(u8, text, pos, '\n');
                const end = nl orelse text.len;
                const line = text[pos..end];
                if (line.len >= magic.len and std.mem.eql(u8, line[line.len - magic.len ..], magic)) {
                    json_text = line[0 .. line.len - magic.len];
                    break;
                }
                if (nl == null) break;
                pos = nl.? + 1;
            }
            if (json_text.len == 0) continue;
            const opt = (try parseJsonOrNull(gpa, json_text)) orelse continue;
            if (!opt.isObject()) continue;

            if (opt.get("framerate").isNumber()) out.framerate = opt.get("framerate").asNumber();
            if (opt.get("turbo").isBool()) out.turbo = opt.get("turbo").asBool();
            if (opt.get("interpolation").isBool()) out.interpolation = opt.get("interpolation").asBool();
            if (opt.get("hqpen").isBool()) out.hqpen = opt.get("hqpen").asBool();

            const ro = opt.get("runtimeOptions");
            if (ro.get("maxClones").isNumber()) out.max_clones = ro.get("maxClones").asNumber();
            if (ro.get("miscLimits").isBool()) out.misc_limits = ro.get("miscLimits").asBool();
            if (ro.get("fencing").isBool()) out.fencing = ro.get("fencing").asBool();
            if (ro.get("removeLimits").isBool()) out.remove_limits = ro.get("removeLimits").asBool();
            if (ro.get("infiniteClones").isBool()) out.infinite_clones = ro.get("infiniteClones").asBool();
            if (opt.get("removeLimits").isBool()) out.remove_limits = opt.get("removeLimits").asBool();
            if (opt.get("infiniteClones").isBool()) out.infinite_clones = opt.get("infiniteClones").asBool();

            const opt_num = struct {
                fn f(v: json.Value) f64 {
                    if (v.isNumber()) return v.asNumber();
                    if (v.isString()) return strtodPrefix(v.asString());
                    return 0;
                }
            }.f;
            const w = opt_num(opt.get("width").*);
            const h = opt_num(opt.get("height").*);
            if (w > 0) out.width = f64ToI32(w);
            if (h > 0) out.height = f64ToI32(h);
            return out; // first config comment only
        }
    }
    return out;
}

fn fileStemOf(path: []const u8) []const u8 {
    var base = path;
    if (std.mem.lastIndexOfAny(u8, base, "/\\")) |slash| base = base[slash + 1 ..];
    if (std.mem.lastIndexOfScalar(u8, base, '.')) |dot| {
        if (dot > 0) base = base[0..dot];
    }
    return if (base.len == 0) "project" else base;
}

/// `"null"` literal check (`jsonParse` returns null on failure too;
/// a literal null is a successful parse).
fn isNullLiteral(text: []const u8) bool {
    return std.mem.eql(u8, std.mem.trim(u8, text, " \t\r\n"), "null");
}

// ---------------------------------------------------------------------
// Public API.

/// SB2 detection: has "objName" or "children" and no "targets".
/// parseSb3Json/parseSb3JsonText delegate SB2 roots to sb2_parser.
pub fn isSb2Json(root: json.Value) bool {
    return root.isObject() and !root.has("targets") and
        (root.has("objName") or root.has("children"));
}

pub fn parseSb3Json(gpa: Allocator, root: json.Value, name: []const u8) Error!Project {
    if (isSb2Json(root)) return sb2.parseSb2Json(gpa, root, name);
    if (!root.isObject()) return error.RootNotObject;
    if (!root.get("targets").isArray()) return error.MissingTargets;

    var project: Project = .{};
    project.name = try dupBytes(gpa, name);
    project.raw_json = try cloneJsonValue(gpa, root);

    var targets = std.ArrayList(Target).empty;
    for (root.get("targets").asArray()) |tv| {
        if (!tv.isObject()) continue;
        try targets.append(gpa, try parseTarget(gpa, tv));
    }
    project.targets = try targets.toOwnedSlice(gpa);

    if (root.get("monitors").isArray()) {
        project.monitors = try cloneValueArray(gpa, root.get("monitors").asArray());
    }
    if (root.get("extensions").isArray()) {
        var extensions = std.ArrayList([]const u8).empty;
        for (root.get("extensions").asArray()) |e| {
            if (e.isString()) try extensions.append(gpa, try dupBytes(gpa, e.asString()));
        }
        project.extensions = try extensions.toOwnedSlice(gpa);
    }
    project.extension_urls = if (root.get("extensionURLs").isObject())
        try cloneJsonValue(gpa, root.get("extensionURLs").*)
    else
        newJsonObject(gpa);
    project.extension_storage = if (root.get("extensionStorage").isObject())
        try cloneJsonValue(gpa, root.get("extensionStorage").*)
    else
        newJsonObject(gpa);
    project.meta = try cloneJsonValue(gpa, root.get("meta").*);
    project.tw_options = try parseTwOptions(gpa, project.targets);
    return project;
}

pub fn parseSb3JsonText(gpa: Allocator, text: []const u8, name: []const u8) Error!Project {
    const root = (try parseJsonOrNull(gpa, text)) orelse .null;
    if (root.isNull() and !isNullLiteral(text)) return error.InvalidJson;
    return parseSb3Json(gpa, root, name);
}

/// If `data` is a ZIP container, return its project.json contents;
/// otherwise return the bytes themselves as JSON text.
pub fn extractProjectJsonFromBytes(gpa: Allocator, data: []const u8, was_zip: ?*bool) Error![]u8 {
    if (was_zip) |w| w.* = false;
    if (data.len == 0) return error.EmptyInput;
    const looks_zip = data.len >= 4 and data[0] == 'P' and data[1] == 'K';
    if (looks_zip) {
        var zr = zip.ZipReader.open(gpa, data) catch |e| {
            if (e == error.OutOfMemory) return error.OutOfMemory;
            return error.ZipOpenFailed;
        };
        const pj = zr.find("project.json") orelse return error.ProjectJsonNotFound;
        const json_data = zr.extract(gpa, pj.*) catch |e| {
            if (e == error.OutOfMemory) return error.OutOfMemory;
            return error.ProjectJsonExtractFailed;
        };
        if (was_zip) |w| w.* = true;
        return json_data;
    }
    return gpa.dupe(u8, data);
}

/// ZIP container (.sb3 with project.json) and raw JSON bytes both
/// accepted. SB2 roots delegate to sb2_parser. When `out_zip` is
/// given and the input was a ZIP, it is opened into `out_zip`
/// (referencing `data`, which must outlive it); open failure is
/// ignored, mirroring the C++.
pub fn parseSb3Bytes(gpa: Allocator, data: []const u8, name: []const u8, out_zip: ?*zip.ZipReader) Error!Project {
    var was_zip = false;
    const json_text = try extractProjectJsonFromBytes(gpa, data, &was_zip);
    if (was_zip and out_zip != null) {
        const opened = zip.ZipReader.open(gpa, data) catch null;
        if (opened) |z| out_zip.?.* = z;
    }
    const root = (try parseJsonOrNull(gpa, json_text)) orelse .null;
    if (root.isNull() and !isNullLiteral(json_text)) return error.InvalidJson;
    if (isSb2Json(root)) return sb2.parseSb2Json(gpa, root, name);
    return parseSb3Json(gpa, root, name);
}

/// Read a project file from disk (relative to the current directory)
/// and parse it. The project name is the file stem. On freestanding
/// targets this always fails with FileOpenFailed; use parseSb3Bytes.
pub fn parseSb3File(io: std.Io, gpa: Allocator, path: []const u8) Error!Project {
    if (builtin.os.tag == .freestanding) return error.FileOpenFailed;
    const data = std.Io.Dir.cwd().readFileAlloc(io, path, gpa, .unlimited) catch |e| {
        if (e == error.OutOfMemory) return error.OutOfMemory;
        return error.FileOpenFailed;
    };
    return parseSb3Bytes(gpa, data, fileStemOf(path), null);
}

// =====================================================================
// Tests (ported from packages/xyo-mir/tests/test_xyo_mir.cpp).
// =====================================================================

const e2e_project_json =
    \\{
    \\    "targets": [{
    \\        "isStage": true,
    \\        "name": "Stage",
    \\        "variables": { "v1": ["counter", 0] },
    \\        "lists": {},
    \\        "broadcasts": {},
    \\        "blocks": {
    \\            "hat": { "opcode": "event_whenflagclicked", "next": "rep", "parent": null, "inputs": {}, "fields": {}, "topLevel": true },
    \\            "rep": { "opcode": "control_repeat", "next": null, "parent": "hat", "inputs": { "TIMES": [1, [6, "10"]], "SUBSTACK": [2, "chg"] }, "fields": {}, "topLevel": false },
    \\            "chg": { "opcode": "data_changevariableby", "next": null, "parent": "rep", "inputs": { "VALUE": [3, "add", [4, "0"]] }, "fields": { "VARIABLE": ["counter", "v1"] }, "topLevel": false },
    \\            "add": { "opcode": "operator_add", "next": null, "parent": "chg", "inputs": { "NUM1": [1, [4, "2"]], "NUM2": [1, [4, "3"]] }, "fields": {}, "topLevel": false }
    \\        }
    \\    }],
    \\    "monitors": [],
    \\    "extensions": [],
    \\    "meta": { "semver": "3.0.0" }
    \\}
;

fn testArena() std.heap.ArenaAllocator {
    return std.heap.ArenaAllocator.init(std.testing.allocator);
}

test "sb3 inline project" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const p = try parseSb3JsonText(gpa, e2e_project_json, "e2e_counter");
    try std.testing.expectEqualStrings("e2e_counter", p.name);
    try std.testing.expectEqual(@as(usize, 1), p.targets.len);
    const t = p.targets[0];
    try std.testing.expect(t.is_stage);
    try std.testing.expectEqualStrings("Stage", t.name);
    try std.testing.expectEqual(@as(usize, 1), t.variables.len);
    try std.testing.expectEqualStrings("v1", t.variables[0].id);
    try std.testing.expectEqualStrings("counter", t.variables[0].name);
    try std.testing.expectEqual(@as(f64, 0), t.variables[0].value.asNumber());
    try std.testing.expectEqual(@as(usize, 4), t.blocks.count());

    const hat = t.blocks.get("hat").?;
    try std.testing.expectEqualStrings("event_whenflagclicked", hat.opcode);
    try std.testing.expect(hat.top_level);
    try std.testing.expectEqualStrings("rep", hat.next.?);
    const rep = t.blocks.get("rep").?;
    try std.testing.expectEqualStrings("control_repeat", rep.opcode);
    try std.testing.expect(rep.inputs.contains("TIMES"));
    try std.testing.expect(rep.inputs.contains("SUBSTACK"));
    // TIMES is [1, [6,"10"]] (obscured shadow).
    const times = rep.inputs.get("TIMES").?;
    try std.testing.expect(times.isArray());
    try std.testing.expectEqual(@as(f64, 1), times.at(0).asNumber());
    try std.testing.expect(times.at(1).isArray());
    try std.testing.expectEqualStrings("10", times.at(1).at(1).asString());

    const chg = t.blocks.get("chg").?;
    try std.testing.expectEqualStrings("data_changevariableby", chg.opcode);
    const var_field = chg.fields.get("VARIABLE").?;
    try std.testing.expectEqualStrings("counter", var_field.at(0).asString());
    try std.testing.expectEqualStrings("v1", var_field.at(1).asString());
    try std.testing.expectEqualStrings("3.0.0", p.meta.get("semver").asString());
    try std.testing.expect(!isSb2Json(p.raw_json));

    const root = (try parseJsonOrNull(gpa, e2e_project_json)).?;
    const p2 = try parseSb3Json(gpa, root, "again");
    try std.testing.expectEqualStrings("again", p2.name);

    // Missing targets array / invalid JSON are rejected with messages.
    try std.testing.expectError(error.MissingTargets, parseSb3JsonText(gpa, "{}", "x"));
    try std.testing.expectError(error.InvalidJson, parseSb3JsonText(gpa, "not json", "x"));
    try std.testing.expectEqualStrings("project.json missing targets array", errorMessage(error.MissingTargets));
    try std.testing.expectEqualStrings("invalid project.json", errorMessage(error.InvalidJson));
}

test "sb3 array blocks and mutations" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const text =
        \\{
        \\  "targets": [{
        \\    "isStage": true, "name": "Stage",
        \\    "variables": { "v1": ["counter", 0, true] },
        \\    "lists": { "l1": ["my list", [1, "two", 3]] },
        \\    "broadcasts": { "b1": "go" },
        \\    "blocks": {
        \\      "vartop": [12, "counter", "v1", 24, 40],
        \\      "listtop": [13, "my list", "l1", 24, 80],
        \\      "numtop": [4, "42"],
        \\      "def1": { "opcode": "procedures_definition", "next": null, "parent": null,
        \\        "inputs": {}, "fields": {}, "topLevel": true,
        \\        "mutation": { "tagName": "mutation", "proccode": "warp %n %s",
        \\          "argumentids": "[\"input0\",\"input1\"]", "argumentnames": "[\"a\",\"b\"]",
        \\          "argumentdefaults": "[\"1\",\"x\"]", "warp": true, "hasnext": false } },
        \\      "def2": { "opcode": "procedures_definition", "next": null, "parent": null,
        \\        "inputs": {}, "fields": {}, "topLevel": true,
        \\        "mutation": { "tagName": "mutation", "proccode": "strwarp",
        \\          "argumentids": [], "argumentnames": [], "argumentdefaults": [], "warp": "true" } },
        \\      "def3": { "opcode": "procedures_definition", "next": null, "parent": null,
        \\        "inputs": {}, "fields": {}, "topLevel": true,
        \\        "mutation": { "tagName": "mutation", "proccode": "nowarp",
        \\          "warp": "false", "hasnext": "true" } }
        \\    }
        \\  }],
        \\  "monitors": [], "extensions": ["pen"], "meta": {}
        \\}
    ;
    const p = try parseSb3JsonText(gpa, text, "arr");
    const t = p.targets[0];
    try std.testing.expect(t.variables[0].is_cloud);
    try std.testing.expectEqual(@as(usize, 1), t.lists.len);
    try std.testing.expectEqual(@as(usize, 3), t.lists[0].values.len);
    try std.testing.expectEqualStrings("two", t.lists[0].values[1].asString());
    try std.testing.expectEqualStrings("go", t.broadcasts.get("b1").?);
    try std.testing.expectEqual(@as(usize, 1), p.extensions.len);
    try std.testing.expectEqualStrings("pen", p.extensions[0]);

    const vt = t.blocks.get("vartop").?;
    try std.testing.expect(vt.is_top_level_array);
    try std.testing.expectEqual(@as(usize, 5), vt.top_level_array.len);
    try std.testing.expectEqualStrings("data_variable", vt.opcode);
    try std.testing.expect(vt.top_level);
    try std.testing.expectEqual(@as(f64, 24), vt.x);
    try std.testing.expectEqual(@as(f64, 40), vt.y);
    try std.testing.expectEqualStrings("counter", vt.fields.get("VARIABLE").?.at(0).asString());
    try std.testing.expectEqualStrings("v1", vt.fields.get("VARIABLE").?.at(1).asString());
    const lt = t.blocks.get("listtop").?;
    try std.testing.expectEqualStrings("data_listcontents", lt.opcode);
    try std.testing.expectEqualStrings("my list", lt.fields.get("LIST").?.at(0).asString());

    const d1 = t.blocks.get("def1").?;
    try std.testing.expect(d1.mutation != null);
    try std.testing.expectEqualStrings("warp %n %s", d1.mutation.?.proccode);
    try std.testing.expect(d1.mutation.?.warp); // boolean true
    try std.testing.expectEqual(@as(usize, 2), d1.mutation.?.argument_ids.len);
    try std.testing.expectEqualStrings("input0", d1.mutation.?.argument_ids[0]);
    try std.testing.expectEqualStrings("b", d1.mutation.?.argument_names[1]);
    try std.testing.expectEqualStrings("1", d1.mutation.?.argument_defaults[0]);
    try std.testing.expect(!d1.mutation.?.has_next);
    const d2 = t.blocks.get("def2").?;
    try std.testing.expect(d2.mutation.?.warp); // string "true"
    const d3 = t.blocks.get("def3").?;
    try std.testing.expect(!d3.mutation.?.warp); // string "false"
    try std.testing.expect(d3.mutation.?.has_next);
}

test "sb3 twconfig" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const text =
        \\{
        \\  "targets": [{
        \\    "isStage": true, "name": "Stage", "variables": {}, "lists": {}, "broadcasts": {},
        \\    "blocks": { "hat": { "opcode": "event_whenflagclicked", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true } },
        \\    "comments": {
        \\      "cplain": { "blockId": null, "x": 0, "y": 0, "text": "just a note" },
        \\      "ctw": { "blockId": null, "x": 0, "y": 0,
        \\        "text": "{\"framerate\":30,\"turbo\":true,\"width\":800,\"height\":600,\"runtimeOptions\":{\"maxClones\":300,\"fencing\":false}} // _twconfig_" }
        \\    }
        \\  }],
        \\  "monitors": [], "extensions": [], "meta": {}
        \\}
    ;
    const p = try parseSb3JsonText(gpa, text, "tw");
    try std.testing.expect(p.tw_options.framerate != null);
    try std.testing.expectEqual(@as(f64, 30), p.tw_options.framerate.?);
    try std.testing.expect(p.tw_options.turbo != null);
    try std.testing.expect(p.tw_options.turbo.?);
    try std.testing.expectEqual(@as(i32, 800), p.tw_options.width.?);
    try std.testing.expectEqual(@as(i32, 600), p.tw_options.height.?);
    try std.testing.expectEqual(@as(f64, 300), p.tw_options.max_clones.?);
    try std.testing.expect(!p.tw_options.fencing.?);

    const p2 = try parseSb3JsonText(gpa, e2e_project_json, "plain");
    try std.testing.expect(p2.tw_options.framerate == null);
}

fn appendU16(list: *std.ArrayList(u8), gpa: Allocator, v: u16) Allocator.Error!void {
    var b: [2]u8 = undefined;
    std.mem.writeInt(u16, &b, v, .little);
    try list.appendSlice(gpa, &b);
}

fn appendU32(list: *std.ArrayList(u8), gpa: Allocator, v: u32) Allocator.Error!void {
    var b: [4]u8 = undefined;
    std.mem.writeInt(u32, &b, v, .little);
    try list.appendSlice(gpa, &b);
}

/// Minimal stored (method 0) ZIP with a single entry, built by hand
/// so the test does not depend on zip.zig's writer.
fn storedZip(gpa: Allocator, name: []const u8, payload: []const u8) Allocator.Error![]u8 {
    var out = std.ArrayList(u8).empty;
    const crc = std.hash.crc.Crc32.hash(payload);
    // Local file header.
    try appendU32(&out, gpa, 0x04034b50);
    try appendU16(&out, gpa, 20); // version needed
    try appendU16(&out, gpa, 0); // flags
    try appendU16(&out, gpa, 0); // method: stored
    try appendU16(&out, gpa, 0); // time
    try appendU16(&out, gpa, 0); // date
    try appendU32(&out, gpa, crc);
    try appendU32(&out, gpa, @intCast(payload.len));
    try appendU32(&out, gpa, @intCast(payload.len));
    try appendU16(&out, gpa, @intCast(name.len));
    try appendU16(&out, gpa, 0); // extra len
    try out.appendSlice(gpa, name);
    try out.appendSlice(gpa, payload);
    const cd_offset: u32 = @intCast(out.items.len);
    // Central directory.
    try appendU32(&out, gpa, 0x02014b50);
    try appendU16(&out, gpa, 20); // version made by
    try appendU16(&out, gpa, 20); // version needed
    try appendU16(&out, gpa, 0); // flags
    try appendU16(&out, gpa, 0); // method
    try appendU16(&out, gpa, 0); // time
    try appendU16(&out, gpa, 0); // date
    try appendU32(&out, gpa, crc);
    try appendU32(&out, gpa, @intCast(payload.len));
    try appendU32(&out, gpa, @intCast(payload.len));
    try appendU16(&out, gpa, @intCast(name.len));
    try appendU16(&out, gpa, 0); // extra len
    try appendU16(&out, gpa, 0); // comment len
    try appendU16(&out, gpa, 0); // disk number
    try appendU16(&out, gpa, 0); // internal attrs
    try appendU32(&out, gpa, 0); // external attrs
    try appendU32(&out, gpa, 0); // local header offset
    try out.appendSlice(gpa, name);
    const cd_size: u32 = @intCast(out.items.len - cd_offset);
    // End of central directory.
    try appendU32(&out, gpa, 0x06054b50);
    try appendU16(&out, gpa, 0); // disk
    try appendU16(&out, gpa, 0); // cd disk
    try appendU16(&out, gpa, 1); // entries on disk
    try appendU16(&out, gpa, 1); // total entries
    try appendU32(&out, gpa, cd_size);
    try appendU32(&out, gpa, cd_offset);
    try appendU16(&out, gpa, 0); // comment len
    return out.toOwnedSlice(gpa);
}

test "sb3 zip extraction" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const bytes = try storedZip(gpa, "project.json", e2e_project_json);
    var was_zip = false;
    const out_json = try extractProjectJsonFromBytes(gpa, bytes, &was_zip);
    try std.testing.expect(was_zip);
    try std.testing.expectEqualStrings(e2e_project_json, out_json);

    const p = try parseSb3Bytes(gpa, bytes, "fromzip", null);
    try std.testing.expectEqual(@as(usize, 1), p.targets.len);
    try std.testing.expectEqual(@as(usize, 4), p.targets[0].blocks.count());

    // Raw JSON bytes also work (wasZip=false).
    var was_zip2 = true;
    const out2 = try extractProjectJsonFromBytes(gpa, e2e_project_json, &was_zip2);
    try std.testing.expect(!was_zip2);
    try std.testing.expectEqualStrings(e2e_project_json, out2);
    const p2 = try parseSb3Bytes(gpa, e2e_project_json, "raw", null);
    try std.testing.expectEqual(@as(usize, 1), p2.targets.len);

    // Empty input fails cleanly.
    try std.testing.expectError(error.EmptyInput, parseSb3Bytes(gpa, "", "x", null));
    try std.testing.expectEqualStrings("empty input", errorMessage(error.EmptyInput));
}

test "isSb2Json detection" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const sb3root = (try parseJsonOrNull(gpa, e2e_project_json)).?;
    try std.testing.expect(!isSb2Json(sb3root));
    const sb2root = (try parseJsonOrNull(gpa, "{\"objName\":\"Stage\",\"children\":[]}")).?;
    try std.testing.expect(isSb2Json(sb2root));
    const children_only = (try parseJsonOrNull(gpa, "{\"children\":[]}")).?;
    try std.testing.expect(isSb2Json(children_only));
    const with_targets = (try parseJsonOrNull(gpa, "{\"objName\":\"x\",\"targets\":[]}")).?;
    try std.testing.expect(!isSb2Json(with_targets));
    const bare = (try parseJsonOrNull(gpa, "{\"foo\":1}")).?;
    try std.testing.expect(!isSb2Json(bare));
    try std.testing.expect(!isSb2Json(jsonNumber(3)));
}
