//! xyo-mir library root: Zig port of `packages/xyo-mir` (CMake project version 0.2.0).
//!
//! The C++ sources under `packages/xyo-mir/src` (json, zip, cast, sb3/sb2
//! parsers, mir, verifier, printer, lower_sb3, deps/flow_graph, opt/*,
//! dialect/*) are ported module by module into the sibling files re-exported
//! below (namespaces plus flattened `xyo::mir` names, snake_case aliases
//! included where the underlying module provides them).
//!
//! This file also carries the pipeline front-end the CLI
//! (`tools/xyo-mir/main.zig`) and the WASM bridge
//! (`tools/xyo-mir-wasm/bridge.zig`) are written against: one entry point
//! per operation of the C++ CLI / bridge. Until the sb3/lower/verify/print
//! core modules land, those entry points reject input with
//! `error.NotImplemented`; the re-exported modules are unaffected.

const std = @import("std");

pub const Allocator = std.mem.Allocator;

// ---------------------------------------------------------------------------
// Module re-exports (mirrors the C++ `xyo::mir` public surface).
// ---------------------------------------------------------------------------

pub const cast = @import("cast.zig");
pub const ext = @import("ext.zig");
pub const json = @import("json.zig");
pub const mir = @import("mir.zig");
pub const types = @import("types.zig");
pub const host_ops = @import("host_ops.zig");
pub const val = @import("value_bits.zig");
pub const zip = @import("zip.zig");
pub const deps = @import("deps.zig");
pub const flow_graph = @import("flow_graph.zig");
pub const cfg_type_hint = @import("cfg_type_hint.zig");
pub const sb2_specmap = @import("sb2_specmap.zig");
pub const sb3_parser = @import("sb3_parser.zig");
pub const sb2_parser = @import("sb2_parser.zig");
pub const lower_sb3 = @import("lower_sb3.zig");
pub const verifier = @import("verifier.zig");
pub const printer = @import("printer.zig");
pub const opt = @import("opt/opt.zig");
pub const dialect = @import("dialect/dialect_ir.zig");

/// C++ `xyo::mir::analysis` bundles deps + flow graph + cfg type hints;
/// `deps` is the primary module behind the alias (see `flow_graph` and
/// `cfg_type_hint` namespaces for the rest).
pub const analysis = deps;

// JSON (camelCase API; snake_case aliases follow below).
pub const JsonValue = json.JsonValue;
pub const JsonArray = json.JsonArray;
pub const JsonObject = json.JsonObject;
pub const jsonParse = json.jsonParse;
pub const jsonParseOrNull = json.jsonParseOrNull;
pub const jsonStringify = json.jsonStringify;
pub const jsonStringifyPretty = json.jsonStringifyPretty;
pub const json_parse = json.jsonParse;
pub const json_parse_or_null = json.jsonParseOrNull;
pub const json_stringify = json.jsonStringify;
pub const json_stringify_pretty = json.jsonStringifyPretty;

// ZIP.
pub const ZipReader = zip.ZipReader;
pub const ZipWriter = zip.ZipWriter;
pub const ZipEntry = zip.ZipEntry;
pub const zipShouldCompress = zip.zipShouldCompress;
pub const zip_should_compress = zip.zipShouldCompress;

// MIR core types (via mir.zig, which re-exports types.zig / host_ops.zig).
pub const Module = mir.Module;
pub const Op = mir.Op;
pub const OpNode = mir.OpNode;
pub const Region = mir.Region;
pub const Script = mir.Script;
pub const Target = mir.Target;
pub const VarDecl = mir.VarDecl;
pub const ListDecl = mir.ListDecl;
pub const Procedure = mir.Procedure;
pub const HatKind = mir.HatKind;
pub const YieldKind = mir.YieldKind;
pub const OpKind = mir.OpKind;
pub const OpResult = mir.OpResult;
pub const BlockParam = mir.BlockParam;
pub const ListBinOp = mir.ListBinOp;
pub const VariableScope = mir.VariableScope;
pub const TargetKind = mir.TargetKind;
pub const ValueId = mir.ValueId;
pub const VarId = mir.VarId;
pub const ListId = mir.ListId;
pub const ProcId = mir.ProcId;
pub const StrId = mir.StrId;
pub const StringId = mir.StringId;
pub const BroadcastId = mir.BroadcastId;
pub const ValType = mir.ValType;
pub const TypeMask = mir.TypeMask;
pub const EffectMask = mir.EffectMask;
pub const IntRange = mir.IntRange;
pub const HostOp = mir.HostOp;
pub const kOpKindCount: u32 = mir.kOpKindCount;
pub const k_op_kind_count: u32 = mir.kOpKindCount;
pub const opKindSerdeName = mir.opKindSerdeName;
pub const op_kind_serde_name = mir.opKindSerdeName;
pub const opKindFromSerdeName = mir.opKindFromSerdeName;
pub const op_kind_from_serde_name = mir.opKindFromSerdeName;
pub const moduleToJson = mir.moduleToJson;
pub const module_to_json = mir.moduleToJson;
pub const moduleFromJson = mir.moduleFromJson;
pub const module_from_json = mir.moduleFromJson;
pub const regionEffects = mir.regionEffects;
pub const region_effects = mir.regionEffects;

// Type-name helpers (from types.zig).
pub const valTypeName = types.valTypeName;
pub const val_type_name = types.valTypeName;
pub const valTypeFromName = types.valTypeFromName;
pub const val_type_from_name = types.valTypeFromName;

// Host-op helpers (host_ops.zig already carries the snake_case aliases).
pub const hostOpName = host_ops.hostOpName;
pub const host_op_name = host_ops.hostOpName;
pub const hostOpSerdeName = host_ops.hostOpSerdeName;
pub const host_op_serde_name = host_ops.hostOpSerdeName;
pub const hostOpFromName = host_ops.hostOpFromName;
pub const host_op_from_name = host_ops.hostOpFromName;
pub const allHostOps = host_ops.allHostOps;
pub const all_host_ops = host_ops.allHostOps;
pub const kHostOpCount: u32 = host_ops.kHostOpCount;
pub const k_host_op_count: u32 = host_ops.kHostOpCount;

/// Matches `project(xyo-mir VERSION 0.2.0)` in `packages/xyo-mir/CMakeLists.txt`.
pub const version = "0.2.0";

pub const Error = error{
    EmptyInput,
    InvalidInput,
    VerificationFailed,
    NotImplemented,
    OutOfMemory,
};

/// Output rendering of a lowered/optimized module (`--format json|text`).
pub const Format = enum { json, text };

/// Result of `verifyInput`: module name and target count, mirroring the
/// `ok: <name> (<n> targets)` line of the C++ CLI's `verify` subcommand.
pub const VerifyInfo = struct {
    name: []const u8,
    target_count: usize,
};

fn requireInput(input: []const u8) Error!void {
    if (input.len == 0) return error.EmptyInput;
}

fn loadModuleFromInput(allocator: Allocator, input: []const u8) Error!Module {
    try requireInput(input);
    // Try MIR JSON first if input starts with '{' and parses as a MIR module.
    const trimmed = std.mem.trim(u8, input, " \t\r\n");
    if (trimmed.len > 0 and trimmed[0] == '{') {
        if (json.jsonParse(allocator, trimmed)) |jv| {
            if (jv.get("schema_version").isNumber() or jv.get("targets").isArray()) {
                if (mir.moduleFromJson(allocator, jv)) |mod| {
                    return mod;
                } else |_| {}
            }
        } else |_| {}
    }
    const project = sb3_parser.parseSb3Bytes(allocator, input, "project", null) catch |err| switch (err) {
        error.OutOfMemory => return error.OutOfMemory,
        else => return error.InvalidInput,
    };
    return lower_sb3.lowerProject(allocator, &project) catch return error.OutOfMemory;
}

fn renderModule(allocator: Allocator, module: *const Module, format: Format) Error![]u8 {
    switch (format) {
        .json => {
            var jv = mir.moduleToJson(allocator, module) catch return error.OutOfMemory;
            defer jv.deinit(allocator);
            return json.jsonStringify(allocator, &jv) catch return error.OutOfMemory;
        },
        .text => {
            const text = printer.printModule(allocator, module) catch return error.OutOfMemory;
            return @constCast(text);
        },
    }
}

/// Lower `.sb3` bytes to a MIR module rendered as JSON or text.
/// Port of C++ `parseSb3Bytes` + `lowerProject` (+ optional `optimizeModule`).
pub fn lowerSb3(
    allocator: Allocator,
    input: []const u8,
    format: Format,
    optimize: bool,
) Error![]u8 {
    try requireInput(input);
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aa = arena.allocator();
    const project = sb3_parser.parseSb3Bytes(aa, input, "project", null) catch |err| switch (err) {
        error.OutOfMemory => return error.OutOfMemory,
        else => return error.InvalidInput,
    };
    var mod = lower_sb3.lowerProject(aa, &project) catch return error.OutOfMemory;
    if (optimize) {
        _ = opt.optimizeModule(aa, &mod) catch return error.OutOfMemory;
    }
    return renderModule(allocator, &mod, format);
}

/// Optimize MIR JSON (or `.sb3` bytes), rendered in `format`.
/// Port of the C++ CLI `opt` subcommand.
pub fn optimizeInput(
    allocator: Allocator,
    input: []const u8,
    format: Format,
) Error![]u8 {
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aa = arena.allocator();
    var mod = try loadModuleFromInput(aa, input);
    _ = opt.optimizeModule(aa, &mod) catch return error.OutOfMemory;
    return renderModule(allocator, &mod, format);
}

/// Pretty-print MIR JSON (or `.sb3` bytes) in human-readable text form.
/// Port of the C++ CLI `print` subcommand.
pub fn printInput(
    allocator: Allocator,
    input: []const u8,
    optimize: bool,
) Error![]u8 {
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aa = arena.allocator();
    var mod = try loadModuleFromInput(aa, input);
    if (optimize) {
        _ = opt.optimizeModule(aa, &mod) catch return error.OutOfMemory;
    }
    return renderModule(allocator, &mod, .text);
}

/// Verify MIR JSON (or `.sb3` bytes) and report the module identity.
/// Port of the C++ CLI `verify` subcommand.
pub fn verifyInput(
    allocator: Allocator,
    input: []const u8,
) Error!VerifyInfo {
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aa = arena.allocator();
    const mod = try loadModuleFromInput(aa, input);
    var vr = verifier.verifyModule(aa, &mod) catch return error.OutOfMemory;
    defer vr.deinit(aa);
    if (!vr.ok()) return error.VerificationFailed;
    const name_copy = allocator.dupe(u8, mod.name) catch return error.OutOfMemory;
    return .{
        .name = name_copy,
        .target_count = mod.targets.len,
    };
}

/// Analyze script memory dependencies of MIR JSON (or `.sb3` bytes),
/// rendered as JSON or Graphviz DOT. Port of the C++ CLI `deps` subcommand.
pub fn analyzeDeps(
    allocator: Allocator,
    input: []const u8,
    dot: bool,
) Error![]u8 {
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aa = arena.allocator();
    const mod = try loadModuleFromInput(aa, input);
    var graph = deps.analyzeDependencies(aa, &mod) catch return error.OutOfMemory;
    defer graph.deinit(aa);
    if (dot) {
        return graph.toDot(allocator) catch return error.OutOfMemory;
    }
    var jv = deps.dependencyGraphToJson(aa, &graph) catch return error.OutOfMemory;
    defer jv.deinit(aa);
    return json.jsonStringify(allocator, &jv) catch return error.OutOfMemory;
}

/// Optimize raw `.sb3` bytes and return the MIR module as compact JSON.
/// Used by the WASM bridge (`xyo_mir_optimize_sb3_json`).
pub fn optimizeSb3Json(allocator: Allocator, input: []const u8) Error![]u8 {
    return lowerSb3(allocator, input, .json, true);
}

/// Optimize raw `.sb3` bytes and return the MIR module as human-readable text.
/// Used by the WASM bridge (`xyo_mir_optimize_sb3_text`).
pub fn optimizeSb3Text(allocator: Allocator, input: []const u8) Error![]u8 {
    return lowerSb3(allocator, input, .text, true);
}

/// Stable human-readable message for an `Error`, matching the wording the
/// C++ bridge puts in `g_error` (e.g. `"empty input"`).
pub fn errorMessage(err: Error) []const u8 {
    return switch (err) {
        error.EmptyInput => "empty input",
        error.InvalidInput => "invalid input",
        error.VerificationFailed => "verification failed",
        error.NotImplemented => "not implemented",
        error.OutOfMemory => "out of memory",
    };
}

test "version is non-empty" {
    try std.testing.expect(version.len > 0);
}

test "empty input is rejected before any parsing" {
    try std.testing.expectError(error.EmptyInput, optimizeSb3Json(std.testing.allocator, ""));
    try std.testing.expectError(error.EmptyInput, optimizeSb3Text(std.testing.allocator, ""));
    try std.testing.expectError(error.EmptyInput, verifyInput(std.testing.allocator, ""));
}

test "re-exports resolve to the sibling modules" {
    try std.testing.expect(JsonValue == json.JsonValue);
    try std.testing.expect(Module == mir.Module);
    try std.testing.expect(HostOp == host_ops.HostOp);
    try std.testing.expect(jsonParse == json_parse);
    try std.testing.expect(moduleToJson == module_to_json);
}

test "error messages are non-empty" {
    const errs = [_]Error{
        error.EmptyInput,
        error.InvalidInput,
        error.VerificationFailed,
        error.NotImplemented,
        error.OutOfMemory,
    };
    for (errs) |err| {
        try std.testing.expect(errorMessage(err).len > 0);
    }
}
