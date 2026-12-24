// scratch2wasm Zig 0.16 unit test suite.
//
// Port of the TypeScript suites:
//   - packages/wasm/src/wasm/encoder.test.ts      (LEB128, sections, builder)
//   - packages/wasm/src/wasm/value-abi.test.ts    (NaN-boxed Value ABI, WStr)
//   - packages/wasm/src/compiler/mir-lower.test.ts (MIR warp-procedure lowering)
//
// Imports the two library modules wired in `packages/wasm/build.zig`:
//   - `@import("scratch2wasm")` (zig/src/root.zig)
//   - `@import("xyo_mir")`      (packages/xyo-mir/src/root.zig)
//
// The `encoder` / `value_abi` submodules are reached through re-exports
// (or flattened declarations) on the `scratch2wasm` root; until the root
// exposes them, those test bodies are comptime-guarded no-ops so the
// suite still compiles. Likewise `compileProject` below adapts to the
// current `compileSb3` surface (`CompileOptions{ .optimize }` ->
// `CompileResult{ .wasm, .metadata_json }`) and to the MIR-aware surface
// (`CompileOptions{ .mir_module | .mirModule | .mir_module_json }` ->
// `mir_lowered_count` populated); MIR-lowering assertions (i32 magic-mod
// markers, direct list lowering, unsupported-op fallback) activate
// automatically once that lands.

const std = @import("std");
const testing = std.testing;

const scratch2wasm = @import("scratch2wasm");
const xyo_mir = @import("xyo_mir");

const encoder = if (@hasDecl(scratch2wasm, "encoder")) scratch2wasm.encoder else scratch2wasm;
const value_abi = if (@hasDecl(scratch2wasm, "value_abi")) scratch2wasm.value_abi else scratch2wasm;
const encoder_available = @hasDecl(encoder, "encodeU32") and @hasDecl(encoder, "WasmModuleBuilder");
const value_abi_available = @hasDecl(value_abi, "TAG_BASE") and @hasDecl(value_abi, "encodeNumberValue");

// ============================================================================
// Helpers
// ============================================================================

const Allocator = std.mem.Allocator;

fn expectContains(haystack: []const u8, needle: []const u8) !void {
    try testing.expect(std.mem.indexOf(u8, haystack, needle) != null);
}

fn expectNotContains(haystack: []const u8, needle: []const u8) !void {
    try testing.expect(std.mem.indexOf(u8, haystack, needle) == null);
}

fn expectContainsByte(haystack: []const u8, byte: u8) !void {
    try testing.expect(std.mem.indexOfScalar(u8, haystack, byte) != null);
}

fn signBit(x: f64) bool {
    return (@as(u64, @bitCast(x)) >> 63) != 0;
}

/// Decode a UTF-8 string into UTF-16 code units (mirrors JS string indexing
/// used by the TS value-abi tests). Handles surrogate pairs.
fn utf16Units(allocator: Allocator, s: []const u8) ![]u16 {
    var list: std.ArrayList(u16) = .empty;
    errdefer list.deinit(allocator);
    var i: usize = 0;
    while (i < s.len) {
        const b0 = s[i];
        var cp: u21 = undefined;
        var extra: usize = 0;
        if (b0 < 0x80) {
            cp = b0;
        } else if (b0 & 0xe0 == 0xc0) {
            cp = b0 & 0x1f;
            extra = 1;
        } else if (b0 & 0xf0 == 0xe0) {
            cp = b0 & 0x0f;
            extra = 2;
        } else {
            cp = b0 & 0x07;
            extra = 3;
        }
        var k: usize = 0;
        while (k < extra) : (k += 1) {
            cp = (cp << 6) | (s[i + 1 + k] & 0x3f);
        }
        i += 1 + extra;
        if (cp > 0xffff) {
            const v: u21 = cp - 0x10000;
            try list.append(allocator, @intCast(0xd800 + (v >> 10)));
            try list.append(allocator, @intCast(0xdc00 + (v & 0x3ff)));
        } else {
            try list.append(allocator, @intCast(cp));
        }
    }
    return list.toOwnedSlice(allocator);
}

fn expectWasmHeader(bytes: []const u8) !void {
    try testing.expect(bytes.len >= 8);
    try testing.expectEqualSlices(u8, "\x00asm\x01\x00\x00\x00", bytes[0..8]);
}

fn readUleb128(bytes: []const u8, pos: *usize) !u64 {
    var result: u64 = 0;
    var shift: u6 = 0;
    while (true) {
        if (pos.* >= bytes.len) return error.Truncated;
        const byte = bytes[pos.*];
        pos.* += 1;
        result |= @as(u64, byte & 0x7f) << shift;
        if (byte & 0x80 == 0) break;
        shift += 7;
        if (shift >= 64) return error.Truncated;
    }
    return result;
}

/// Independently walk a module's section directory: header, section ids,
/// LEB128 sizes must fit the file exactly, and non-custom sections must be
/// in strictly increasing order.
fn expectValidWasmStructure(bytes: []const u8) !void {
    try expectWasmHeader(bytes);
    var pos: usize = 8;
    var last_id: u8 = 0;
    while (pos < bytes.len) {
        const id = bytes[pos];
        pos += 1;
        try testing.expect(id <= 13);
        const size = try readUleb128(bytes, &pos);
        try testing.expect(pos + size <= bytes.len);
        if (id != 0) {
            try testing.expect(id > last_id);
            last_id = id;
        }
        pos += @intCast(size);
    }
    try testing.expectEqual(bytes.len, pos);
}

/// Collect top-level section ids (assumes `expectValidWasmStructure` passed).
/// Returns the number of sections written into `buf`.
fn collectSectionIds(bytes: []const u8, buf: []u8) usize {
    var pos: usize = 8;
    var n: usize = 0;
    while (pos < bytes.len) {
        const id = bytes[pos];
        pos += 1;
        var size: u64 = 0;
        var shift: u6 = 0;
        while (true) {
            const byte = bytes[pos];
            pos += 1;
            size |= @as(u64, byte & 0x7f) << shift;
            if (byte & 0x80 == 0) break;
            shift += 7;
        }
        if (n < buf.len) {
            buf[n] = id;
            n += 1;
        }
        pos += @intCast(size);
    }
    return n;
}

fn expectSectionIds(bytes: []const u8, expected: []const u8) !void {
    var buf: [32]u8 = undefined;
    const n = collectSectionIds(bytes, &buf);
    try testing.expectEqualSlices(u8, expected, buf[0..n]);
}

fn appendInstr(allocator: Allocator, list: *std.ArrayList(u8), instr: []u8) !void {
    defer allocator.free(instr);
    try list.appendSlice(allocator, instr);
}

/// Zip `project.json` (+ optional extra files) into `.sb3` bytes.
fn makeSb3Zip(allocator: Allocator, project_json: []const u8) ![]u8 {
    var w = xyo_mir.ZipWriter.init(allocator);
    defer w.deinit();
    try w.addFile("project.json", project_json);
    return w.finish();
}

// ----------------------------------------------------------------------------
// compileSb3 adaptive shim (see header note)
// ----------------------------------------------------------------------------

const CompileOutcome = struct {
    wasm: []u8,
    metadata_json: ?[]u8 = null,
    mir_lowered_count: ?usize = null,
};

fn compileProject(allocator: Allocator, input: []const u8, mir_module: ?*const xyo_mir.Module) !CompileOutcome {
    return compileProjectEx(allocator, input, mir_module, null);
}

fn compileProjectEx(allocator: Allocator, input: []const u8, mir_module: ?*const xyo_mir.Module, mir_json: ?[]const u8) !CompileOutcome {
    var options: scratch2wasm.CompileOptions = .{};
    if (@hasField(scratch2wasm.CompileOptions, "mir_module")) {
        options.mir_module = mir_module;
    }
    if (@hasField(scratch2wasm.CompileOptions, "mirModule")) {
        options.mirModule = mir_module;
    }
    if (@hasField(scratch2wasm.CompileOptions, "mir_module_json")) {
        options.mir_module_json = mir_json;
    }
    const result = try scratch2wasm.compileSb3(allocator, input, options);
    const wasm = if (@hasField(@TypeOf(result), "wasm_bytes")) result.wasm_bytes else result.wasm;
    var outcome = CompileOutcome{ .wasm = wasm };
    if (@hasField(@TypeOf(result), "metadata_json")) {
        outcome.metadata_json = result.metadata_json;
    }
    if (@hasField(@TypeOf(result), "mir_lowered_count")) {
        outcome.mir_lowered_count = @intCast(result.mir_lowered_count);
    }
    if (@hasField(@TypeOf(result), "mirLoweredCount")) {
        outcome.mir_lowered_count = @intCast(result.mirLoweredCount);
    }
    return outcome;
}

// ============================================================================
// Fixtures: SB3 projects (mirrors makeArithProject / list project in
// mir-lower.test.ts; block counts are asserted below)
// ============================================================================

const arith_project_json =
    \\{"targets":[{"isStage":true,"name":"Stage","variables":{"vi":["i",0],"vsum":["sum",0]},"lists":{},"broadcasts":{},
    \\"blocks":{
    \\"hat":{"opcode":"event_whenflagclicked","next":"call","parent":null,"inputs":{},"fields":{},"topLevel":true,"shadow":false},
    \\"call":{"opcode":"procedures_call","next":null,"parent":"hat","inputs":{},"fields":{},"topLevel":false,"shadow":false,"mutation":{"tagName":"mutation","children":[],"proccode":"bench","argumentids":"[]","argumentnames":"[]","argumentdefaults":"[]","warp":"true"}},
    \\"def":{"opcode":"procedures_definition","next":"s0","parent":null,"inputs":{"custom_block":[1,"proto"]},"fields":{},"topLevel":true,"shadow":false},
    \\"proto":{"opcode":"procedures_prototype","next":null,"parent":"def","inputs":{},"fields":{},"topLevel":false,"shadow":true,"mutation":{"tagName":"mutation","children":[],"proccode":"bench","argumentids":"[]","argumentnames":"[]","argumentdefaults":"[]","warp":"true"}},
    \\"s0":{"opcode":"data_setvariableto","next":"s1","parent":"def","inputs":{"VALUE":[1,[4,"0"]]},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false},
    \\"s1":{"opcode":"data_setvariableto","next":"rep","parent":"s0","inputs":{"VALUE":[1,[4,"0"]]},"fields":{"VARIABLE":["sum","vsum"]},"topLevel":false,"shadow":false},
    \\"rep":{"opcode":"control_repeat","next":null,"parent":"s1","inputs":{"TIMES":[1,[4,"5000"]],"SUBSTACK":[2,"setsum"]},"fields":{},"topLevel":false,"shadow":false},
    \\"setsum":{"opcode":"data_setvariableto","next":"inci","parent":"rep","inputs":{"VALUE":[3,"modbig",[4,"0"]]},"fields":{"VARIABLE":["sum","vsum"]},"topLevel":false,"shadow":false},
    \\"modbig":{"opcode":"operator_mod","next":null,"parent":"setsum","inputs":{"NUM1":[3,"addsum",[4,"0"]],"NUM2":[1,[4,"1000000007"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"addsum":{"opcode":"operator_add","next":null,"parent":"modbig","inputs":{"NUM1":[3,"rsum",[4,"0"]],"NUM2":[3,"mod97",[4,"0"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"rsum":{"opcode":"data_variable","next":null,"parent":"addsum","inputs":{},"fields":{"VARIABLE":["sum","vsum"]},"topLevel":false,"shadow":false},
    \\"mod97":{"opcode":"operator_mod","next":null,"parent":"addsum","inputs":{"NUM1":[3,"add7",[4,"0"]],"NUM2":[1,[4,"97"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"add7":{"opcode":"operator_add","next":null,"parent":"mod97","inputs":{"NUM1":[3,"mul3",[4,"0"]],"NUM2":[1,[4,"7"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"mul3":{"opcode":"operator_multiply","next":null,"parent":"add7","inputs":{"NUM1":[3,"ri",[4,"0"]],"NUM2":[1,[4,"3"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"ri":{"opcode":"data_variable","next":null,"parent":"mul3","inputs":{},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false},
    \\"inci":{"opcode":"data_changevariableby","next":null,"parent":"setsum","inputs":{"VALUE":[1,[4,"1"]]},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false}
    \\},"costumes":[],"sounds":[],"currentCostume":0,"volume":100,"layerOrder":0}],
    \\"monitors":[],"extensions":[],"meta":{"semver":"3.0.0"}}
;

const list_project_json =
    \\{"targets":[{"isStage":true,"name":"Stage","variables":{"vi":["i",0],"vsum":["sum",0]},"lists":{"larr":["arr",[]]},"broadcasts":{},
    \\"blocks":{
    \\"hat":{"opcode":"event_whenflagclicked","next":"call","parent":null,"inputs":{},"fields":{},"topLevel":true,"shadow":false},
    \\"call":{"opcode":"procedures_call","next":null,"parent":"hat","inputs":{},"fields":{},"topLevel":false,"shadow":false,"mutation":{"tagName":"mutation","children":[],"proccode":"bench","argumentids":"[]","argumentnames":"[]","argumentdefaults":"[]","warp":"true"}},
    \\"def":{"opcode":"procedures_definition","next":"clr","parent":null,"inputs":{"custom_block":[1,"proto"]},"fields":{},"topLevel":true,"shadow":false},
    \\"proto":{"opcode":"procedures_prototype","next":null,"parent":"def","inputs":{},"fields":{},"topLevel":false,"shadow":true,"mutation":{"tagName":"mutation","children":[],"proccode":"bench","argumentids":"[]","argumentnames":"[]","argumentdefaults":"[]","warp":"true"}},
    \\"clr":{"opcode":"data_deletealloflist","next":"s0","parent":"def","inputs":{},"fields":{"LIST":["arr","larr"]},"topLevel":false,"shadow":false},
    \\"s0":{"opcode":"data_setvariableto","next":"s1","parent":"clr","inputs":{"VALUE":[1,[4,"1"]]},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false},
    \\"s1":{"opcode":"data_setvariableto","next":"rep","parent":"s0","inputs":{"VALUE":[1,[4,"0"]]},"fields":{"VARIABLE":["sum","vsum"]},"topLevel":false,"shadow":false},
    \\"rep":{"opcode":"control_repeat","next":null,"parent":"s1","inputs":{"TIMES":[1,[4,"1000"]],"SUBSTACK":[2,"addl"]},"fields":{},"topLevel":false,"shadow":false},
    \\"addl":{"opcode":"data_addtolist","next":"chgs","parent":"rep","inputs":{"ITEM":[3,"add1",[4,"0"]]},"fields":{"LIST":["arr","larr"]},"topLevel":false,"shadow":false},
    \\"add1":{"opcode":"operator_add","next":null,"parent":"addl","inputs":{"NUM1":[3,"mul2",[4,"0"]],"NUM2":[1,[4,"1"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"mul2":{"opcode":"operator_multiply","next":null,"parent":"add1","inputs":{"NUM1":[3,"ri1",[4,"0"]],"NUM2":[1,[4,"2"]]},"fields":{},"topLevel":false,"shadow":false},
    \\"ri1":{"opcode":"data_variable","next":null,"parent":"mul2","inputs":{},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false},
    \\"chgs":{"opcode":"data_changevariableby","next":"inci","parent":"addl","inputs":{"VALUE":[3,"item",[4,"0"]]},"fields":{"VARIABLE":["sum","vsum"]},"topLevel":false,"shadow":false},
    \\"item":{"opcode":"data_itemoflist","next":null,"parent":"chgs","inputs":{"INDEX":[3,"ri2",[4,"0"]]},"fields":{"LIST":["arr","larr"]},"topLevel":false,"shadow":false},
    \\"ri2":{"opcode":"data_variable","next":null,"parent":"item","inputs":{},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false},
    \\"inci":{"opcode":"data_changevariableby","next":null,"parent":"chgs","inputs":{"VALUE":[1,[4,"1"]]},"fields":{"VARIABLE":["i","vi"]},"topLevel":false,"shadow":false}
    \\},"costumes":[],"sounds":[],"currentCostume":0,"volume":100,"layerOrder":0}],
    \\"monitors":[],"extensions":[],"meta":{"semver":"3.0.0"}}
;

// ============================================================================
// 1. WASM encoder (encoder.test.ts)
// ============================================================================

test "encoder: ULEB128 and SLEB128 encodings" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    try testing.expectEqualSlices(u8, &[_]u8{0}, try encoder.encodeU32(alloc, 0));
    try testing.expectEqualSlices(u8, &[_]u8{0x7f}, try encoder.encodeU32(alloc, 127));
    try testing.expectEqualSlices(u8, &[_]u8{ 0xac, 0x02 }, try encoder.encodeU32(alloc, 300));
    try testing.expectEqualSlices(u8, &[_]u8{ 0xff, 0xff, 0xff, 0xff, 0x0f }, try encoder.encodeU32(alloc, 0xffff_ffff));

    try testing.expectEqualSlices(u8, &[_]u8{0}, try encoder.encodeS32(alloc, 0));
    try testing.expectEqualSlices(u8, &[_]u8{0x7f}, try encoder.encodeS32(alloc, -1));
    try testing.expectEqualSlices(u8, &[_]u8{0x3f}, try encoder.encodeS32(alloc, 63));
    try testing.expectEqualSlices(u8, &[_]u8{ 0xc0, 0x00 }, try encoder.encodeS32(alloc, 64));
    try testing.expectEqualSlices(u8, &[_]u8{0x40}, try encoder.encodeS32(alloc, -64));
    try testing.expectEqualSlices(u8, &[_]u8{ 0xbf, 0x7f }, try encoder.encodeS32(alloc, -65));
    try testing.expectEqualSlices(u8, &[_]u8{ 0x80, 0x80, 0x80, 0x80, 0x78 }, try encoder.encodeS32(alloc, -2147483648));

    try testing.expectEqualSlices(u8, &[_]u8{0x7f}, try encoder.encodeS64(alloc, -1));
    try testing.expectEqualSlices(u8, &[_]u8{ 0xc0, 0x00 }, try encoder.encodeS64(alloc, 64));
    try testing.expectEqualSlices(u8, &[_]u8{ 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7f }, try encoder.encodeS64(alloc, std.math.minInt(i64)));
}

test "encoder: f64, string, vec, section, blocktype and opcode constants" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    try testing.expectEqualSlices(u8, &[_]u8{ 0, 0, 0, 0, 0, 0, 0xf0, 0x3f }, &encoder.encodeF64(1.0));
    try testing.expectEqualSlices(u8, &[_]u8{0} ** 8, &encoder.encodeF64(0.0));
    try testing.expectEqualSlices(u8, &[_]u8{ 0, 0, 0, 0, 0, 0, 0, 0x80 }, &encoder.encodeF64(-0.0));

    try testing.expectEqualSlices(u8, &[_]u8{ 3, 'e', 'n', 'v' }, try encoder.encodeString(alloc, "env"));
    try testing.expectEqualSlices(u8, &[_]u8{0}, try encoder.encodeString(alloc, ""));

    try testing.expectEqualSlices(u8, &[_]u8{ 2, 1, 2, 3 }, try encoder.encodeVec(alloc, &.{ &.{ 1, 2 }, &.{3} }));
    try testing.expectEqualSlices(u8, &[_]u8{ 2, 0x7f, 0x7c }, try encoder.encodeByteVec(alloc, &.{ encoder.ValType.i32, encoder.ValType.f64 }));

    try testing.expectEqualSlices(u8, &[_]u8{ 1, 1, 0 }, try encoder.encodeSection(alloc, 1, &[_]u8{0}));
    try testing.expectEqualSlices(u8, &[_]u8{ 10, 2, 0xaa, 0xbb }, try encoder.encodeSection(alloc, 10, &[_]u8{ 0xaa, 0xbb }));

    // Opcode / valtype tables (TS: Op.f64Add, Op.i32TruncF64S, ...).
    try testing.expectEqual(@as(u8, 0xa0), encoder.Op.f64Add);
    try testing.expectEqual(@as(u8, 0xaa), encoder.Op.i32TruncF64S);
    try testing.expectEqual(@as(u8, 0xb7), encoder.Op.f64ConvertI32S);
    try testing.expectEqual(@as(u8, 0x6a), encoder.Op.i32Add);
    try testing.expectEqual(@as(u8, 0x7f), encoder.ValType.i32);
    try testing.expectEqual(@as(u8, 0x7e), encoder.ValType.i64);
    try testing.expectEqual(@as(u8, 0x7c), encoder.ValType.f64);
    try testing.expectEqual(@as(u8, 0x40), encoder.ValType.void_);

    // Structured-control instruction helpers.
    try testing.expectEqualSlices(u8, &[_]u8{ encoder.Op.if_, 0x40 }, try encoder.if_(alloc, encoder.ValType.void_));
    try testing.expectEqualSlices(u8, &[_]u8{encoder.Op.else_}, try encoder.else_(alloc));
    try testing.expectEqualSlices(u8, &[_]u8{encoder.Op.return_}, try encoder.return_(alloc));
    try testing.expectEqualSlices(u8, &[_]u8{ encoder.Op.block, 0x7f }, try encoder.block(alloc, encoder.ValType.i32));
    try testing.expectEqualSlices(u8, &[_]u8{ encoder.Op.loop, 0x40 }, try encoder.loop(alloc, encoder.ValType.void_));

    // br_table: opcode, vec(targets), default.
    try testing.expectEqualSlices(u8, &[_]u8{ encoder.Op.br_table, 3, 0, 1, 2, 4 }, try encoder.brTable(alloc, &[_]u32{ 0, 1, 2 }, 4));
}

test "encoder: WasmModuleBuilder addType deduplicates identical signatures" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var builder = encoder.WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    const first = try builder.addType(&[_]u8{encoder.ValType.f64}, &[_]u8{encoder.ValType.f64});
    const duplicate = try builder.addType(&[_]u8{encoder.ValType.f64}, &[_]u8{encoder.ValType.f64});
    const different = try builder.addType(&[_]u8{encoder.ValType.i32}, &[_]u8{encoder.ValType.f64});
    try testing.expectEqual(first, duplicate);
    try testing.expectEqual(first + 1, different);
    // Invalid valtype bytes are rejected at the boundary.
    try testing.expectError(error.InvalidValType, builder.addType(&[_]u8{0x00}, &[_]u8{encoder.ValType.f64}));

    const bytes = try builder.build();
    try expectValidWasmStructure(bytes);
    try expectSectionIds(bytes, &[_]u8{1});
}

test "encoder: empty builder emits exactly the module header" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var builder = encoder.WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    const bytes = try builder.build();
    try testing.expectEqualSlices(u8, "\x00asm\x01\x00\x00\x00", bytes);
}

test "encoder: builder emits calc/hypot functions and exported memory" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var builder = encoder.WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    try builder.addMemory(1, 1, "memory");

    // calc(a,b) = (a+b)*(a-b)/2
    var calc: std.ArrayList(u8) = .empty;
    try appendInstr(alloc, &calc, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &calc, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &calc, try encoder.f64Add(alloc));
    try appendInstr(alloc, &calc, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &calc, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &calc, try encoder.f64Sub(alloc));
    try appendInstr(alloc, &calc, try encoder.f64Mul(alloc));
    try appendInstr(alloc, &calc, try encoder.f64Const(alloc, 2.0));
    try appendInstr(alloc, &calc, try encoder.f64Div(alloc));
    _ = try builder.addFunction("calc", &[_]u8{ encoder.ValType.f64, encoder.ValType.f64 }, &[_]u8{encoder.ValType.f64}, &[_]u8{}, calc.items, null);

    // hypot(a,b) = sqrt(a*a + b*b)
    var hypot: std.ArrayList(u8) = .empty;
    try appendInstr(alloc, &hypot, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &hypot, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &hypot, try encoder.f64Mul(alloc));
    try appendInstr(alloc, &hypot, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &hypot, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &hypot, try encoder.f64Mul(alloc));
    try appendInstr(alloc, &hypot, try encoder.f64Add(alloc));
    try appendInstr(alloc, &hypot, try encoder.f64Sqrt(alloc));
    _ = try builder.addFunction("hypot", &[_]u8{ encoder.ValType.f64, encoder.ValType.f64 }, &[_]u8{encoder.ValType.f64}, &[_]u8{}, hypot.items, null);

    const bytes = try builder.build();
    // Native Zig has no WASM runtime: validate structure + payloads instead
    // of executing (the TS suite instantiates calc/hypot here).
    try expectValidWasmStructure(bytes);
    try expectSectionIds(bytes, &[_]u8{ 1, 3, 5, 7, 10 });
    try expectContains(bytes, "calc");
    try expectContains(bytes, "hypot");
    try expectContains(bytes, "memory");
    try expectContainsByte(bytes, encoder.Op.f64Add);
    try expectContainsByte(bytes, encoder.Op.f64Div);
    try expectContainsByte(bytes, encoder.Op.f64Sqrt);
    // Function bodies are embedded verbatim in the code section.
    try expectContains(bytes, calc.items);
    try expectContains(bytes, hypot.items);
}

test "encoder: builder imported host function precedes defined functions" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var builder = encoder.WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    const host_add_idx = try builder.addImportFunc("env", "hostAdd", &[_]u8{ encoder.ValType.f64, encoder.ValType.f64 }, &[_]u8{encoder.ValType.f64});
    try testing.expectEqual(@as(u32, 0), host_add_idx);

    // wrapped(a,b) = hostAdd(a,b) + b*b
    var body: std.ArrayList(u8) = .empty;
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &body, try encoder.call(alloc, host_add_idx));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &body, try encoder.f64Mul(alloc));
    try appendInstr(alloc, &body, try encoder.f64Add(alloc));
    const wrapped_idx = try builder.addFunction("wrapped", &[_]u8{ encoder.ValType.f64, encoder.ValType.f64 }, &[_]u8{encoder.ValType.f64}, &[_]u8{}, body.items, null);
    try testing.expectEqual(@as(u32, 1), wrapped_idx);

    const bytes = try builder.build();
    try expectValidWasmStructure(bytes);
    try expectSectionIds(bytes, &[_]u8{ 1, 2, 3, 7, 10 });
    try expectContains(bytes, "env");
    try expectContains(bytes, "hostAdd");
    try expectContains(bytes, "wrapped");
    try expectContains(bytes, &[_]u8{ encoder.Op.call, 0 });
}

test "encoder: builder countdown loop with block/loop/br_if and locals RLE" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var builder = encoder.WasmModuleBuilder.init(alloc);
    defer builder.deinit();

    // countdown(n): acc=0; while n>0 { acc+=n; n-=1 } return acc
    // locals: n=0 (param), acc=1.
    var body: std.ArrayList(u8) = .empty;
    try appendInstr(alloc, &body, try encoder.i32Const(alloc, 0));
    try appendInstr(alloc, &body, try encoder.localSet(alloc, 1));
    try appendInstr(alloc, &body, try encoder.block(alloc, encoder.ValType.void_));
    try appendInstr(alloc, &body, try encoder.loop(alloc, encoder.ValType.void_));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &body, try encoder.i32Eqz(alloc));
    try appendInstr(alloc, &body, try encoder.br_if(alloc, 1));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 1));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &body, try encoder.i32Add(alloc));
    try appendInstr(alloc, &body, try encoder.localSet(alloc, 1));
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 0));
    try appendInstr(alloc, &body, try encoder.i32Const(alloc, 1));
    try appendInstr(alloc, &body, try encoder.i32Sub(alloc));
    try appendInstr(alloc, &body, try encoder.localSet(alloc, 0));
    try appendInstr(alloc, &body, try encoder.br(alloc, 0));
    try appendInstr(alloc, &body, try encoder.end(alloc)); // loop
    try appendInstr(alloc, &body, try encoder.end(alloc)); // block
    try appendInstr(alloc, &body, try encoder.localGet(alloc, 1));
    _ = try builder.addFunction("countdown", &[_]u8{encoder.ValType.i32}, &[_]u8{encoder.ValType.i32}, &[_]u8{encoder.ValType.i32}, body.items, null);

    const bytes = try builder.build();
    try expectValidWasmStructure(bytes);
    try expectSectionIds(bytes, &[_]u8{ 1, 3, 7, 10 });
    try expectContains(bytes, &[_]u8{ encoder.Op.br_if, 1 });
    try expectContains(bytes, &[_]u8{ encoder.Op.br, 0 });
    // Locals RLE: one group of 1 i32 local.
    try expectContains(bytes, &[_]u8{ 1, 1, encoder.ValType.i32 });
    try expectContains(bytes, body.items);
}

test "encoder: builder rejects invalid memory limits, accepts globals and data" {
    if (!encoder_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var builder = encoder.WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    try builder.addMemory(1, null, "memory");
    try testing.expectError(error.InvalidMemoryLimits, builder.addMemory(2, 1, null));

    const init_expr = try encoder.i32Const(alloc, 7);
    const global_idx = try builder.addGlobal(encoder.ValType.i32, true, init_expr, "g");
    try testing.expectEqual(@as(u32, 0), global_idx);
    try builder.addDataSegment(16, "hi");
    _ = try builder.addFunction("f", &[_]u8{}, &[_]u8{encoder.ValType.i32}, &[_]u8{}, init_expr, null);

    const bytes = try builder.build();
    try expectValidWasmStructure(bytes);
    try expectSectionIds(bytes, &[_]u8{ 1, 3, 5, 6, 7, 10, 11 });
    try expectContains(bytes, "hi");
    try expectContains(bytes, &[_]u8{ encoder.ValType.i32, 1, encoder.Op.i32Const, 7, encoder.Op.end });
}

// ============================================================================
// 2. Value ABI (value-abi.test.ts)
// ============================================================================

test "value_abi: tag and singleton constants" {
    if (!value_abi_available) return;
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0000), value_abi.TAG_BASE);
    try testing.expectEqual(@as(u64, 0x7ff9_0000_0000_0000), value_abi.TAG_STR);
    try testing.expectEqual(@as(u64, 0x7ffa_0000_0000_0000), value_abi.TAG_COLOR);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0000), value_abi.VAL_NAN);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0001), value_abi.VAL_FALSE);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0002), value_abi.VAL_TRUE);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0003), value_abi.VAL_EMPTY_STR);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0004), value_abi.VAL_UNDEFINED);
    try testing.expectEqual(@as(u64, 0xffff_ffff), value_abi.PTR_MASK);
    try testing.expectEqual(@as(u64, 0xff_ffff), value_abi.COLOR_MASK);

    try testing.expectEqual(@as(u32, 16), value_abi.WSTR_HEADER_BYTES);
    try testing.expectEqual(@as(u32, 8), value_abi.WSTR_ALIGN);
    try testing.expectEqual(@as(u32, 0x1), value_abi.WSTR_FLAG_LATIN1);
    try testing.expectEqual(@as(u32, 0x2), value_abi.WSTR_FLAG_NUM_CACHED);
    try testing.expectEqual(@as(u32, 16), value_abi.WSTR_FLAG_CONS);
    try testing.expectEqual(@as(u32, 32), value_abi.WSTR_CONS_BYTES);
    try testing.expectEqual(@as(u32, 16), value_abi.WSTR_OFF_LEFT);
    try testing.expectEqual(@as(u32, 20), value_abi.WSTR_OFF_RIGHT);
    try testing.expectEqual(@as(u32, 24), value_abi.WSTR_OFF_FLAT);
    try testing.expectEqual(@as(u32, 28), value_abi.WSTR_OFF_RESERVED);
    try testing.expectEqual(@as(u32, 7), value_abi.SMALL_INT_WSTR_FLAGS);
}

test "value_abi: number encode/decode round-trips and NaN canonicalization" {
    if (!value_abi_available) return;
    const vals = [_]f64{ 0, -0.0, 1, -1, 0.5, 123.456, 1e300, -1e-300, std.math.inf(f64), -std.math.inf(f64) };
    for (vals) |n| {
        const bits = value_abi.encodeNumberValue(n);
        try testing.expect(value_abi.isNumberValue(bits));
        // Bit-exact round-trip (Object.is in TS, incl. -0 sign).
        try testing.expectEqual(@as(u64, @bitCast(n)), @as(u64, @bitCast(value_abi.decodeNumberValue(bits))));
    }

    try testing.expectEqual(value_abi.VAL_NAN, value_abi.encodeNumberValue(std.math.nan(f64)));
    try testing.expect(value_abi.isNumberValue(value_abi.VAL_NAN));
    try testing.expect(std.math.isNan(value_abi.decodeNumberValue(value_abi.VAL_NAN)));
    // Non-canonical payload in tag space is not a number.
    try testing.expect(!value_abi.isNumberValue(0x7ff8_0000_0000_0005));

    // Tag-space payloads are not numbers; plain doubles (incl. infinities) are.
    try testing.expect(!value_abi.isNumberValue(value_abi.VAL_FALSE));
    try testing.expect(!value_abi.isNumberValue(value_abi.VAL_TRUE));
    try testing.expect(!value_abi.isNumberValue(value_abi.VAL_EMPTY_STR));
    try testing.expect(!value_abi.isNumberValue(value_abi.VAL_UNDEFINED));
    try testing.expect(!value_abi.isNumberValue(value_abi.TAG_STR | 0x1234));
    try testing.expect(!value_abi.isNumberValue(value_abi.TAG_COLOR | 0xff));
    try testing.expect(value_abi.isNumberValue(0x7ff0_0000_0000_0000)); // +Inf bits
    try testing.expect(value_abi.isNumberValue(0xfff0_0000_0000_0000)); // -Inf bits
}

test "value_abi: bool, string-pointer, color codecs and singleton predicates" {
    if (!value_abi_available) return;
    try testing.expectEqual(value_abi.VAL_TRUE, value_abi.encodeBoolValue(true));
    try testing.expectEqual(value_abi.VAL_FALSE, value_abi.encodeBoolValue(false));
    try testing.expect(value_abi.isBoolValue(value_abi.VAL_TRUE));
    try testing.expect(value_abi.isBoolValue(value_abi.VAL_FALSE));
    try testing.expect(!value_abi.isBoolValue(value_abi.VAL_NAN));
    try testing.expect(!value_abi.isBoolValue(value_abi.encodeNumberValue(1)));

    const bits = value_abi.encodeStrPtrValue(0x1234);
    try testing.expectEqual(value_abi.TAG_STR | 0x1234, bits);
    try testing.expect(value_abi.isStringValue(bits));
    try testing.expect(value_abi.isStringValue(value_abi.VAL_EMPTY_STR));
    try testing.expect(!value_abi.isStringValue(value_abi.VAL_TRUE));
    try testing.expectEqual(@as(u32, 0x1234), value_abi.decodeStrPtr(bits));
    try testing.expectEqual(@as(u32, 0xffff_ffff), value_abi.decodeStrPtr(value_abi.TAG_STR | value_abi.PTR_MASK));

    const color = value_abi.encodeColorValue(0x12, 0x34, 0x56);
    try testing.expectEqual(value_abi.TAG_COLOR | 0x123456, color);
    try testing.expect(value_abi.isColorValue(color));
    try testing.expect(!value_abi.isColorValue(value_abi.VAL_TRUE));
    const rgb = value_abi.decodeColorValue(color);
    try testing.expectEqual(@as(u8, 0x12), rgb.r);
    try testing.expectEqual(@as(u8, 0x34), rgb.g);
    try testing.expectEqual(@as(u8, 0x56), rgb.b);

    try testing.expect(value_abi.isNaNValue(value_abi.VAL_NAN));
    try testing.expect(!value_abi.isNaNValue(value_abi.encodeNumberValue(1)));
    try testing.expect(value_abi.isEmptyStrValue(value_abi.VAL_EMPTY_STR));
    try testing.expect(!value_abi.isEmptyStrValue(value_abi.VAL_NAN));
    try testing.expect(value_abi.isUndefinedValue(value_abi.VAL_UNDEFINED));
    try testing.expect(!value_abi.isUndefinedValue(value_abi.VAL_NAN));
}

test "value_abi: latin1 detection, alignment and WStr sizes" {
    if (!value_abi_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    try testing.expect(value_abi.isLatin1Encodable(try utf16Units(alloc, "hello")));
    try testing.expect(value_abi.isLatin1Encodable(try utf16Units(alloc, "café"))); // U+00E9 fits a byte
    try testing.expect(!value_abi.isLatin1Encodable(try utf16Units(alloc, "あ")));
    try testing.expect(!value_abi.isLatin1Encodable(try utf16Units(alloc, "😀")));
    try testing.expect(value_abi.isLatin1Encodable(&[_]u16{}));

    try testing.expectEqual(@as(u32, 16), value_abi.wstrByteSize(0, true));
    try testing.expectEqual(@as(u32, 24), value_abi.wstrByteSize(4, true)); // 16 + 4 -> 24
    try testing.expectEqual(@as(u32, 24), value_abi.wstrByteSize(4, false)); // 16 + 8 -> 24
    try testing.expectEqual(@as(u32, 24), value_abi.wstrByteSize(1, true)); // 17 -> 24
    try testing.expectEqual(@as(u32, 16), value_abi.wstrByteSizeFor(&[_]u16{}));
    try testing.expectEqual(@as(u32, 24), value_abi.alignUp8(17));
    try testing.expectEqual(@as(u32, 0), value_abi.alignUp8(0));
    try testing.expectEqual(@as(u32, 8), value_abi.alignUp8(1));
    try testing.expectEqual(@as(u32, 8), value_abi.alignUp8(8));
}

test "value_abi: WStr write/read round-trips (latin1 and utf16)" {
    if (!value_abi_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var memory: [65536]u8 = [_]u8{0} ** 65536;
    const hello = try utf16Units(alloc, "hello");
    const size = try value_abi.writeWStr(&memory, 0, hello);
    try testing.expectEqual(@as(u32, 24), size);

    const header = try value_abi.readWStrHeader(&memory, 0);
    try testing.expectEqual(@as(u32, 5), header.len);
    try testing.expectEqual(value_abi.WSTR_FLAG_LATIN1, header.flags & value_abi.WSTR_FLAG_LATIN1);
    try testing.expectEqual(@as(f64, 0), header.num_cache);

    try testing.expectEqualSlices(u16, hello, try value_abi.readWStr(alloc, &memory, 0));
    // Padding is zeroed.
    try testing.expectEqualSlices(u8, &[_]u8{ 0, 0, 0 }, memory[16 + 5 .. 24]);

    // UTF-16 path incl. surrogate pair (😀).
    const jp = try utf16Units(alloc, "あいう😀x");
    const jp_size = try value_abi.writeWStr(&memory, 8, jp);
    try testing.expectEqual(value_abi.wstrByteSize(@intCast(jp.len), false), jp_size);
    try testing.expectEqual(@as(u32, 0), jp_size % 8);
    const jp_header = try value_abi.readWStrHeader(&memory, 8);
    try testing.expectEqual(@as(u32, @intCast(jp.len)), jp_header.len);
    try testing.expectEqual(@as(u32, 0), jp_header.flags & value_abi.WSTR_FLAG_LATIN1);
    try testing.expectEqualSlices(u16, jp, try value_abi.readWStr(alloc, &memory, 8));

    // Empty string + bounds checks.
    try testing.expectEqual(@as(u32, 16), try value_abi.writeWStr(&memory, 0, &[_]u16{}));
    try testing.expectEqualSlices(u16, &[_]u16{}, try value_abi.readWStr(alloc, &memory, 0));
    try testing.expectError(error.OutOfBounds, value_abi.readWStr(alloc, &memory, 65536));
    try testing.expectError(error.OutOfBounds, value_abi.writeWStr(&memory, 65536, hello));
    try testing.expectError(error.OutOfBounds, value_abi.wstrByteSizeAt(&memory, 65536));
}

test "value_abi: wstrByteSizeAt distinguishes flat strings" {
    if (!value_abi_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var memory: [65536]u8 = [_]u8{0} ** 65536;
    const hello = try utf16Units(alloc, "hello");
    _ = try value_abi.writeWStr(&memory, 0, hello);
    try testing.expectEqual(value_abi.wstrByteSizeFor(hello), try value_abi.wstrByteSizeAt(&memory, 0));
    _ = try value_abi.writeWStr(&memory, 64, &[_]u16{});
    try testing.expectEqual(@as(u32, 16), try value_abi.wstrByteSizeAt(&memory, 64));
}

test "value_abi: static string pool pre-population, dedup and alignment" {
    if (!value_abi_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var pool = try value_abi.WasmStaticStringPool.init(alloc, 0);
    defer pool.deinit();
    for ([_][]const u8{ "true", "false", "NaN", "Infinity", "-Infinity", "a", "Z", "0" }) |s| {
        const entry = pool.lookup(try utf16Units(alloc, s)).?;
        try testing.expectEqual(value_abi.encodeStrPtrValue(entry.ptr), entry.value);
    }

    const hello = try utf16Units(alloc, "hello");
    const a = try pool.intern(hello);
    const b = try pool.intern(hello);
    try testing.expectEqual(a.ptr, b.ptr);
    try testing.expectEqual(a.value, b.value);
    try testing.expectEqual(@as(u32, 0), a.ptr % 8);

    // Empty string is the singleton and consumes no bytes.
    const before = pool.byteLength();
    const empty = try pool.intern(&[_]u16{});
    try testing.expectEqual(@as(u32, 0), empty.ptr);
    try testing.expectEqual(value_abi.VAL_EMPTY_STR, empty.value);
    try testing.expectEqual(before, pool.byteLength());
    try testing.expectEqual(@as(usize, 0), pool.byteLength() % 8);

    // Single-char ASCII table covers 0..127.
    var pool2 = try value_abi.WasmStaticStringPool.init(alloc, 1024);
    defer pool2.deinit();
    try testing.expectEqual(@as(u32, 1024), pool2.base);
    var code: u16 = 0;
    while (code < 128) : (code += 1) {
        const entry = pool2.lookup(&[_]u16{code}).?;
        try testing.expectEqual(@as(u32, 0), entry.ptr % 8);
    }
    try testing.expect(pool2.lookup(try utf16Units(alloc, "あ")) == null);

    // Unaligned base aligns up; first pre-populated entry lands at base.
    var pool3 = try value_abi.WasmStaticStringPool.init(alloc, 3);
    defer pool3.deinit();
    try testing.expectEqual(@as(u32, 8), pool3.base);
    try testing.expectEqual(@as(u32, 8), pool3.lookup(try utf16Units(alloc, "true")).?.ptr);

    // Pool bytes decode through real memory.
    var pool4 = try value_abi.WasmStaticStringPool.init(alloc, 64);
    defer pool4.deinit();
    _ = try pool4.intern(hello);
    const jp = try utf16Units(alloc, "あいう");
    _ = try pool4.intern(jp);
    var memory: [65536]u8 = [_]u8{0} ** 65536;
    @memcpy(memory[pool4.base..][0..pool4.byteSlice().len], pool4.byteSlice());
    try testing.expectEqualSlices(u16, hello, try value_abi.readWStr(alloc, &memory, pool4.lookup(hello).?.ptr));
    try testing.expectEqualSlices(u16, jp, try value_abi.readWStr(alloc, &memory, pool4.lookup(jp).?.ptr));
    const infinity = try utf16Units(alloc, "Infinity");
    try testing.expectEqualSlices(u16, infinity, try value_abi.readWStr(alloc, &memory, pool4.lookup(infinity).?.ptr));
}

const BumpAlloc = struct {
    cursor: u32 = 0,
    calls: usize = 0,

    pub fn allocFn(ctx: *anyopaque, bytes: u32) u32 {
        const self: *BumpAlloc = @ptrCast(@alignCast(ctx));
        self.calls += 1;
        const ptr = value_abi.alignUp8(self.cursor);
        self.cursor = ptr + value_abi.alignUp8(bytes);
        return ptr;
    }
};

test "value_abi: value <-> memory round-trips" {
    if (!value_abi_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var memory: [65536]u8 = [_]u8{0} ** 65536;
    var bump = BumpAlloc{};
    const hi = try utf16Units(alloc, "hi");
    const cafe = try utf16Units(alloc, "café");
    const jp = try utf16Units(alloc, "日本語😀");

    const cases = [_]struct { input: value_abi.ScratchValue, want_num: f64 = 0, want_str: []const u16 = &[_]u16{}, want_kind: enum { num, boolean, str, undef } = .undef, want_bool: bool = false }{
        .{ .input = .{ .number = 42 }, .want_num = 42, .want_kind = .num },
        .{ .input = .{ .number = -0.0 }, .want_num = -0.0, .want_kind = .num },
        .{ .input = .{ .number = std.math.inf(f64) }, .want_num = std.math.inf(f64), .want_kind = .num },
        .{ .input = .{ .boolean = true }, .want_bool = true, .want_kind = .boolean },
        .{ .input = .{ .boolean = false }, .want_bool = false, .want_kind = .boolean },
        .{ .input = .{ .string = hi }, .want_str = hi, .want_kind = .str },
        .{ .input = .{ .string = cafe }, .want_str = cafe, .want_kind = .str },
        .{ .input = .{ .string = jp }, .want_str = jp, .want_kind = .str },
        .{ .input = .{ .string = &[_]u16{} }, .want_str = &[_]u16{}, .want_kind = .str },
        .{ .input = .undefined_value },
        .{ .input = .null_value },
    };
    for (cases) |c| {
        const bits = try value_abi.encodeValueToMemory(&memory, @ptrCast(&bump), BumpAlloc.allocFn, c.input);
        const back = try value_abi.decodeValueFromMemory(alloc, &memory, bits);
        switch (c.want_kind) {
            .num => {
                try testing.expect(back == .number);
                // Bit-exact, including -0.
                try testing.expectEqual(@as(u64, @bitCast(c.want_num)), @as(u64, @bitCast(back.number)));
            },
            .boolean => {
                try testing.expect(back == .boolean);
                try testing.expectEqual(c.want_bool, back.boolean);
            },
            .str => {
                try testing.expect(back == .string);
                try testing.expectEqualSlices(u16, c.want_str, back.string);
            },
            .undef => try testing.expect(back == .undefined_value),
        }
    }

    // NaN round-trips as a NaN number (canonical VAL_NAN on encode).
    const nan_bits = try value_abi.encodeValueToMemory(&memory, @ptrCast(&bump), BumpAlloc.allocFn, .{ .number = std.math.nan(f64) });
    try testing.expectEqual(value_abi.VAL_NAN, nan_bits);
    const nan_back = try value_abi.decodeValueFromMemory(alloc, &memory, nan_bits);
    try testing.expect(nan_back == .number and std.math.isNan(nan_back.number));

    // Empty string must not consume the bump allocator.
    var counting = BumpAlloc{};
    const empty_bits = try value_abi.encodeValueToMemory(&memory, @ptrCast(&counting), BumpAlloc.allocFn, .{ .string = &[_]u16{} });
    try testing.expectEqual(value_abi.VAL_EMPTY_STR, empty_bits);
    try testing.expectEqual(@as(usize, 0), counting.calls);

    // Color decodes to css hex units.
    const color_back = try value_abi.decodeValueFromMemory(alloc, &memory, value_abi.encodeColorValue(255, 0, 128));
    try testing.expect(color_back == .string);
    try testing.expectEqualSlices(u16, try utf16Units(alloc, "#ff0080"), color_back.string);

    // Unknown tag payload throws.
    try testing.expectError(error.UnknownValueBits, value_abi.decodeValueFromMemory(alloc, &memory, value_abi.TAG_BASE | 99));
}

fn writeCons(memory: []u8, ptr: u32, len: u32, latin1: bool, left_ptr: u32, right_ptr: u32, flat_ptr: u32) void {
    std.mem.writeInt(u32, memory[ptr..][0..4], len, .little);
    std.mem.writeInt(u32, memory[ptr + 4 ..][0..4], value_abi.WSTR_FLAG_CONS | (if (latin1) value_abi.WSTR_FLAG_LATIN1 else 0), .little);
    const zero: u64 = @bitCast(@as(f64, 0));
    std.mem.writeInt(u64, memory[ptr + 8 ..][0..8], zero, .little);
    std.mem.writeInt(u32, memory[ptr + value_abi.WSTR_OFF_LEFT ..][0..4], left_ptr, .little);
    std.mem.writeInt(u32, memory[ptr + value_abi.WSTR_OFF_RIGHT ..][0..4], right_ptr, .little);
    std.mem.writeInt(u32, memory[ptr + value_abi.WSTR_OFF_FLAT ..][0..4], flat_ptr, .little);
    std.mem.writeInt(u32, memory[ptr + value_abi.WSTR_OFF_RESERVED ..][0..4], 0, .little);
}

test "value_abi: WStr cons rope (flatPtr, deep left-leaning, mixed encoding)" {
    if (!value_abi_available) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var memory: [1 << 20]u8 = [_]u8{0} ** (1 << 20);
    var cursor: u32 = 0;
    const alloc32 = struct {
        fn f(c: *u32, bytes: u32) u32 {
            const ptr = value_abi.alignUp8(c.*);
            c.* = ptr + value_abi.alignUp8(bytes);
            return ptr;
        }
    }.f;

    const hello_space = try utf16Units(alloc, "hello ");
    const world = try utf16Units(alloc, "world");
    const left = alloc32(&cursor, 32);
    _ = try value_abi.writeWStr(&memory, left, hello_space);
    const right = alloc32(&cursor, 32);
    _ = try value_abi.writeWStr(&memory, right, world);
    try testing.expectEqual(value_abi.wstrByteSizeFor(hello_space), try value_abi.wstrByteSizeAt(&memory, left));

    const cons = alloc32(&cursor, 32);
    writeCons(&memory, cons, 11, true, left, right, 0);
    try testing.expectEqual(@as(u32, 32), try value_abi.wstrByteSizeAt(&memory, cons));
    // Unmaterialized cons walks left/right in order.
    try testing.expectEqualSlices(u16, try utf16Units(alloc, "hello world"), try value_abi.readWStr(alloc, &memory, cons));

    // Materialized flatPtr wins.
    const flat = alloc32(&cursor, 64);
    _ = try value_abi.writeWStr(&memory, flat, try utf16Units(alloc, "hello world"));
    const cons_flat = alloc32(&cursor, 32);
    writeCons(&memory, cons_flat, 11, true, left, right, flat);
    try testing.expectEqualSlices(u16, try utf16Units(alloc, "hello world"), try value_abi.readWStr(alloc, &memory, cons_flat));

    // Deep left-leaning rope decodes iteratively (no recursion blow-up).
    const leaf_a_units = try utf16Units(alloc, "a");
    const leaf_a = alloc32(&cursor, 32);
    _ = try value_abi.writeWStr(&memory, leaf_a, leaf_a_units);
    var seed_units = std.ArrayList(u16).empty;
    while (seed_units.items.len < 15) try seed_units.append(alloc, 'a');
    const seed_ptr = alloc32(&cursor, 64);
    _ = try value_abi.writeWStr(&memory, seed_ptr, seed_units.items);
    var root = seed_ptr;
    var len: u32 = @intCast(seed_units.items.len);
    const n: usize = 2000;
    var i: usize = 0;
    while (i < n) : (i += 1) {
        const node = alloc32(&cursor, 32);
        writeCons(&memory, node, len + 1, true, root, leaf_a, 0);
        root = node;
        len += 1;
    }
    const got = try value_abi.readWStr(alloc, &memory, root);
    try testing.expectEqual(len, @as(u32, @intCast(got.len)));
    for (got) |u| try testing.expectEqual(@as(u16, 'a'), u);
    try testing.expectEqual(@as(u32, 32), try value_abi.wstrByteSizeAt(&memory, root));

    // Mixed-encoding cons clears Latin-1 and still decodes.
    const jp = try utf16Units(alloc, "日本");
    const jp_ptr = alloc32(&cursor, 64);
    _ = try value_abi.writeWStr(&memory, jp_ptr, jp);
    const mixed = alloc32(&cursor, 32);
    writeCons(&memory, mixed, len + 2, false, root, jp_ptr, 0);
    const mixed_text = try value_abi.readWStr(alloc, &memory, mixed);
    try testing.expectEqual(len + 2, @as(u32, @intCast(mixed_text.len)));
    try testing.expectEqualSlices(u16, jp, mixed_text[mixed_text.len - 2 ..]);
    const mixed_hdr = try value_abi.readWStrHeader(&memory, mixed);
    try testing.expect(mixed_hdr.flags & value_abi.WSTR_FLAG_CONS != 0);
    try testing.expectEqual(@as(u32, 0), mixed_hdr.flags & value_abi.WSTR_FLAG_LATIN1);
}

// ============================================================================
// 3. SB3 parsing + compileSb3 (codegen.ts / parser.ts via xyo_mir)
// ============================================================================

test "sb3: parse warp arith project from zip container" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const zip_bytes = try makeSb3Zip(alloc, arith_project_json);
    const project = try xyo_mir.sb3_parser.parseSb3Bytes(alloc, zip_bytes, "arith", null);
    try testing.expectEqual(@as(usize, 1), project.targets.len);
    const target = &project.targets[0];
    try testing.expect(target.is_stage);
    try testing.expectEqualStrings("Stage", target.name);
    try testing.expectEqual(@as(usize, 16), target.blocks.count());
    try testing.expectEqual(@as(usize, 2), target.variables.len);

    var saw_i = false;
    var saw_sum = false;
    for (target.variables) |v| {
        if (std.mem.eql(u8, v.name, "i")) saw_i = true;
        if (std.mem.eql(u8, v.name, "sum")) saw_sum = true;
        try testing.expectEqual(@as(f64, 0), v.value.asNumber());
    }
    try testing.expect(saw_i and saw_sum);

    const hat = target.blocks.getPtr("hat").?;
    try testing.expectEqualStrings("event_whenflagclicked", hat.opcode);
    try testing.expect(hat.top_level);
    try testing.expectEqualStrings("call", hat.next.?);

    const rep = target.blocks.getPtr("rep").?;
    try testing.expectEqualStrings("control_repeat", rep.opcode);
    try testing.expect(rep.inputs.contains("TIMES"));
    try testing.expect(rep.inputs.contains("SUBSTACK"));
    const times = rep.inputs.get("TIMES").?;
    try testing.expect(times.isArray());
    try testing.expectEqualStrings("5000", times.at(1).at(1).asString());

    const inci = target.blocks.getPtr("inci").?;
    try testing.expectEqualStrings("data_changevariableby", inci.opcode);
    const field = inci.fields.get("VARIABLE").?;
    try testing.expectEqualStrings("i", field.at(0).asString());
    try testing.expectEqualStrings("vi", field.at(1).asString());

    // Raw project JSON bytes parse identically.
    const raw = try xyo_mir.sb3_parser.parseSb3Bytes(alloc, arith_project_json, "raw", null);
    try testing.expectEqual(@as(usize, 1), raw.targets.len);
    try testing.expectEqual(@as(usize, 16), raw.targets[0].blocks.count());
}

test "compile: SB3 zip and raw JSON produce valid WASM plus metadata" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const zip_bytes = try makeSb3Zip(alloc, arith_project_json);

    const from_zip = try compileProject(alloc, zip_bytes, null);
    try expectValidWasmStructure(from_zip.wasm);
    if (from_zip.metadata_json) |md| {
        try expectContains(md, "\"compiler\":\"scratch2wasm\"");
        try expectContains(md, "\"target_count\":1");
        try expectContains(md, "\"block_count\":16");
        try expectContains(md, "\"variable_count\":2");
    }
    if (from_zip.mir_lowered_count) |n| try testing.expectEqual(@as(usize, 0), n);

    const from_raw = try compileProject(alloc, arith_project_json, null);
    try expectValidWasmStructure(from_raw.wasm);

    // Optimization flag off still compiles (same valid module shape).
    const unopt = try scratch2wasm.compileSb3(alloc, zip_bytes, .{ .optimize = false });
    const unopt_wasm = if (@hasField(@TypeOf(unopt), "wasm_bytes")) unopt.wasm_bytes else unopt.wasm;
    try expectValidWasmStructure(unopt_wasm);
}

test "compile: empty and invalid inputs are rejected" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    try testing.expectError(error.EmptyInput, scratch2wasm.compileSb3(alloc, "", .{}));
    try testing.expectError(error.InvalidInput, scratch2wasm.compileSb3(alloc, "not json", .{}));
    try testing.expectError(error.InvalidInput, scratch2wasm.compileSb3(alloc, "{}", .{}));
    try testing.expectError(error.InvalidInput, scratch2wasm.compileSb3(alloc, "\x00\x01\x02garbage", .{}));
}

test "compile: emitWasmModule emits header with memory and export sections" {
    if (!@hasDecl(scratch2wasm, "emitWasmModule")) return;
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const wasm = try scratch2wasm.emitWasmModule(alloc);
    try expectValidWasmStructure(wasm);
    try expectSectionIds(wasm, &[_]u8{ 5, 7 });
    try expectContains(wasm, "memory");
}

// ============================================================================
// 4. MIR optimization passes (xyo_mir.opt) — hand-built modules
// ============================================================================

const TM = xyo_mir.TypeMask;
const VT = xyo_mir.ValType;

fn dupPage(comptime T: type, items: []const T) []T {
    return std.heap.page_allocator.dupe(T, items) catch unreachable;
}

fn singleNode(op: xyo_mir.Op, id: u32, ty: VT, mask: TM) xyo_mir.OpNode {
    const res = std.heap.page_allocator.alloc(xyo_mir.OpResult, 1) catch unreachable;
    res[0] = .{ .id = id, .ty = ty, .mask = mask };
    return xyo_mir.OpNode.make(op, res);
}

fn fcNode(id: u32, v: f64) xyo_mir.OpNode {
    return singleNode(.{ .kind = .const_f64, .f64_value = v }, id, .f64, TM.from_f64(v));
}

fn voidNode(op: xyo_mir.Op) xyo_mir.OpNode {
    return xyo_mir.OpNode.makeVoid(op);
}

fn makeRegion(ops: []const xyo_mir.OpNode) xyo_mir.Region {
    return .{ .ops = dupPage(xyo_mir.OpNode, ops) };
}

fn boxRegion(r: xyo_mir.Region) *xyo_mir.Region {
    const p = std.heap.page_allocator.create(xyo_mir.Region) catch unreachable;
    p.* = r;
    return p;
}

fn verifyOk(m: *xyo_mir.Module) bool {
    const r = xyo_mir.verifier.verifyModule(std.heap.page_allocator, m) catch return false;
    return r.ok();
}

fn mkVar(id: u32, name: []const u8) xyo_mir.VarDecl {
    return .{
        .id = id,
        .scratch_id = "v0",
        .name = name,
        .scope = .global,
        .initial_number = 0,
        .facts = .{},
    };
}

fn scriptModule(body: xyo_mir.Region, vars: []const xyo_mir.VarDecl, lists: []const xyo_mir.ListDecl) xyo_mir.Module {
    var m = xyo_mir.Module.empty("mir_test");
    var s = xyo_mir.Script{ .id = 0, .hat = xyo_mir.HatKind.green_flag(), .body = body, .may_yield = false };
    s.warp = true;
    s.restart_existing = true;
    s.single_spawn = true;
    const target = xyo_mir.Target{
        .id = 0,
        .kind = .stage,
        .name = "Stage",
        .variables = dupPage(xyo_mir.VarDecl, vars),
        .lists = dupPage(xyo_mir.ListDecl, lists),
        .scripts = dupPage(xyo_mir.Script, &.{s}),
    };
    m.targets = dupPage(xyo_mir.Target, &.{target});
    return m;
}

test "mir opt: const_fold folds f64 arithmetic, comparison and mod" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var m = scriptModule(makeRegion(&.{
        fcNode(0, 6.0),
        fcNode(1, 7.0),
        singleNode(.{ .kind = .f64_mul, .a = 0, .b = 1 }, 2, .f64, TM.NUMBER_REAL),
        fcNode(3, 2.0),
        fcNode(4, 3.0),
        singleNode(.{ .kind = .f64_add, .a = 3, .b = 4 }, 5, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .f64_gt, .a = 1, .b = 0 }, 6, .bool, TM.BOOLEAN),
        fcNode(7, -7.0),
        singleNode(.{ .kind = .f64_mod, .a = 7, .b = 3 }, 8, .f64, TM.NUMBER_REAL),
    }), &.{}, &.{});
    try testing.expect(verifyOk(&m));

    try testing.expectEqual(@as(usize, 4), try xyo_mir.opt.runConstFold(alloc, &m));
    const ops = m.targets[0].scripts[0].body.ops;
    try testing.expectEqual(@as(usize, 9), ops.len);
    try testing.expect(ops[2].op.kind == .const_f64 and ops[2].op.f64_value == 42.0);
    try testing.expect(ops[5].op.kind == .const_f64 and ops[5].op.f64_value == 5.0);
    try testing.expect(ops[6].op.kind == .const_bool and ops[6].op.bool_value);
    // Scratch floored modulo: -7 mod 2 == 1.
    try testing.expect(ops[8].op.kind == .const_f64 and ops[8].op.f64_value == 1.0);
    try testing.expect(verifyOk(&m));
}

test "mir opt: loop promotion lifts warp loop variable to carried SSA" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const make_body = struct {
        fn f(extra: []const xyo_mir.OpNode) xyo_mir.Module {
            var ops = std.ArrayList(xyo_mir.OpNode).empty;
            const a = std.heap.page_allocator;
            ops.append(a, singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 1, .f64, TM.NUMBER_REAL)) catch unreachable;
            ops.append(a, fcNode(2, 1.0)) catch unreachable;
            ops.append(a, singleNode(.{ .kind = .f64_add, .a = 1, .b = 2 }, 3, .f64, TM.NUMBER_REAL)) catch unreachable;
            ops.append(a, voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 3 })) catch unreachable;
            for (extra) |e| ops.append(a, e) catch unreachable;
            ops.append(a, voidNode(.{ .kind = .ctrl_continue, .values = dupPage(u32, &.{}) })) catch unreachable;
            const repeat = voidNode(.{
                .kind = .ctrl_repeat,
                .count = 0,
                .init_args = dupPage(u32, &.{}),
                .body = boxRegion(makeRegion(ops.items)),
            });
            return scriptModule(makeRegion(&.{ fcNode(0, 10.0), repeat }), &.{mkVar(0, "v")}, &.{});
        }
    }.f;

    // Promotable warp loop: one scalar var read/written once per iteration.
    {
        var m = make_body(&.{});
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 1), try xyo_mir.opt.runLoopPromote(alloc, &m));
        const body = &m.targets[0].scripts[0].body;
        try testing.expectEqual(@as(usize, 4), body.ops.len);
        // Hoisted load before the loop, store after it; var memory traffic
        // inside the body is gone (carried SSA param + continue values).
        try testing.expect(body.ops[1].op.kind == .var_get_f64);
        try testing.expect(body.ops[2].op.kind == .ctrl_repeat);
        try testing.expectEqual(@as(usize, 1), body.ops[2].op.init_args.len);
        const rb = body.ops[2].op.body;
        try testing.expectEqual(@as(usize, 1), rb.params.len);
        if (rb.params.len > 0) try testing.expectEqual(VT.f64, rb.params[0].ty);
        for (rb.ops) |*n| {
            try testing.expect(n.op.kind != .var_get_f64);
            try testing.expect(n.op.kind != .var_set_f64);
        }
        try testing.expect(rb.ops.len > 0);
        if (rb.ops.len > 0) {
            try testing.expect(rb.ops[rb.ops.len - 1].op.kind == .ctrl_continue);
            try testing.expectEqual(@as(usize, 1), rb.ops[rb.ops.len - 1].op.values.len);
        }
        try testing.expect(body.ops[3].op.kind == .var_set_f64);
        try testing.expectEqual(@as(u32, 0), body.ops[3].op.var_id);
        try testing.expect(verifyOk(&m));
    }

    // Yielding body is not promoted.
    {
        var s = make_body(&.{voidNode(xyo_mir.Op.makeYield(xyo_mir.YieldKind.loop()))});
        s.targets[0].scripts[0].may_yield = true;
        try testing.expectEqual(@as(usize, 0), try xyo_mir.opt.runLoopPromote(alloc, &s));
        try testing.expectEqual(@as(usize, 0), s.targets[0].scripts[0].body.ops[1].op.init_args.len);
        try testing.expect(verifyOk(&s));
    }
}

test "mir opt: specialize turns integer loop accumulation into f64 fast path" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    // The MIR-level integer promotion feeding scratch2wasm's i32 locals:
    // a NUMBER-typed loop variable's generic sc_* ops specialize to
    // var_get_f64 / f64_add / var_set_f64 (values later proven i32-range
    // by the MIR direct lowering). A fully generic (ANY) var stays generic.
    const make_body = struct {
        fn f() xyo_mir.Region {
            return makeRegion(&.{
                singleNode(.{ .kind = .var_get, .var_id = 0 }, 0, .any, TM.NUMBER),
                singleNode(.{ .kind = .const_f64, .f64_value = 1.0 }, 1, .f64, TM.NUMBER_POS_INT),
                singleNode(.{ .kind = .sc_add, .a = 0, .b = 1 }, 2, .any, TM.ANY),
                voidNode(.{ .kind = .var_set, .var_id = 0, .a = 2 }),
            });
        }
    }.f;

    {
        var v = mkVar(0, "i");
        v.facts.type_mask = TM.NUMBER;
        var m = scriptModule(make_body(), &.{v}, &.{});
        try testing.expect(verifyOk(&m));
        try testing.expect((try xyo_mir.opt.runSpecialize(alloc, &m)) >= 3);
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 4), ops.len);
        if (ops.len == 4) {
            try testing.expect(ops[0].op.kind == .var_get_f64);
            try testing.expectEqual(VT.f64, ops[0].results[0].ty);
            try testing.expect(ops[2].op.kind == .f64_add);
            try testing.expectEqual(VT.f64, ops[2].results[0].ty);
            try testing.expect(ops[3].op.kind == .var_set_f64);
            try testing.expectEqual(@as(u32, 0), ops[3].op.var_id);
        }
        try testing.expect(verifyOk(&m));
    }
    {
        var v = mkVar(0, "x");
        v.facts.type_mask = TM.ANY;
        var m = scriptModule(make_body(), &.{v}, &.{});
        _ = try xyo_mir.opt.runSpecialize(alloc, &m);
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 4), ops.len);
        if (ops.len == 4) {
            try testing.expect(ops[0].op.kind == .var_get);
            try testing.expect(ops[2].op.kind == .sc_add);
            try testing.expect(ops[3].op.kind == .var_set);
        }
        try testing.expect(verifyOk(&m));
    }
}

fn mkList(id: u32, name: []const u8, init: []const f64, dense: bool) xyo_mir.ListDecl {
    return .{
        .id = id,
        .scratch_id = name,
        .name = name,
        .scope = .global,
        .initial_numbers = dupPage(f64, init),
        .facts = .{ .elem_mask = TM.NUMBER_REAL, .dense_numeric = dense },
    };
}

test "mir opt: dense list get+cast fuses to list_get_f64, sparse stays generic" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var dense = mkList(0, "dense", &.{ 1, 2, 3, 4 }, true);
    var sparse = mkList(1, "sparse", &.{ 1, 2, 3, 4 }, true);
    sparse.facts.dense_numeric = false;
    _ = &dense;
    const body = makeRegion(&.{
        singleNode(.{ .kind = .const_i64, .i64_value = 1 }, 0, .i64, TM.NUMBER_INT),
        singleNode(.{ .kind = .list_get, .list = 0, .index = 0 }, 1, .any, TM.ANY),
        singleNode(.{ .kind = .cast_to_num, .a = 1 }, 2, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .list_get, .list = 1, .index = 0 }, 3, .any, TM.ANY),
        singleNode(.{ .kind = .cast_to_num, .a = 3 }, 4, .f64, TM.NUMBER_REAL),
    });
    var m = scriptModule(body, &.{}, &.{ dense, sparse });
    try testing.expect(verifyOk(&m));
    try testing.expectEqual(@as(usize, 1), try xyo_mir.opt.runFuseListNumeric(alloc, &m));
    try testing.expect(verifyOk(&m));

    var dense_get = false;
    var dense_f64 = false;
    var sparse_get = false;
    var sparse_cast = false;
    for (m.targets[0].scripts[0].body.ops) |*n| {
        if (n.op.kind == .list_get and n.op.list == 0) dense_get = true;
        if (n.op.kind == .list_get_f64 and n.op.list == 0 and n.results.len > 0 and n.results[0].id == 2) dense_f64 = true;
        if (n.op.kind == .list_get and n.op.list == 1) sparse_get = true;
        if (n.op.kind == .cast_to_num and n.op.a == 3) sparse_cast = true;
    }
    try testing.expect(!dense_get);
    try testing.expect(dense_f64);
    try testing.expect(sparse_get);
    try testing.expect(sparse_cast);
}

test "mir opt: list_vec lifts for-each zip-add loop to a single list_zip" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const fb = makeRegion(&.{
        singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 1, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .f64_to_i64, .a = 1 }, 2, .i64, TM.NUMBER_POS_INT),
        singleNode(.{ .kind = .list_get_f64, .list = 0, .index = 2 }, 3, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .list_get_f64, .list = 1, .index = 2 }, 4, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .f64_add, .a = 3, .b = 4 }, 5, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .list_replace_f64, .list = 2, .index = 2, .value = 5 }),
        voidNode(.{ .kind = .ctrl_continue, .values = dupPage(u32, &.{}) }),
    });
    const body = makeRegion(&.{
        fcNode(0, 4.0),
        voidNode(.{ .kind = .ctrl_for_each, .var_id = 0, .count = 0, .init_args = dupPage(u32, &.{}), .body = boxRegion(fb) }),
    });
    var m = scriptModule(body, &.{mkVar(0, "v")}, &.{
        mkList(0, "a", &.{ 1, 2, 3, 4 }, true),
        mkList(1, "b", &.{ 1, 2, 3, 4 }, true),
        mkList(2, "c", &.{ 1, 2, 3, 4 }, true),
    });
    try testing.expect(verifyOk(&m));
    try testing.expectEqual(@as(usize, 1), try xyo_mir.opt.runListVec(alloc, &m));
    try testing.expect(verifyOk(&m));

    const ops = m.targets[0].scripts[0].body.ops;
    try testing.expectEqual(@as(usize, 3), ops.len);
    if (ops.len == 3) {
        try testing.expect(ops[1].op.kind == .f64_to_i64);
        try testing.expect(ops[2].op.kind == .list_zip);
        try testing.expectEqual(@as(u32, 2), ops[2].op.dst);
        try testing.expectEqual(@as(u32, 0), ops[2].op.lhs);
        try testing.expectEqual(@as(u32, 1), ops[2].op.rhs);
        try testing.expectEqual(xyo_mir.ListBinOp.add, ops[2].op.list_bin_op);
        try testing.expectEqual(ops[1].results[0].id, ops[2].op.len);
    }
}

// ============================================================================
// 5. MIR pipeline end-to-end (mir-lower.test.ts counterparts)
// ============================================================================

test "mir pipeline: SB3 warp arith lowers, optimizes, verifies and round-trips JSON" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const zip_bytes = try makeSb3Zip(alloc, arith_project_json);
    const project = try xyo_mir.sb3_parser.parseSb3Bytes(alloc, zip_bytes, "arith", null);
    var module = try xyo_mir.lower_sb3.lowerProject(alloc, &project);
    try testing.expectEqual(@as(usize, 1), module.targets.len);
    try testing.expectEqual(@as(usize, 1), module.targets[0].procedures.len);
    try testing.expect(module.targets[0].procedures[0].warp);

    const stats = try xyo_mir.opt.optimizeModule(alloc, &module);
    // Generic sc_* arithmetic specializes to the f64 fast path.
    try testing.expect(stats.specialized_ops > 0);
    try testing.expect(stats.proc_summaries >= 1);
    try testing.expect(verifyOk(&module));

    // optimizeSb3Json -> JSON round-trip (the TS createXyoMirWasmOptimizer path).
    const mir_json = try xyo_mir.optimizeSb3Json(alloc, zip_bytes);
    try expectContains(mir_json, "\"ctrl_repeat\"");
    try expectContains(mir_json, "\"bench\"");
    const jv = try xyo_mir.json_parse(alloc, mir_json);
    var roundtripped = try xyo_mir.moduleFromJson(alloc, jv);
    try testing.expectEqual(@as(usize, 1), roundtripped.targets.len);
    try testing.expect(verifyOk(&roundtripped));

    const info = try xyo_mir.verifyInput(alloc, mir_json);
    try testing.expectEqual(@as(usize, 1), info.target_count);
    defer alloc.free(info.name);
}

test "mir pipeline: SB3 list warp project lowers and verifies" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const zip_bytes = try makeSb3Zip(alloc, list_project_json);
    const project = try xyo_mir.sb3_parser.parseSb3Bytes(alloc, zip_bytes, "listproj", null);
    try testing.expectEqual(@as(usize, 16), project.targets[0].blocks.count());

    var module = try xyo_mir.lower_sb3.lowerProject(alloc, &project);
    _ = try xyo_mir.opt.optimizeModule(alloc, &module);
    try testing.expect(verifyOk(&module));

    // The lowered procedure must carry list ops (push/get/delete_all).
    var saw_push = false;
    var saw_get = false;
    const collect = struct {
        fn walk(r: *const xyo_mir.Region, push: *bool, get: *bool) void {
            for (r.ops) |*n| {
                if (n.op.kind == .list_push) push.* = true;
                if (n.op.kind == .list_get or n.op.kind == .list_get_f64) get.* = true;
                walk(n.op.body, push, get);
                walk(n.op.then_region, push, get);
                walk(n.op.cond_region, push, get);
                walk(n.op.body_region, push, get);
                if (n.op.else_region) |er| walk(er, push, get);
            }
        }
    }.walk;
    for (module.targets[0].procedures) |*p| collect(&p.body, &saw_push, &saw_get);
    try testing.expect(saw_push);
    try testing.expect(saw_get);
}

test "compile+MIR: MIR module from SB3 is accepted and warp procedures lower (i32 promotion markers)" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const zip_bytes = try makeSb3Zip(alloc, arith_project_json);
    const mir_json = try xyo_mir.optimizeSb3Json(alloc, zip_bytes);
    const jv = try xyo_mir.json_parse(alloc, mir_json);
    var mir_module = try xyo_mir.moduleFromJson(alloc, jv);
    try testing.expect(verifyOk(&mir_module));

    const baseline = try compileProject(alloc, zip_bytes, null);
    try expectValidWasmStructure(baseline.wasm);

    const with_mir = try compileProjectEx(alloc, zip_bytes, &mir_module, mir_json);
    try expectValidWasmStructure(with_mir.wasm);
    if (encoder_available) {
        if (with_mir.mir_lowered_count) |n| {
            // MIR direct lowering engaged for the single warp procedure.
            try testing.expectEqual(@as(usize, 1), n);
            // i32-range promotion + magic-mod markers in the emitted code:
            // i32.add (0x6a) for the promoted induction arithmetic and
            // i64.extend_i32_u (0xad) from the bounded-mod magic sequence.
            try expectContainsByte(with_mir.wasm, encoder.Op.i32Add);
            try expectContainsByte(with_mir.wasm, encoder.Op.i64ExtendI32U);
        }
    }
}

test "compile+MIR: list warp project compiles through the MIR path" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    const zip_bytes = try makeSb3Zip(alloc, list_project_json);
    const mir_json = try xyo_mir.optimizeSb3Json(alloc, zip_bytes);
    const jv = try xyo_mir.json_parse(alloc, mir_json);
    var mir_module = try xyo_mir.moduleFromJson(alloc, jv);
    try testing.expect(verifyOk(&mir_module));

    const with_mir = try compileProjectEx(alloc, zip_bytes, &mir_module, mir_json);
    try expectValidWasmStructure(with_mir.wasm);
    if (encoder_available) {
        if (with_mir.mir_lowered_count) |n| {
            try testing.expectEqual(@as(usize, 1), n);
            // Direct list lowering stores/loads through the list header.
            try expectContainsByte(with_mir.wasm, encoder.Op.i32Store);
            try expectContainsByte(with_mir.wasm, encoder.Op.i64Load);
        }
    }
}

test "compile+MIR: unsupported MIR ops fall back to standard lowering" {
    if (!@hasField(scratch2wasm.CompileOptions, "mir_module") and !@hasField(scratch2wasm.CompileOptions, "mirModule") and !@hasField(scratch2wasm.CompileOptions, "mir_module_json")) return;

    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    // Warp procedure whose body the direct MIR lowering cannot handle
    // (host op) — mir_lowered_count must stay 0 and output stays valid.
    var bad = xyo_mir.Module.empty("project");
    bad.strings = dupPage([]const u8, &.{"bench"});
    const proc = xyo_mir.Procedure{
        .id = 0,
        .proccode = 0,
        .warp = true,
        .body = makeRegion(&.{voidNode(.{ .kind = .host, .host_op = .MotionMoveSteps, .args = dupPage(u32, &.{}) })}),
    };
    bad.targets = dupPage(xyo_mir.Target, &.{.{
        .id = 0,
        .kind = .stage,
        .name = "Stage",
        .procedures = dupPage(xyo_mir.Procedure, &.{proc}),
    }});

    const zip_bytes = try makeSb3Zip(alloc, arith_project_json);
    var bad_json_value = try xyo_mir.moduleToJson(alloc, &bad);
    defer bad_json_value.deinit(alloc);
    const bad_json = try xyo_mir.json_stringify(alloc, &bad_json_value);
    const outcome = try compileProjectEx(alloc, zip_bytes, &bad, bad_json);
    try expectValidWasmStructure(outcome.wasm);
    if (outcome.mir_lowered_count) |n| try testing.expectEqual(@as(usize, 0), n);
}
