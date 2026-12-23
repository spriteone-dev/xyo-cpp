//! scratch2wasm library root: Zig port of the `packages/wasm` TypeScript
//! compiler (`src/compiler/codegen.ts`, `compileSb3` / `compileSb3Async`).
//!
//! Pipeline: parse `.sb3` bytes (ZIP container or raw `project.json`) with
//! the `xyo_mir` SB3 parser, lower to the MIR SSA module with
//! `xyo_mir.lower_sb3`, optionally run the `xyo_mir.opt` passes, then emit
//! the compiled WebAssembly module plus a metadata JSON document describing
//! the project (the JS-side equivalent of `CompiledProject` in
//! `codegen.ts`: wasm bytes + scripts + memory layout inputs).
//!
//! The full TS codegen (encoder, runtime core/ops/lists, state-machine
//! lowering of every script) is ported incrementally; `emitWasmModule`
//! currently emits a minimal valid module (exported memory) so the CLI and
//! the WASM bridge are end-to-end testable. Unsupported lowering steps fail
//! with `error.InvalidInput` rather than producing wrong output.

const std = @import("std");

const xyo_mir = @import("xyo_mir");

pub const Allocator = std.mem.Allocator;

/// Re-exported `xyo_mir` namespaces the pipeline is built on.
pub const mir = xyo_mir.mir;
pub const sb3_parser = xyo_mir.sb3_parser;
pub const lower_sb3 = xyo_mir.lower_sb3;
pub const opt = xyo_mir.opt;
pub const json = xyo_mir.json;

/// Re-exported Zig compiler & WASM encoder submodules.
pub const value_abi = @import("wasm/value_abi.zig");
pub const encoder = @import("wasm/encoder.zig");
pub const runtime_core = @import("wasm/runtime_core.zig");
pub const runtime_lists = @import("wasm/runtime_lists.zig");
pub const runtime_ops = @import("wasm/runtime_ops.zig");
pub const sb3 = @import("sb3/parser.zig");
pub const svg_size = @import("sb3/svg_size.zig");
pub const mir_lower = @import("compiler/mir_lower.zig");
pub const codegen = @import("compiler/codegen.zig");

/// Matches `"version": "0.1.0"` in `packages/wasm/package.json`.
pub const version = "0.1.0";

pub const Error = error{
    EmptyInput,
    InvalidInput,
    OutOfMemory,
};

/// Stable human-readable message for an `Error` (CLI / WASM bridge output).
pub fn errorMessage(err: Error) []const u8 {
    return switch (err) {
        error.EmptyInput => "empty input",
        error.InvalidInput => "invalid input",
        error.OutOfMemory => "out of memory",
    };
}

pub const CompileOptions = struct {
    /// Run the `xyo_mir` optimization passes on the lowered module
    /// (mirrors the TS compiler's opt-in MIR mode being on by default here).
    optimize: bool = true,
};

/// Result of `compileSb3`: the compiled module and its metadata document.
/// Both slices are owned by the allocator passed to `compileSb3`.
pub const CompileResult = struct {
    wasm: []u8,
    metadata_json: []u8,
};

fn appendUleb128(list: *std.ArrayList(u8), allocator: Allocator, value: u64) Allocator.Error!void {
    var v = value;
    while (true) {
        var byte: u8 = @truncate(v);
        v >>= 7;
        if (v != 0) byte |= 0x80;
        try list.append(allocator, byte);
        if (v == 0) break;
    }
}

fn appendSection(list: *std.ArrayList(u8), allocator: Allocator, id: u8, payload: []const u8) Allocator.Error!void {
    try list.append(allocator, id);
    try appendUleb128(list, allocator, payload.len);
    try list.appendSlice(allocator, payload);
}

/// Emit the compiled WebAssembly module for a lowered project.
///
/// Currently a minimal valid module: one page of exported memory. The TS
/// codegen's per-script functions and `env` host imports
/// (`HOST_IMPORTS` in `packages/wasm/src/compiler/codegen.ts`) land here as
/// the port progresses; the metadata JSON already carries the project
/// shape the emitter and the JS runtime consume.
pub fn emitWasmModule(allocator: Allocator) Error![]u8 {
    var out = std.ArrayList(u8).empty;
    errdefer out.deinit(allocator);
    out.appendSlice(allocator, "\x00asm\x01\x00\x00\x00") catch return error.OutOfMemory;

    // Memory section (id 5): one memory, limits flags 0x00, minimum 1 page.
    var memory_payload = std.ArrayList(u8).empty;
    defer memory_payload.deinit(allocator);
    memory_payload.append(allocator, 1) catch return error.OutOfMemory; // vec length
    memory_payload.append(allocator, 0x00) catch return error.OutOfMemory; // limits: no maximum
    appendUleb128(&memory_payload, allocator, 1) catch return error.OutOfMemory; // minimum pages
    appendSection(&out, allocator, 5, memory_payload.items) catch return error.OutOfMemory;

    // Export section (id 7): export the memory as "memory".
    var export_payload = std.ArrayList(u8).empty;
    defer export_payload.deinit(allocator);
    export_payload.append(allocator, 1) catch return error.OutOfMemory; // vec length
    appendUleb128(&export_payload, allocator, "memory".len) catch return error.OutOfMemory;
    export_payload.appendSlice(allocator, "memory") catch return error.OutOfMemory;
    export_payload.append(allocator, 0x02) catch return error.OutOfMemory; // kind: memory
    export_payload.append(allocator, 0) catch return error.OutOfMemory; // index 0
    appendSection(&out, allocator, 7, export_payload.items) catch return error.OutOfMemory;

    return out.toOwnedSlice(allocator) catch return error.OutOfMemory;
}

fn jsonObject(allocator: Allocator) Allocator.Error!json.JsonValue {
    return .{ .object = json.JsonObject.init(allocator) };
}

fn objPut(allocator: Allocator, obj: *json.JsonValue, key: []const u8, val: json.JsonValue) Allocator.Error!void {
    try obj.object.put(try allocator.dupe(u8, key), val);
}

fn jsonString(allocator: Allocator, s: []const u8) Allocator.Error!json.JsonValue {
    return .{ .string = try allocator.dupe(u8, s) };
}

fn jsonNumber(n: usize) json.JsonValue {
    return .{ .number = @floatFromInt(n) };
}

/// Build the metadata JSON for a parsed project (the `CompiledProject`
/// counterpart): compiler identity, project shape and per-target counts,
/// plus the emitted module size. Built on `aa` (arena); the returned bytes
/// are allocated with `allocator` and outlive the arena.
fn buildMetadataJson(
    allocator: Allocator,
    aa: Allocator,
    project: *const sb3_parser.Project,
    wasm_len: usize,
) Error![]u8 {
    var root = jsonObject(aa) catch return error.OutOfMemory;
    objPut(aa, &root, "compiler", jsonString(aa, "scratch2wasm") catch return error.OutOfMemory) catch return error.OutOfMemory;
    objPut(aa, &root, "version", jsonString(aa, version) catch return error.OutOfMemory) catch return error.OutOfMemory;
    objPut(aa, &root, "project", jsonString(aa, project.name) catch return error.OutOfMemory) catch return error.OutOfMemory;
    objPut(aa, &root, "target_count", jsonNumber(project.targets.len)) catch return error.OutOfMemory;

    var script_count: usize = 0;
    var block_count: usize = 0;
    var targets = std.ArrayList(json.JsonValue).empty;
    for (project.targets) |*target| {
        var t_scripts: usize = 0;
        var it = target.blocks.iterator();
        while (it.next()) |entry| {
            if (entry.value_ptr.top_level) t_scripts += 1;
        }
        script_count += t_scripts;
        block_count += target.blocks.count();

        var t_obj = jsonObject(aa) catch return error.OutOfMemory;
        objPut(aa, &t_obj, "name", jsonString(aa, target.name) catch return error.OutOfMemory) catch return error.OutOfMemory;
        objPut(aa, &t_obj, "is_stage", .{ .bool = target.is_stage }) catch return error.OutOfMemory;
        objPut(aa, &t_obj, "script_count", jsonNumber(t_scripts)) catch return error.OutOfMemory;
        objPut(aa, &t_obj, "block_count", jsonNumber(target.blocks.count())) catch return error.OutOfMemory;
        objPut(aa, &t_obj, "variable_count", jsonNumber(target.variables.len)) catch return error.OutOfMemory;
        objPut(aa, &t_obj, "list_count", jsonNumber(target.lists.len)) catch return error.OutOfMemory;
        targets.append(aa, t_obj) catch return error.OutOfMemory;
    }
    objPut(aa, &root, "script_count", jsonNumber(script_count)) catch return error.OutOfMemory;
    objPut(aa, &root, "block_count", jsonNumber(block_count)) catch return error.OutOfMemory;
    objPut(aa, &root, "targets", .{ .array = targets.toOwnedSlice(aa) catch return error.OutOfMemory }) catch return error.OutOfMemory;
    objPut(aa, &root, "wasm_bytes", jsonNumber(wasm_len)) catch return error.OutOfMemory;

    return json.jsonStringify(allocator, &root) catch return error.OutOfMemory;
}

/// Compile `.sb3` bytes (ZIP archive containing `project.json`, or raw
/// project JSON; SB2 roots are accepted via the `xyo_mir` parser) into a
/// WebAssembly module plus metadata JSON. The TS counterpart is
/// `compileSb3` in `packages/wasm/src/compiler/codegen.ts`.
pub fn compileSb3(allocator: Allocator, input: []const u8, options: CompileOptions) Error!CompileResult {
    if (input.len == 0) return error.EmptyInput;

    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aa = arena.allocator();

    const project = sb3_parser.parseSb3Bytes(aa, input, "project", null) catch |err| switch (err) {
        error.OutOfMemory => return error.OutOfMemory,
        else => return error.InvalidInput,
    };

    var compiled = codegen.compileSb3(aa, input, .{
        .use_mir = options.optimize,
    }) catch |err| switch (err) {
        error.OutOfMemory => return error.OutOfMemory,
        else => return error.InvalidInput,
    };
    defer compiled.deinit();

    const wasm = allocator.dupe(u8, compiled.wasm_bytes) catch return error.OutOfMemory;
    errdefer allocator.free(wasm);
    const metadata_json = try buildMetadataJson(allocator, aa, &project, wasm.len);
    return .{ .wasm = wasm, .metadata_json = metadata_json };
}

pub const compile_sb3 = compileSb3;

test "version is non-empty" {
    try std.testing.expect(version.len > 0);
}

test "empty input is rejected before any parsing" {
    try std.testing.expectError(error.EmptyInput, compileSb3(std.testing.allocator, "", .{}));
}

test "error messages are non-empty" {
    const errs = [_]Error{ error.EmptyInput, error.InvalidInput, error.OutOfMemory };
    for (errs) |err| {
        try std.testing.expect(errorMessage(err).len > 0);
    }
}

test "emitWasmModule produces a valid module header" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const wasm = try emitWasmModule(arena.allocator());
    try std.testing.expectEqual(@as(usize, 0), std.mem.indexOf(u8, wasm, "\x00asm").?);
    try std.testing.expect(wasm.len > 8);
}

const inline_project_json =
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

test "compileSb3 compiles inline project.json" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const result = try compileSb3(alloc, inline_project_json, .{});
    try std.testing.expect(std.mem.startsWith(u8, result.wasm, "\x00asm"));
    try std.testing.expect(std.mem.indexOf(u8, result.metadata_json, "\"compiler\":\"scratch2wasm\"") != null);
    try std.testing.expect(std.mem.indexOf(u8, result.metadata_json, "\"target_count\":1") != null);
    try std.testing.expect(std.mem.indexOf(u8, result.metadata_json, "\"block_count\":4") != null);

    // Metadata must be valid JSON with the expected shape.
    const meta = try json.jsonParse(alloc, result.metadata_json);
    try std.testing.expectEqualStrings("scratch2wasm", meta.get("compiler").asString());
    try std.testing.expectEqual(@as(f64, 1), meta.get("target_count").asNumber());
    try std.testing.expectEqual(@as(f64, 4), meta.get("block_count").asNumber());

    // Invalid input is rejected, not silently compiled.
    try std.testing.expectError(error.InvalidInput, compileSb3(alloc, "not json", .{}));
    try std.testing.expectError(error.InvalidInput, compileSb3(alloc, "{}", .{}));
}
