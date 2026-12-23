//! SB3 (`project.json` / `.sb3` archive) parser.
//! Zig port of `packages/wasm/src/sb3/parser.ts`.
//!
//! `parseSb3` accepts raw bytes: a ZIP archive (detected by the
//! `PK\x03\x04` signature, exactly as the TS `isZip`) is unpacked
//! with `xyo_mir.zip`, every entry except `project.json` becomes an
//! asset, and `project.json` is parsed with `xyo_mir.json`;
//! non-ZIP bytes are parsed as JSON text directly. `parseSb3Value`
//! is the TS `already-parsed object` input case (the value is
//! borrowed; every field is deep-copied into the result).
//!
//! Normalization mirrors the TS functions one-to-one: synthetic
//! `[12, name, id, x, y]` / `[13, name, id, x, y]` variable/list
//! reporter blocks, `uniqueId` collision handling, array-form
//! blocks, asset lookup by md5ext -> assetId -> `assetId.format`,
//! PNG-dimension and SVG-size costume sizing with the TS fallbacks
//! (480x360 stage / 100x100 sprite, then raw `width`/`height`),
//! `currentCostume` trunc+clamp, direction wrapping to
//! [-179, 180], the non-stage `layerOrder` index fallback, and
//! monitors/extensions filtering. JS truthiness (`Boolean(...)`)
//! is preserved for the boolean fields. One addition beyond the
//! TS parser: per-target `comments` are preserved (typed
//! `Sb3Comment`, see `types.zig`) instead of dropped.
//!
//! Ownership: all allocations come from the supplied allocator and
//! are owned by the returned `Sb3Project` (call `deinit`); the
//! parsed JSON DOM and ZIP reader are released before returning,
//! including on error paths.

const std = @import("std");
const xyo_mir = @import("xyo_mir");
const types = @import("types.zig");
const svg_size = @import("svg_size.zig");

pub const Allocator = std.mem.Allocator;
pub const JsonValue = types.JsonValue;
pub const JsonObject = types.JsonObject;

pub const Sb3Block = types.Sb3Block;
pub const Sb3Costume = types.Sb3Costume;
pub const Sb3Sound = types.Sb3Sound;
pub const Sb3Variable = types.Sb3Variable;
pub const Sb3List = types.Sb3List;
pub const Sb3Comment = types.Sb3Comment;
pub const Sb3Target = types.Sb3Target;
pub const Sb3Monitor = types.Sb3Monitor;
pub const Sb3Project = types.Sb3Project;

pub const SvgLogicalSize = svg_size.SvgLogicalSize;
pub const svgLogicalSize = svg_size.svgLogicalSize;

const BlockMap = types.StringMap(Sb3Block);
const AssetMap = types.StringMap([]u8);
const JsonArrayMap = types.JsonArrayMap;

pub const ParseError = error{
    InvalidJson,
    RootNotObject,
    MissingTargets,
    ProjectJsonNotFound,
    InvalidZip,
    OutOfMemory,
};
pub const Error = ParseError;

pub fn errorMessage(err: ParseError) []const u8 {
    return switch (err) {
        error.InvalidJson => "invalid JSON",
        error.RootNotObject => "parseSb3: project must be a JSON object",
        error.MissingTargets => "parseSb3: project.targets must be an array",
        error.ProjectJsonNotFound => "SB3 archive is missing project.json",
        error.InvalidZip => "invalid zip archive",
        error.OutOfMemory => "out of memory",
    };
}

// ---------------------------------------------------------------------
// Small helpers (mirroring the TS free functions).
// ---------------------------------------------------------------------

fn freeStr(allocator: Allocator, s: []const u8) void {
    if (s.len > 0) allocator.free(@constCast(s));
}

fn dup(allocator: Allocator, s: []const u8) ParseError![]const u8 {
    return allocator.dupe(u8, s);
}

/// TS `isRecord`: a JSON object (not null, not an array).
fn isRecord(v: *const JsonValue) bool {
    return v.isObject();
}

/// TS `finiteNumber(value, fallback)`.
fn finiteNumber(v: *const JsonValue, fallback: f64) f64 {
    if (v.isNumber() and std.math.isFinite(v.asNumber())) return v.asNumber();
    return fallback;
}

/// TS `stringValue(value, fallback)`.
fn stringValue(v: *const JsonValue, fallback: []const u8) []const u8 {
    return if (v.isString()) v.asString() else fallback;
}

fn dupStringValue(allocator: Allocator, v: *const JsonValue, fallback: []const u8) ParseError![]const u8 {
    return dup(allocator, stringValue(v, fallback));
}

/// JS `Boolean(value)` truthiness over JSON values: null, false,
/// 0 / -0 / NaN and "" are falsy; everything else (including empty
/// arrays/objects) is truthy.
fn jsBool(v: *const JsonValue) bool {
    return switch (v.*) {
        .null => false,
        .bool => |b| b,
        .number => |n| !(n == 0 or std.math.isNan(n)),
        .string => |s| s.len > 0,
        .array, .object => true,
    };
}

/// TS `wrapDirection`: wrap into [-179, 180] with JS `%` semantics
/// (Zig `@rem` is the same truncated remainder).
fn wrapDirection(direction: f64) f64 {
    const min: f64 = -179;
    const period: f64 = 360;
    const a = @rem(direction - min, period);
    const b = @rem(a + period, period);
    return min + b;
}

fn elemAt(arr: []const JsonValue, i: usize) *const JsonValue {
    return if (i < arr.len) &arr[i] else &JsonValue.null_value;
}

fn eqlIgnoreCaseAscii(a: []const u8, b: []const u8) bool {
    if (a.len != b.len) return false;
    return std.ascii.eqlIgnoreCase(a, b);
}

fn cloneJson(allocator: Allocator, v: *const JsonValue) ParseError!JsonValue {
    return switch (v.*) {
        .null => .null,
        .bool => |b| .{ .bool = b },
        .number => |n| .{ .number = n },
        .string => |s| .{ .string = try allocator.dupe(u8, s) },
        .array => |a| blk: {
            var list = std.ArrayList(JsonValue).empty;
            errdefer {
                for (list.items) |*e| e.deinit(allocator);
                list.deinit(allocator);
            }
            for (a) |*e| {
                var cloned = try cloneJson(allocator, e);
                list.append(allocator, cloned) catch |err| {
                    cloned.deinit(allocator);
                    return err;
                };
            }
            break :blk .{ .array = try list.toOwnedSlice(allocator) };
        },
        .object => |*o| blk: {
            var map = JsonObject.init(allocator);
            errdefer {
                var it = map.iterator();
                while (it.next()) |kv| {
                    allocator.free(kv.key_ptr.*);
                    kv.value_ptr.deinit(allocator);
                }
                map.deinit();
            }
            var src = o.*;
            var it = src.iterator();
            while (it.next()) |kv| {
                const kd = try allocator.dupe(u8, kv.key_ptr.*);
                const vd = cloneJson(allocator, kv.value_ptr) catch |err| {
                    allocator.free(kd);
                    return err;
                };
                map.put(kd, vd) catch |err| {
                    allocator.free(kd);
                    var vv = vd;
                    vv.deinit(allocator);
                    return err;
                };
            }
            break :blk .{ .object = map };
        },
    };
}

fn cloneJsonArray(allocator: Allocator, arr: []const JsonValue) ParseError![]JsonValue {
    var list = std.ArrayList(JsonValue).empty;
    errdefer {
        for (list.items) |*e| e.deinit(allocator);
        list.deinit(allocator);
    }
    for (arr) |*e| {
        var cloned = try cloneJson(allocator, e);
        list.append(allocator, cloned) catch |err| {
            cloned.deinit(allocator);
            return err;
        };
    }
    return list.toOwnedSlice(allocator);
}

fn deinitBlockMap(allocator: Allocator, map: *BlockMap) void {
    var it = map.iterator();
    while (it.next()) |e| {
        freeStr(allocator, e.key_ptr.*);
        e.value_ptr.deinit(allocator);
    }
    map.deinit(allocator);
}

fn deinitAssetMap(allocator: Allocator, map: *AssetMap) void {
    var it = map.iterator();
    while (it.next()) |e| {
        freeStr(allocator, e.key_ptr.*);
        if (e.value_ptr.len > 0) allocator.free(e.value_ptr.*);
    }
    map.deinit(allocator);
}

/// TS `pngDimensions`: PNG signature plus big-endian u32 width /
/// height at offsets 16 / 20; zero dimensions are rejected.
fn pngDimensions(data: ?[]const u8) ?SvgLogicalSize {
    const d = data orelse return null;
    if (d.len < 24) return null;
    const signature = [_]u8{ 137, 80, 78, 71, 13, 10, 26, 10 };
    if (!std.mem.eql(u8, d[0..8], signature[0..])) return null;
    const width = std.mem.readInt(u32, d[16..][0..4], .big);
    const height = std.mem.readInt(u32, d[20..][0..4], .big);
    if (width == 0 or height == 0) return null;
    return .{
        .width = @floatFromInt(width),
        .height = @floatFromInt(height),
    };
}

/// TS `lookupAsset`: md5ext, then assetId, then `assetId.format`.
/// The returned slice borrows the assets map entry.
fn lookupAsset(
    allocator: Allocator,
    assets: *const AssetMap,
    md5ext: []const u8,
    asset_id: []const u8,
    data_format: []const u8,
) ParseError!?[]const u8 {
    if (md5ext.len > 0) {
        if (assets.*.get(md5ext)) |d| return d;
    }
    if (asset_id.len > 0) {
        if (assets.*.get(asset_id)) |d| return d;
        if (data_format.len > 0) {
            const key = try std.mem.concat(allocator, u8, &.{ asset_id, ".", data_format });
            defer allocator.free(key);
            if (assets.*.get(key)) |d| return d;
        }
    }
    return null;
}

/// TS `arrayRecord`: keep only array entries, deep-copied.
fn arrayRecord(allocator: Allocator, v: *const JsonValue) ParseError!JsonArrayMap {
    var result: JsonArrayMap = .empty;
    errdefer {
        var it = result.iterator();
        while (it.next()) |e| {
            freeStr(allocator, e.key_ptr.*);
            for (e.value_ptr.*) |*x| x.deinit(allocator);
            if (e.value_ptr.len > 0) allocator.free(e.value_ptr.*);
        }
        result.deinit(allocator);
    }
    if (!v.isObject()) return result;
    var src = v.asObject().*;
    var it = src.iterator();
    while (it.next()) |e| {
        if (!e.value_ptr.isArray()) continue;
        const cloned = try cloneJsonArray(allocator, e.value_ptr.asArray());
        const kd = allocator.dupe(u8, e.key_ptr.*) catch {
            const c = cloned;
            for (c) |*x| x.deinit(allocator);
            if (c.len > 0) allocator.free(c);
            return error.OutOfMemory;
        };
        result.put(allocator, kd, cloned) catch {
            allocator.free(kd);
            const c = cloned;
            for (c) |*x| x.deinit(allocator);
            if (c.len > 0) allocator.free(c);
            return error.OutOfMemory;
        };
    }
    return result;
}

/// TS `uniqueId`. The returned slice is allocator-owned.
fn uniqueId(
    allocator: Allocator,
    base: []const u8,
    index: usize,
    blocks: *const BlockMap,
) ParseError![]const u8 {
    const base_owned: []u8 = if (base.len > 0)
        try allocator.dupe(u8, base)
    else
        try std.fmt.allocPrint(allocator, "compact-{d}", .{index});
    defer allocator.free(base_owned);
    if (!blocks.*.contains(base_owned)) {
        return allocator.dupe(u8, base_owned);
    }
    const candidate = try std.fmt.allocPrint(allocator, "{s}-{d}", .{ base_owned, index });
    if (!blocks.*.contains(candidate)) return candidate;
    allocator.free(candidate);
    var suffix: usize = 2;
    while (true) : (suffix += 1) {
        const cand = try std.fmt.allocPrint(allocator, "{s}-{d}-{d}", .{ base_owned, index, suffix });
        if (!blocks.*.contains(cand)) return cand;
        allocator.free(cand);
    }
}

/// Consumes `blk` (frees it on failure) after storing a duplicated
/// key copy in the map.
fn putBlock(allocator: Allocator, blocks: *BlockMap, blk: Sb3Block) ParseError!void {
    const kd = allocator.dupe(u8, blk.id) catch {
        var b = blk;
        b.deinit(allocator);
        return error.OutOfMemory;
    };
    blocks.put(allocator, kd, blk) catch {
        allocator.free(kd);
        var b = blk;
        b.deinit(allocator);
        return error.OutOfMemory;
    };
}

/// TS `syntheticBlock` for `[12, name, id, x, y]` /
/// `[13, name, id, x, y]` entries. Ownership: on success the block
/// owns `id_owned`; on error it is freed here; a null result (code
/// is neither 12 nor 13) leaves ownership with the caller.
fn syntheticBlock(
    allocator: Allocator,
    id_owned: []const u8,
    entry: []const JsonValue,
) ParseError!?Sb3Block {
    const code_v = elemAt(entry, 0);
    const is_variable = code_v.isNumber() and code_v.asNumber() == 12;
    const is_list = code_v.isNumber() and code_v.asNumber() == 13;
    if (!is_variable and !is_list) return null;

    var block: Sb3Block = .{ .id = id_owned };
    errdefer block.deinit(allocator);
    block.opcode = try dup(allocator, if (is_variable) "data_variable" else "data_listcontents");
    block.top_level = true;

    const arr = try allocator.alloc(JsonValue, 2);
    arr[0] = .{ .string = try allocator.dupe(u8, stringValue(elemAt(entry, 1), "")) };
    arr[1] = .{ .string = try allocator.dupe(u8, stringValue(elemAt(entry, 2), "")) };
    const kd = allocator.dupe(u8, if (is_variable) "VARIABLE" else "LIST") catch {
        for (arr) |*e| e.deinit(allocator);
        allocator.free(arr);
        return error.OutOfMemory;
    };
    block.fields.put(allocator, kd, arr) catch {
        allocator.free(kd);
        for (arr) |*e| e.deinit(allocator);
        allocator.free(arr);
        return error.OutOfMemory;
    };

    const x = finiteNumber(elemAt(entry, 3), std.math.nan(f64));
    if (std.math.isFinite(x)) block.x = x;
    const y = finiteNumber(elemAt(entry, 4), std.math.nan(f64));
    if (std.math.isFinite(y)) block.y = y;
    return block;
}

/// TS `objectBlock`. Takes ownership of `id_owned` in all outcomes.
fn objectBlock(
    allocator: Allocator,
    id_owned: []const u8,
    raw: *const JsonValue,
) ParseError!Sb3Block {
    var block: Sb3Block = .{ .id = id_owned };
    errdefer block.deinit(allocator);
    block.opcode = try dupStringValue(allocator, raw.get("opcode"), "");
    if (raw.get("next").isString()) {
        block.next = try dup(allocator, raw.get("next").asString());
    }
    if (raw.get("parent").isString()) {
        block.parent = try dup(allocator, raw.get("parent").asString());
    }
    block.inputs = try arrayRecord(allocator, raw.get("inputs"));
    block.fields = try arrayRecord(allocator, raw.get("fields"));
    block.shadow = jsBool(raw.get("shadow"));
    block.top_level = jsBool(raw.get("topLevel"));
    if (isRecord(raw.get("mutation"))) {
        block.mutation = try cloneJson(allocator, raw.get("mutation"));
    }
    const x = finiteNumber(raw.get("x"), std.math.nan(f64));
    if (std.math.isFinite(x)) block.x = x;
    const y = finiteNumber(raw.get("y"), std.math.nan(f64));
    if (std.math.isFinite(y)) block.y = y;
    return block;
}

/// TS `normalizeBlocks` (array form and record form).
fn normalizeBlocks(allocator: Allocator, v: *const JsonValue) ParseError!BlockMap {
    var blocks: BlockMap = .empty;
    errdefer deinitBlockMap(allocator, &blocks);

    if (v.isArray()) {
        for (v.asArray(), 0..) |*entry, index| {
            if (entry.isArray()) {
                const arr = entry.asArray();
                const base = stringValue(elemAt(arr, 2), "");
                const id = try uniqueId(allocator, base, index, &blocks);
                const blk_opt = try syntheticBlock(allocator, id, arr);
                if (blk_opt) |blk| {
                    try putBlock(allocator, &blocks, blk);
                } else {
                    freeStr(allocator, id);
                }
            } else if (entry.isObject()) {
                const base = stringValue(entry.get("id"), "");
                const id = try uniqueId(allocator, base, index, &blocks);
                const blk = try objectBlock(allocator, id, entry);
                try putBlock(allocator, &blocks, blk);
            }
        }
        return blocks;
    }

    if (!v.isObject()) return blocks;
    var src = v.asObject().*;
    var it = src.iterator();
    while (it.next()) |e| {
        if (e.value_ptr.isArray()) {
            const id = try dup(allocator, e.key_ptr.*);
            const blk_opt = try syntheticBlock(allocator, id, e.value_ptr.asArray());
            if (blk_opt) |blk| {
                try putBlock(allocator, &blocks, blk);
            } else {
                freeStr(allocator, id);
            }
        } else if (e.value_ptr.isObject()) {
            const id = try dup(allocator, e.key_ptr.*);
            const blk = try objectBlock(allocator, id, e.value_ptr);
            try putBlock(allocator, &blocks, blk);
        }
    }
    return blocks;
}

fn normalizeVariables(
    allocator: Allocator,
    v: *const JsonValue,
) ParseError!types.StringMap(Sb3Variable) {
    var out: types.StringMap(Sb3Variable) = .empty;
    errdefer {
        var it = out.iterator();
        while (it.next()) |e| {
            freeStr(allocator, e.key_ptr.*);
            e.value_ptr.deinit(allocator);
        }
        out.deinit(allocator);
    }
    if (!v.isObject()) return out;
    var src = v.asObject().*;
    var it = src.iterator();
    while (it.next()) |e| {
        const entry = e.value_ptr;
        if (!entry.isArray()) continue;
        const arr = entry.asArray();
        if (arr.len < 2) continue;
        var variable: Sb3Variable = .{};
        variable.name = try dupStringValue(allocator, elemAt(arr, 0), "");
        variable.value = cloneJson(allocator, elemAt(arr, 1)) catch |err| {
            freeStr(allocator, variable.name);
            return err;
        };
        const kd = allocator.dupe(u8, e.key_ptr.*) catch {
            variable.deinit(allocator);
            return error.OutOfMemory;
        };
        out.put(allocator, kd, variable) catch {
            allocator.free(kd);
            variable.deinit(allocator);
            return error.OutOfMemory;
        };
    }
    return out;
}

fn normalizeLists(
    allocator: Allocator,
    v: *const JsonValue,
) ParseError!types.StringMap(Sb3List) {
    var out: types.StringMap(Sb3List) = .empty;
    errdefer {
        var it = out.iterator();
        while (it.next()) |e| {
            freeStr(allocator, e.key_ptr.*);
            e.value_ptr.deinit(allocator);
        }
        out.deinit(allocator);
    }
    if (!v.isObject()) return out;
    var src = v.asObject().*;
    var it = src.iterator();
    while (it.next()) |e| {
        const entry = e.value_ptr;
        if (!entry.isArray()) continue;
        const arr = entry.asArray();
        if (arr.len < 2) continue;
        var list: Sb3List = .{};
        list.name = try dupStringValue(allocator, elemAt(arr, 0), "");
        const values_v = elemAt(arr, 1);
        if (values_v.isArray()) {
            list.values = cloneJsonArray(allocator, values_v.asArray()) catch |err| {
                freeStr(allocator, list.name);
                return err;
            };
        }
        const kd = allocator.dupe(u8, e.key_ptr.*) catch {
            list.deinit(allocator);
            return error.OutOfMemory;
        };
        out.put(allocator, kd, list) catch {
            allocator.free(kd);
            list.deinit(allocator);
            return error.OutOfMemory;
        };
    }
    return out;
}

fn normalizeBroadcasts(
    allocator: Allocator,
    v: *const JsonValue,
) ParseError!types.StringMap([]const u8) {
    var out: types.StringMap([]const u8) = .empty;
    errdefer {
        var it = out.iterator();
        while (it.next()) |e| {
            freeStr(allocator, e.key_ptr.*);
            freeStr(allocator, e.value_ptr.*);
        }
        out.deinit(allocator);
    }
    if (!v.isObject()) return out;
    var src = v.asObject().*;
    var it = src.iterator();
    while (it.next()) |e| {
        if (!e.value_ptr.isString()) continue;
        const kd = try dup(allocator, e.key_ptr.*);
        const vd = dup(allocator, e.value_ptr.asString()) catch {
            freeStr(allocator, kd);
            return error.OutOfMemory;
        };
        out.put(allocator, kd, vd) catch {
            freeStr(allocator, kd);
            freeStr(allocator, vd);
            return error.OutOfMemory;
        };
    }
    return out;
}

/// Comments have no TS counterpart (see `types.zig`); object
/// entries become typed `Sb3Comment` values, others are skipped.
fn normalizeComments(
    allocator: Allocator,
    v: *const JsonValue,
) ParseError!types.StringMap(Sb3Comment) {
    var out: types.StringMap(Sb3Comment) = .empty;
    errdefer {
        var it = out.iterator();
        while (it.next()) |e| {
            freeStr(allocator, e.key_ptr.*);
            e.value_ptr.deinit(allocator);
        }
        out.deinit(allocator);
    }
    if (!v.isObject()) return out;
    var src = v.asObject().*;
    var it = src.iterator();
    while (it.next()) |e| {
        const entry = e.value_ptr;
        if (!entry.isObject()) continue;
        var comment: Sb3Comment = .{};
        comment.id = try dup(allocator, e.key_ptr.*);
        comment.raw = cloneJson(allocator, entry) catch |err| {
            freeStr(allocator, comment.id);
            return err;
        };
        comment.text = dupStringValue(allocator, entry.get("text"), "") catch |err| {
            comment.deinit(allocator);
            return err;
        };
        if (entry.get("blockId").isString()) {
            comment.block_id = dup(allocator, entry.get("blockId").asString()) catch |err| {
                comment.deinit(allocator);
                return err;
            };
        }
        comment.x = finiteNumber(entry.get("x"), 0);
        comment.y = finiteNumber(entry.get("y"), 0);
        const kd = allocator.dupe(u8, e.key_ptr.*) catch {
            comment.deinit(allocator);
            return error.OutOfMemory;
        };
        out.put(allocator, kd, comment) catch {
            allocator.free(kd);
            comment.deinit(allocator);
            return error.OutOfMemory;
        };
    }
    return out;
}

/// TS `normalizeCostume`.
fn normalizeCostume(
    allocator: Allocator,
    raw: *const JsonValue,
    is_stage: bool,
    assets: *const AssetMap,
) ParseError!Sb3Costume {
    var costume: Sb3Costume = .{};
    errdefer costume.deinit(allocator);

    const asset_id_b = stringValue(raw.get("assetId"), "");
    const data_format_b = stringValue(raw.get("dataFormat"), "");
    const md5ext_b = stringValue(raw.get("md5ext"), "");
    var md5_tmp: ?[]u8 = null;
    defer if (md5_tmp) |t| allocator.free(t);
    if (md5ext_b.len == 0 and asset_id_b.len > 0 and data_format_b.len > 0) {
        md5_tmp = try std.mem.concat(allocator, u8, &.{ asset_id_b, ".", data_format_b });
    }
    const md5_final: []const u8 = if (md5_tmp) |t| t else md5ext_b;

    const data = try lookupAsset(allocator, assets, md5_final, asset_id_b, data_format_b);

    const bitmap_raw = finiteNumber(raw.get("bitmapResolution"), 1);
    const bitmap_resolution: f64 = if (bitmap_raw > 0) bitmap_raw else 1;
    const png_size = pngDimensions(data);
    const svg_size_opt: ?SvgLogicalSize = if (data != null and eqlIgnoreCaseAscii(data_format_b, "svg"))
        svgLogicalSize(data.?)
    else
        null;
    const fallback_w: f64 = if (is_stage) 480 else 100;
    const fallback_h: f64 = if (is_stage) 360 else 100;
    const raw_w = finiteNumber(raw.get("width"), std.math.nan(f64));
    const raw_h = finiteNumber(raw.get("height"), std.math.nan(f64));

    var width = fallback_w;
    var height = fallback_h;
    var logical_width = fallback_w;
    var logical_height = fallback_h;
    if (png_size) |p| {
        width = p.width;
        height = p.height;
        logical_width = width / bitmap_resolution;
        logical_height = height / bitmap_resolution;
    } else if (svg_size_opt) |s| {
        width = s.width;
        height = s.height;
        logical_width = s.width;
        logical_height = s.height;
    } else if (std.math.isFinite(raw_w) and std.math.isFinite(raw_h)) {
        width = raw_w;
        height = raw_h;
        logical_width = raw_w;
        logical_height = raw_h;
    }

    costume.name = try dupStringValue(allocator, raw.get("name"), "");
    costume.asset_id = try dup(allocator, asset_id_b);
    costume.md5ext = try dup(allocator, md5_final);
    costume.data_format = try dup(allocator, data_format_b);
    costume.bitmap_resolution = bitmap_resolution;
    costume.rotation_center_x = finiteNumber(raw.get("rotationCenterX"), 0);
    costume.rotation_center_y = finiteNumber(raw.get("rotationCenterY"), 0);
    costume.width = width;
    costume.height = height;
    costume.logical_width = logical_width;
    costume.logical_height = logical_height;
    costume.data = data;
    return costume;
}

/// TS `normalizeSound`.
fn normalizeSound(
    allocator: Allocator,
    raw: *const JsonValue,
    assets: *const AssetMap,
) ParseError!Sb3Sound {
    var sound: Sb3Sound = .{};
    errdefer sound.deinit(allocator);

    const asset_id_b = stringValue(raw.get("assetId"), "");
    const data_format_b = stringValue(raw.get("dataFormat"), "");
    const md5ext_b = stringValue(raw.get("md5ext"), "");
    var md5_tmp: ?[]u8 = null;
    defer if (md5_tmp) |t| allocator.free(t);
    if (md5ext_b.len == 0 and asset_id_b.len > 0 and data_format_b.len > 0) {
        md5_tmp = try std.mem.concat(allocator, u8, &.{ asset_id_b, ".", data_format_b });
    }
    const md5_final: []const u8 = if (md5_tmp) |t| t else md5ext_b;

    const data = try lookupAsset(allocator, assets, md5_final, asset_id_b, data_format_b);

    sound.name = try dupStringValue(allocator, raw.get("name"), "");
    sound.asset_id = try dup(allocator, asset_id_b);
    sound.md5ext = try dup(allocator, md5_final);
    sound.data_format = try dup(allocator, data_format_b);
    sound.rate = finiteNumber(raw.get("rate"), 0);
    sound.sample_count = finiteNumber(raw.get("sampleCount"), 0);
    sound.data = data;
    return sound;
}

/// TS `normalizeTarget`.
fn normalizeTarget(
    allocator: Allocator,
    raw: *const JsonValue,
    assets: *const AssetMap,
) ParseError!Sb3Target {
    var target: Sb3Target = .{};
    errdefer target.deinit(allocator);

    target.is_stage = jsBool(raw.get("isStage"));
    target.name = try dupStringValue(allocator, raw.get("name"), if (target.is_stage) "Stage" else "");
    target.variables = try normalizeVariables(allocator, raw.get("variables"));
    target.lists = try normalizeLists(allocator, raw.get("lists"));
    target.broadcasts = try normalizeBroadcasts(allocator, raw.get("broadcasts"));
    target.blocks = try normalizeBlocks(allocator, raw.get("blocks"));
    target.comments = try normalizeComments(allocator, raw.get("comments"));

    {
        var list = std.ArrayList(Sb3Costume).empty;
        errdefer {
            for (list.items) |*c| c.deinit(allocator);
            list.deinit(allocator);
        }
        if (raw.get("costumes").isArray()) {
            for (raw.get("costumes").asArray()) |*c| {
                if (!c.isObject()) continue;
                const costume = try normalizeCostume(allocator, c, target.is_stage, assets);
                list.append(allocator, costume) catch {
                    var cc = costume;
                    cc.deinit(allocator);
                    return error.OutOfMemory;
                };
            }
        }
        target.costumes = try list.toOwnedSlice(allocator);
    }
    {
        var list = std.ArrayList(Sb3Sound).empty;
        errdefer {
            for (list.items) |*s| s.deinit(allocator);
            list.deinit(allocator);
        }
        if (raw.get("sounds").isArray()) {
            for (raw.get("sounds").asArray()) |*s| {
                if (!s.isObject()) continue;
                const sound = try normalizeSound(allocator, s, assets);
                list.append(allocator, sound) catch {
                    var ss = sound;
                    ss.deinit(allocator);
                    return error.OutOfMemory;
                };
            }
        }
        target.sounds = try list.toOwnedSlice(allocator);
    }

    const max_costume: f64 = if (target.costumes.len == 0)
        0
    else
        @floatFromInt(target.costumes.len - 1);
    const current_raw = @trunc(finiteNumber(raw.get("currentCostume"), 0));
    target.current_costume = std.math.clamp(current_raw, 0, max_costume);

    target.volume = finiteNumber(raw.get("volume"), 100);
    target.layer_order = finiteNumber(raw.get("layerOrder"), 0);
    target.visible = if (!raw.has("visible")) true else jsBool(raw.get("visible"));
    target.x = finiteNumber(raw.get("x"), 0);
    target.y = finiteNumber(raw.get("y"), 0);
    target.size = finiteNumber(raw.get("size"), 100);
    target.direction = wrapDirection(finiteNumber(raw.get("direction"), 90));
    target.draggable = jsBool(raw.get("draggable"));
    target.rotation_style = try dupStringValue(allocator, raw.get("rotationStyle"), "all around");
    return target;
}

/// TS `normalizeMonitor`.
fn normalizeMonitor(allocator: Allocator, raw: *const JsonValue) ParseError!Sb3Monitor {
    var monitor: Sb3Monitor = .{};
    errdefer monitor.deinit(allocator);
    monitor.id = try dupStringValue(allocator, raw.get("id"), "");
    monitor.opcode = try dupStringValue(allocator, raw.get("opcode"), "");
    monitor.params = if (isRecord(raw.get("params")))
        try cloneJson(allocator, raw.get("params"))
    else
        .{ .object = JsonObject.init(allocator) };
    if (raw.get("spriteName").isString()) {
        monitor.sprite_name = try dup(allocator, raw.get("spriteName").asString());
    }
    monitor.visible = jsBool(raw.get("visible"));
    return monitor;
}

/// Shared project assembly (everything after the JSON value and the
/// assets map exist). Takes ownership of `assets` in all outcomes.
fn buildProject(
    allocator: Allocator,
    root: *const JsonValue,
    assets: AssetMap,
) ParseError!Sb3Project {
    var project: Sb3Project = .{ .assets = assets };
    errdefer project.deinit(allocator);

    if (!root.isObject()) return error.RootNotObject;
    if (!root.get("targets").isArray()) return error.MissingTargets;

    {
        var list = std.ArrayList(Sb3Target).empty;
        errdefer {
            for (list.items) |*t| t.deinit(allocator);
            list.deinit(allocator);
        }
        for (root.get("targets").asArray()) |*tv| {
            if (!tv.isObject()) continue;
            const target = try normalizeTarget(allocator, tv, &project.assets);
            list.append(allocator, target) catch {
                var tt = target;
                tt.deinit(allocator);
                return error.OutOfMemory;
            };
        }
        project.targets = try list.toOwnedSlice(allocator);
    }

    // TS: non-stage targets without layerOrder get their (filtered)
    // index as layerOrder.
    {
        var index: usize = 0;
        for (root.get("targets").asArray()) |*raw_target| {
            if (!raw_target.isObject()) continue;
            const target = &project.targets[index];
            if (!target.is_stage and !raw_target.has("layerOrder")) {
                target.layer_order = @floatFromInt(index);
            }
            index += 1;
        }
    }

    {
        var list = std.ArrayList(Sb3Monitor).empty;
        errdefer {
            for (list.items) |*m| m.deinit(allocator);
            list.deinit(allocator);
        }
        if (root.get("monitors").isArray()) {
            for (root.get("monitors").asArray()) |*mv| {
                if (!mv.isObject()) continue;
                const monitor = try normalizeMonitor(allocator, mv);
                list.append(allocator, monitor) catch {
                    var mm = monitor;
                    mm.deinit(allocator);
                    return error.OutOfMemory;
                };
            }
        }
        project.monitors = try list.toOwnedSlice(allocator);
    }

    {
        var list = std.ArrayList([]const u8).empty;
        errdefer {
            for (list.items) |e| freeStr(allocator, e);
            list.deinit(allocator);
        }
        if (root.get("extensions").isArray()) {
            for (root.get("extensions").asArray()) |*e| {
                if (!e.isString()) continue;
                const name = try dup(allocator, e.asString());
                list.append(allocator, name) catch {
                    freeStr(allocator, name);
                    return error.OutOfMemory;
                };
            }
        }
        project.extensions = try list.toOwnedSlice(allocator);
    }

    return project;
}

// ---------------------------------------------------------------------
// Public entry points.
// ---------------------------------------------------------------------

/// Parse an already-parsed JSON project object (the TS object-input
/// case). The input value is borrowed and may be freed afterwards;
/// the result is fully deep-copied. No assets are available, so
/// costume/sound `data` stays null and sizing uses the raw
/// `width`/`height` fallbacks.
pub fn parseSb3Value(allocator: Allocator, root: *const JsonValue) ParseError!Sb3Project {
    return buildProject(allocator, root, .empty);
}

pub const parseSb3JsonValue = parseSb3Value;
pub const parseSb3FromJsonValue = parseSb3Value;
pub const parse_sb3_value = parseSb3Value;
pub const parse_sb3_json_value = parseSb3Value;

fn isZip(bytes: []const u8) bool {
    return bytes.len >= 4 and
        bytes[0] == 0x50 and bytes[1] == 0x4b and
        bytes[2] == 0x03 and bytes[3] == 0x04;
}

fn mapJsonError(err: xyo_mir.json.ParseError) ParseError {
    return switch (err) {
        error.OutOfMemory => error.OutOfMemory,
        else => error.InvalidJson,
    };
}

fn mapZipError(err: xyo_mir.zip.ZipError) ParseError {
    return switch (err) {
        error.OutOfMemory => error.OutOfMemory,
        else => error.InvalidZip,
    };
}

/// Parse `.sb3` ZIP bytes or raw `project.json` text (the TS
/// `parseSb3` byte/string-input case).
pub fn parseSb3(allocator: Allocator, input: []const u8) ParseError!Sb3Project {
    var assets: AssetMap = .empty;
    errdefer deinitAssetMap(allocator, &assets);

    if (isZip(input)) {
        var reader = xyo_mir.zip.ZipReader.open(allocator, input) catch |err| {
            return mapZipError(err);
        };
        defer reader.deinit();
        const entry = reader.find("project.json") orelse return error.ProjectJsonNotFound;
        const project_bytes = reader.extract(allocator, entry.*) catch |err| {
            return mapZipError(err);
        };
        defer {
            if (project_bytes.len > 0) allocator.free(project_bytes);
        }
        for (reader.entries()) |e| {
            if (std.mem.eql(u8, e.name, "project.json")) continue;
            const data = reader.extract(allocator, e) catch |err| {
                return mapZipError(err);
            };
            const kd = allocator.dupe(u8, e.name) catch {
                if (data.len > 0) allocator.free(data);
                return error.OutOfMemory;
            };
            assets.put(allocator, kd, data) catch {
                allocator.free(kd);
                if (data.len > 0) allocator.free(data);
                return error.OutOfMemory;
            };
        }
        var root = xyo_mir.json.jsonParse(allocator, project_bytes) catch |err| {
            return mapJsonError(err);
        };
        defer root.deinit(allocator);
        const project = buildProject(allocator, &root, assets) catch |err| {
            assets = .empty;
            return err;
        };
        assets = .empty;
        return project;
    }

    var root = xyo_mir.json.jsonParse(allocator, input) catch |err| {
        return mapJsonError(err);
    };
    defer root.deinit(allocator);
    return buildProject(allocator, &root, .empty);
}

pub const parse_sb3 = parseSb3;
pub const parseSb3Bytes = parseSb3;
pub const parse_sb3_bytes = parseSb3;
pub const parseSb3Json = parseSb3;
pub const parseSb3JsonText = parseSb3;
pub const parse_sb3_json = parseSb3;
pub const parse_sb3_json_text = parseSb3;

// ---------------------------------------------------------------------
// Tests.
// ---------------------------------------------------------------------

const raw_project_json =
    \\{
    \\  "targets": [
    \\    {
    \\      "isStage": true, "name": "Stage",
    \\      "variables": { "v1": ["counter", 0] },
    \\      "lists": { "l1": ["my list", [1, "two", 3]] },
    \\      "broadcasts": { "b1": "go", "b2": 42 },
    \\      "blocks": {
    \\        "hat": { "opcode": "event_whenflagclicked", "next": "rep", "parent": null, "inputs": {}, "fields": {}, "topLevel": true },
    \\        "rep": { "opcode": "control_repeat", "next": null, "parent": "hat", "inputs": { "TIMES": [1, [6, "10"]], "BAD": "nope", "SUBSTACK": [2, "chg"] }, "fields": {}, "topLevel": false },
    \\        "vartop": [12, "counter", "v1", 24, 40],
    \\        "def": { "opcode": "procedures_definition", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true, "mutation": { "proccode": "warp %n", "warp": true } }
    \\      },
    \\      "comments": { "c1": { "blockId": null, "x": 10, "y": 20, "text": "hello" } },
    \\      "currentCostume": 0,
    \\      "costumes": [{ "name": "backdrop", "assetId": "abc", "dataFormat": "svg", "md5ext": "abc.svg", "bitmapResolution": 1, "rotationCenterX": 240, "rotationCenterY": 180, "width": 480, "height": 360 }],
    \\      "sounds": [{ "name": "meow", "assetId": "def", "dataFormat": "wav", "md5ext": "def.wav", "rate": 22050, "sampleCount": 100 }],
    \\      "volume": 80, "layerOrder": 0, "visible": true, "x": 0, "y": 0, "size": 100, "direction": 90, "draggable": false, "rotationStyle": "all around"
    \\    },
    \\    {
    \\      "name": "Sprite1",
    \\      "variables": {}, "lists": {}, "broadcasts": {}, "blocks": {},
    \\      "currentCostume": 99,
    \\      "costumes": [
    \\        { "name": "c0", "assetId": "a0", "dataFormat": "png", "width": 10, "height": 20 },
    \\        { "name": "c1", "assetId": "a1", "dataFormat": "png" }
    \\      ],
    \\      "sounds": [], "direction": 270
    \\    }
    \\  ],
    \\  "monitors": [
    \\    { "id": "m1", "opcode": "data_variable", "params": { "VARIABLE": "counter" }, "spriteName": "Stage", "visible": true },
    \\    { "id": "m2", "opcode": "data_listcontents", "params": "nope", "spriteName": null, "visible": false }
    \\  ],
    \\  "extensions": ["pen", 42, "music"],
    \\  "meta": {}
    \\}
;

test "parseSb3 raw project.json text" {
    const alloc = std.testing.allocator;
    var project = try parseSb3(alloc, raw_project_json);
    defer project.deinit(alloc);

    try std.testing.expectEqual(@as(usize, 2), project.targets.len);
    try std.testing.expectEqual(@as(usize, 0), project.assets.count());
    try std.testing.expectEqual(@as(usize, 2), project.extensions.len);
    try std.testing.expectEqualStrings("pen", project.extensions[0]);
    try std.testing.expectEqualStrings("music", project.extensions[1]);

    const stage = &project.targets[0];
    try std.testing.expect(stage.is_stage);
    try std.testing.expectEqualStrings("Stage", stage.name);
    try std.testing.expectEqual(@as(f64, 80), stage.volume);
    try std.testing.expectEqualStrings("counter", stage.variables.get("v1").?.name);
    try std.testing.expectEqual(@as(f64, 0), stage.variables.get("v1").?.value.asNumber());
    try std.testing.expectEqualStrings("my list", stage.lists.get("l1").?.name);
    try std.testing.expectEqualStrings("two", stage.lists.get("l1").?.values[1].asString());
    try std.testing.expectEqualStrings("go", stage.broadcasts.get("b1").?);
    try std.testing.expect(!stage.broadcasts.contains("b2")); // non-string dropped

    // Object blocks: inputs keep only array entries.
    const rep = stage.blocks.get("rep").?;
    try std.testing.expectEqualStrings("control_repeat", rep.opcode);
    try std.testing.expectEqualStrings("hat", rep.parent.?);
    try std.testing.expectEqual(@as(usize, 2), rep.inputs.count());
    try std.testing.expect(rep.getInput("SUBSTACK") != null);
    try std.testing.expect(rep.getField("MISSING") == null);

    // Synthetic array-form block inside the blocks record.
    const vartop = stage.blocks.get("vartop").?;
    try std.testing.expectEqualStrings("data_variable", vartop.opcode);
    try std.testing.expect(vartop.top_level);
    try std.testing.expectEqual(@as(f64, 24), vartop.x.?);
    try std.testing.expectEqual(@as(f64, 40), vartop.y.?);
    try std.testing.expectEqualStrings("counter", vartop.fields.get("VARIABLE").?[0].asString());
    try std.testing.expectEqualStrings("v1", vartop.fields.get("VARIABLE").?[1].asString());

    const def = stage.blocks.get("def").?;
    try std.testing.expect(def.mutation != null);
    try std.testing.expectEqualStrings("warp %n", def.mutation.?.get("proccode").asString());

    // Comments preserved (extension beyond the TS parser).
    const comment = stage.comments.get("c1").?;
    try std.testing.expectEqualStrings("hello", comment.text);
    try std.testing.expectEqual(@as(f64, 10), comment.x);
    try std.testing.expect(comment.block_id == null);

    // Costume without asset bytes: raw width/height are used.
    try std.testing.expectEqual(@as(usize, 1), stage.costumes.len);
    const costume = stage.costumes[0];
    try std.testing.expectEqualStrings("abc.svg", costume.md5ext);
    try std.testing.expectEqual(@as(f64, 480), costume.width);
    try std.testing.expectEqual(@as(f64, 480), costume.logical_width.?);
    try std.testing.expect(costume.data == null);
    try std.testing.expectEqualStrings("meow", stage.sounds[0].name);
    try std.testing.expectEqual(@as(f64, 22050), stage.sounds[0].rate);

    // Sprite: currentCostume clamped, direction wrapped, layerOrder
    // falls back to the filtered target index, visible defaults true.
    const sprite = &project.targets[1];
    try std.testing.expect(!sprite.is_stage);
    try std.testing.expectEqual(@as(f64, 1), sprite.current_costume);
    try std.testing.expectEqual(@as(f64, -90), sprite.direction);
    try std.testing.expectEqual(@as(f64, 1), sprite.layer_order);
    try std.testing.expect(sprite.visible);
    try std.testing.expectEqualStrings("all around", sprite.rotation_style);
    // Second sprite costume has no raw size and no data: 100x100 fallback.
    try std.testing.expectEqual(@as(f64, 100), sprite.costumes[1].width);
    try std.testing.expectEqual(@as(f64, 20), sprite.costumes[0].height);

    // Monitors.
    try std.testing.expectEqual(@as(usize, 2), project.monitors.len);
    try std.testing.expectEqualStrings("counter", project.monitors[0].params.get("VARIABLE").asString());
    try std.testing.expectEqualStrings("Stage", project.monitors[0].sprite_name.?);
    try std.testing.expect(project.monitors[1].params.isObject());
    try std.testing.expectEqual(@as(usize, 0), project.monitors[1].params.asObject().count());
    try std.testing.expect(project.monitors[1].sprite_name == null);
    try std.testing.expect(!project.monitors[1].visible);
}

test "parseSb3 array-form blocks and uniqueId" {
    const alloc = std.testing.allocator;
    const text =
        \\{ "targets": [{ "isStage": true, "name": "Stage", "variables": {}, "lists": {}, "broadcasts": {},
        \\  "blocks": [
        \\    [12, "counter", "v1", 24, 40],
        \\    [13, "my list", "l1", 24, 80],
        \\    [4, "42"],
        \\    { "id": "dup", "opcode": "event_whenflagclicked", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true },
        \\    { "id": "dup", "opcode": "control_forever", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": true },
        \\    { "opcode": "looks_say", "next": null, "parent": null, "inputs": {}, "fields": {}, "topLevel": false }
        \\  ] }], "monitors": [], "extensions": [] }
    ;
    var project = try parseSb3(alloc, text);
    defer project.deinit(alloc);
    const blocks = &project.targets[0].blocks;
    try std.testing.expectEqual(@as(usize, 5), blocks.count());
    try std.testing.expectEqualStrings("data_variable", blocks.get("v1").?.opcode);
    try std.testing.expectEqualStrings("data_listcontents", blocks.get("l1").?.opcode);
    try std.testing.expectEqualStrings("counter", blocks.get("v1").?.fields.get("VARIABLE").?[0].asString());
    try std.testing.expectEqualStrings("dup", blocks.get("dup").?.id);
    // Second `dup` at array index 4 becomes `dup-4` (TS uniqueId).
    try std.testing.expect(blocks.contains("dup-4"));
    // Missing id gets `compact-<index>`.
    try std.testing.expect(blocks.contains("compact-5"));
}

fn pngBytes(allocator: Allocator, width: u32, height: u32) ![]u8 {
    var buf: [24]u8 = .{ 137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 0, 0, 0, 0, 0 };
    std.mem.writeInt(u32, buf[16..24][0..4], width, .big);
    std.mem.writeInt(u32, buf[20..24][0..4], height, .big);
    return allocator.dupe(u8, &buf);
}

test "parseSb3 zip archive with assets and sized costumes" {
    const alloc = std.testing.allocator;

    const svg_text = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"16\"><rect width=\"32\" height=\"16\"/></svg>";
    const png = try pngBytes(alloc, 64, 48);
    defer alloc.free(png);

    const project_json =
        \\{ "targets": [{ "isStage": false, "name": "Sprite1", "variables": {}, "lists": {}, "broadcasts": {}, "blocks": {},
        \\  "currentCostume": 1,
        \\  "costumes": [
        \\    { "name": "svgc", "assetId": "svg1", "dataFormat": "svg", "md5ext": "svg1.svg", "bitmapResolution": 1, "width": 999, "height": 999 },
        \\    { "name": "pngc", "assetId": "png1", "dataFormat": "png", "bitmapResolution": 2, "width": 999, "height": 999 }
        \\  ],
        \\  "sounds": [{ "name": "s", "assetId": "snd1", "dataFormat": "wav", "rate": 8000, "sampleCount": 10 }] }],
        \\  "monitors": [], "extensions": [] }
    ;

    var writer = xyo_mir.zip.ZipWriter.init(alloc);
    defer writer.deinit();
    try writer.addFileCompressed("project.json", project_json);
    try writer.addFileCompressed("svg1.svg", svg_text);
    try writer.addFile("png1.png", png);
    try writer.addFile("snd1.wav", "RIFFfake");
    try writer.addFile("extra.bin", &[_]u8{ 1, 2, 3 });
    const sb3 = try writer.finish();
    defer alloc.free(sb3);

    var project = try parseSb3(alloc, sb3);
    defer project.deinit(alloc);

    // project.json itself is not an asset.
    try std.testing.expectEqual(@as(usize, 4), project.assets.count());
    try std.testing.expectEqualStrings(svg_text, project.getAsset("svg1.svg").?);
    try std.testing.expect(project.getAsset("project.json") == null);
    try std.testing.expectEqual(@as(usize, 3), project.getAsset("extra.bin").?.len);

    const target = &project.targets[0];
    const svg_costume = target.costumes[0];
    try std.testing.expectEqual(@as(f64, 32), svg_costume.width);
    try std.testing.expectEqual(@as(f64, 16), svg_costume.height);
    try std.testing.expectEqual(@as(f64, 32), svg_costume.logical_width.?);
    try std.testing.expectEqualStrings(svg_text, svg_costume.data.?);

    // PNG pixels win over raw width/height; logical divides by
    // bitmapResolution. md5ext synthesized from assetId.format.
    const png_costume = target.costumes[1];
    try std.testing.expectEqualStrings("png1.png", png_costume.md5ext);
    try std.testing.expectEqual(@as(f64, 64), png_costume.width);
    try std.testing.expectEqual(@as(f64, 48), png_costume.height);
    try std.testing.expectEqual(@as(f64, 32), png_costume.logical_width.?);
    try std.testing.expectEqual(@as(f64, 24), png_costume.logical_height.?);
    try std.testing.expectEqual(@as(f64, 2), png_costume.bitmap_resolution);

    // Sound md5ext synthesized; data attached.
    try std.testing.expectEqualStrings("snd1.wav", target.sounds[0].md5ext);
    try std.testing.expectEqualStrings("RIFFfake", target.sounds[0].data.?);
}

test "parseSb3Value from a parsed JSON value" {
    const alloc = std.testing.allocator;
    var root = try xyo_mir.json.jsonParse(alloc, raw_project_json);
    defer root.deinit(alloc);
    var project = try parseSb3Value(alloc, &root);
    defer project.deinit(alloc);
    try std.testing.expectEqual(@as(usize, 2), project.targets.len);
    try std.testing.expectEqualStrings("Stage", project.targets[0].name);
}

test "parseSb3 error cases" {
    const alloc = std.testing.allocator;
    try std.testing.expectError(error.InvalidJson, parseSb3(alloc, "not json"));
    try std.testing.expectError(error.RootNotObject, parseSb3(alloc, "[]"));
    try std.testing.expectError(error.RootNotObject, parseSb3(alloc, "null"));
    try std.testing.expectError(error.MissingTargets, parseSb3(alloc, "{}"));
    try std.testing.expectError(error.MissingTargets, parseSb3(alloc, "{\"targets\":{}}"));
    try std.testing.expectEqualStrings("parseSb3: project.targets must be an array", errorMessage(error.MissingTargets));
    try std.testing.expectEqualStrings("SB3 archive is missing project.json", errorMessage(error.ProjectJsonNotFound));

    // ZIP without project.json.
    var writer = xyo_mir.zip.ZipWriter.init(alloc);
    defer writer.deinit();
    try writer.addFile("other.txt", "hello");
    const bytes = try writer.finish();
    defer alloc.free(bytes);
    try std.testing.expectError(error.ProjectJsonNotFound, parseSb3(alloc, bytes));
}
