// xyo-mir Zig 0.16 unit test suite.
//
// Port of `packages/xyo-mir/tests/test_xyo_mir.cpp` (C++20) to Zig, importing
// the library via `@import("xyo_mir")`. Coverage mirrors the C++ suite's key
// cases: JSON, ZIP, cast (Scratch/ES semantics), SB3/SB2 parsing, MIR
// lowering, verifier, printer, dependency analysis, FlowGraph, optimization
// passes, and dialect IR/passes.
//
// Assumed library surface (mirrors the C++ `xyo::mir` API, Zig-idiomatized):
//   - Root re-exports: JsonValue/json_parse/json_stringify(+Pretty), ZipReader/
//     ZipWriter/zip_should_compress, Sb3* parser types + parseSb3*, is_sb2_json,
//     parseSb2*, normalize_sb2_op_spec/sb2* helpers, Module/Op/OpNode/Region/
//     Script/Target/VarDecl/ListDecl/Procedure, TypeMask/EffectMask/IntRange/
//     ValType + name helpers, verifyModule/VerifyResult, moduleToJson/
//     moduleFromJson, printModule, lowerProject/lowerProjectWithExtensions,
//     val.* (value bits), opKind/hostOp name helpers.
//   - Sub-namespaces: `cast` (ScratchVal + conversions), `opt` (passes),
//     `analysis` (deps + FlowGraph + cfg hint), `dialect` (dialect IR).
//   - Allocator-first, error-union returns for fallible operations;
//     `std.StringHashMap` for JSON objects / SB3 blocks / inputs / fields;
//     slices (`[]const T`) for lists of nodes/targets/scripts.
// Note: `src/root.zig` must additionally re-export the submodule pub consts
// `sb3_parser`, `sb2_parser`, `lower_sb3`, `verifier`, `printer`, and `ext`
// (mirroring the existing `cast`/`json`/`mir`/… re-exports) for the
// `@import("xyo_mir")` surface used below to resolve. Dialect pass tests
// (canonicalize/cse/dce/hoist/promote/pipeline) are guarded with
// `@hasDecl` and activate automatically once those passes land in
// `dialect/dialect_ir.zig` (currently only IR + builder + verifier exist).

const std = @import("std");
const testing = std.testing;

const xyo = @import("xyo_mir");

const JsonValue = xyo.JsonValue;
const Module = xyo.Module;

// ------------------------------------------------------------------ helpers

fn expectContains(haystack: []const u8, needle: []const u8) !void {
    try testing.expect(std.mem.indexOf(u8, haystack, needle) != null);
}

fn expectNotContains(haystack: []const u8, needle: []const u8) !void {
    try testing.expect(std.mem.indexOf(u8, haystack, needle) == null);
}

fn countOccurrences(haystack: []const u8, needle: []const u8) usize {
    var n: usize = 0;
    var pos: usize = 0;
    while (pos < haystack.len) {
        const hit = std.mem.indexOf(u8, haystack[pos..], needle) orelse break;
        n += 1;
        pos += hit + @max(needle.len, 1);
    }
    return n;
}

fn signBit(x: f64) bool {
    return (@as(u64, @bitCast(x)) >> 63) != 0;
}

fn strEql(a: []const u8, b: []const u8) bool {
    return std.mem.eql(u8, a, b);
}

fn sliceContainsU32(slice: []const u32, x: u32) bool {
    for (slice) |e| {
        if (e == x) return true;
    }
    return false;
}

// ============================================================================
// 1. Foundation: JSON
// ============================================================================

test "json: parse scalars" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    try testing.expect((try xyo.json_parse(alloc, "null")).isNull());
    try testing.expect((try xyo.json_parse(alloc, "true")).asBool());
    try testing.expect(!(try xyo.json_parse(alloc, "false")).asBool());
    try testing.expectEqual(@as(f64, 42), (try xyo.json_parse(alloc, "42")).asNumber());
    try testing.expectEqual(@as(f64, -2.5), (try xyo.json_parse(alloc, "-2.5")).asNumber());
    try testing.expectEqual(@as(f64, 1000), (try xyo.json_parse(alloc, "1e3")).asNumber());
    const zero = try xyo.json_parse(alloc, "0");
    try testing.expectEqual(@as(f64, 0), zero.asNumber());
    try testing.expect(!signBit(zero.asNumber()));
    try testing.expectEqualStrings("hello", (try xyo.json_parse(alloc, "\"hello\"")).asString());
    // Leading/trailing whitespace tolerated.
    const arr = try xyo.json_parse(alloc, "  [ 1 , 2 ] ");
    try testing.expectEqual(@as(usize, 2), arr.size());
}

test "json: parse nested and access" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const v = try xyo.json_parse(alloc, "{\"a\":[1,2,{\"b\":\"x\"}],\"c\":true,\"d\":null}");
    try testing.expect(v.isObject());
    try testing.expect(v.has("a"));
    try testing.expect(!v.has("zzz"));
    try testing.expectEqual(@as(usize, 3), v.size());
    try testing.expectEqual(@as(f64, 1), v.get("a").at(0).asNumber());
    try testing.expectEqualStrings("x", v.get("a").at(2).get("b").asString());
    try testing.expect(v.get("c").asBool());
    try testing.expect(v.get("d").isNull());
    // Missing key / out-of-range index yield null, never crash.
    try testing.expect(v.get("missing").isNull());
    try testing.expect(v.get("a").at(99).isNull());
    try testing.expectEqual(@as(usize, 3), v.get("a").size());
    // Scalar size() is 0.
    try testing.expectEqual(@as(usize, 0), (try xyo.json_parse(alloc, "5")).size());
    // Duplicate keys collapse to a single entry.
    const dup = try xyo.json_parse(alloc, "{\"k\":1,\"k\":2}");
    try testing.expect(dup.has("k"));
    try testing.expectEqual(@as(usize, 1), dup.size());
}

test "json: escapes and unicode" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    try testing.expectEqualStrings("a\nb\t\"q\"\\/", (try xyo.json_parse(alloc, "\"a\\nb\\t\\\"q\\\"\\\\\\/\"")).asString());
    try testing.expectEqualStrings("\x08\x0c\r", (try xyo.json_parse(alloc, "\"\\b\\f\\r\"")).asString());
    try testing.expectEqualStrings("A", (try xyo.json_parse(alloc, "\"\\u0041\"")).asString());
    // Surrogate pair U+1F600 -> UTF-8 F0 9F 98 80.
    try testing.expectEqualStrings("\xF0\x9F\x98\x80", (try xyo.json_parse(alloc, "\"\\uD83D\\uDE00\"")).asString());
    // Non-ASCII BMP escape: U+00E9 -> C3 A9.
    try testing.expectEqualStrings("\xC3\xA9", (try xyo.json_parse(alloc, "\"\\u00e9\"")).asString());
    // Raw UTF-8 bytes pass through.
    try testing.expectEqualStrings("caf\xC3\xA9", (try xyo.json_parse(alloc, "\"caf\xC3\xA9\"")).asString());
    // Stringify escapes control characters and quotes.
    const s = JsonValue{ .string = @constCast("a\"b\\c\nd\x01") };
    try testing.expectEqualStrings("\"a\\\"b\\\\c\\nd\\u0001\"", try xyo.json_stringify(alloc, &s));
    // Slash is not escaped on output.
    try testing.expectEqualStrings("\"a/b\"", try xyo.json_stringify(alloc, &JsonValue{ .string = @constCast("a/b") }));
}

test "json: stringify compact and pretty" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const v = try xyo.json_parse(alloc, "{\"b\":1,\"a\":[true,null,\"x\"]}");
    // Compact form round-trips back to an equal-shaped value.
    const compact = try xyo.json_stringify(alloc, &v);
    const reparsed = try xyo.json_parse(alloc, compact);
    try testing.expectEqualStrings("x", reparsed.get("a").at(2).asString());
    try testing.expectEqual(@as(f64, 1), reparsed.get("b").asNumber());
    try testing.expectEqualStrings("1.5", try xyo.json_stringify(alloc, &JsonValue{ .number = 1.5 }));
    try testing.expectEqualStrings("2", try xyo.json_stringify(alloc, &JsonValue{ .number = 2.0 }));
    try testing.expectEqualStrings("-0", try xyo.json_stringify(alloc, &JsonValue{ .number = -0.0 }));
    try testing.expectEqualStrings("true", try xyo.json_stringify(alloc, &JsonValue{ .bool = true }));
    const nullv: JsonValue = .null;
    try testing.expectEqualStrings("null", try xyo.json_stringify(alloc, &nullv));
    // Non-finite numbers stringify as null (serde_json behavior).
    try testing.expectEqualStrings("null", try xyo.json_stringify(alloc, &JsonValue{ .number = std.math.inf(f64) }));
    try testing.expectEqualStrings("null", try xyo.json_stringify(alloc, &JsonValue{ .number = std.math.nan(f64) }));
    // Pretty: indent 2, empty containers stay compact.
    const pretty = try xyo.json_stringify_pretty(alloc, &v, 2);
    try expectContains(pretty, "\n  \"a\": ");
    var empty_obj = std.StringHashMap(JsonValue).init(alloc);
    _ = &empty_obj;
    try testing.expectEqualStrings("{}", try xyo.json_stringify_pretty(alloc, &JsonValue{ .object = empty_obj }, 2));
    try testing.expectEqualStrings("[]", try xyo.json_stringify_pretty(alloc, &(try xyo.json_parse(alloc, "[]")), 2));
    const pretty_arr = try xyo.json_stringify_pretty(alloc, &(try xyo.json_parse(alloc, "[1,[2]]")), 2);
    try expectContains(pretty_arr, "\n    2");
    // Round-trip through both compact and pretty forms.
    const w = try xyo.json_parse(alloc, "{\"k\":[1.5,-2,\"s\",false,null,{\"n\":[]}]}");
    const w2 = try xyo.json_parse(alloc, try xyo.json_stringify(alloc, &w));
    try testing.expectEqualStrings("s", w2.get("k").at(2).asString());
    try testing.expectEqual(@as(f64, -2), w2.get("k").at(1).asNumber());
    const w3 = try xyo.json_parse(alloc, try xyo.json_stringify_pretty(alloc, &w, 2));
    try testing.expectEqual(@as(f64, 1.5), w3.get("k").at(0).asNumber());
    try testing.expect(w3.get("k").at(3).asBool() == false);
}

test "json: invalid inputs and negative zero" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const bad = [_][]const u8{ "", "{", "[1,]", "{\"a\":}", "tru", "1 2", "\"unterminated", "\"\\x\"" };
    for (bad) |text| {
        try testing.expectError(error.InvalidJson, xyo.json_parse(alloc, text));
    }
    // Negative zero keeps its sign bit through the parser.
    const nz = try xyo.json_parse(alloc, "-0");
    try testing.expect(nz.isNumber());
    try testing.expectEqual(@as(f64, 0), nz.asNumber());
    try testing.expect(signBit(nz.asNumber()));
    const nz2 = (try xyo.json_parse(alloc, "[-0.0]")).at(0);
    try testing.expect(signBit(nz2.asNumber()));
    // "-0" inside a string is untouched.
    try testing.expectEqualStrings("-0", (try xyo.json_parse(alloc, "\"-0\"")).asString());
}

// ============================================================================
// 1b. Foundation: ZIP
// ============================================================================

test "zip: stored roundtrip" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var w = xyo.ZipWriter.init(alloc);
    defer w.deinit();
    const payload = "hello stored world";
    try w.addFile("a.txt", payload);
    try w.addFile("empty.bin", "");
    try testing.expectEqual(@as(usize, 2), w.entryCount());
    try testing.expectEqual(@as(usize, 0), w.compressedCount());
    const bytes = try w.finish();
    try testing.expect(bytes.len > 0);

    var r = try xyo.ZipReader.open(alloc, bytes);
    defer r.deinit();
    try testing.expectEqual(@as(usize, 2), r.entries().len);
    try testing.expectEqual(@as(u32, 0), r.entries()[0].method); // stored
    const e = r.find("a.txt").?;
    const out = try r.extract(alloc, e.*);
    try testing.expectEqualStrings(payload, out);
    const empty = r.find("empty.bin").?;
    const out2 = try r.extract(alloc, empty.*);
    try testing.expectEqual(@as(usize, 0), out2.len);
    try testing.expect(r.find("missing.txt") == null);
    // Garbage is not a zip.
    try testing.expectError(error.InvalidZip, xyo.ZipReader.open(alloc, &.{ 1, 2, 3, 4, 5, 6, 7, 8 }));
    try testing.expectError(error.InvalidZip, xyo.ZipReader.open(alloc, &.{}));
}

test "zip: deflate roundtrip" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var big = std.ArrayList(u8).empty;
    defer big.deinit(alloc);
    var i: usize = 0;
    while (i < 500) : (i += 1) try big.appendSlice(alloc, "The quick brown fox jumps. ");

    var w = xyo.ZipWriter.init(alloc);
    defer w.deinit();
    try w.addFileCompressed("project.json", big.items);
    // Incompressible-ish / tiny payloads fall back to stored.
    try w.addFileCompressed("tiny.txt", "x");
    try testing.expectEqual(@as(usize, 2), w.entryCount());
    try testing.expectEqual(@as(usize, 1), w.compressedCount());
    const bytes = try w.finish();
    try testing.expect(bytes.len < big.items.len); // actually compressed

    var r = try xyo.ZipReader.open(alloc, bytes);
    defer r.deinit();
    const e = r.find("project.json").?;
    try testing.expectEqual(@as(u32, 8), e.method); // deflate
    try testing.expect(e.compressed_size < e.uncompressed_size);
    const out = try r.extract(alloc, e.*);
    try testing.expectEqualStrings(big.items, out);
    const tiny = r.find("tiny.txt").?;
    const out2 = try r.extract(alloc, tiny.*);
    try testing.expectEqualStrings("x", out2);
}

test "zip: should compress" {
    try testing.expect(xyo.zip_should_compress("project.json"));
    try testing.expect(xyo.zip_should_compress("costume.svg"));
    try testing.expect(xyo.zip_should_compress("sound.wav"));
    try testing.expect(xyo.zip_should_compress("font.ttf"));
    try testing.expect(xyo.zip_should_compress("font.otf"));
    try testing.expect(xyo.zip_should_compress("UPPER.JSON")); // case-insensitive extension
    try testing.expect(!xyo.zip_should_compress("image.png"));
    try testing.expect(!xyo.zip_should_compress("audio.mp3"));
    try testing.expect(!xyo.zip_should_compress("noextension"));
    try testing.expect(!xyo.zip_should_compress("trailingdot."));
    try testing.expect(!xyo.zip_should_compress("json")); // no dot
    try testing.expect(!xyo.zip_should_compress("dir.json/file"));
}

// ============================================================================
// 1c. Foundation: cast (Scratch / ES semantics)
// ============================================================================

test "cast: parse ES number" {
    const parse = xyo.cast.parseEsNumber;
    try testing.expectEqual(@as(f64, 0), parse(""));
    try testing.expectEqual(@as(f64, 0), parse("   "));
    try testing.expectEqual(@as(f64, 42), parse("42"));
    try testing.expectEqual(@as(f64, -2.5), parse("  -2.5\t"));
    try testing.expectEqual(@as(f64, 12), parse("+12"));
    try testing.expectEqual(@as(f64, 1000), parse("1e3"));
    try testing.expectApproxEqAbs(@as(f64, 0.01), parse("1E-2"), 1e-15);
    try testing.expectEqual(@as(f64, 0.5), parse(".5"));
    try testing.expectEqual(@as(f64, 5), parse("5."));
    try testing.expectEqual(@as(f64, 31), parse("0x1F"));
    try testing.expectEqual(@as(f64, 255), parse("0Xff"));
    try testing.expectEqual(@as(f64, 5), parse("0b101"));
    try testing.expectEqual(@as(f64, 15), parse("0o17"));
    try testing.expectEqual(std.math.inf(f64), parse("Infinity"));
    try testing.expectEqual(std.math.inf(f64), parse("+Infinity"));
    try testing.expectEqual(-std.math.inf(f64), parse("-Infinity"));
    try testing.expect(std.math.isNan(parse("abc")));
    try testing.expect(std.math.isNan(parse("12a")));
    try testing.expect(std.math.isNan(parse("0x")));
    try testing.expect(std.math.isNan(parse("0b2")));
    try testing.expect(std.math.isNan(parse("0o8")));
    try testing.expect(std.math.isNan(parse("1e")));
    try testing.expect(std.math.isNan(parse(".")));
    try testing.expect(std.math.isNan(parse("- 1")));
    try testing.expect(std.math.isNan(parse("infinity"))); // case-sensitive in ES
    // Negative zero preserved.
    try testing.expect(signBit(parse("-0")));
}

test "cast: to number and boolean" {
    const nan = std.math.nan(f64);
    try testing.expectEqual(@as(f64, 3.5), xyo.cast.toNumber(.{ .number = 3.5 }));
    try testing.expectEqual(@as(f64, 0), xyo.cast.toNumber(.{ .number = nan })); // NaN collapses to 0
    try testing.expect(std.math.isNan(xyo.cast.toNumberOrNaN(.{ .number = nan })));
    try testing.expectEqual(@as(f64, 1), xyo.cast.toNumber(.{ .boolean = true }));
    try testing.expectEqual(@as(f64, 0), xyo.cast.toNumber(.{ .boolean = false }));
    try testing.expectEqual(@as(f64, 3.5), xyo.cast.toNumber(.{ .string = "3.5" }));
    try testing.expectEqual(@as(f64, 0), xyo.cast.toNumber(.{ .string = "abc" }));
    try testing.expectEqual(@as(f64, 0), xyo.cast.toNumber(.{ .string = "" }));
    try testing.expectEqual(@as(f64, 16), xyo.cast.toNumber(.{ .string = "0x10" }));
    try testing.expect(std.math.isNan(xyo.cast.toNumberOrNaN(.{ .string = "abc" })));

    try testing.expect(xyo.cast.toBoolean(.{ .boolean = true }));
    try testing.expect(!xyo.cast.toBoolean(.{ .boolean = false }));
    try testing.expect(xyo.cast.toBoolean(.{ .number = 1.0 }));
    try testing.expect(xyo.cast.toBoolean(.{ .number = -1.0 }));
    try testing.expect(!xyo.cast.toBoolean(.{ .number = 0.0 }));
    try testing.expect(!xyo.cast.toBoolean(.{ .number = -0.0 }));
    try testing.expect(!xyo.cast.toBoolean(.{ .number = nan }));
    try testing.expect(!xyo.cast.toBoolean(.{ .string = "" }));
    try testing.expect(!xyo.cast.toBoolean(.{ .string = "0" }));
    try testing.expect(!xyo.cast.toBoolean(.{ .string = "false" }));
    try testing.expect(!xyo.cast.toBoolean(.{ .string = "FALSE" }));
    try testing.expect(!xyo.cast.toBoolean(.{ .string = "False" }));
    try testing.expect(xyo.cast.toBoolean(.{ .string = "true" }));
    try testing.expect(xyo.cast.toBoolean(.{ .string = "x" }));
    try testing.expect(xyo.cast.toBoolean(.{ .string = "00" })); // only exact "0" is false
    try testing.expect(xyo.cast.toBoolean(.{ .string = "0.0" }));
}

test "cast: to string and number to string" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const num = xyo.cast.numberToString;
    try testing.expectEqualStrings("0", try num(alloc, 0.0));
    try testing.expectEqualStrings("0", try num(alloc, -0.0));
    try testing.expectEqualStrings("1.5", try num(alloc, 1.5));
    try testing.expectEqualStrings("-2.5", try num(alloc, -2.5));
    try testing.expectEqualStrings("100", try num(alloc, 100.0));
    try testing.expectEqualStrings("0.1", try num(alloc, 0.1));
    try testing.expectEqualStrings("100000000000000000000", try num(alloc, 1e20));
    try testing.expectEqualStrings("1e+21", try num(alloc, 1e21));
    try testing.expectEqualStrings("0.000001", try num(alloc, 1e-6));
    try testing.expectEqualStrings("1e-7", try num(alloc, 1e-7));
    try testing.expectEqualStrings("NaN", try num(alloc, std.math.nan(f64)));
    try testing.expectEqualStrings("Infinity", try num(alloc, std.math.inf(f64)));
    try testing.expectEqualStrings("-Infinity", try num(alloc, -std.math.inf(f64)));
    try testing.expectEqualStrings("hi", try xyo.cast.toString(alloc, .{ .string = "hi" }));
    try testing.expectEqualStrings("true", try xyo.cast.toString(alloc, .{ .boolean = true }));
    try testing.expectEqualStrings("false", try xyo.cast.toString(alloc, .{ .boolean = false }));
    try testing.expectEqualStrings("42", try xyo.cast.toString(alloc, .{ .number = 42.0 }));
    // Round-trip: parse(number_to_string(x)) == x for representative values.
    const vals = [_]f64{ 0.1, 1.5, -123.25, 1e15, 3.141592653589793, 2.5e-8 };
    for (vals) |d| {
        try testing.expectEqual(d, xyo.cast.parseEsNumber(try num(alloc, d)));
    }
}

test "cast: compare" {
    const cmp = xyo.cast.compare;
    try testing.expect(cmp(.{ .number = 2.0 }, .{ .number = 10.0 }) < 0);
    try testing.expect(cmp(.{ .number = 10.0 }, .{ .number = 2.0 }) > 0);
    try testing.expectEqual(@as(i32, 0), cmp(.{ .number = 5.0 }, .{ .number = 5.0 }));
    // Numeric strings compare numerically, not lexicographically.
    try testing.expect(cmp(.{ .string = "2" }, .{ .string = "10" }) < 0);
    try testing.expect(cmp(.{ .string = "10" }, .{ .number = 9.0 }) > 0);
    try testing.expectEqual(@as(i32, 0), cmp(.{ .string = "5" }, .{ .number = 5.0 }));
    // Non-numeric strings compare case-insensitively.
    try testing.expect(cmp(.{ .string = "apple" }, .{ .string = "Banana" }) < 0);
    try testing.expect(cmp(.{ .string = "b" }, .{ .string = "A" }) > 0);
    try testing.expectEqual(@as(i32, 0), cmp(.{ .string = "ABC" }, .{ .string = "abc" }));
    // Booleans coerce to 1/0 numerically.
    try testing.expectEqual(@as(i32, 0), cmp(.{ .boolean = true }, .{ .number = 1.0 }));
    try testing.expect(cmp(.{ .boolean = false }, .{ .number = 1.0 }) < 0);
    // Whitespace-only string is NaN for comparison -> string compare "" < "0".
    try testing.expect(cmp(.{ .string = "" }, .{ .number = 0.0 }) < 0);
    try testing.expectEqual(@as(i32, 0), cmp(.{ .string = "" }, .{ .string = "" }));
}

test "cast: scratch mod, trig specials, js round, int exact" {
    const m = xyo.cast.scratchMod;
    try testing.expectEqual(@as(f64, 1), m(7.0, 3.0));
    try testing.expectEqual(@as(f64, 2), m(-7.0, 3.0)); // sign follows divisor
    try testing.expectEqual(@as(f64, -2), m(7.0, -3.0));
    try testing.expectEqual(@as(f64, -1), m(-7.0, -3.0));
    try testing.expectEqual(@as(f64, 0), m(6.0, 3.0));
    try testing.expectEqual(@as(f64, 1.5), m(5.5, 2.0));
    try testing.expect(std.math.isNan(m(5.0, 0.0)));

    try testing.expectEqual(@as(f64, 0), xyo.cast.scratchSin(0.0));
    try testing.expectEqual(@as(f64, 0.5), xyo.cast.scratchSin(30.0));
    try testing.expectEqual(@as(f64, 1), xyo.cast.scratchSin(90.0));
    try testing.expectApproxEqAbs(@as(f64, 0.7071067812), xyo.cast.scratchSin(45.0), 1e-9);
    try testing.expectEqual(@as(f64, 1), xyo.cast.scratchCos(0.0));
    try testing.expectEqual(@as(f64, -1), xyo.cast.scratchCos(180.0));
    try testing.expectApproxEqAbs(@as(f64, 0.5), xyo.cast.scratchCos(60.0), 1e-9);
    try testing.expectApproxEqAbs(@as(f64, 1), xyo.cast.scratchTan(45.0), 1e-9);
    try testing.expectEqual(std.math.inf(f64), xyo.cast.scratchTan(90.0));
    try testing.expectEqual(-std.math.inf(f64), xyo.cast.scratchTan(-90.0));
    try testing.expectEqual(-std.math.inf(f64), xyo.cast.scratchTan(270.0));
    try testing.expectEqual(std.math.inf(f64), xyo.cast.scratchTan(-270.0));
    try testing.expectEqual(@as(f64, 0), xyo.cast.scratchTan(0.0));
    try testing.expectApproxEqAbs(@as(f64, 1), xyo.cast.scratchTan(405.0), 1e-9);

    const r = xyo.cast.jsRound;
    try testing.expectEqual(@as(f64, 3), r(2.5));
    try testing.expectEqual(@as(f64, 2), r(2.4));
    try testing.expectEqual(@as(f64, -2), r(-2.5)); // half rounds toward +inf
    try testing.expectEqual(@as(f64, -3), r(-2.6));
    try testing.expectEqual(@as(f64, 1), r(0.5));
    try testing.expectEqual(@as(f64, 0), r(0.49));
    try testing.expect(!signBit(r(0.49)));
    try testing.expectEqual(@as(f64, 0), r(-0.4));
    try testing.expect(signBit(r(-0.4))); // -0
    try testing.expect(signBit(r(-0.5)));
    try testing.expectEqual(@as(f64, 0), r(-0.5));
    try testing.expectEqual(std.math.inf(f64), r(std.math.inf(f64)));
    try testing.expectEqual(@as(f64, 1e20), r(1e20));

    try testing.expect(xyo.cast.intExactOk(0.0));
    try testing.expect(xyo.cast.intExactOk(-2147483648.0));
    try testing.expect(xyo.cast.intExactOk(2147483647.0));
    try testing.expect(!xyo.cast.intExactOk(2147483648.0));
    try testing.expect(!xyo.cast.intExactOk(-2147483649.0));
    try testing.expect(!xyo.cast.intExactOk(1.5));
    try testing.expect(!xyo.cast.intExactOk(std.math.nan(f64)));
    try testing.expect(!xyo.cast.intExactOk(std.math.inf(f64)));
}

// ============================================================================
// 2. Parser tests: SB3
// ============================================================================

const k_e2e_project_json =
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

fn blockById(t: *const xyo.sb3_parser.Sb3Target, id: []const u8) ?*const xyo.sb3_parser.Sb3Block {
    return t.blocks.getPtr(id);
}

test "sb3 parser: inline project" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const p = try xyo.sb3_parser.parseSb3JsonText(alloc, k_e2e_project_json, "e2e_counter");
    try testing.expectEqualStrings("e2e_counter", p.name);
    try testing.expectEqual(@as(usize, 1), p.targets.len);
    const t = &p.targets[0];
    try testing.expect(t.is_stage);
    try testing.expectEqualStrings("Stage", t.name);
    try testing.expectEqual(@as(usize, 1), t.variables.len);
    try testing.expectEqualStrings("v1", t.variables[0].id);
    try testing.expectEqualStrings("counter", t.variables[0].name);
    try testing.expectEqual(@as(f64, 0), t.variables[0].value.asNumber());
    try testing.expectEqual(@as(usize, 4), t.blocks.count());
    const hat = blockById(t, "hat").?;
    try testing.expectEqualStrings("event_whenflagclicked", hat.opcode);
    try testing.expect(hat.top_level);
    try testing.expect(hat.next != null);
    try testing.expectEqualStrings("rep", hat.next.?);
    const rep = blockById(t, "rep").?;
    try testing.expectEqualStrings("control_repeat", rep.opcode);
    try testing.expect(rep.inputs.contains("TIMES"));
    try testing.expect(rep.inputs.contains("SUBSTACK"));
    // TIMES is [1, [6,"10"]] (obscured shadow).
    const times = rep.inputs.get("TIMES").?;
    try testing.expect(times.isArray());
    try testing.expectEqual(@as(f64, 1), times.at(0).asNumber());
    try testing.expect(times.at(1).isArray());
    try testing.expectEqualStrings("10", times.at(1).at(1).asString());
    const chg = blockById(t, "chg").?;
    try testing.expectEqualStrings("data_changevariableby", chg.opcode);
    const var_field = chg.fields.get("VARIABLE").?;
    try testing.expectEqualStrings("counter", var_field.at(0).asString());
    try testing.expectEqualStrings("v1", var_field.at(1).asString());
    try testing.expectEqualStrings("3.0.0", p.meta.get("semver").asString());
    try testing.expect(!xyo.sb3_parser.isSb2Json(p.raw_json));
    // parse_sb3_json on a pre-parsed JsonValue agrees.
    const p2 = try xyo.sb3_parser.parseSb3Json(alloc, try xyo.json_parse(alloc, k_e2e_project_json), "again");
    try testing.expectEqual(@as(usize, 1), p2.targets.len);
    // Missing targets array / malformed JSON are rejected.
    try testing.expectError(error.MissingTargets, xyo.sb3_parser.parseSb3JsonText(alloc, "{}", "x"));
    try testing.expectError(error.InvalidJson, xyo.sb3_parser.parseSb3JsonText(alloc, "not json", "x"));
}

test "sb3 parser: array blocks and mutations" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text =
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
    const p = try xyo.sb3_parser.parseSb3JsonText(alloc, json_text, "arr");
    const t = &p.targets[0];
    try testing.expect(t.variables[0].is_cloud);
    try testing.expectEqual(@as(usize, 1), t.lists.len);
    try testing.expectEqual(@as(usize, 3), t.lists[0].values.len);
    try testing.expectEqualStrings("two", t.lists[0].values[1].asString());
    try testing.expectEqualStrings("go", t.broadcasts.get("b1").?);
    try testing.expectEqual(@as(usize, 1), p.extensions.len);
    try testing.expectEqualStrings("pen", p.extensions[0]);

    const vt = blockById(t, "vartop").?;
    try testing.expect(vt.is_top_level_array);
    try testing.expectEqual(@as(usize, 5), vt.top_level_array.len);
    try testing.expectEqualStrings("data_variable", vt.opcode);
    try testing.expect(vt.top_level);
    try testing.expectEqual(@as(f64, 24), vt.x);
    try testing.expectEqual(@as(f64, 40), vt.y);
    try testing.expectEqualStrings("counter", vt.fields.get("VARIABLE").?.at(0).asString());
    try testing.expectEqualStrings("v1", vt.fields.get("VARIABLE").?.at(1).asString());
    const lt = blockById(t, "listtop").?;
    try testing.expectEqualStrings("data_listcontents", lt.opcode);
    try testing.expectEqualStrings("my list", lt.fields.get("LIST").?.at(0).asString());

    const d1 = blockById(t, "def1").?;
    try testing.expect(d1.mutation != null);
    try testing.expectEqualStrings("warp %n %s", d1.mutation.?.proccode);
    try testing.expect(d1.mutation.?.warp); // boolean true
    try testing.expectEqual(@as(usize, 2), d1.mutation.?.argument_ids.len);
    try testing.expectEqualStrings("input0", d1.mutation.?.argument_ids[0]);
    try testing.expectEqualStrings("b", d1.mutation.?.argument_names[1]);
    try testing.expectEqualStrings("1", d1.mutation.?.argument_defaults[0]);
    try testing.expect(!d1.mutation.?.has_next);
    const d2 = blockById(t, "def2").?;
    try testing.expect(d2.mutation != null);
    try testing.expect(d2.mutation.?.warp); // string "true"
    const d3 = blockById(t, "def3").?;
    try testing.expect(d3.mutation != null);
    try testing.expect(!d3.mutation.?.warp); // string "false"
    try testing.expect(d3.mutation.?.has_next);
}

test "sb3 parser: twconfig comments" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text =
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
    const p = try xyo.sb3_parser.parseSb3JsonText(alloc, json_text, "tw");
    // The plain comment has no magic suffix and must be skipped; the config
    // comment applies.
    try testing.expect(p.tw_options.framerate != null);
    try testing.expectEqual(@as(f64, 30), p.tw_options.framerate.?);
    try testing.expect(p.tw_options.turbo != null);
    try testing.expect(p.tw_options.turbo.?);
    try testing.expect(p.tw_options.width != null);
    try testing.expectEqual(@as(i32, 800), p.tw_options.width.?);
    try testing.expect(p.tw_options.height != null);
    try testing.expectEqual(@as(i32, 600), p.tw_options.height.?);
    try testing.expect(p.tw_options.max_clones != null);
    try testing.expectEqual(@as(f64, 300), p.tw_options.max_clones.?);
    try testing.expect(p.tw_options.fencing != null);
    try testing.expect(!p.tw_options.fencing.?);
    // A project without any config comment leaves everything unset.
    const p2 = try xyo.sb3_parser.parseSb3JsonText(alloc, k_e2e_project_json, "plain");
    try testing.expect(p2.tw_options.framerate == null);
}

test "sb3 parser: zip extraction" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var w = xyo.ZipWriter.init(alloc);
    defer w.deinit();
    try w.addFile("project.json", k_e2e_project_json);
    var svg = std.ArrayList(u8).empty;
    defer svg.deinit(alloc);
    var i: usize = 0;
    while (i < 200) : (i += 1) try svg.appendSlice(alloc, "<rect x='1' y='2'/>");
    try w.addFileCompressed("asset.svg", svg.items);
    const bytes = try w.finish();

    var was_zip = false;
    const extracted = try xyo.sb3_parser.extractProjectJsonFromBytes(alloc, bytes, &was_zip);
    try testing.expect(was_zip);
    try testing.expectEqualStrings(k_e2e_project_json, extracted);

    const p = try xyo.sb3_parser.parseSb3Bytes(alloc, bytes, "fromzip", null);
    try testing.expectEqual(@as(usize, 1), p.targets.len);
    try testing.expectEqual(@as(usize, 4), p.targets[0].blocks.count());
    // Raw JSON bytes also work (was_zip=false).
    var was_zip2 = true;
    const extracted2 = try xyo.sb3_parser.extractProjectJsonFromBytes(alloc, k_e2e_project_json, &was_zip2);
    try testing.expect(!was_zip2);
    try testing.expectEqualStrings(k_e2e_project_json, extracted2);
    const p2 = try xyo.sb3_parser.parseSb3Bytes(alloc, k_e2e_project_json, "raw", null);
    try testing.expectEqual(@as(usize, 1), p2.targets.len);
    // Empty input fails cleanly.
    try testing.expectError(error.EmptyInput, xyo.sb3_parser.parseSb3Bytes(alloc, "", "x", null));
}

// ============================================================================
// 2b. Parser tests: SB2
// ============================================================================

const k_sb2_json =
    \\{
    \\  "objName": "Stage",
    \\  "indexInLibrary": 0,
    \\  "variables": [ { "name": "score", "value": 5, "isPersistent": true } ],
    \\  "lists": [ { "listName": "my list", "contents": [1, 2] } ],
    \\  "costumes": [ { "costumeName": "backdrop1", "baseLayerMD5": "abc.svg",
    \\                  "bitmapResolution": 1, "rotationCenterX": 240, "rotationCenterY": 180 } ],
    \\  "sounds": [],
    \\  "scripts": [ [10, 20, [
    \\      ["whenGreenFlag"],
    \\      ["forward:", 10],
    \\      ["setVar:to:", "score", ["+", ["readVariable", "score"], 1]]
    \\  ] ] ],
    \\  "scratchX": 0, "scratchY": 0, "direction": 90, "scale": 1, "visible": true,
    \\  "currentCostumeIndex": 0, "rotationStyle": "allAround", "tempoBPM": 120,
    \\  "children": [
    \\    {
    \\      "objName": "Sprite1", "indexInLibrary": 1,
    \\      "variables": [], "lists": [], "costumes": [], "sounds": [],
    \\      "scripts": [ [30, 40, [
    \\          ["whenClicked"],
    \\          ["doRepeat", 3, [ ["changeVar:by:", "score", 1] ]]
    \\      ] ] ],
    \\      "scratchX": 10, "scratchY": 20, "direction": 90, "scale": 1, "visible": true,
    \\      "currentCostumeIndex": 0
    \\    },
    \\    { "cmd": "getVar:", "param": "score", "target": "Stage", "mode": 1,
    \\      "sliderMin": 0, "sliderMax": 10, "x": 5, "y": 5, "width": 80, "height": 20,
    \\      "visible": true }
    \\  ],
    \\  "info": {}
    \\}
;

fn targetHasOpcode(t: *const xyo.sb3_parser.Sb3Target, opcode: []const u8) bool {
    var it = t.blocks.iterator();
    while (it.next()) |entry| {
        if (strEql(entry.value_ptr.opcode, opcode)) return true;
    }
    return false;
}

test "sb2 parser: is_sb2 and specmap" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const sb3 = try xyo.json_parse(alloc, k_e2e_project_json);
    try testing.expect(!xyo.sb3_parser.isSb2Json(sb3));
    const sb2 = try xyo.json_parse(alloc, k_sb2_json);
    try testing.expect(xyo.sb3_parser.isSb2Json(sb2));
    const sb2_children = try xyo.json_parse(alloc, "{\"children\":[]}");
    try testing.expect(xyo.sb3_parser.isSb2Json(sb2_children));
    const sb3_like = try xyo.json_parse(alloc, "{\"objName\":\"x\",\"targets\":[]}");
    try testing.expect(!xyo.sb3_parser.isSb2Json(sb3_like));
    const foo_obj = try xyo.json_parse(alloc, "{\"foo\":1}");
    try testing.expect(!xyo.sb3_parser.isSb2Json(foo_obj));
    try testing.expect(!xyo.sb3_parser.isSb2Json(.{ .number = 3 }));

    // Spec-map conversion for representative old opcodes.
    try testing.expectEqualStrings("motion_movesteps", (try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "forward:", null)).opcode.?);
    try testing.expectEqualStrings("control_repeat", (try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "doRepeat", null)).opcode.?);
    try testing.expectEqualStrings("event_whenflagclicked", (try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "whenGreenFlag", null)).opcode.?);
    try testing.expectEqualStrings("procedures_definition", (try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "procDef", null)).opcode.?);
    try testing.expect((try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "no_such_opcode_xyz", null)).opcode == null);
    // whenSensorGreaterThan forks on the sensor name (second element).
    const loud = try xyo.json_parse(alloc, "[\"whenSensorGreaterThan\",\"loudness\",50]");
    try testing.expectEqualStrings("event_whengreaterthan", (try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "whenSensorGreaterThan", loud)).opcode.?);
    const video = try xyo.json_parse(alloc, "[\"whenSensorGreaterThan\",\"video motion\",10]");
    try testing.expectEqualStrings("videoSensing_whenMotionGreaterThan", (try xyo.sb2_parser.normalizeSb2OpSpec(alloc, "whenSensorGreaterThan", video)).opcode.?);
    // Static table spot checks.
    try testing.expect(xyo.sb2_specmap.spec_map.get("forward:") != null);
    try testing.expect(xyo.sb2_specmap.spec_map.get("setVar:to:") != null);
    try testing.expectEqualStrings("operator_add", xyo.sb2_specmap.spec_map.get("+").?.opcode.?);

    // Procedure arg-map generation from %n/%s/%b placeholders.
    const ids = try xyo.sb2_parser.sb2ProcedureArgIds(alloc, "move %n by %s and %b");
    try testing.expectEqual(@as(usize, 3), ids.len);
    try testing.expectEqualStrings("input0", ids[0]);
    try testing.expectEqualStrings("input1", ids[1]);
    try testing.expectEqualStrings("input2", ids[2]);
    try testing.expectEqualStrings("[\"input0\"]", try xyo.sb2_parser.sb2ProcedureArgIdsJson(alloc, "x %n"));
    const amap = try xyo.sb2_parser.parseSb2ProcedureArgMap(alloc, "x %n %s %b");
    try testing.expectEqual(@as(usize, 4), amap.len); // dummy head + 3 args
    try testing.expectEqualStrings("math_number", amap[1].input_op.?);
    try testing.expectEqualStrings("text", amap[2].input_op.?);
    try testing.expectEqualStrings("boolean", amap[3].input_op.?);

    // Field value coercion: scalars pass, containers become "".
    try testing.expectEqual(@as(f64, 3.5), xyo.sb2_parser.sb2FieldValue(.{ .number = 3.5 }).asNumber());
    try testing.expect(xyo.sb2_parser.sb2FieldValue(.{ .bool = true }).asBool());
    try testing.expectEqualStrings("s", xyo.sb2_parser.sb2FieldValue(.{ .string = @constCast("s") }).asString());
    try testing.expectEqualStrings("", xyo.sb2_parser.sb2FieldValue(.null).asString());
    try testing.expectEqualStrings("", xyo.sb2_parser.sb2FieldValue(try xyo.json_parse(alloc, "[1]")).asString());
}

test "sb2 parser: stage/sprite scripts and monitors" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const root = try xyo.json_parse(alloc, k_sb2_json);
    const proj = try xyo.sb2_parser.parseSb2Json(alloc, root, "sb2test");
    try testing.expectEqual(@as(usize, 2), proj.targets.len);
    const stage = &proj.targets[0];
    try testing.expect(stage.is_stage);
    try testing.expectEqualStrings("Stage", stage.name);
    try testing.expectEqual(@as(usize, 1), stage.variables.len);
    try testing.expectEqualStrings("score", stage.variables[0].name);
    try testing.expectEqual(@as(f64, 5), stage.variables[0].value.asNumber());
    try testing.expect(stage.variables[0].is_cloud);
    try testing.expectEqual(@as(usize, 1), stage.lists.len);
    try testing.expectEqualStrings("my list", stage.lists[0].name);
    try testing.expectEqual(@as(usize, 2), stage.lists[0].values.len);
    try testing.expectEqual(@as(f64, 2), stage.lists[0].values[1].asNumber());
    try testing.expectEqual(@as(usize, 1), stage.costumes.len);
    try testing.expectEqualStrings("svg", stage.costumes[0].data_format);
    try testing.expectEqualStrings("all around", stage.rotation_style);
    try testing.expectEqual(@as(f64, 120), stage.tempo);

    // Script conversion: hat + movesteps + setvar/add (+ readVariable var).
    try testing.expect(targetHasOpcode(stage, "event_whenflagclicked"));
    try testing.expect(targetHasOpcode(stage, "motion_movesteps"));
    try testing.expect(targetHasOpcode(stage, "data_setvariableto"));
    try testing.expect(targetHasOpcode(stage, "operator_add"));
    try testing.expect(targetHasOpcode(stage, "data_variable"));
    // The movesteps shadow carries the numeric literal 10.
    var saw_shadow = false;
    var it = stage.blocks.iterator();
    while (it.next()) |entry| {
        const b = entry.value_ptr;
        if (!strEql(b.opcode, "motion_movesteps")) continue;
        const inp = b.inputs.get("STEPS") orelse continue;
        const sid = inp.at(1).asString();
        const sh = blockById(stage, sid) orelse continue;
        try testing.expectEqualStrings("math_number", sh.opcode);
        const num_field = sh.fields.get("NUM") orelse continue;
        try testing.expectEqual(@as(f64, 10), num_field.at(0).asNumber());
        saw_shadow = true;
    }
    try testing.expect(saw_shadow);

    const sprite = &proj.targets[1];
    try testing.expect(!sprite.is_stage);
    try testing.expectEqualStrings("Sprite1", sprite.name);
    try testing.expectEqual(@as(f64, 10), sprite.x);
    try testing.expectEqual(@as(f64, 20), sprite.y);
    try testing.expect(targetHasOpcode(sprite, "event_whenthisspriteclicked"));
    try testing.expect(targetHasOpcode(sprite, "control_repeat"));
    try testing.expect(targetHasOpcode(sprite, "data_changevariableby"));

    // Monitor object converted to an SB3 monitor entry.
    try testing.expectEqual(@as(usize, 1), proj.monitors.len);
    if (proj.monitors.len > 0) {
        const mon = &proj.monitors[0];
        try testing.expectEqualStrings("data_variable", mon.get("opcode").asString());
        try testing.expectEqualStrings("score", mon.get("params").get("VARIABLE").asString());
        try testing.expectEqualStrings("", mon.get("spriteName").asString());
    }
    // parse_sb3_json delegates SB2 roots transparently.
    const via_sb3 = try xyo.sb3_parser.parseSb3Json(alloc, root, "sb2via3");
    try testing.expectEqual(@as(usize, 2), via_sb3.targets.len);
    // Structured wrapper agrees.
    const wrapped = try xyo.sb2_parser.parseSb2Project(alloc, root, "wrapped");
    try testing.expectEqual(@as(usize, 2), wrapped.project.targets.len);
    // Non-SB2 root rejected by parse_sb2_json.
    const sb3_root = try xyo.json_parse(alloc, k_e2e_project_json);
    try testing.expectError(error.NotSb2Project, xyo.sb2_parser.parseSb2Json(alloc, sb3_root, "x"));
}

// ============================================================================
// 3. MIR core + verifier + JSON round-trip (helpers mirror the C++ suite's)
// ============================================================================

const TM = xyo.TypeMask;
const EM = xyo.EffectMask;
const VT = xyo.ValType;

fn fcNode(id: u32, v: f64) xyo.OpNode {
    return singleNode(.{ .kind = .const_f64, .f64_value = v }, id, .f64, TM.from_f64(v));
}
fn icNode(id: u32, v: i64) xyo.OpNode {
    return singleNode(.{ .kind = .const_i64, .i64_value = v }, id, .i64, TM.NUMBER_INT);
}
fn bcNode(id: u32, v: bool) xyo.OpNode {
    return singleNode(.{ .kind = .const_bool, .bool_value = v }, id, .bool, TM.BOOLEAN);
}
fn scNode(id: u32, s: xyo.StrId) xyo.OpNode {
    return singleNode(.{ .kind = .const_str, .str_value = s }, id, .str, TM.STRING);
}
fn singleNode(op: xyo.Op, id: u32, ty: VT, mask: TM) xyo.OpNode {
    // OpNode.results is a mutable slice in the library; test nodes are
    // short-lived, so back them with page_allocator storage.
    const res = std.heap.page_allocator.alloc(xyo.OpResult, 1) catch unreachable;
    res[0] = .{ .id = id, .ty = ty, .mask = mask };
    return xyo.OpNode.make(op, res);
}
fn voidNode(op: xyo.Op) xyo.OpNode {
    return xyo.OpNode.makeVoid(op);
}
fn nodeWith(op: xyo.Op, results: []const xyo.OpResult) xyo.OpNode {
    return xyo.OpNode.make(op, dupSlice(xyo.OpResult, results));
}
fn dupSlice(comptime T: type, items: []const T) []T {
    // Library structs own mutable slices; test fixtures back them with
    // page_allocator storage (never freed, lives for the test process).
    return std.heap.page_allocator.dupe(T, items) catch unreachable;
}
fn makeRegion(ops: []const xyo.OpNode) xyo.Region {
    return .{ .ops = dupSlice(xyo.OpNode, ops) };
}
fn makeRegionParams(params: []const xyo.BlockParam, ops: []const xyo.OpNode) xyo.Region {
    return .{ .params = dupSlice(xyo.BlockParam, params), .ops = dupSlice(xyo.OpNode, ops) };
}
fn fParam(id: u32) xyo.BlockParam {
    return .{ .id = id, .ty = .f64, .mask = TM.NUMBER_REAL };
}
fn boxRegion(alloc: std.mem.Allocator, r: xyo.Region) !*xyo.Region {
    const p = try alloc.create(xyo.Region);
    p.* = r;
    return p;
}

fn mkVar(alloc: std.mem.Allocator, id: u32, name: []const u8) !xyo.VarDecl {
    return .{
        .id = id,
        .scratch_id = try std.fmt.allocPrint(alloc, "v{d}", .{id}),
        .name = name,
        .scope = .global,
        .initial_number = 0,
        .facts = .{ .type_mask = TM.NONE },
    };
}
fn mkList(id: u32, name: []const u8, init: []const f64, dense: bool) xyo.ListDecl {
    return .{
        .id = id,
        .scratch_id = name,
        .name = name,
        .scope = .global,
        .initial_numbers = dupSlice(f64, init),
        .facts = .{ .elem_mask = TM.NUMBER_REAL, .dense_numeric = dense },
    };
}
fn mkScript(body: xyo.Region) xyo.Script {
    return .{ .id = 0, .hat = xyo.HatKind.green_flag(), .body = body, .may_yield = false };
}
fn mkScriptEx(id: u32, hat: xyo.HatKind, body: xyo.Region, may_yield: bool) xyo.Script {
    return .{ .id = id, .hat = hat, .body = body, .may_yield = may_yield };
}
fn mkModule(alloc: std.mem.Allocator, name: []const u8, vars: []const xyo.VarDecl, lists: []const xyo.ListDecl, procs: []const xyo.Procedure, scripts: []const xyo.Script) !Module {
    var m = Module.empty(name);
    const t = xyo.Target{
        .id = 0,
        .kind = .stage,
        .name = "Stage",
        .variables = dupSlice(xyo.VarDecl, vars),
        .lists = dupSlice(xyo.ListDecl, lists),
        .procedures = dupSlice(xyo.Procedure, procs),
        .scripts = dupSlice(xyo.Script, scripts),
    };
    m.targets = try alloc.dupe(xyo.Target, &.{t});
    return m;
}
fn bodyModule(alloc: std.mem.Allocator, name: []const u8, body: xyo.Region) !Module {
    return mkModule(alloc, name, &.{}, &.{}, &.{}, &.{mkScript(body)});
}
fn bodyModuleVars(alloc: std.mem.Allocator, name: []const u8, body: xyo.Region, vars: []const xyo.VarDecl, lists: []const xyo.ListDecl) !Module {
    return mkModule(alloc, name, vars, lists, &.{}, &.{mkScript(body)});
}
fn verifyOk(m: *Module) bool {
    // The verifier allocates its error slice; page_allocator keeps this
    // sync helper allocation-agnostic (test-process only, tiny slices).
    const r = xyo.verifier.verifyModule(std.heap.page_allocator, m) catch return false;
    return r.ok();
}

fn collectOpsRec(r: *const xyo.Region, kinds: *std.ArrayList(xyo.OpKind), hosts: *std.ArrayList(xyo.HostOp), alloc: std.mem.Allocator) !void {
    for (r.ops) |*n| {
        try kinds.append(alloc, n.op.kind);
        if (n.op.kind == .host) {
            try hosts.append(alloc, n.op.host_op);
        }
        try collectOpsRec(n.op.body, kinds, hosts, alloc);
        try collectOpsRec(n.op.then_region, kinds, hosts, alloc);
        if (n.op.else_region) |b| try collectOpsRec(b, kinds, hosts, alloc);
        try collectOpsRec(n.op.cond_region, kinds, hosts, alloc);
        try collectOpsRec(n.op.body_region, kinds, hosts, alloc);
    }
}
const CollectedOps = struct { kinds: []xyo.OpKind, hosts: []xyo.HostOp };
fn collectScriptOps(alloc: std.mem.Allocator, m: *const Module, script_idx: usize) !CollectedOps {
    var kinds = std.ArrayList(xyo.OpKind).empty;
    var hosts = std.ArrayList(xyo.HostOp).empty;
    if (m.targets.len > 0 and script_idx < m.targets[0].scripts.len) {
        try collectOpsRec(&m.targets[0].scripts[script_idx].body, &kinds, &hosts, alloc);
    }
    return .{ .kinds = kinds.items, .hosts = hosts.items };
}
fn hasKind(ops: []const xyo.OpKind, k: xyo.OpKind) bool {
    for (ops) |o| {
        if (o == k) return true;
    }
    return false;
}
fn hasHostOp(ops: []const xyo.HostOp, h: xyo.HostOp) bool {
    for (ops) |o| {
        if (o == h) return true;
    }
    return false;
}
fn regionHasResultRec(r: *const xyo.Region, id: u32) bool {
    for (r.ops) |*n| {
        for (n.results) |res| {
            if (res.id == id) return true;
        }
        if (regionHasResultRec(n.op.body, id)) return true;
        if (regionHasResultRec(n.op.then_region, id)) return true;
        if (n.op.else_region) |b| {
            if (regionHasResultRec(b, id)) return true;
        }
        if (regionHasResultRec(n.op.cond_region, id)) return true;
        if (regionHasResultRec(n.op.body_region, id)) return true;
    }
    return false;
}

test "mir: e2e parse, lower, verify, opt, print, json round-trip" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const ast = try xyo.sb3_parser.parseSb3JsonText(alloc, k_e2e_project_json, "e2e_counter");
    var m = try xyo.lower_sb3.lowerProject(alloc, &ast);
    try testing.expect(verifyOk(&m));

    _ = try xyo.opt.optimizeModule(alloc, &m);
    try testing.expect(verifyOk(&m));

    const printed = try xyo.printer.printModule(alloc, &m);
    try expectContains(printed, "e2e_counter");
    try expectContains(printed, "@counter");

    const json = try xyo.module_to_json(alloc, &m);
    const text = try xyo.json_stringify_pretty(alloc, &json, 2);
    const reparsed = try xyo.json_parse(alloc, text);
    var rt = try xyo.module_from_json(alloc, reparsed);
    try testing.expectEqualStrings("e2e_counter", rt.name);
    try testing.expect(verifyOk(&rt));
    // Direct (non-text) round-trip too.
    var rt2 = try xyo.module_from_json(alloc, json);
    try testing.expect(verifyOk(&rt2));
    // Garbage JSON does not produce a module.
    const bad = try xyo.json_parse(alloc, "{\"schema_version\":\"nope\"}");
    try testing.expect((xyo.module_from_json(alloc, bad) catch null) == null);
}

test "mir: verifier rejects bad modules" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Unsupported schema version.
    {
        var m = try bodyModule(alloc, "ver", makeRegion(&.{fcNode(0, 1.0)}));
        m.schema_version = 99;
        const r = try xyo.verifier.verifyModule(alloc, &m);
        try testing.expect(!r.ok());
        try testing.expect(r.errors.len > 0);
        if (r.errors.len > 0) try testing.expectEqual(xyo.verifier.VerifyErrorKind.unsupported_version, r.errors[0].kind);
    }
    // Duplicate value id.
    {
        var m = try bodyModule(alloc, "ver", makeRegion(&.{ fcNode(0, 1.0), fcNode(0, 2.0) }));
        const r = try xyo.verifier.verifyModule(alloc, &m);
        try testing.expect(!r.ok());
        var saw_dup = false;
        for (r.errors) |e| {
            if (e.kind == .duplicate_value) saw_dup = true;
        }
        try testing.expect(saw_dup);
    }
    // Undefined value use.
    {
        var m = try bodyModule(alloc, "ver", makeRegion(&.{
            fcNode(0, 1.0),
            singleNode(.{ .kind = .f64_add, .a = 7, .b = 0 }, 1, .f64, TM.NUMBER_REAL),
        }));
        const r = try xyo.verifier.verifyModule(alloc, &m);
        try testing.expect(!r.ok());
        var saw_undef = false;
        for (r.errors) |e| {
            if (e.kind == .undefined_value) saw_undef = true;
        }
        try testing.expect(saw_undef);
    }
    // Invalid variable id (no such VarDecl).
    {
        var m = try bodyModule(alloc, "ver", makeRegion(&.{
            singleNode(.{ .kind = .var_get_f64, .var_id = 3 }, 0, .f64, TM.NUMBER_REAL),
        }));
        try testing.expect(!verifyOk(&m));
    }
    // Invalid list id.
    {
        var m = try bodyModule(alloc, "ver", makeRegion(&.{
            fcNode(0, 1.0),
            voidNode(.{ .kind = .list_push, .list = 2, .value = 0 }),
        }));
        try testing.expect(!verifyOk(&m));
    }
    // A well-formed module passes with zero errors.
    {
        var m = try bodyModule(alloc, "ver", makeRegion(&.{fcNode(0, 1.0)}));
        const r = try xyo.verifier.verifyModule(alloc, &m);
        try testing.expect(r.ok());
        try testing.expectEqual(@as(usize, 0), r.errors.len);
    }
}

test "mir: types and masks" {
    // TypeMask.from_f64 classification.
    try testing.expectEqual(TM.NUMBER_POS_INT, TM.from_f64(3.0));
    try testing.expectEqual(TM.NUMBER_NEG_INT, TM.from_f64(-3.0));
    try testing.expectEqual(TM.NUMBER_POS_FRACT, TM.from_f64(3.5));
    try testing.expectEqual(TM.NUMBER_NEG_FRACT, TM.from_f64(-3.5));
    try testing.expectEqual(TM.NUMBER_ZERO, TM.from_f64(0.0));
    try testing.expectEqual(TM.NUMBER_NEG_ZERO, TM.from_f64(-0.0));
    try testing.expectEqual(TM.NUMBER_POS_INF, TM.from_f64(std.math.inf(f64)));
    try testing.expectEqual(TM.NUMBER_NEG_INF, TM.from_f64(-std.math.inf(f64)));
    try testing.expectEqual(TM.NUMBER_NAN, TM.from_f64(std.math.nan(f64)));
    // Lattice ops.
    try testing.expect(TM.NUMBER_POS_INT.always(TM.NUMBER_INT));
    try testing.expect(TM.NUMBER_POS_INT.sometimes(TM.NUMBER));
    try testing.expect(!TM.NUMBER_POS_INT.sometimes(TM.BOOLEAN));
    try testing.expectEqual(@as(u16, 0x0022), (TM.NUMBER_POS_INT.union_with(TM.NUMBER_NEG_INT)).bits);
    try testing.expectEqual(TM.NUMBER_INT, TM.NUMBER_POS_INT.union_with(TM.NUMBER_NEG_INT).union_with(TM.NUMBER_ZERO).union_with(TM.NUMBER_NEG_ZERO));
    try testing.expectEqual(TM.NUMBER_OR_NAN, TM.NUMBER.union_with(TM.NUMBER_NAN));
    try testing.expectEqual(@as(u16, 0), TM.NONE.bits);
    try testing.expect(TM.NUMBER_OR_NAN.contains(TM.NUMBER));
    // from_val_type mapping.
    try testing.expectEqual(TM.BOOLEAN, TM.from_val_type(.bool));
    try testing.expectEqual(TM.STRING, TM.from_val_type(.str));
    try testing.expectEqual(TM.NUMBER_OR_NAN, TM.from_val_type(.f64));
    // EffectMask predicates.
    try testing.expect((EM.READS_VAR.union_with(EM.WRITES_LIST)).reads_memory());
    try testing.expect(EM.WRITES_VAR.writes_memory());
    try testing.expect(!EM.READS_VAR.writes_memory());
    try testing.expect(EM.MAY_YIELD.contains(EM.MAY_YIELD));
    try testing.expect(EM.PURE.is_pure());
    // IntRange algebra.
    const r = xyo.IntRange{ .min = 1, .max = 5 };
    try testing.expect(r.containsValue(3));
    try testing.expect(!r.containsValue(6));
    try testing.expect(r.containsRange(.{ .min = 2, .max = 4 }));
    try testing.expectEqual(xyo.IntRange{ .min = 1, .max = 9 }, r.union_with(.{ .min = 4, .max = 9 }));
    try testing.expectEqual(xyo.IntRange{ .min = 4, .max = 5 }, r.intersect(.{ .min = 4, .max = 9 }));
    try testing.expect(xyo.IntRange.exactValue(7).isExact());
    // ValType name round-trip.
    const tys = [_]VT{ .any, .f64, .i64, .bool, .str, .color };
    for (tys) |t| {
        const back = xyo.val_type_from_name(xyo.val_type_name(t)).?;
        try testing.expectEqual(t, back);
    }
    try testing.expect(xyo.val_type_from_name("nope") == null);
}

test "mir: module internals" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = Module.empty("internals");
    try testing.expectEqual(@as(u32, 2), m.schema_version);
    const a = try m.intern_string(alloc, "hello");
    const b = try m.intern_string(alloc, "world");
    const a2 = try m.intern_string(alloc, "hello");
    try testing.expectEqual(a, a2); // dedup
    try testing.expect(a != b);
    try testing.expectEqualStrings("hello", m.stringAt(a));
    try testing.expectEqualStrings("<invalid-str>", m.stringAt(9999));
    try m.add_feature(alloc, "list_vec");
    try m.add_feature(alloc, "list_vec"); // dedup
    try testing.expectEqual(@as(usize, 1), m.features.len);

    // Every OpKind has a serde name that maps back.
    var i: u32 = 0;
    while (i < xyo.k_op_kind_count) : (i += 1) {
        const k: xyo.OpKind = @enumFromInt(i);
        const name = xyo.op_kind_serde_name(k);
        const back = xyo.op_kind_from_serde_name(name).?;
        try testing.expectEqual(k, back);
    }
    try testing.expect(xyo.op_kind_from_serde_name("not_an_op") == null);
    try testing.expectEqualStrings("const_f64", xyo.op_kind_serde_name(.const_f64));
    try testing.expectEqualStrings("ctrl_repeat", xyo.op_kind_serde_name(.ctrl_repeat));

    // Every HostOp round-trips through both name forms.
    try testing.expectEqual(@as(usize, xyo.k_host_op_count), xyo.all_host_ops().len);
    for (xyo.all_host_ops()) |h| {
        try testing.expectEqual(h, xyo.host_op_from_name(xyo.host_op_name(h)).?);
        try testing.expectEqual(h, xyo.host_op_from_name(xyo.host_op_serde_name(h)).?);
    }
    try testing.expect(xyo.host_op_from_name("nope.nope") == null);

    // Default effects spot checks.
    try testing.expect((xyo.Op{ .kind = .const_f64, .f64_value = 1.0 }).defaultEffects().is_pure());
    try testing.expect((xyo.Op{ .kind = .var_get, .var_id = 0 }).defaultEffects().contains(EM.READS_VAR));
    try testing.expect((xyo.Op{ .kind = .var_set, .var_id = 0, .a = 0 }).defaultEffects().contains(EM.WRITES_VAR));
    try testing.expect((xyo.Op.makeYield(xyo.YieldKind.loop())).defaultEffects().contains(EM.MAY_YIELD));
    try testing.expect((xyo.Op.host(.MotionMoveSteps, dupSlice(u32, &.{0}))).defaultEffects().contains(EM.WRITES_HOST));
    // Region effect union.
    const reg = makeRegion(&.{ fcNode(0, 1.0), voidNode(.{ .kind = .list_push, .list = 0, .value = 0 }) });
    try testing.expect(xyo.region_effects(&reg).contains(EM.WRITES_LIST));
    // Value-bits helpers.
    try testing.expect(xyo.val.isNumberBits(xyo.val.numBits(2.5)));
    try testing.expectEqual(@as(f64, 2.5), xyo.val.bitsToDoubleUnchecked(xyo.val.numBits(2.5)));
    try testing.expect(xyo.val.isBoolBits(xyo.val.kTrue));
    try testing.expect(xyo.val.isBoolBits(xyo.val.kFalse));
    try testing.expect(!xyo.val.isBoolBits(xyo.val.kNan));
    try testing.expect(xyo.val.isStringBits(xyo.val.kEmptyStr));
    try testing.expect(xyo.val.isNaNBits(xyo.val.kNan));
    try testing.expectEqual(xyo.val.kNan, xyo.val.numCanonicalBits(std.math.nan(f64)));
}

// ============================================================================
// 4. Lowering tests (helpers mirror the C++ suite's TB/makeProject builder,
//    emitting SB3 JSON text and going through parse_sb3_json_text)
// ============================================================================

const InE = struct { name: []const u8, raw: []const u8 };
const FldE = struct { name: []const u8, display: []const u8, fid: []const u8 = "" };
const TB = struct {
    id: []const u8,
    op: []const u8,
    ins: []const InE = &.{},
    flds: []const FldE = &.{},
    next: ?[]const u8 = null,
    parent: ?[]const u8 = null,
    top: bool = false,
};
const VarE = struct { id: []const u8, name: []const u8 };
const ListE = struct { id: []const u8, name: []const u8 };

fn blk(id: []const u8, op: []const u8) TB {
    return .{ .id = id, .op = op };
}
fn blkIn(id: []const u8, op: []const u8, ins: []const InE) TB {
    return .{ .id = id, .op = op, .ins = ins };
}
fn blkInFld(id: []const u8, op: []const u8, ins: []const InE, flds: []const FldE) TB {
    return .{ .id = id, .op = op, .ins = ins, .flds = flds };
}
fn blkFld(id: []const u8, op: []const u8, flds: []const FldE) TB {
    return .{ .id = id, .op = op, .flds = flds };
}
fn jIn(alloc: std.mem.Allocator, block_id: []const u8) ![]const u8 {
    return std.fmt.allocPrint(alloc, "[1,\"{s}\"]", .{block_id});
}
fn jNumIn(alloc: std.mem.Allocator, n: f64) ![]const u8 {
    return std.fmt.allocPrint(alloc, "[1,\"{s}\"]", .{try xyo.cast.numberToString(alloc, n)});
}

fn appendJsonStr(alloc: std.mem.Allocator, out: *std.ArrayList(u8), s: []const u8) !void {
    try out.append(alloc, '"');
    try out.appendSlice(alloc, s);
    try out.append(alloc, '"');
}
fn appendBlockJson(alloc: std.mem.Allocator, out: *std.ArrayList(u8), b: *const TB, parent: ?[]const u8, next: ?[]const u8, top_level: bool) !void {
    try appendJsonStr(alloc, out, b.id);
    try out.appendSlice(alloc, ":{\"opcode\":");
    try appendJsonStr(alloc, out, b.op);
    try out.appendSlice(alloc, ",\"next\":");
    if (next) |n| try appendJsonStr(alloc, out, n) else try out.appendSlice(alloc, "null");
    try out.appendSlice(alloc, ",\"parent\":");
    if (parent) |p| try appendJsonStr(alloc, out, p) else try out.appendSlice(alloc, "null");
    try out.appendSlice(alloc, ",\"inputs\":{");
    for (b.ins, 0..) |in, idx| {
        if (idx > 0) try out.append(alloc, ',');
        try appendJsonStr(alloc, out, in.name);
        try out.appendSlice(alloc, ":");
        try out.appendSlice(alloc, in.raw);
    }
    try out.appendSlice(alloc, "},\"fields\":{");
    for (b.flds, 0..) |f, idx| {
        if (idx > 0) try out.append(alloc, ',');
        try appendJsonStr(alloc, out, f.name);
        try out.appendSlice(alloc, ":[");
        try appendJsonStr(alloc, out, f.display);
        try out.appendSlice(alloc, ",");
        try appendJsonStr(alloc, out, f.fid);
        try out.appendSlice(alloc, "]");
    }
    try out.appendSlice(alloc, "},\"topLevel\":");
    try out.appendSlice(alloc, if (top_level) "true" else "false");
    try out.appendSlice(alloc, "}");
}

fn makeProjectJson(alloc: std.mem.Allocator, chain: []const TB, extra: []const TB, vars: []const VarE, lists: []const ListE, hat_op: []const u8, hat_fields: []const FldE) ![]u8 {
    var out = std.ArrayList(u8).empty;
    try out.appendSlice(alloc, "{\"targets\":[{\"isStage\":true,\"name\":\"Stage\",\"variables\":{");
    for (vars, 0..) |v, idx| {
        if (idx > 0) try out.append(alloc, ',');
        try appendJsonStr(alloc, &out, v.id);
        try out.appendSlice(alloc, ":[");
        try appendJsonStr(alloc, &out, v.name);
        try out.appendSlice(alloc, ",0]");
    }
    try out.appendSlice(alloc, "},\"lists\":{");
    for (lists, 0..) |l, idx| {
        if (idx > 0) try out.append(alloc, ',');
        try appendJsonStr(alloc, &out, l.id);
        try out.appendSlice(alloc, ":[");
        try appendJsonStr(alloc, &out, l.name);
        try out.appendSlice(alloc, ",[]]");
    }
    try out.appendSlice(alloc, "},\"broadcasts\":{},\"blocks\":{");
    // Hat block first.
    const hat = TB{ .id = "hat", .op = hat_op, .flds = hat_fields };
    try appendBlockJson(alloc, &out, &hat, null, if (chain.len > 0) chain[0].id else null, true);
    // Chain: first parented to "hat", linked via next.
    for (chain, 0..) |b, idx| {
        try out.append(alloc, ',');
        const parent = if (idx == 0) "hat" else chain[idx - 1].id;
        const next = if (idx + 1 < chain.len) chain[idx + 1].id else null;
        try appendBlockJson(alloc, &out, &b, parent, next, b.top);
    }
    for (extra) |b| {
        try out.append(alloc, ',');
        try appendBlockJson(alloc, &out, &b, b.parent, b.next, b.top);
    }
    try out.appendSlice(alloc, "}}],\"monitors\":[],\"extensions\":[],\"meta\":{}}");
    return out.items;
}

fn lowerProjectJson(alloc: std.mem.Allocator, json_text: []const u8) !Module {
    const p = try xyo.sb3_parser.parseSb3JsonText(alloc, json_text, "test");
    return try xyo.lower_sb3.lowerProject(alloc, &p);
}

fn hasDeleteCloneStopRec(r: *const xyo.Region) bool {
    for (r.ops) |*n| {
        if (n.op.kind == .ctrl_stop and n.op.stop_kind == .delete_clone) return true;
        if (hasDeleteCloneStopRec(n.op.body)) return true;
        if (hasDeleteCloneStopRec(n.op.then_region)) return true;
        if (n.op.else_region) |b| {
            if (hasDeleteCloneStopRec(b)) return true;
        }
        if (hasDeleteCloneStopRec(n.op.cond_region)) return true;
        if (hasDeleteCloneStopRec(n.op.body_region)) return true;
    }
    return false;
}

test "lowering: motion host ops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text = try makeProjectJson(alloc, &.{
        blkIn("m1", "motion_movesteps", &.{.{ .name = "STEPS", .raw = try jNumIn(alloc, 10) }}),
        blkIn("m2", "motion_turnright", &.{.{ .name = "DEGREES", .raw = try jNumIn(alloc, 15) }}),
        blkIn("m3", "motion_turnleft", &.{.{ .name = "DEGREES", .raw = try jNumIn(alloc, 15) }}),
        blkIn("m4", "motion_goto", &.{.{ .name = "TO", .raw = try jIn(alloc, "_mouse_") }}),
        blkIn("m5", "motion_gotoxy", &.{ .{ .name = "X", .raw = try jNumIn(alloc, 1) }, .{ .name = "Y", .raw = try jNumIn(alloc, 2) } }),
        blkIn("m6", "motion_glideto", &.{ .{ .name = "SECS", .raw = try jNumIn(alloc, 1) }, .{ .name = "TO", .raw = try jIn(alloc, "_mouse_") } }),
        blkIn("m7", "motion_glidesecstoxy", &.{ .{ .name = "SECS", .raw = try jNumIn(alloc, 1) }, .{ .name = "X", .raw = try jNumIn(alloc, 0) }, .{ .name = "Y", .raw = try jNumIn(alloc, 0) } }),
        blkIn("m8", "motion_pointindirection", &.{.{ .name = "DIRECTION", .raw = try jNumIn(alloc, 90) }}),
        blkIn("m9", "motion_pointtowards", &.{.{ .name = "TOWARDS", .raw = try jIn(alloc, "_mouse_") }}),
        blkIn("m10", "motion_changexby", &.{.{ .name = "DX", .raw = try jNumIn(alloc, 10) }}),
        blkIn("m11", "motion_setx", &.{.{ .name = "X", .raw = try jNumIn(alloc, 0) }}),
        blkIn("m12", "motion_changeyby", &.{.{ .name = "DY", .raw = try jNumIn(alloc, 10) }}),
        blkIn("m13", "motion_sety", &.{.{ .name = "Y", .raw = try jNumIn(alloc, 0) }}),
        blk("m14", "motion_ifonedgebounce"),
        blkFld("m15", "motion_setrotationstyle", &.{.{ .name = "STYLE", .display = "left-right" }}),
        blkIn("m16", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "rx") }}),
    }, &.{
        blk("rx", "motion_xposition"),
        blk("ry", "motion_yposition"),
        blk("rd", "motion_direction"),
    }, &.{}, &.{}, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    try testing.expectEqual(@as(usize, 1), m.targets[0].scripts.len);
    const ops = try collectScriptOps(alloc, &m, 0);
    const wants = [_]xyo.HostOp{
        .MotionMoveSteps,     .MotionTurnRight,        .MotionTurnLeft,
        .MotionGoto,          .MotionGotoXY,           .MotionGlideTo,
        .MotionGlideSecsToXY, .MotionPointInDirection, .MotionPointTowards,
        .MotionChangeXBy,     .MotionSetX,             .MotionChangeYBy,
        .MotionSetY,          .MotionIfOnEdgeBounce,   .MotionSetRotationStyle,
        .MotionXPosition,     .LooksSay,
    };
    for (wants) |h| try testing.expect(hasHostOp(ops.hosts, h));
    try testing.expect(m.targets[0].scripts[0].may_yield); // glide yields
}

test "lowering: looks and sound host ops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text = try makeProjectJson(alloc, &.{
        blkIn("l1", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "hi") }}),
        blkIn("l2", "looks_sayforsecs", &.{ .{ .name = "MESSAGE", .raw = try jIn(alloc, "hi") }, .{ .name = "SECS", .raw = try jNumIn(alloc, 2) } }),
        blkIn("l3", "looks_think", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "hmm") }}),
        blkIn("l4", "looks_thinkforsecs", &.{ .{ .name = "MESSAGE", .raw = try jIn(alloc, "hmm") }, .{ .name = "SECS", .raw = try jNumIn(alloc, 1) } }),
        blkIn("l5", "looks_switchcostumeto", &.{.{ .name = "COSTUME", .raw = try jIn(alloc, "c1") }}),
        blk("l6", "looks_nextcostume"),
        blkIn("l7", "looks_switchbackdropto", &.{.{ .name = "BACKDROP", .raw = try jIn(alloc, "b1") }}),
        blkIn("l8", "looks_switchbackdroptoandwait", &.{.{ .name = "BACKDROP", .raw = try jIn(alloc, "b1") }}),
        blk("l9", "looks_nextbackdrop"),
        blkIn("l10", "looks_changesizeby", &.{.{ .name = "CHANGE", .raw = try jNumIn(alloc, 10) }}),
        blkIn("l11", "looks_setsizeto", &.{.{ .name = "SIZE", .raw = try jNumIn(alloc, 100) }}),
        blkInFld("l12", "looks_changeeffectby", &.{.{ .name = "CHANGE", .raw = try jNumIn(alloc, 25) }}, &.{.{ .name = "EFFECT", .display = "color" }}),
        blkInFld("l13", "looks_seteffectto", &.{.{ .name = "VALUE", .raw = try jNumIn(alloc, 50) }}, &.{.{ .name = "EFFECT", .display = "ghost" }}),
        blk("l14", "looks_cleargraphiceffects"),
        blk("l15", "looks_show"),
        blk("l16", "looks_hide"),
        blkFld("l17", "looks_gotofrontback", &.{.{ .name = "FRONT_BACK", .display = "front" }}),
        blkInFld("l18", "looks_goforwardbackwardlayers", &.{.{ .name = "NUM", .raw = try jNumIn(alloc, 1) }}, &.{.{ .name = "FORWARD_BACKWARD", .display = "forward" }}),
        blkIn("s1", "sound_play", &.{.{ .name = "SOUND_MENU", .raw = try jIn(alloc, "pop") }}),
        blkIn("s2", "sound_playuntildone", &.{.{ .name = "SOUND_MENU", .raw = try jIn(alloc, "pop") }}),
        blk("s3", "sound_stopallsounds"),
        blkInFld("s4", "sound_changeeffectby", &.{.{ .name = "VALUE", .raw = try jNumIn(alloc, 10) }}, &.{.{ .name = "EFFECT", .display = "pitch" }}),
        blkInFld("s5", "sound_seteffectto", &.{.{ .name = "VALUE", .raw = try jNumIn(alloc, 10) }}, &.{.{ .name = "EFFECT", .display = "pan" }}),
        blk("s6", "sound_cleareffects"),
        blkIn("s7", "sound_changevolumeby", &.{.{ .name = "VOLUME", .raw = try jNumIn(alloc, -10) }}),
        blkIn("s8", "sound_setvolumeto", &.{.{ .name = "VOLUME", .raw = try jNumIn(alloc, 100) }}),
        blkIn("s9", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "rc") }}),
    }, &.{
        blkFld("rc", "looks_costumenumbername", &.{.{ .name = "NUMBER_NAME", .display = "number" }}),
    }, &.{}, &.{}, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    const ops = try collectScriptOps(alloc, &m, 0);
    const wants = [_]xyo.HostOp{
        .LooksSay,             .LooksSayForSecs,              .LooksThink,             .LooksThinkForSecs,
        .LooksSwitchCostumeTo, .LooksNextCostume,             .LooksSwitchBackdropTo,  .LooksSwitchBackdropToAndWait,
        .LooksNextBackdrop,    .LooksChangeSizeBy,            .LooksSetSizeTo,         .LooksChangeEffectBy,
        .LooksSetEffectTo,     .LooksClearGraphicEffects,     .LooksShow,              .LooksHide,
        .LooksGotoFrontBack,   .LooksGoForwardBackwardLayers, .LooksCostumeNumberName, .SoundPlay,
        .SoundPlayUntilDone,   .SoundStopAllSounds,           .SoundChangeEffectBy,    .SoundSetEffectTo,
        .SoundClearEffects,    .SoundChangeVolumeBy,          .SoundSetVolumeTo,
    };
    for (wants) |h| try testing.expect(hasHostOp(ops.hosts, h));
    try testing.expect(m.targets[0].scripts[0].may_yield);
}

test "lowering: pen host ops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text = try makeProjectJson(alloc, &.{
        blk("p1", "pen_clear"),
        blk("p2", "pen_stamp"),
        blk("p3", "pen_penDown"),
        blkIn("p4", "pen_setPenColorToColor", &.{.{ .name = "COLOR", .raw = try jNumIn(alloc, 0) }}),
        blkInFld("p5", "pen_changePenColorParamBy", &.{.{ .name = "VALUE", .raw = try jNumIn(alloc, 10) }}, &.{.{ .name = "COLOR_PARAM", .display = "color" }}),
        blkInFld("p6", "pen_setPenColorParamTo", &.{.{ .name = "VALUE", .raw = try jNumIn(alloc, 50) }}, &.{.{ .name = "COLOR_PARAM", .display = "saturation" }}),
        blkIn("p7", "pen_changePenSizeBy", &.{.{ .name = "SIZE", .raw = try jNumIn(alloc, 1) }}),
        blkIn("p8", "pen_setPenSizeTo", &.{.{ .name = "SIZE", .raw = try jNumIn(alloc, 1) }}),
        blkIn("p9", "pen_setPenHueToNumber", &.{.{ .name = "HUE", .raw = try jNumIn(alloc, 10) }}),
        blkIn("p10", "pen_changePenShadeBy", &.{.{ .name = "SHADE", .raw = try jNumIn(alloc, 10) }}),
        blk("p11", "pen_penUp"),
    }, &.{}, &.{}, &.{}, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    const ops = try collectScriptOps(alloc, &m, 0);
    const wants = [_]xyo.HostOp{
        .PenClear,              .PenStamp,           .PenDown,         .PenUp,        .PenSetColorToColor,
        .PenChangeColorParamBy, .PenSetColorParamTo, .PenChangeSizeBy, .PenSetSizeTo, .PenSetHueLegacy,
        .PenChangeShadeLegacy,
    };
    for (wants) |h| try testing.expect(hasHostOp(ops.hosts, h));
}

test "lowering: sensing host ops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text = try makeProjectJson(alloc, &.{
        blkIn("q1", "sensing_askandwait", &.{.{ .name = "QUESTION", .raw = try jIn(alloc, "name?") }}),
        blk("q2", "sensing_resettimer"),
        blkFld("q3", "sensing_setdragmode", &.{.{ .name = "DRAG_MODE", .display = "draggable" }}),
        blkIn("q4", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "r1") }}),
    }, &.{
        blkIn("r1", "sensing_touchingobject", &.{.{ .name = "TOUCHINGOBJECTMENU", .raw = try jIn(alloc, "_mouse_") }}),
    }, &.{}, &.{}, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    const ops = try collectScriptOps(alloc, &m, 0);
    try testing.expect(hasHostOp(ops.hosts, .SensingAskAndWait));
    try testing.expect(hasHostOp(ops.hosts, .SensingResetTimer));
    try testing.expect(hasHostOp(ops.hosts, .SensingSetDragMode));
    try testing.expect(hasHostOp(ops.hosts, .SensingTouchingObject));
    try testing.expect(m.targets[0].scripts[0].may_yield);

    // Every other sensing reporter, referenced from its own say block.
    const Reps = struct {
        reporter: TB,
        want: xyo.HostOp,
    };
    const reps = [_]Reps{
        .{ .reporter = blkIn("rr0", "sensing_touchingcolor", &.{ .{ .name = "COLOR", .raw = try jNumIn(alloc, 0) }, .{ .name = "COLOR2", .raw = try jNumIn(alloc, 0) } }), .want = .SensingTouchingColor },
        .{ .reporter = blkIn("rr1", "sensing_coloristouchingcolor", &.{ .{ .name = "COLOR", .raw = try jNumIn(alloc, 0) }, .{ .name = "COLOR2", .raw = try jNumIn(alloc, 0) } }), .want = .SensingColorIsTouchingColor },
        .{ .reporter = blkIn("rr2", "sensing_distanceto", &.{.{ .name = "DISTANCETOMENU", .raw = try jIn(alloc, "_mouse_") }}), .want = .SensingDistanceTo },
        .{ .reporter = blk("rr3", "sensing_answer"), .want = .SensingAnswer },
        .{ .reporter = blkIn("rr4", "sensing_keypressed", &.{.{ .name = "KEY_OPTION", .raw = try jIn(alloc, "space") }}), .want = .SensingKeyPressed },
        .{ .reporter = blk("rr5", "sensing_mousedown"), .want = .SensingMouseDown },
        .{ .reporter = blk("rr6", "sensing_mousex"), .want = .SensingMouseX },
        .{ .reporter = blk("rr7", "sensing_mousey"), .want = .SensingMouseY },
        .{ .reporter = blk("rr8", "sensing_loudness"), .want = .SensingLoudness },
        .{ .reporter = blk("rr9", "sensing_loud"), .want = .SensingLoud },
        .{ .reporter = blk("rr10", "sensing_timer"), .want = .SensingTimer },
        .{ .reporter = blkInFld("rr11", "sensing_of", &.{.{ .name = "OBJECT", .raw = try jIn(alloc, "_stage_") }}, &.{.{ .name = "PROPERTY", .display = "x position" }}), .want = .SensingOf },
        .{ .reporter = blkIn("rr12", "sensing_current", &.{.{ .name = "CURRENTMENU", .raw = try jIn(alloc, "YEAR") }}), .want = .SensingCurrent },
        .{ .reporter = blk("rr13", "sensing_dayssince2000"), .want = .SensingDaysSince2000 },
        .{ .reporter = blk("rr14", "sensing_username"), .want = .SensingUsername },
    };
    var chain = std.ArrayList(TB).empty;
    try chain.append(alloc, blkIn("q1", "sensing_askandwait", &.{.{ .name = "QUESTION", .raw = try jIn(alloc, "name?") }}));
    var extra = std.ArrayList(TB).empty;
    for (reps, 0..) |r, idx| {
        const sid = try std.fmt.allocPrint(alloc, "s{d}", .{idx});
        try chain.append(alloc, blkIn(sid, "looks_say", try alloc.dupe(InE, &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, r.reporter.id) }})));
        try extra.append(alloc, r.reporter);
    }
    const json2 = try makeProjectJson(alloc, chain.items, extra.items, &.{}, &.{}, "event_whenflagclicked", &.{});
    var m2 = try lowerProjectJson(alloc, json2);
    try testing.expect(verifyOk(&m2));
    const ops2 = try collectScriptOps(alloc, &m2, 0);
    for (reps) |r| try testing.expect(hasHostOp(ops2.hosts, r.want));
}

test "lowering: list and variable ops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const vars = [_]VarE{.{ .id = "var1", .name = "my variable" }};
    const lists = [_]ListE{.{ .id = "list1", .name = "my list" }};
    const list_fld = &[_]FldE{.{ .name = "LIST", .display = "my list", .fid = "list1" }};
    const var_fld = &[_]FldE{.{ .name = "VARIABLE", .display = "my variable", .fid = "var1" }};
    const json_text = try makeProjectJson(alloc, &.{
        blkInFld("d1", "data_addtolist", &.{.{ .name = "ITEM", .raw = try jIn(alloc, "a") }}, list_fld),
        blkInFld("d2", "data_insertatlist", &.{ .{ .name = "INDEX", .raw = try jNumIn(alloc, 1) }, .{ .name = "ITEM", .raw = try jIn(alloc, "b") } }, list_fld),
        blkInFld("d3", "data_replaceitemoflist", &.{ .{ .name = "INDEX", .raw = try jNumIn(alloc, 1) }, .{ .name = "ITEM", .raw = try jIn(alloc, "c") } }, list_fld),
        blkInFld("d4", "data_deleteoflist", &.{.{ .name = "INDEX", .raw = try jNumIn(alloc, 1) }}, list_fld),
        blkFld("d5", "data_deletealloflist", list_fld),
        blkInFld("d6", "data_setvariableto", &.{.{ .name = "VALUE", .raw = try jIn(alloc, "g1") }}, var_fld),
        blkInFld("d7", "data_changevariableby", &.{.{ .name = "VALUE", .raw = try jIn(alloc, "g2") }}, var_fld),
        blkFld("d8", "data_showvariable", var_fld),
        blkFld("d9", "data_hidevariable", var_fld),
        blkFld("d10", "data_showlist", list_fld),
        blkFld("d11", "data_hidelist", list_fld),
    }, &.{
        blkInFld("g1", "data_itemoflist", &.{.{ .name = "INDEX", .raw = try jNumIn(alloc, 1) }}, list_fld),
        blkInFld("g2", "data_itemnumoflist", &.{.{ .name = "ITEM", .raw = try jIn(alloc, "a") }}, list_fld),
        blkFld("g3", "data_lengthoflist", list_fld),
        blkInFld("g4", "data_listcontainsitem", &.{.{ .name = "ITEM", .raw = try jIn(alloc, "a") }}, list_fld),
        blkFld("g5", "data_listcontents", list_fld),
    }, &vars, &lists, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    const ops = try collectScriptOps(alloc, &m, 0);
    try testing.expect(hasKind(ops.kinds, .list_push));
    try testing.expect(hasKind(ops.kinds, .list_insert));
    try testing.expect(hasKind(ops.kinds, .list_replace));
    try testing.expect(hasKind(ops.kinds, .list_delete));
    try testing.expect(hasKind(ops.kinds, .list_delete_all));
    try testing.expect(hasKind(ops.kinds, .list_get));
    try testing.expect(hasKind(ops.kinds, .list_index_of));
    try testing.expect(hasKind(ops.kinds, .var_set));
    try testing.expect(hasHostOp(ops.hosts, .DataShowVariable));
    try testing.expect(hasHostOp(ops.hosts, .DataHideVariable));
    try testing.expect(hasHostOp(ops.hosts, .DataShowList));
    try testing.expect(hasHostOp(ops.hosts, .DataHideList));

    const json2 = try makeProjectJson(alloc, &.{
        blkInFld("d1", "data_setvariableto", &.{.{ .name = "VALUE", .raw = try jIn(alloc, "g3") }}, var_fld),
        blkInFld("d2", "data_setvariableto", &.{.{ .name = "VALUE", .raw = try jIn(alloc, "g4") }}, var_fld),
        blkIn("d3", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "g5") }}),
    }, &.{
        blkFld("g3", "data_lengthoflist", list_fld),
        blkInFld("g4", "data_listcontainsitem", &.{.{ .name = "ITEM", .raw = try jIn(alloc, "a") }}, list_fld),
        blkFld("g5", "data_listcontents", list_fld),
    }, &vars, &lists, "event_whenflagclicked", &.{});
    var m2 = try lowerProjectJson(alloc, json2);
    try testing.expect(verifyOk(&m2));
    const ops2 = try collectScriptOps(alloc, &m2, 0);
    try testing.expect(hasKind(ops2.kinds, .list_len));
    try testing.expect(hasKind(ops2.kinds, .list_contains));
    try testing.expect(hasKind(ops2.kinds, .list_contents));
}

test "lowering: string and math ops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const Variant = struct { name: []const u8, kind: xyo.OpKind };
    const variants = [_]Variant{
        .{ .name = "abs", .kind = .f64_abs },
        .{ .name = "floor", .kind = .f64_floor },
        .{ .name = "ceiling", .kind = .f64_ceil },
        .{ .name = "sqrt", .kind = .f64_sqrt },
        .{ .name = "sin", .kind = .f64_sin },
        .{ .name = "cos", .kind = .f64_cos },
        .{ .name = "tan", .kind = .f64_tan },
        .{ .name = "asin", .kind = .f64_asin },
        .{ .name = "acos", .kind = .f64_acos },
        .{ .name = "atan", .kind = .f64_atan },
        .{ .name = "ln", .kind = .f64_ln },
        .{ .name = "log", .kind = .f64_log10 },
        .{ .name = "e ^", .kind = .f64_exp },
        .{ .name = "10 ^", .kind = .f64_pow10 },
    };
    var chain = std.ArrayList(TB).empty;
    var extra = std.ArrayList(TB).empty;
    for (variants, 0..) |v, idx| {
        const sid = try std.fmt.allocPrint(alloc, "say{d}", .{idx});
        const mid = try std.fmt.allocPrint(alloc, "mm{d}", .{idx});
        try chain.append(alloc, blkIn(sid, "looks_say", try alloc.dupe(InE, &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, mid) }})));
        try extra.append(alloc, blkInFld(mid, "operator_mathop", try alloc.dupe(InE, &.{.{ .name = "NUM", .raw = try jNumIn(alloc, 4) }}), try alloc.dupe(FldE, &.{.{ .name = "OPERATOR", .display = v.name }})));
    }
    try chain.append(alloc, blkIn("say_rnd", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "rnd") }}));
    try chain.append(alloc, blkIn("say_join", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "join") }}));
    try chain.append(alloc, blkIn("say_letter", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "letter") }}));
    try chain.append(alloc, blkIn("say_len", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "len") }}));
    try chain.append(alloc, blkIn("say_cont", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "cont") }}));
    try extra.append(alloc, blkIn("rnd", "operator_random", &.{ .{ .name = "FROM", .raw = try jNumIn(alloc, 1) }, .{ .name = "TO", .raw = try jNumIn(alloc, 10) } }));
    try extra.append(alloc, blkIn("join", "operator_join", &.{ .{ .name = "STRING1", .raw = try jIn(alloc, "a") }, .{ .name = "STRING2", .raw = try jIn(alloc, "b") } }));
    try extra.append(alloc, blkIn("letter", "operator_letter_of", &.{ .{ .name = "LETTER", .raw = try jNumIn(alloc, 1) }, .{ .name = "STRING", .raw = try jIn(alloc, "abc") } }));
    try extra.append(alloc, blkIn("len", "operator_length", &.{.{ .name = "STRING", .raw = try jIn(alloc, "abc") }}));
    try extra.append(alloc, blkIn("cont", "operator_contains", &.{ .{ .name = "STRING1", .raw = try jIn(alloc, "abc") }, .{ .name = "STRING2", .raw = try jIn(alloc, "b") } }));

    const json_text = try makeProjectJson(alloc, chain.items, extra.items, &.{}, &.{}, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    const ops = try collectScriptOps(alloc, &m, 0);
    for (variants) |v| try testing.expect(hasKind(ops.kinds, v.kind));
    try testing.expect(hasKind(ops.kinds, .sc_random));
    try testing.expect(hasKind(ops.kinds, .sc_join));
    try testing.expect(hasKind(ops.kinds, .sc_letter_of));
    try testing.expect(hasKind(ops.kinds, .sc_str_len));
    try testing.expect(hasKind(ops.kinds, .sc_str_contains));
}

fn scriptConstF64Of(m: *const Module, script_idx: usize, id: u32) ?f64 {
    const body = &m.targets[0].scripts[script_idx].body;
    for (body.ops) |*n| {
        if (n.op.kind == .const_f64 and n.results.len > 0 and n.results[0].id == id) return n.op.f64_value;
    }
    return null;
}

test "lowering: extension registry" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var reg = xyo.ext.ExtensionRegistry.init(alloc);
    try reg.registerSpec(.{
        .opcode = "music_playNoteForBeats",
        .input_names = &.{ "BEATS", "NOTE" },
        .field_names = &.{},
        .result_type = null,
        .effects = EM.WRITES_HOST.union_with(EM.MAY_YIELD),
    });
    try reg.registerSpec(.{
        .opcode = "tw_getLastKeyPressed",
        .input_names = &.{},
        .field_names = &.{},
        .result_type = .{ .val_type = .str, .mask = TM.STRING },
        .effects = EM.READS_HOST,
    });
    try testing.expectEqual(@as(usize, 2), reg.specs.count());
    try testing.expect(reg.contains("music_playNoteForBeats"));
    try testing.expect(!reg.contains("nope"));

    const json_text = try makeProjectJson(alloc, &.{
        blkIn("e1", "music_playNoteForBeats", &.{ .{ .name = "BEATS", .raw = try jNumIn(alloc, 0.5) }, .{ .name = "NOTE", .raw = try jNumIn(alloc, 60) } }),
        blkIn("e2", "looks_say", &.{.{ .name = "MESSAGE", .raw = try jIn(alloc, "ek") }}),
        blkInFld("e3", "foo_unknownBlock", &.{.{ .name = "FOO", .raw = try jNumIn(alloc, 3) }}, &.{.{ .name = "BAR", .display = "baz" }}),
    }, &.{
        blk("ek", "tw_getLastKeyPressed"),
    }, &.{}, &.{}, "event_whenflagclicked", &.{});
    const p = try xyo.sb3_parser.parseSb3JsonText(alloc, json_text, "test");
    var m = try xyo.lower_sb3.lowerProjectWithExtensions(alloc, &p, &reg);
    try testing.expect(verifyOk(&m));
    const body = &m.targets[0].scripts[0].body;
    var stmt: ?*const xyo.OpNode = null;
    var rep: ?*const xyo.OpNode = null;
    var unk: ?*const xyo.OpNode = null;
    for (body.ops) |*n| {
        if (n.op.kind != .ext_call) continue;
        const oc = m.stringAt(n.op.opcode);
        if (strEql(oc, "music_playNoteForBeats")) stmt = n;
        if (strEql(oc, "tw_getLastKeyPressed")) rep = n;
        if (strEql(oc, "foo_unknownBlock")) unk = n;
    }
    try testing.expect(stmt != null);
    if (stmt) |s| {
        try testing.expect(s.effects.contains(EM.MAY_YIELD));
        try testing.expectEqual(@as(usize, 2), s.op.args.len);
        if (s.op.args.len == 2) {
            try testing.expectEqual(@as(f64, 0.5), scriptConstF64Of(&m, 0, s.op.args[0]).?);
            try testing.expectEqual(@as(f64, 60), scriptConstF64Of(&m, 0, s.op.args[1]).?);
        }
    }
    try testing.expect(rep != null);
    if (rep) |r| {
        try testing.expectEqual(EM.READS_HOST, r.effects);
        try testing.expectEqual(@as(usize, 1), r.results.len);
        if (r.results.len > 0) try testing.expectEqual(VT.str, r.results[0].ty);
    }
    try testing.expect(unk != null);
    if (unk) |u| {
        try testing.expectEqual(EM.ALL, u.effects);
        try testing.expectEqual(@as(usize, 1), u.op.args.len);
        try testing.expectEqual(@as(usize, 1), u.op.fields.len);
        if (u.op.fields.len > 0) {
            try testing.expectEqualStrings("BAR", m.stringAt(u.op.fields[0].first));
            try testing.expectEqualStrings("baz", m.stringAt(u.op.fields[0].second));
        }
    }
    try testing.expect(m.targets[0].scripts[0].may_yield);
}

test "lowering: control and event" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const json_text = try makeProjectJson(alloc, &.{
        blkIn("c1", "control_wait_until", &.{.{ .name = "CONDITION", .raw = try jIn(alloc, "k1") }}),
        blkIn("c2", "control_create_clone_of", &.{.{ .name = "CLONE_OPTION", .raw = try jIn(alloc, "_myself_") }}),
        blk("c3", "control_incr_counter"),
        blk("c4", "control_clear_counter"),
        blkInFld("c5", "control_for", &.{.{ .name = "VALUE", .raw = try jNumIn(alloc, 4) }}, &.{.{ .name = "VARIABLE", .display = "i", .fid = "vari" }}),
        blkIn("c6", "event_broadcast", &.{.{ .name = "BROADCAST_INPUT", .raw = try jIn(alloc, "go") }}),
        blkIn("c7", "event_broadcastandwait", &.{.{ .name = "BROADCAST_INPUT", .raw = try jIn(alloc, "go") }}),
        blk("c8", "control_delete_this_clone"),
    }, &.{
        blk("k1", "sensing_mousedown"),
    }, &.{.{ .id = "vari", .name = "i" }}, &.{}, "event_whenflagclicked", &.{});
    var m = try lowerProjectJson(alloc, json_text);
    try testing.expect(verifyOk(&m));
    const ops = try collectScriptOps(alloc, &m, 0);
    try testing.expect(hasKind(ops.kinds, .ctrl_while));
    try testing.expect(hasHostOp(ops.hosts, .ControlCreateCloneOf));
    try testing.expect(hasHostOp(ops.hosts, .ControlIncrCounter));
    try testing.expect(hasHostOp(ops.hosts, .ControlClearCounter));
    try testing.expect(hasKind(ops.kinds, .ctrl_for_each));
    try testing.expect(hasHostOp(ops.hosts, .EventBroadcast));
    try testing.expect(hasHostOp(ops.hosts, .EventBroadcastAndWait));
    try testing.expect(hasDeleteCloneStopRec(&m.targets[0].scripts[0].body));
    try testing.expect(m.targets[0].scripts[0].may_yield);

    // event_whengreaterthan hat: WhenGreaterThan + edge-activated.
    const json2 = try makeProjectJson(alloc, &.{
        blkIn("s1", "motion_movesteps", &.{.{ .name = "STEPS", .raw = try jNumIn(alloc, 1) }}),
    }, &.{}, &.{}, &.{}, "event_whengreaterthan", &.{.{ .name = "WHENGREATERTHANMENU", .display = "TIMER" }});
    var m2 = try lowerProjectJson(alloc, json2);
    try testing.expect(verifyOk(&m2));
    try testing.expectEqual(@as(usize, 1), m2.targets[0].scripts.len);
    if (m2.targets[0].scripts.len > 0) {
        const s = &m2.targets[0].scripts[0];
        try testing.expectEqual(xyo.HatKind.Kind.when_greater_than, s.hat.kind);
        try testing.expectEqualStrings("TIMER", s.hat.value);
        try testing.expect(s.edge_activated);
    }
}

test "lowering: may_yield propagation" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Pure script: no yield.
    {
        const json_text = try makeProjectJson(alloc, &.{blk("s1", "looks_show")}, &.{}, &.{}, &.{}, "event_whenflagclicked", &.{});
        var m = try lowerProjectJson(alloc, json_text);
        try testing.expect(verifyOk(&m));
        try testing.expect(!m.targets[0].scripts[0].may_yield);
    }
    // control_wait yields.
    {
        const json_text = try makeProjectJson(alloc, &.{
            blkIn("s1", "control_wait", &.{.{ .name = "DURATION", .raw = try jNumIn(alloc, 1) }}),
        }, &.{}, &.{}, &.{}, "event_whenflagclicked", &.{});
        var m = try lowerProjectJson(alloc, json_text);
        try testing.expect(verifyOk(&m));
        try testing.expect(m.targets[0].scripts[0].may_yield);
    }
    // Yielding host op (glide) propagates may_yield.
    {
        const json_text = try makeProjectJson(alloc, &.{
            blkIn("s1", "motion_glidesecstoxy", &.{ .{ .name = "SECS", .raw = try jNumIn(alloc, 1) }, .{ .name = "X", .raw = try jNumIn(alloc, 0) }, .{ .name = "Y", .raw = try jNumIn(alloc, 0) } }),
        }, &.{}, &.{}, &.{}, "event_whenflagclicked", &.{});
        var m = try lowerProjectJson(alloc, json_text);
        try testing.expect(verifyOk(&m));
        try testing.expect(m.targets[0].scripts[0].may_yield);
    }
}

// ============================================================================
// 5. Printer tests
// ============================================================================

fn printerModule(alloc: std.mem.Allocator, name: []const u8, body: xyo.Region) !Module {
    return mkModule(alloc, name, &.{}, &.{}, &.{}, &.{mkScript(body)});
}
fn printerModuleHat(alloc: std.mem.Allocator, name: []const u8, body: xyo.Region, hat: xyo.HatKind) !Module {
    return mkModule(alloc, name, &.{}, &.{}, &.{}, &.{mkScriptEx(0, hat, body, false)});
}

test "printer: arithmetic reads readably" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try printerModule(alloc, "arith", makeRegion(&.{
        fcNode(0, 1.0),
        fcNode(1, 2.0),
        singleNode(.{ .kind = .f64_add, .a = 0, .b = 1 }, 2, .f64, TM.NUMBER_POS_INT),
        voidNode(xyo.Op.makeYield(xyo.YieldKind.wait_poll(.wait_secs))),
    }));
    const out = try xyo.printer.printModule(alloc, &m);
    try expectContains(out, "%2: f64 = f64.add %0, %1");
    try expectContains(out, "%0: f64 = const.f64 1.0");
    try expectContains(out, "yield wait_poll(wait_secs)");
    try expectNotContains(out, "F64Add");
}

test "printer: ctrl_repeat with names" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const loop_body = makeRegionParams(&.{.{ .id = 2, .ty = .f64, .mask = TM.NUMBER_REAL }}, &.{
        singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 3, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{3}) }),
    });
    const body = makeRegion(&.{
        fcNode(0, 3.0),
        fcNode(1, 0.0),
        nodeWith(.{
            .kind = .ctrl_repeat,
            .a = 0,
            .init_args = dupSlice(u32, &.{1}),
            .body = try boxRegion(alloc, loop_body),
        }, &.{.{ .id = 4, .ty = .f64, .mask = TM.NUMBER_REAL }}),
        voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 4 }),
    });
    const v0 = try mkVar(alloc, 0, "counter");
    var m = try mkModule(alloc, "repeat", &.{v0}, &.{}, &.{}, &.{mkScript(body)});
    const out = try xyo.printer.printModule(alloc, &m);
    try expectContains(out, "ctrl.repeat %0 init(%1)");
    try expectContains(out, "^entry(%2: f64)");
    try expectContains(out, "ctrl.continue %3");
    try expectContains(out, "var.set.f64 @counter, %4");
}

test "printer: ctrl_if then/else" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try printerModule(alloc, "cond", makeRegion(&.{
        bcNode(0, true),
        voidNode(.{
            .kind = .ctrl_if,
            .cond = 0,
            .then_region = try boxRegion(alloc, makeRegion(&.{fcNode(1, 1.0)})),
            .else_region = try boxRegion(alloc, makeRegion(&.{fcNode(2, 2.0)})),
        }),
    }));
    const out = try xyo.printer.printModule(alloc, &m);
    try expectContains(out, "ctrl.if %0 {");
    try expectContains(out, "} else {");
}

fn printerListModule(alloc: std.mem.Allocator) !Module {
    return mkModule(alloc, "lists", &.{}, &.{ mkList(0, "A", &.{}, false), mkList(1, "B", &.{}, false), mkList(2, "C", &.{}, false) }, &.{}, &.{mkScript(makeRegion(&.{
        singleNode(.{ .kind = .list_len, .list = 0 }, 0, .f64, TM.NUMBER_POS_INT),
        fcNode(1, 2.0),
        voidNode(.{ .kind = .list_zip, .dst = 2, .lhs = 0, .rhs = 1, .len = 0, .list_bin_op = .add }),
        voidNode(.{ .kind = .list_map_scalar, .dst = 2, .src = 0, .scalar = 1, .len = 0, .list_bin_op = .mul }),
    }))});
}

test "printer: list zip and map scalar" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try printerListModule(alloc);
    const out = try xyo.printer.printModule(alloc, &m);
    try expectContains(out, "list.zip @C = @A + @B (len=%0)");
    try expectContains(out, "list.map.scalar @C = @A * %1 (len=%0)");
}

test "printer: hat when_greater_than" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try printerModuleHat(alloc, "t", makeRegion(&.{}), xyo.HatKind.when_greater_than("LOUDNESS"));
    const out = try xyo.printer.printModule(alloc, &m);
    try expectContains(out, "when_greater_than(\"LOUDNESS\")");
}

test "printer: string ops, f64 math ops, list ops, host ops, ext call" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // String ops.
    {
        var m = try printerModule(alloc, "t", makeRegion(&.{
            singleNode(.{ .kind = .sc_letter_of, .a = 0, .b = 1 }, 2, .any, TM.ANY),
            singleNode(.{ .kind = .sc_str_len, .a = 0 }, 3, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .sc_str_contains, .a = 0, .b = 1 }, 4, .bool, TM.BOOLEAN),
            singleNode(.{ .kind = .sc_random, .a = 0, .b = 1 }, 5, .f64, TM.NUMBER_REAL),
        }));
        const out = try xyo.printer.printModule(alloc, &m);
        try expectContains(out, "sc.letter_of %0, %1");
        try expectContains(out, "sc.str_len %0");
        try expectContains(out, "sc.str_contains %0, %1");
        try expectContains(out, "sc.random %0, %1");
    }
    // f64 math ops.
    {
        var m = try printerModule(alloc, "t", makeRegion(&.{
            singleNode(.{ .kind = .f64_asin, .a = 0 }, 1, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_acos, .a = 0 }, 2, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_atan, .a = 0 }, 3, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_ln, .a = 0 }, 4, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_log10, .a = 0 }, 5, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_exp, .a = 0 }, 6, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_pow10, .a = 0 }, 7, .f64, TM.NUMBER_REAL),
        }));
        const out = try xyo.printer.printModule(alloc, &m);
        const expected = [_][]const u8{ "f64.asin %0", "f64.acos %0", "f64.atan %0", "f64.ln %0", "f64.log10 %0", "f64.exp %0", "f64.pow10 %0" };
        for (expected) |e| try expectContains(out, e);
    }
    // List ops.
    {
        var m = try mkModule(alloc, "t", &.{}, &.{mkList(0, "L", &.{}, false)}, &.{}, &.{mkScript(makeRegion(&.{
            voidNode(.{ .kind = .list_insert, .list = 0, .index = 1, .value = 2 }),
            singleNode(.{ .kind = .list_index_of, .list = 0, .item = 1 }, 3, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .list_contains, .list = 0, .item = 1 }, 4, .bool, TM.BOOLEAN),
            singleNode(.{ .kind = .list_contents, .list = 0 }, 5, .any, TM.ANY),
        }))});
        const out = try xyo.printer.printModule(alloc, &m);
        try expectContains(out, "list.insert @L[%1], %2");
        try expectContains(out, "list.index_of @L, %1");
        try expectContains(out, "list.contains @L, %1");
        try expectContains(out, "list.contents @L");
    }
    // Host ops.
    {
        var m = try printerModule(alloc, "t", makeRegion(&.{
            voidNode(xyo.Op.host(.MotionMoveSteps, dupSlice(u32, &.{0}))),
            singleNode(xyo.Op.host(.SensingMouseX, dupSlice(u32, &.{})), 1, .f64, TM.NUMBER_REAL),
        }));
        const out = try xyo.printer.printModule(alloc, &m);
        try expectContains(out, "motion.move_steps(%0)");
        try expectContains(out, "%1: f64 = sensing.mouse_x()");
    }
    // Ext call.
    {
        var m = try mkModule(alloc, "t", &.{}, &.{mkList(0, "L", &.{}, false)}, &.{}, &.{mkScript(makeRegion(&.{}))});
        const opcode = try m.intern_string(alloc, "music_playNote");
        const field = try m.intern_string(alloc, "NOTE");
        const val = try m.intern_string(alloc, "60");
        m.targets[0].scripts[0].body = makeRegion(&.{
            voidNode(xyo.Op.extCallFields(opcode, dupSlice(u32, &.{ 0, 1 }), dupSlice(xyo.mir.StrPair, &.{.{ .first = field, .second = val }}))),
            voidNode(xyo.Op.extCallFields(opcode, &.{}, &.{})),
        });
        const out = try xyo.printer.printModule(alloc, &m);
        try expectContains(out, "ext.call \"music_playNote\"(%0, %1) [NOTE=\"60\"]");
        try expectContains(out, "ext.call \"music_playNote\"()");
    }
}

// ============================================================================
// 6. Optimization pass tests (key subset)
// ============================================================================

fn repeatNode(alloc: std.mem.Allocator, count: u32, init: []const u32, body: xyo.Region, results: []const struct { id: u32, ty: VT }) !xyo.OpNode {
    var res = std.ArrayList(xyo.OpResult).empty;
    for (results) |r| try res.append(alloc, .{ .id = r.id, .ty = r.ty, .mask = TM.from_val_type(r.ty) });
    return nodeWith(.{
        .kind = .ctrl_repeat,
        .a = count,
        .init_args = dupSlice(u32, init),
        .body = try boxRegion(alloc, body),
    }, res.items);
}

test "opt: const_fold f64 arithmetic" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try bodyModule(alloc, "const_fold_test", makeRegion(&.{
        fcNode(0, 2.0),
        fcNode(1, 3.0),
        singleNode(.{ .kind = .f64_add, .a = 0, .b = 1 }, 2, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .f64_mul, .a = 0, .b = 1 }, 3, .f64, TM.NUMBER_REAL),
        singleNode(.{ .kind = .f64_gt, .a = 1, .b = 0 }, 4, .bool, TM.BOOLEAN),
    }));
    try testing.expectEqual(@as(usize, 3), try xyo.opt.runConstFold(alloc, &m));
    const ops = m.targets[0].scripts[0].body.ops;
    try testing.expectEqual(@as(usize, 5), ops.len);
    try testing.expect(ops[2].op.kind == .const_f64 and ops[2].op.f64_value == 5.0);
    try testing.expect(ops[3].op.kind == .const_f64 and ops[3].op.f64_value == 6.0);
    try testing.expect(ops[4].op.kind == .const_bool and ops[4].op.bool_value);
    try testing.expect(verifyOk(&m));
}

test "opt: const_fold scratch semantics" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try bodyModule(alloc, "scratch_semantics", makeRegion(&.{
        fcNode(0, -7.0),
        fcNode(1, 3.0),
        singleNode(.{ .kind = .f64_mod, .a = 0, .b = 1 }, 2, .f64, TM.NUMBER_REAL),
        fcNode(3, 30.0),
        singleNode(.{ .kind = .f64_sin, .a = 3 }, 4, .f64, TM.NUMBER_REAL),
        fcNode(5, -2.5),
        singleNode(.{ .kind = .f64_round, .a = 5 }, 6, .f64, TM.NUMBER_REAL),
    }));
    try testing.expectEqual(@as(usize, 3), try xyo.opt.runConstFold(alloc, &m));
    const ops = m.targets[0].scripts[0].body.ops;
    // Scratch floored modulo: -7 mod 3 == 2.
    try testing.expect(ops[2].op.kind == .const_f64 and ops[2].op.f64_value == 2.0);
    // Degree-based sin: sin(30deg) == 0.5.
    try testing.expect(ops[4].op.kind == .const_f64 and ops[4].op.f64_value == 0.5);
    // JS Math.round: round(-2.5) == -2.
    try testing.expect(ops[6].op.kind == .const_f64 and ops[6].op.f64_value == -2.0);
    try testing.expect(verifyOk(&m));
}

test "opt: const_fold casts and int/bool" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = Module.empty("casts");
    const numeric = try m.intern_string(alloc, "12.5");
    const nan_str = try m.intern_string(alloc, "abc");
    const body = makeRegion(&.{
        scNode(0, numeric),
        singleNode(.{ .kind = .cast_to_num, .a = 0 }, 1, .f64, TM.NUMBER_OR_NAN),
        scNode(2, nan_str),
        singleNode(.{ .kind = .cast_to_num, .a = 2 }, 3, .f64, TM.NUMBER_OR_NAN),
        icNode(4, 7),
        icNode(5, 6),
        singleNode(.{ .kind = .i64_mul, .a = 4, .b = 5 }, 6, .i64, TM.NUMBER_INT),
        singleNode(.{ .kind = .i64_to_f64, .a = 4 }, 7, .f64, TM.NUMBER_REAL),
        bcNode(8, true),
        bcNode(9, false),
        singleNode(.{ .kind = .bool_and, .a = 8, .b = 9 }, 10, .bool, TM.BOOLEAN),
    });
    m.targets = try alloc.dupe(xyo.Target, &.{.{ .id = 0, .kind = .stage, .name = "Stage", .scripts = dupSlice(xyo.Script, &.{mkScript(body)}) }});
    try testing.expectEqual(@as(usize, 5), try xyo.opt.runConstFold(alloc, &m));
    const ops = m.targets[0].scripts[0].body.ops;
    try testing.expect(ops[1].op.kind == .const_f64 and ops[1].op.f64_value == 12.5);
    // Scratch CastToNum maps NaN -> 0.
    try testing.expect(ops[3].op.kind == .const_f64 and ops[3].op.f64_value == 0.0);
    try testing.expect(ops[6].op.kind == .const_i64 and ops[6].op.i64_value == 42);
    try testing.expect(ops[7].op.kind == .const_f64 and ops[7].op.f64_value == 7.0);
    try testing.expect(ops[10].op.kind == .const_bool and !ops[10].op.bool_value);
    try testing.expect(verifyOk(&m));
}

test "opt: const_fold if with constant condition and repeat non-positive" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Constant-false if folds to the else region's value.
    {
        var m = try bodyModule(alloc, "const_fold_test", makeRegion(&.{
            bcNode(0, false),
            voidNode(.{
                .kind = .ctrl_if,
                .cond = 0,
                .then_region = try boxRegion(alloc, makeRegion(&.{fcNode(1, 1.0)})),
                .else_region = try boxRegion(alloc, makeRegion(&.{fcNode(2, 9.0)})),
            }),
        }));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runConstFold(alloc, &m));
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 2), ops.len);
        try testing.expect(ops[1].op.kind == .const_f64 and ops[1].op.f64_value == 9.0);
        try testing.expect(verifyOk(&m));
    }
    // repeat(0) is removed entirely.
    {
        const m_body = makeRegion(&.{ fcNode(1, 1.0), voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }) });
        var m = try bodyModule(alloc, "const_fold_test", makeRegion(&.{
            fcNode(0, 0.0),
            nodeWith(.{ .kind = .ctrl_repeat, .count = 0, .init_args = dupSlice(u32, &.{}), .body = try boxRegion(alloc, m_body) }, &.{}),
        }));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runConstFold(alloc, &m));
        try testing.expectEqual(@as(usize, 1), m.targets[0].scripts[0].body.ops.len);
        try testing.expect(verifyOk(&m));
    }
}

fn constLoopModule(alloc: std.mem.Allocator, body: xyo.Region, may_yield: bool) !Module {
    var v = try mkVar(alloc, 0, "v");
    v.scratch_id = "v";
    var s = mkScript(body);
    s.may_yield = may_yield;
    return mkModule(alloc, "const_loop_test", &.{v}, &.{}, &.{}, &.{s});
}

test "opt: const_loop folds repeat-100 sum" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // acc = 0; i = 1; repeat 100 { acc += i; i += 1 } => acc = 5050.
    const loop_body = makeRegionParams(&.{ fParam(10), fParam(11) }, &.{
        singleNode(.{ .kind = .f64_add, .a = 10, .b = 11 }, 20, .f64, TM.NUMBER_REAL),
        fcNode(21, 1.0),
        singleNode(.{ .kind = .f64_add, .a = 11, .b = 21 }, 22, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{ 20, 22 }) }),
    });
    const outer = makeRegion(&.{
        fcNode(0, 100.0),
        fcNode(1, 0.0),
        fcNode(2, 1.0),
        try repeatNode(alloc, 0, &.{ 1, 2 }, loop_body, &.{ .{ .id = 30, .ty = .f64 }, .{ .id = 31, .ty = .f64 } }),
    });
    var m = try constLoopModule(alloc, outer, false);
    try testing.expect(verifyOk(&m));
    try testing.expectEqual(@as(usize, 1), try xyo.opt.runConstLoopFold(alloc, &m));
    const ops = m.targets[0].scripts[0].body.ops;
    try testing.expectEqual(@as(usize, 5), ops.len);
    try testing.expect(ops[3].op.kind == .const_f64 and ops[3].op.f64_value == 5050.0);
    try testing.expectEqual(@as(u32, 30), ops[3].results[0].id);
    try testing.expect(ops[4].op.kind == .const_f64 and ops[4].op.f64_value == 101.0);
    try testing.expectEqual(@as(u32, 31), ops[4].results[0].id);
    try testing.expect(verifyOk(&m));
}

test "opt: const_loop folds nested loops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Outer: acc = 0; repeat 3 { acc += inner } where
    // inner: t = 10; repeat 2 { t += 1 } => inner = 12, acc = 36.
    const inner_body = makeRegionParams(&.{fParam(20)}, &.{
        fcNode(21, 1.0),
        singleNode(.{ .kind = .f64_add, .a = 20, .b = 21 }, 23, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{23}) }),
    });
    const outer_body = makeRegionParams(&.{fParam(10)}, &.{
        fcNode(11, 2.0),
        fcNode(12, 10.0),
        try repeatNode(alloc, 11, &.{12}, inner_body, &.{.{ .id = 14, .ty = .f64 }}),
        singleNode(.{ .kind = .f64_add, .a = 10, .b = 14 }, 16, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{16}) }),
    });
    const body = makeRegion(&.{
        fcNode(0, 3.0),
        fcNode(1, 0.0),
        try repeatNode(alloc, 0, &.{1}, outer_body, &.{.{ .id = 3, .ty = .f64 }}),
    });
    var m = try constLoopModule(alloc, body, false);
    try testing.expect(verifyOk(&m));
    try testing.expectEqual(@as(usize, 2), try xyo.opt.runConstLoopFold(alloc, &m));
    const ops = m.targets[0].scripts[0].body.ops;
    try testing.expectEqual(@as(usize, 3), ops.len);
    try testing.expect(ops[2].op.kind == .const_f64 and ops[2].op.f64_value == 36.0);
    try testing.expectEqual(@as(u32, 3), ops[2].results[0].id);
    try testing.expect(verifyOk(&m));
}

test "opt: const_loop does not fold side-effecting loops" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // VarSet body.
    {
        const b = makeRegion(&.{
            fcNode(0, 10.0),
            nodeWith(.{
                .kind = .ctrl_repeat,
                .a = 0,
                .init_args = dupSlice(u32, &.{}),
                .body = try boxRegion(alloc, makeRegion(&.{
                    fcNode(1, 1.0),
                    voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 1 }),
                    voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
                })),
            }, &.{}),
        });
        var m = try constLoopModule(alloc, b, false);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runConstLoopFold(alloc, &m));
        try testing.expect(m.targets[0].scripts[0].body.ops[1].op.kind == .ctrl_repeat);
        try testing.expect(verifyOk(&m));
    }
    // Yield body.
    {
        const b = makeRegion(&.{
            fcNode(0, 10.0),
            nodeWith(.{
                .kind = .ctrl_repeat,
                .a = 0,
                .init_args = dupSlice(u32, &.{}),
                .body = try boxRegion(alloc, makeRegion(&.{
                    voidNode(xyo.Op.makeYield(xyo.YieldKind.loop())),
                    voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
                })),
            }, &.{}),
        });
        var m = try constLoopModule(alloc, b, true);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runConstLoopFold(alloc, &m));
        try testing.expect(m.targets[0].scripts[0].body.ops[1].op.kind == .ctrl_repeat);
    }
    // Host body.
    {
        const b = makeRegion(&.{
            fcNode(0, 10.0),
            nodeWith(.{
                .kind = .ctrl_repeat,
                .a = 0,
                .init_args = dupSlice(u32, &.{}),
                .body = try boxRegion(alloc, makeRegion(&.{
                    fcNode(1, 10.0),
                    voidNode(xyo.Op.host(.MotionMoveSteps, dupSlice(u32, &.{1}))),
                    voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
                })),
            }, &.{}),
        });
        var m = try constLoopModule(alloc, b, false);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runConstLoopFold(alloc, &m));
        try testing.expect(m.targets[0].scripts[0].body.ops[1].op.kind == .ctrl_repeat);
    }
    // Count above the fold limit is kept.
    {
        const loop_body = makeRegionParams(&.{fParam(10)}, &.{
            fcNode(11, 1.0),
            singleNode(.{ .kind = .f64_add, .a = 10, .b = 11 }, 12, .f64, TM.NUMBER_REAL),
            voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{12}) }),
        });
        const outer = makeRegion(&.{
            fcNode(0, 10001.0),
            fcNode(1, 0.0),
            try repeatNode(alloc, 0, &.{1}, loop_body, &.{.{ .id = 30, .ty = .f64 }}),
        });
        var m = try constLoopModule(alloc, outer, false);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runConstLoopFold(alloc, &m));
        try testing.expect(m.targets[0].scripts[0].body.ops[2].op.kind == .ctrl_repeat);
        try testing.expect(verifyOk(&m));
    }
}

test "opt: cse removes duplicate pure ops, preserves impure, remaps nested uses" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Duplicate pure ops eliminated (both constants and adds).
    {
        var m = try bodyModule(alloc, "cse_test", makeRegion(&.{
            fcNode(0, 1.0),
            fcNode(1, 1.0),
            singleNode(.{ .kind = .f64_add, .a = 0, .b = 0 }, 2, .f64, TM.NUMBER_OR_NAN),
            singleNode(.{ .kind = .f64_add, .a = 1, .b = 1 }, 3, .f64, TM.NUMBER_OR_NAN),
        }));
        try testing.expectEqual(@as(usize, 2), try xyo.opt.runCse(alloc, &m));
        try testing.expectEqual(@as(usize, 2), m.targets[0].scripts[0].body.ops.len);
        try testing.expect(verifyOk(&m));
    }
    // Impure var reads are preserved.
    {
        const v0 = try mkVar(alloc, 0, "v");
        var m = try bodyModuleVars(alloc, "cse_test", makeRegion(&.{
            fcNode(0, 1.0),
            singleNode(.{ .kind = .var_get, .var_id = 0 }, 1, .any, TM.ANY),
            singleNode(.{ .kind = .var_get, .var_id = 0 }, 2, .any, TM.ANY),
        }), &.{v0}, &.{});
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runCse(alloc, &m));
        try testing.expectEqual(@as(usize, 3), m.targets[0].scripts[0].body.ops.len);
        try testing.expect(verifyOk(&m));
    }
    // Uses inside nested regions are remapped to the surviving value.
    {
        const then_r = makeRegion(&.{
            singleNode(.{ .kind = .bool_and, .a = 1, .b = 1 }, 10, .bool, TM.BOOLEAN),
        });
        var m = try bodyModule(alloc, "cse_test", makeRegion(&.{
            bcNode(0, true),
            bcNode(1, true),
            voidNode(.{ .kind = .ctrl_if, .cond = 1, .then_region = try boxRegion(alloc, then_r) }),
        }));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runCse(alloc, &m));
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 2), ops.len);
        try testing.expect(ops[1].op.kind == .ctrl_if);
        try testing.expectEqual(@as(u32, 0), ops[1].op.cond);
        const then_region = ops[1].op.then_region;
        try testing.expectEqual(@as(usize, 1), then_region.ops.len);
        if (then_region.ops.len > 0) {
            try testing.expect(then_region.ops[0].op.kind == .bool_and);
            try testing.expectEqual(@as(u32, 0), then_region.ops[0].op.a);
            try testing.expectEqual(@as(u32, 0), then_region.ops[0].op.b);
        }
        try testing.expect(verifyOk(&m));
    }
}

test "opt: dce removes dead pure code, preserves side effects, truncates after return" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Unused pure result removed; used one kept.
    {
        const v0 = try dceVar0(alloc);
        var m = try bodyModuleVars(alloc, "dce_test", makeRegion(&.{
            fcNode(0, 1.0),
            fcNode(1, 2.0),
            singleNode(.{ .kind = .f64_add, .a = 0, .b = 0 }, 2, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_add, .a = 0, .b = 1 }, 3, .f64, TM.NUMBER_REAL),
            voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 3 }),
        }), &.{v0}, &.{});
        const n = try xyo.opt.runDce(alloc, &m);
        try testing.expect(n >= 1);
        const body = &m.targets[0].scripts[0].body;
        try testing.expect(!regionHasResultRec(body, 2));
        try testing.expect(regionHasResultRec(body, 3));
        try testing.expect(verifyOk(&m));
    }
    // Whole dead chain collapses.
    {
        var m = try bodyModule(alloc, "dce_test", makeRegion(&.{
            fcNode(0, 1.0),
            singleNode(.{ .kind = .f64_neg, .a = 0 }, 1, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_neg, .a = 1 }, 2, .f64, TM.NUMBER_REAL),
        }));
        try testing.expectEqual(@as(usize, 3), try xyo.opt.runDce(alloc, &m));
        try testing.expectEqual(@as(usize, 0), m.targets[0].scripts[0].body.ops.len);
        try testing.expect(verifyOk(&m));
    }
    // Side effects preserved; only the dead pure op goes.
    {
        var m = Module.empty("dce_effects");
        const host = try m.intern_string(alloc, "ext.ping");
        const v0 = try dceVar0(alloc);
        const body = makeRegion(&.{
            fcNode(0, 1.0),
            voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 0 }),
            voidNode(.{ .kind = .host_call, .opcode = host, .args = dupSlice(u32, &.{0}) }),
            singleNode(.{ .kind = .f64_neg, .a = 0 }, 1, .f64, TM.NUMBER_REAL),
        });
        m.targets = try alloc.dupe(xyo.Target, &.{.{ .id = 0, .kind = .stage, .name = "Stage", .variables = dupSlice(xyo.VarDecl, &.{v0}), .scripts = dupSlice(xyo.Script, &.{mkScript(body)}) }});
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runDce(alloc, &m));
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 3), ops.len);
        var saw_set = false;
        var saw_host = false;
        for (ops) |*n| {
            if (n.op.kind == .var_set_f64 and n.op.var_id == 0 and n.op.value == 0) saw_set = true;
            if (n.op.kind == .host_call) saw_host = true;
        }
        try testing.expect(saw_set);
        try testing.expect(saw_host);
        try testing.expect(verifyOk(&m));
    }
    // Code after ctrl.return is truncated.
    {
        var m = try bodyModule(alloc, "dce_test", makeRegion(&.{
            fcNode(0, 1.0),
            voidNode(.{ .kind = .ctrl_return, .return_value = 0 }),
            fcNode(1, 2.0),
            singleNode(.{ .kind = .f64_neg, .a = 1 }, 2, .f64, TM.NUMBER_REAL),
        }));
        try testing.expectEqual(@as(usize, 2), try xyo.opt.runDce(alloc, &m));
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 2), ops.len);
        try testing.expect(ops[1].op.kind == .ctrl_return);
        try testing.expect(verifyOk(&m));
    }
}

fn dceVar0(alloc: std.mem.Allocator) !xyo.VarDecl {
    var v = try mkVar(alloc, 0, "v");
    v.scratch_id = "v";
    v.facts.type_mask = TM.NUMBER_REAL;
    return v;
}

fn ifHoistModule(alloc: std.mem.Allocator, else_first: xyo.Op) !Module {
    const then_r = makeRegion(&.{
        singleNode(.{ .kind = .f64_add, .a = 0, .b = 1 }, 3, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 3 }),
    });
    const else_r = makeRegion(&.{
        singleNode(else_first, 4, .f64, TM.NUMBER_REAL),
        voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 4 }),
    });
    const body = makeRegion(&.{
        fcNode(0, 2.0),
        fcNode(1, 3.0),
        bcNode(2, true),
        voidNode(.{
            .kind = .ctrl_if,
            .cond = 2,
            .then_region = try boxRegion(alloc, then_r),
            .else_region = try boxRegion(alloc, else_r),
        }),
    });
    var s = mkScript(body);
    s.restart_existing = true;
    s.single_spawn = true;
    s.warp = true;
    const v0 = try mkVar(alloc, 0, "v");
    return mkModule(alloc, "if_hoist_test", &.{v0}, &.{}, &.{}, &.{s});
}
fn findIfNode(m: *const Module) ?*const xyo.OpNode {
    for (m.targets[0].scripts[0].body.ops) |*n| {
        if (n.op.kind == .ctrl_if) return n;
    }
    return null;
}

test "opt: if_hoist hoists identical leading ops, skips mismatched heads" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Identical leading f64.add in both branches hoists above the if.
    {
        var m = try ifHoistModule(alloc, .{ .kind = .f64_add, .a = 0, .b = 1 });
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runIfHoist(alloc, &m));
        const body = &m.targets[0].scripts[0].body;
        var if_pos: usize = body.ops.len;
        for (body.ops, 0..) |*n, idx| {
            if (n.op.kind == .ctrl_if) if_pos = idx;
        }
        try testing.expect(if_pos != body.ops.len and if_pos > 0);
        if (if_pos != body.ops.len and if_pos > 0) {
            try testing.expect(body.ops[if_pos - 1].op.kind == .f64_add);
            try testing.expectEqual(@as(u32, 0), body.ops[if_pos - 1].op.a);
            try testing.expectEqual(@as(u32, 1), body.ops[if_pos - 1].op.b);
            const hoisted_id = body.ops[if_pos - 1].results[0].id;
            const if_node = findIfNode(&m).?;
            const then_r = if_node.op.then_region;
            try testing.expectEqual(@as(usize, 1), then_r.ops.len);
            if (then_r.ops.len > 0) {
                try testing.expect(then_r.ops[0].op.kind == .var_set_f64);
                try testing.expectEqual(hoisted_id, then_r.ops[0].op.value);
            }
            try testing.expect(if_node.op.else_region != null);
            if (if_node.op.else_region) |else_r| {
                try testing.expectEqual(@as(usize, 1), else_r.ops.len);
                if (else_r.ops.len > 0) {
                    try testing.expect(else_r.ops[0].op.kind == .var_set_f64);
                    try testing.expectEqual(hoisted_id, else_r.ops[0].op.value);
                }
            }
        }
        try testing.expect(verifyOk(&m));
    }
    // Mismatched heads (add vs sub) are left alone.
    {
        var m = try ifHoistModule(alloc, .{ .kind = .f64_sub, .a = 0, .b = 1 });
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runIfHoist(alloc, &m));
        const if_node = findIfNode(&m).?;
        const then_r = if_node.op.then_region;
        try testing.expect(then_r.ops.len > 0);
        if (then_r.ops.len > 0) try testing.expect(then_r.ops[0].op.kind == .f64_add);
        if (if_node.op.else_region) |else_r| {
            try testing.expect(else_r.ops.len > 0);
            if (else_r.ops.len > 0) try testing.expect(else_r.ops[0].op.kind == .f64_sub);
        }
        try testing.expect(verifyOk(&m));
    }
}

test "opt: int_range proves variables and list elems, eliminates redundant floor/ceil" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Variable range proven from constant assignments.
    {
        const v0 = try mkVar(alloc, 0, "v0");
        var m = try bodyModuleVars(alloc, "int_range_test", makeRegion(&.{
            fcNode(0, 2.0),
            fcNode(1, 3.0),
            singleNode(.{ .kind = .f64_add, .a = 0, .b = 1 }, 2, .f64, TM.NUMBER_OR_NAN),
            voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 2 }),
        }), &.{v0}, &.{});
        try testing.expect(verifyOk(&m));
        const n = try xyo.opt.runIntRange(alloc, &m);
        try testing.expect(n >= 1);
        const facts = &m.targets[0].variables[0].facts;
        try testing.expect(facts.int_range != null);
        if (facts.int_range) |r| try testing.expectEqual(xyo.IntRange{ .min = 0, .max = 5 }, r);
        try testing.expectEqual(TM.NUMBER_INT, facts.type_mask);
        try testing.expect(verifyOk(&m));
    }
    // List element range proven from initial values + pushes.
    {
        var l = mkList(0, "l", &.{ 1.0, 2.0 }, false);
        l.scratch_id = "l";
        var m = try bodyModuleVars(alloc, "int_range_test", makeRegion(&.{
            fcNode(0, 5.0),
            voidNode(.{ .kind = .list_push, .list = 0, .value = 0 }),
        }), &.{}, &.{l});
        try testing.expect(verifyOk(&m));
        const n = try xyo.opt.runIntRange(alloc, &m);
        try testing.expect(n >= 1);
        const facts = &m.targets[0].lists[0].facts;
        try testing.expect(facts.elem_int_range != null);
        if (facts.elem_int_range) |r| try testing.expectEqual(xyo.IntRange{ .min = 0, .max = 5 }, r);
        try testing.expect(facts.dense_numeric);
        try testing.expect(verifyOk(&m));
    }
    // floor() of a proven integer is eliminated, operands rewired.
    {
        var m = try bodyModule(alloc, "int_range_test", makeRegion(&.{
            fcNode(0, 4.0),
            singleNode(.{ .kind = .f64_floor, .a = 0 }, 1, .f64, TM.NUMBER_OR_NAN),
            singleNode(.{ .kind = .f64_add, .a = 1, .b = 0 }, 2, .f64, TM.NUMBER_OR_NAN),
        }));
        try testing.expect(verifyOk(&m));
        try testing.expect((try xyo.opt.runIntRange(alloc, &m)) >= 1);
        const ops = m.targets[0].scripts[0].body.ops;
        for (ops) |*n| try testing.expect(n.op.kind != .f64_floor);
        try testing.expect(ops.len > 0);
        if (ops.len > 0) {
            try testing.expect(ops[ops.len - 1].op.kind == .f64_add);
            try testing.expectEqual(@as(u32, 0), ops[ops.len - 1].op.a);
            try testing.expectEqual(@as(u32, 0), ops[ops.len - 1].op.b);
        }
        try testing.expect(verifyOk(&m));
    }
}

fn lvVar(alloc: std.mem.Allocator) !xyo.VarDecl {
    var v = try mkVar(alloc, 0, "v");
    v.facts.type_mask = TM.NUMBER_REAL;
    return v;
}
fn lvModule(alloc: std.mem.Allocator, lists: []const xyo.ListDecl, vars: []const xyo.VarDecl, scripts: []const xyo.Script) !Module {
    return mkModule(alloc, "list_vec_test", vars, lists, &.{}, scripts);
}
fn moduleHasFeature(m: *const Module, f: []const u8) bool {
    for (m.features) |x| {
        if (strEql(x, f)) return true;
    }
    return false;
}

test "opt: list_vec lifts zip-add and map-scalar, rejects yield/push bodies" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Zip-add loop lifts to a single list_zip.
    {
        const fb = makeRegion(&.{
            singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 1, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_to_i64, .a = 1 }, 2, .i64, TM.NUMBER_POS_INT),
            singleNode(.{ .kind = .list_get_f64, .list = 0, .index = 2 }, 3, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .list_get_f64, .list = 1, .index = 2 }, 4, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_add, .a = 3, .b = 4 }, 5, .f64, TM.NUMBER_REAL),
            voidNode(.{ .kind = .list_replace_f64, .list = 2, .index = 2, .value = 5 }),
            voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
        });
        const body = makeRegion(&.{
            fcNode(0, 4.0),
            voidNode(.{ .kind = .ctrl_for_each, .var_id = 0, .count = 0, .init_args = dupSlice(u32, &.{}), .body = try boxRegion(alloc, fb) }),
        });
        var m = try lvModule(alloc, &.{ mkList(0, "a", &.{ 1, 2, 3, 4 }, true), mkList(1, "b", &.{ 1, 2, 3, 4 }, true), mkList(2, "c", &.{ 1, 2, 3, 4 }, true) }, &.{try lvVar(alloc)}, &.{mkScript(body)});
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runListVec(alloc, &m));
        try testing.expect(moduleHasFeature(&m, "list_vec"));
        try testing.expect(verifyOk(&m));
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 3), ops.len);
        if (ops.len == 3) {
            try testing.expect(ops[1].op.kind == .f64_to_i64);
            try testing.expectEqual(@as(u32, 0), ops[1].op.a);
            try testing.expect(ops[2].op.kind == .list_zip);
            try testing.expectEqual(@as(u32, 2), ops[2].op.dst);
            try testing.expectEqual(@as(u32, 0), ops[2].op.lhs);
            try testing.expectEqual(@as(u32, 1), ops[2].op.rhs);
            try testing.expectEqual(xyo.ListBinOp.add, ops[2].op.list_bin_op);
            try testing.expectEqual(ops[1].results[0].id, ops[2].op.len);
        }
    }
    // Map-scalar loop lifts to a single list_map_scalar.
    {
        const fb = makeRegion(&.{
            singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 2, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_to_i64, .a = 2 }, 3, .i64, TM.NUMBER_POS_INT),
            singleNode(.{ .kind = .list_get_f64, .list = 0, .index = 3 }, 4, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_mul, .a = 4, .b = 1 }, 5, .f64, TM.NUMBER_REAL),
            voidNode(.{ .kind = .list_replace_f64, .list = 1, .index = 3, .value = 5 }),
            voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
        });
        const body = makeRegion(&.{
            fcNode(0, 4.0),
            fcNode(1, 2.0),
            voidNode(.{ .kind = .ctrl_for_each, .var_id = 0, .count = 0, .init_args = dupSlice(u32, &.{}), .body = try boxRegion(alloc, fb) }),
        });
        var m = try lvModule(alloc, &.{ mkList(0, "a", &.{ 1, 2, 3, 4 }, true), mkList(1, "c", &.{ 1, 2, 3, 4 }, true) }, &.{try lvVar(alloc)}, &.{mkScript(body)});
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runListVec(alloc, &m));
        try testing.expect(moduleHasFeature(&m, "list_vec"));
        try testing.expect(verifyOk(&m));
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 4), ops.len);
        if (ops.len == 4) {
            try testing.expect(ops[3].op.kind == .list_map_scalar);
            try testing.expectEqual(@as(u32, 1), ops[3].op.dst);
            try testing.expectEqual(@as(u32, 0), ops[3].op.src);
            try testing.expectEqual(xyo.ListBinOp.mul, ops[3].op.list_bin_op);
            try testing.expectEqual(@as(u32, 1), ops[3].op.scalar);
            try testing.expectEqual(ops[2].results[0].id, ops[3].op.len);
        }
    }
    // Yielding and push-containing bodies are rejected.
    {
        const fb1 = makeRegion(&.{
            singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 1, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_to_i64, .a = 1 }, 2, .i64, TM.NUMBER_POS_INT),
            singleNode(.{ .kind = .list_get_f64, .list = 0, .index = 2 }, 3, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .list_get_f64, .list = 1, .index = 2 }, 4, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_add, .a = 3, .b = 4 }, 5, .f64, TM.NUMBER_REAL),
            voidNode(xyo.Op.makeYield(xyo.YieldKind.loop())),
            voidNode(.{ .kind = .list_replace_f64, .list = 2, .index = 2, .value = 5 }),
            voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
        });
        const body1 = makeRegion(&.{
            fcNode(0, 4.0),
            voidNode(.{ .kind = .ctrl_for_each, .var_id = 0, .count = 0, .init_args = dupSlice(u32, &.{}), .body = try boxRegion(alloc, fb1) }),
        });
        const fb2 = makeRegion(&.{
            singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 11, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_to_i64, .a = 11 }, 12, .i64, TM.NUMBER_POS_INT),
            singleNode(.{ .kind = .list_get_f64, .list = 0, .index = 12 }, 13, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .list_get_f64, .list = 1, .index = 12 }, 14, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .f64_add, .a = 13, .b = 14 }, 15, .f64, TM.NUMBER_REAL),
            voidNode(.{ .kind = .list_push, .list = 2, .value = 15 }),
            voidNode(.{ .kind = .list_replace_f64, .list = 2, .index = 12, .value = 15 }),
            voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }),
        });
        const body2 = makeRegion(&.{
            fcNode(10, 4.0),
            voidNode(.{ .kind = .ctrl_for_each, .var_id = 0, .count = 10, .init_args = dupSlice(u32, &.{}), .body = try boxRegion(alloc, fb2) }),
        });
        var m = try lvModule(alloc, &.{ mkList(0, "a", &.{ 1, 2, 3, 4 }, true), mkList(1, "b", &.{ 1, 2, 3, 4 }, true), mkList(2, "c", &.{ 1, 2, 3, 4 }, true) }, &.{try lvVar(alloc)}, &.{
            mkScriptEx(0, xyo.HatKind.green_flag(), body1, true),
            mkScriptEx(1, xyo.HatKind.green_flag(), body2, false),
        });
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runListVec(alloc, &m));
        try testing.expect(!moduleHasFeature(&m, "list_vec"));
        try testing.expect(verifyOk(&m));
        for (m.targets[0].scripts) |*s| {
            var saw_loop = false;
            for (s.body.ops) |*n| {
                if (n.op.kind == .ctrl_for_each) saw_loop = true;
            }
            try testing.expect(saw_loop);
        }
    }
    // Fuse dense-only: list_get+cast_to_num fuses only for dense lists.
    {
        var dense = mkList(0, "dense", &.{ 1, 2, 3, 4 }, true);
        var sparse = mkList(1, "sparse", &.{ 1, 2, 3, 4 }, true);
        sparse.facts.dense_numeric = false;
        _ = &dense;
        const body = makeRegion(&.{
            icNode(0, 1),
            singleNode(.{ .kind = .list_get, .list = 0, .index = 0 }, 1, .any, TM.ANY),
            singleNode(.{ .kind = .cast_to_num, .a = 1 }, 2, .f64, TM.NUMBER_REAL),
            singleNode(.{ .kind = .list_get, .list = 1, .index = 0 }, 3, .any, TM.ANY),
            singleNode(.{ .kind = .cast_to_num, .a = 3 }, 4, .f64, TM.NUMBER_REAL),
        });
        var m = try lvModule(alloc, &.{ dense, sparse }, &.{}, &.{mkScript(body)});
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runFuseListNumeric(alloc, &m));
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
}

fn loopPromoteModule(alloc: std.mem.Allocator, body: xyo.Region, may_yield: bool) !Module {
    var s = mkScript(body);
    s.may_yield = may_yield;
    s.restart_existing = true;
    s.single_spawn = true;
    s.warp = true;
    const v0 = try mkVar(alloc, 0, "v");
    return mkModule(alloc, "loop_promote_test", &.{v0}, &.{}, &.{}, &.{s});
}
fn loopPromoteRepeatBody(alloc: std.mem.Allocator, extra: []const xyo.OpNode) !xyo.Region {
    var ops = std.ArrayList(xyo.OpNode).empty;
    try ops.append(alloc, singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 1, .f64, TM.NUMBER_REAL));
    try ops.append(alloc, fcNode(2, 1.0));
    try ops.append(alloc, singleNode(.{ .kind = .f64_add, .a = 1, .b = 2 }, 3, .f64, TM.NUMBER_REAL));
    try ops.append(alloc, voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 3 }));
    for (extra) |e| try ops.append(alloc, e);
    try ops.append(alloc, voidNode(.{ .kind = .ctrl_continue, .values = dupSlice(u32, &.{}) }));
    return makeRegion(ops.items);
}
fn loopPromoteScriptModule(alloc: std.mem.Allocator, extra: []const xyo.OpNode, may_yield: bool) !Module {
    const body = makeRegion(&.{
        fcNode(0, 10.0),
        nodeWith(.{
            .kind = .ctrl_repeat,
            .a = 0,
            .init_args = dupSlice(u32, &.{}),
            .body = try boxRegion(alloc, try loopPromoteRepeatBody(alloc, extra)),
        }, &.{}),
    });
    return loopPromoteModule(alloc, body, may_yield);
}

test "opt: loop_promote promotes scalar loop var, skips yielding/call bodies" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Scalar var promoted to a loop-carried parameter.
    {
        var m = try loopPromoteScriptModule(alloc, &.{}, false);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 1), try xyo.opt.runLoopPromote(alloc, &m));
        const body = &m.targets[0].scripts[0].body;
        try testing.expectEqual(@as(usize, 4), body.ops.len);
        if (body.ops.len == 4) {
            try testing.expect(body.ops[1].op.kind == .var_get_f64);
            try testing.expect(body.ops[2].op.kind == .ctrl_repeat);
            try testing.expectEqual(@as(usize, 1), body.ops[2].op.init_args.len);
            const rb = body.ops[2].op.body;
            try testing.expectEqual(@as(usize, 1), rb.params.len);
            if (rb.params.len > 0) try testing.expectEqual(VT.f64, rb.params[0].ty);
            try testing.expect(rb.ops.len > 0);
            if (rb.ops.len > 0) {
                try testing.expect(rb.ops[rb.ops.len - 1].op.kind == .ctrl_continue);
                try testing.expectEqual(@as(usize, 1), rb.ops[rb.ops.len - 1].op.values.len);
            }
            try testing.expect(body.ops[3].op.kind == .var_set_f64);
            try testing.expectEqual(@as(u32, 0), body.ops[3].op.var_id);
        }
        try testing.expect(verifyOk(&m));
    }
    // Yielding body is skipped.
    {
        var m = try loopPromoteScriptModule(alloc, &.{voidNode(xyo.Op.makeYield(xyo.YieldKind.loop()))}, true);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runLoopPromote(alloc, &m));
        try testing.expect(m.targets[0].scripts[0].body.ops[1].op.kind == .ctrl_repeat);
        try testing.expectEqual(@as(usize, 0), m.targets[0].scripts[0].body.ops[1].op.init_args.len);
        try testing.expect(verifyOk(&m));
    }
    // Body with a procedure call is skipped.
    {
        var m = try loopPromoteScriptModule(alloc, &.{voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) })}, false);
        try testing.expect(verifyOk(&m));
        try testing.expectEqual(@as(usize, 0), try xyo.opt.runLoopPromote(alloc, &m));
        try testing.expect(verifyOk(&m));
    }
}

fn mkProc(id: u32, code: xyo.StrId, warp: bool, may_yield: bool, recursive: bool, effects: EM, body: xyo.Region) xyo.Procedure {
    return .{
        .id = id,
        .proccode = code,
        .warp = warp,
        .may_yield = may_yield,
        .is_recursive = recursive,
        .effects = effects,
        .body = body,
    };
}
fn procScript(body: xyo.Region, may_yield: bool) xyo.Script {
    var s = mkScript(body);
    s.may_yield = may_yield;
    s.restart_existing = true;
    return s;
}

test "opt: proc_summary pure helper and yield propagation" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    // Pure helper: effects narrow to pure, call site rewritten.
    {
        var m = Module.empty("pure_call");
        const code = try m.intern_string(alloc, "helper %s");
        const helper = mkProc(0, code, false, false, false, EM.ALL, makeRegion(&.{fcNode(0, 1.0)}));
        const script_body = makeRegion(&.{voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) })});
        m.targets = try alloc.dupe(xyo.Target, &.{.{
            .id = 0,
            .kind = .stage,
            .name = "Stage",
            .procedures = dupSlice(xyo.Procedure, &.{helper}),
            .scripts = dupSlice(xyo.Script, &.{procScript(script_body, false)}),
        }});
        try testing.expect(verifyOk(&m));
        const n = try xyo.opt.runProcSummary(alloc, &m);
        try testing.expect(n >= 2);
        const proc = &m.targets[0].procedures[0];
        try testing.expect(proc.effects.is_pure());
        try testing.expect(!proc.may_yield);
        try testing.expect(!proc.is_recursive);
        const call = &m.targets[0].scripts[0].body.ops[0];
        try testing.expect(call.effects.is_pure());
        try testing.expect(!m.targets[0].scripts[0].may_yield);
        try testing.expect(verifyOk(&m));
    }
    // Yield propagates callee -> caller -> script. Mutual recursion is
    // marked recursive and conservatively yielding.
    {
        var m = Module.empty("yield_prop");
        const callee_code = try m.intern_string(alloc, "waiter");
        const caller_code = try m.intern_string(alloc, "caller");
        const callee = mkProc(0, callee_code, false, true, false, EM.ALL, makeRegion(&.{voidNode(xyo.Op.makeYield(xyo.YieldKind.tick()))}));
        var if_node = voidNode(.{
            .kind = .ctrl_if,
            .cond = 0,
            .then_region = try boxRegion(alloc, makeRegion(&.{voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) })})),
        });
        if_node.effects = EM.ALL; // conservative pre-state
        const caller = mkProc(1, caller_code, false, false, false, EM.ALL, makeRegion(&.{
            bcNode(0, true),
            if_node,
            voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) }),
        }));
        m.targets = try alloc.dupe(xyo.Target, &.{.{
            .id = 0,
            .kind = .stage,
            .name = "Stage",
            .procedures = dupSlice(xyo.Procedure, &.{ callee, caller }),
            .scripts = dupSlice(xyo.Script, &.{procScript(makeRegion(&.{voidNode(.{ .kind = .ctrl_call, .proc_id = 1, .args = dupSlice(u32, &.{}) })}), false)}),
        }});
        try testing.expect(verifyOk(&m));
        _ = try xyo.opt.runProcSummary(alloc, &m);
        try testing.expect(m.targets[0].procedures[0].effects.contains(EM.MAY_YIELD));
        try testing.expect(m.targets[0].procedures[0].may_yield);
        try testing.expect(m.targets[0].procedures[1].effects.contains(EM.MAY_YIELD));
        try testing.expect(m.targets[0].procedures[1].may_yield);
        try testing.expect(m.targets[0].procedures[1].body.ops[1].op.kind == .ctrl_if);
        try testing.expect(m.targets[0].procedures[1].body.ops[1].effects.contains(EM.MAY_YIELD));
        for (m.targets[0].procedures[1].body.ops) |*node| {
            if (node.op.kind == .ctrl_call) try testing.expect(node.effects.contains(EM.MAY_YIELD));
        }
        const then_r = m.targets[0].procedures[1].body.ops[1].op.then_region;
        for (then_r.ops) |*inner| {
            try testing.expect(inner.op.kind == .ctrl_call);
            try testing.expect(inner.effects.contains(EM.MAY_YIELD));
        }
        try testing.expect(m.targets[0].scripts[0].may_yield);
        try testing.expect(m.targets[0].scripts[0].body.ops[0].effects.contains(EM.MAY_YIELD));
        try testing.expect(verifyOk(&m));
    }
    // Direct self-recursion: recursive + yielding (non-warp), recursive +
    // pure (warp).
    {
        var m = Module.empty("direct_rec");
        const code = try m.intern_string(alloc, "self");
        m.targets = try alloc.dupe(xyo.Target, &.{.{
            .id = 0,
            .kind = .stage,
            .name = "Stage",
            .procedures = dupSlice(xyo.Procedure, &.{mkProc(0, code, false, false, false, EM.ALL, makeRegion(&.{voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) })}))}),
        }});
        try testing.expect(verifyOk(&m));
        _ = try xyo.opt.runProcSummary(alloc, &m);
        try testing.expect(m.targets[0].procedures[0].is_recursive);
        try testing.expect(m.targets[0].procedures[0].may_yield);
        try testing.expect(verifyOk(&m));
    }
    {
        var m = Module.empty("warp_rec");
        const code = try m.intern_string(alloc, "warped");
        m.targets = try alloc.dupe(xyo.Target, &.{.{
            .id = 0,
            .kind = .stage,
            .name = "Stage",
            .procedures = dupSlice(xyo.Procedure, &.{mkProc(0, code, true, false, false, EM.ALL, makeRegion(&.{voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) })}))}),
        }});
        try testing.expect(verifyOk(&m));
        _ = try xyo.opt.runProcSummary(alloc, &m);
        try testing.expect(m.targets[0].procedures[0].is_recursive);
        try testing.expect(m.targets[0].procedures[0].effects.is_pure());
        try testing.expect(!m.targets[0].procedures[0].may_yield);
        try testing.expect(verifyOk(&m));
    }
}

fn specializeModule(alloc: std.mem.Allocator, body: xyo.Region, var_mask: TM) !Module {
    var v = try mkVar(alloc, 0, "v");
    v.scratch_id = "v";
    v.facts.type_mask = var_mask;
    return mkModule(alloc, "specialize_test", &.{v}, &.{}, &.{}, &.{mkScript(body)});
}
fn specializeNumericBody() xyo.Region {
    return makeRegion(&.{
        singleNode(.{ .kind = .var_get, .var_id = 0 }, 0, .any, TM.NUMBER),
        singleNode(.{ .kind = .const_f64, .f64_value = 1.0 }, 1, .f64, TM.NUMBER_POS_INT),
        singleNode(.{ .kind = .sc_add, .a = 0, .b = 1 }, 2, .any, TM.ANY),
        voidNode(.{ .kind = .var_set, .var_id = 0, .a = 2 }),
    });
}

test "opt: specialize numeric var, mixed var stays generic, redundant casts" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    {
        var m = try specializeModule(alloc, specializeNumericBody(), TM.NUMBER);
        try testing.expect(verifyOk(&m));
        const n = try xyo.opt.runSpecialize(alloc, &m);
        try testing.expect(n >= 3);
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
        var m = try specializeModule(alloc, specializeNumericBody(), TM.ANY);
        try testing.expect(verifyOk(&m));
        _ = try xyo.opt.runSpecialize(alloc, &m);
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 4), ops.len);
        if (ops.len == 4) {
            try testing.expect(ops[0].op.kind == .var_get);
            try testing.expectEqual(VT.any, ops[0].results[0].ty);
            try testing.expect(ops[2].op.kind == .sc_add);
            try testing.expect(ops[3].op.kind == .var_set);
        }
        try testing.expect(verifyOk(&m));
    }
    {
        const body = makeRegion(&.{
            bcNode(0, true),
            singleNode(.{ .kind = .cast_to_bool, .a = 0 }, 1, .bool, TM.BOOLEAN),
            singleNode(.{ .kind = .const_f64, .f64_value = 2.0 }, 2, .f64, TM.NUMBER_POS_INT),
            singleNode(.{ .kind = .cast_to_num, .a = 2 }, 3, .f64, TM.NUMBER),
            voidNode(.{ .kind = .var_set, .var_id = 0, .a = 3 }),
        });
        var m = try specializeModule(alloc, body, TM.ANY);
        try testing.expect(verifyOk(&m));
        try testing.expect((try xyo.opt.runSpecialize(alloc, &m)) >= 2);
        try testing.expect(verifyOk(&m));
    }
}

fn typeFlowModule(alloc: std.mem.Allocator, body: xyo.Region, var_mask: TM) !Module {
    var v = try mkVar(alloc, 0, "v");
    v.scratch_id = "v";
    v.facts.type_mask = var_mask;
    return mkModule(alloc, "type_flow_test", &.{v}, &.{}, &.{}, &.{mkScript(body)});
}

test "opt: type_flow narrows masks and updates var decl" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    {
        const body = makeRegion(&.{
            singleNode(.{ .kind = .const_f64, .f64_value = 5.0 }, 0, .f64, TM.ANY),
            singleNode(.{ .kind = .f64_neg, .a = 0 }, 1, .f64, TM.ANY),
            singleNode(.{ .kind = .const_bool, .bool_value = true }, 2, .bool, TM.ANY),
            singleNode(.{ .kind = .bool_not, .a = 2 }, 3, .bool, TM.ANY),
            singleNode(.{ .kind = .const_i64, .i64_value = 7 }, 4, .i64, TM.ANY),
            singleNode(.{ .kind = .i64_to_f64, .a = 4 }, 5, .f64, TM.ANY),
            singleNode(.{ .kind = .cast_to_num, .a = 0 }, 6, .f64, TM.ANY),
            singleNode(.{ .kind = .cast_box, .a = 2 }, 7, .any, TM.ANY),
        });
        var m = try typeFlowModule(alloc, body, TM.ANY);
        const n = try xyo.opt.runTypeFlow(alloc, &m);
        try testing.expect(n >= 8);
        const ops = m.targets[0].scripts[0].body.ops;
        try testing.expectEqual(@as(usize, 8), ops.len);
        if (ops.len == 8) {
            try testing.expectEqual(TM.NUMBER_POS_INT, ops[0].results[0].mask);
            try testing.expectEqual(TM.NUMBER_OR_NAN, ops[1].results[0].mask);
            try testing.expectEqual(TM.BOOLEAN, ops[2].results[0].mask);
            try testing.expectEqual(TM.BOOLEAN, ops[3].results[0].mask);
            try testing.expectEqual(TM.NUMBER_POS_INT, ops[4].results[0].mask);
            try testing.expectEqual(TM.NUMBER, ops[6].results[0].mask);
            try testing.expectEqual(TM.BOOLEAN, ops[7].results[0].mask);
        }
        try testing.expect(verifyOk(&m));
    }
    {
        const body = makeRegion(&.{
            singleNode(.{ .kind = .const_f64, .f64_value = 2.0 }, 0, .f64, TM.ANY),
            voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 0 }),
        });
        var m = try typeFlowModule(alloc, body, TM.ANY);
        try testing.expect((try xyo.opt.runTypeFlow(alloc, &m)) >= 2);
        try testing.expectEqual(TM.NUMBER_POS_INT, m.targets[0].variables[0].facts.type_mask);
        try testing.expect(verifyOk(&m));
    }
}

test "opt: full pipeline smoke" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    const ast = try xyo.sb3_parser.parseSb3JsonText(alloc, k_e2e_project_json, "pipe");
    var m = try xyo.lower_sb3.lowerProject(alloc, &ast);
    const stats = try xyo.opt.optimizeModule(alloc, &m);
    try testing.expect(verifyOk(&m));
    const text = try xyo.opt.formatOptStats(alloc, stats);
    try expectContains(text, "OptStats {");
}

// ============================================================================
// 7. Dependency analysis tests
// ============================================================================

const analysis = xyo.analysis;
const MemKey = analysis.MemKey;

fn depsScript(id: u32, hat: xyo.HatKind, ops: []const xyo.OpNode) xyo.Script {
    var s = mkScriptEx(id, hat, makeRegion(ops), false);
    s.restart_existing = true;
    s.warp = true;
    return s;
}
fn depsVar(alloc: std.mem.Allocator, id: u32, name: []const u8, scope: xyo.VariableScope) !xyo.VarDecl {
    var v = try mkVar(alloc, id, name);
    v.scope = scope;
    v.scratch_id = try std.fmt.allocPrint(alloc, "v_{d}", .{id});
    return v;
}
fn depsTarget(id: u32, name: []const u8, kind: xyo.TargetKind, vars: []const xyo.VarDecl, scripts: []const xyo.Script) xyo.Target {
    return .{ .id = id, .kind = kind, .name = name, .variables = dupSlice(xyo.VarDecl, vars), .scripts = dupSlice(xyo.Script, scripts) };
}
fn moduleWithTargets(alloc: std.mem.Allocator, name: []const u8, targets: []const xyo.Target) !Module {
    var m = Module.empty(name);
    m.targets = try alloc.dupe(xyo.Target, targets);
    return m;
}

test "deps: disjoint var writes separate groups; read-read no conflict" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    {
        var m = try moduleWithTargets(alloc, "disjoint", &.{
            depsTarget(0, "Stage", .stage, &.{ try depsVar(alloc, 0, "a", .global), try depsVar(alloc, 1, "b", .global) }, &.{
                depsScript(0, xyo.HatKind.green_flag(), &.{ fcNode(0, 1.0), voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 0 }) }),
                depsScript(1, xyo.HatKind.green_flag(), &.{ fcNode(0, 2.0), voidNode(.{ .kind = .var_set_f64, .var_id = 1, .value = 0 }) }),
            }),
        });
        const g = try analysis.analyzeDependencies(alloc, &m);
        try testing.expectEqual(@as(usize, 0), g.conflicts.len);
        try testing.expectEqual(@as(usize, 2), g.parallel_groups.len);
        if (g.parallel_groups.len == 2) {
            try testing.expectEqualSlices(usize, &.{0}, g.parallel_groups[0]);
            try testing.expectEqualSlices(usize, &.{1}, g.parallel_groups[1]);
        }
        try testing.expect(g.scripts[0].workerSafe());
        try testing.expect(g.scripts[1].workerSafe());
    }
    {
        var m = try moduleWithTargets(alloc, "rr", &.{
            depsTarget(0, "Stage", .stage, &.{try depsVar(alloc, 0, "x", .global)}, &.{
                depsScript(0, xyo.HatKind.green_flag(), &.{singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 0, .f64, TM.NUMBER)}),
                depsScript(1, xyo.HatKind.green_flag(), &.{singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 0, .f64, TM.NUMBER)}),
            }),
        });
        const g = try analysis.analyzeDependencies(alloc, &m);
        try testing.expectEqual(@as(usize, 0), g.conflicts.len);
        try testing.expectEqual(@as(usize, 2), g.parallel_groups.len);
    }
}

test "deps: write-read on a global conflicts" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var m = try moduleWithTargets(alloc, "global_wr", &.{
        depsTarget(0, "Stage", .stage, &.{try depsVar(alloc, 0, "score", .global)}, &.{
            depsScript(0, xyo.HatKind.green_flag(), &.{ fcNode(0, 5.0), voidNode(.{ .kind = .var_set_f64, .var_id = 0, .value = 0 }) }),
        }),
        depsTarget(1, "Sprite1", .sprite, &.{try depsVar(alloc, 0, "score", .global)}, &.{
            depsScript(0, xyo.HatKind.green_flag(), &.{singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 0, .f64, TM.NUMBER)}),
        }),
    });
    const g = try analysis.analyzeDependencies(alloc, &m);
    try testing.expectEqual(@as(usize, 1), g.conflicts.len);
    if (g.conflicts.len > 0) {
        try testing.expectEqual(@as(usize, 0), g.conflicts[0].a);
        try testing.expectEqual(@as(usize, 1), g.conflicts[0].b);
    }
    try testing.expectEqual(@as(usize, 1), g.parallel_groups.len);
    if (g.parallel_groups.len > 0) try testing.expectEqualSlices(usize, &.{ 0, 1 }, g.parallel_groups[0]);
}

test "deps: fine-grained target fields; sensing_of var-dynamic note" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    {
        var m = try moduleWithTargets(alloc, "fields", &.{
            depsTarget(1, "Sprite1", .sprite, &.{}, &.{
                depsScript(0, xyo.HatKind.green_flag(), &.{ fcNode(0, 10.0), voidNode(xyo.Op.host(.MotionSetX, dupSlice(u32, &.{0}))) }),
                depsScript(1, xyo.HatKind.green_flag(), &.{singleNode(xyo.Op.host(.LooksCostumeNumberName, dupSlice(u32, &.{})), 0, .any, TM.ANY)}),
            }),
        });
        const g = try analysis.analyzeDependencies(alloc, &m);
        try testing.expectEqual(@as(usize, 0), g.conflicts.len);
        try testing.expectEqual(@as(usize, 2), g.parallel_groups.len);
        try testing.expect(g.scripts[0].main_thread);
        try testing.expect(!g.scripts[0].workerSafe());
        try testing.expect(g.scripts[1].workerSafe());
    }
    {
        var m = try moduleWithTargets(alloc, "sensing_of", &.{
            depsTarget(1, "Sprite1", .sprite, &.{}, &.{
                depsScript(0, xyo.HatKind.green_flag(), &.{singleNode(xyo.Op.host(.SensingOf, dupSlice(u32, &.{})), 0, .any, TM.ANY)}),
            }),
        });
        const g = try analysis.analyzeDependencies(alloc, &m);
        try testing.expectEqual(@as(usize, 1), g.scripts.len);
        if (g.scripts.len > 0) {
            try testing.expect(g.scripts[0].var_dynamic);
            try testing.expect(g.scripts[0].has_unknown);
            var saw_note = false;
            for (g.scripts[0].notes) |n| {
                if (n.kind == .var_dynamic) saw_note = true;
            }
            try testing.expect(saw_note);
        }
    }
}

test "deps: broadcast and clone spawn edges; recursive procedure guard" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    {
        var m = Module.empty("spawns");
        const go_sid = try m.intern_string(alloc, "go");
        m.targets = try alloc.dupe(xyo.Target, &.{
            depsTarget(1, "Sprite1", .sprite, &.{}, &.{
                depsScript(0, xyo.HatKind.green_flag(), &.{
                    scNode(0, go_sid),
                    voidNode(xyo.Op.host(.EventBroadcast, dupSlice(u32, &.{0}))),
                    voidNode(xyo.Op.host(.ControlCreateCloneOf, dupSlice(u32, &.{}))),
                }),
                depsScript(1, xyo.HatKind.broadcast("go"), &.{}),
                depsScript(2, xyo.HatKind.clone_start(), &.{}),
            }),
        });
        const g = try analysis.analyzeDependencies(alloc, &m);
        var saw_broadcast = false;
        var saw_clone = false;
        for (g.spawn_edges) |e| {
            if (e.a == 0 and e.b == 1 and e.kind.kind == .broadcast and strEql(e.kind.value, "go")) saw_broadcast = true;
            if (e.a == 0 and e.b == 2 and e.kind.kind == .clone) saw_clone = true;
        }
        try testing.expect(saw_broadcast);
        try testing.expect(saw_clone);
        const dot = try g.toDot(alloc);
        try expectContains(dot, "broadcast:go");
        try expectContains(dot, "clone");
        try expectContains(dot, "graph dependencies");
    }
    {
        var m = Module.empty("rec");
        const p_sid = try m.intern_string(alloc, "loop");
        const proc = mkProc(0, p_sid, true, false, true, EM.READS_VAR, makeRegion(&.{
            singleNode(.{ .kind = .var_get_f64, .var_id = 0 }, 0, .f64, TM.NUMBER),
            voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) }),
        }));
        var t = depsTarget(0, "Stage", .stage, &.{try depsVar(alloc, 0, "x", .global)}, &.{
            depsScript(0, xyo.HatKind.green_flag(), &.{voidNode(.{ .kind = .ctrl_call, .proc_id = 0, .args = dupSlice(u32, &.{}) })}),
        });
        t.procedures = dupSlice(xyo.Procedure, &.{proc});
        m.targets = try alloc.dupe(xyo.Target, &.{t});
        const g = try analysis.analyzeDependencies(alloc, &m);
        try testing.expectEqual(@as(usize, 1), g.scripts.len);
        if (g.scripts.len > 0) {
            var found = false;
            for (g.scripts[0].reads) |k| {
                if (MemKey.eql(k, MemKey.varKey(0, 0))) found = true;
            }
            try testing.expect(found);
        }
    }
}

fn pairSum3(i: usize, j: usize) bool {
    return i + j == 3;
}

test "deps: union-find, conflict graph, memkey ordering and JSON" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var uf = try analysis.UnionFind.init(alloc, 4);
    uf.unite(0, 2);
    uf.unite(1, 3);
    try testing.expect(uf.same(0, 2));
    try testing.expect(!uf.same(0, 1));
    try testing.expectEqual(@as(usize, 0), uf.find(2));
    const comps = try uf.components(alloc);
    try testing.expectEqual(@as(usize, 2), comps.len);
    if (comps.len == 2) {
        try testing.expectEqualSlices(usize, &.{ 0, 2 }, comps[0]);
        try testing.expectEqualSlices(usize, &.{ 1, 3 }, comps[1]);
    }
    uf.unite(2, 3);
    const comps2 = try uf.components(alloc);
    try testing.expectEqual(@as(usize, 1), comps2.len);
    if (comps2.len == 1) try testing.expectEqualSlices(usize, &.{ 0, 1, 2, 3 }, comps2[0]);

    const cg = try analysis.buildConflictGraph(alloc, 4, pairSum3);
    try testing.expect(cg.conflictsWith(0, 3));
    try testing.expect(cg.conflictsWith(1, 2));
    try testing.expect(!cg.conflictsWith(0, 1));
    const groups = try cg.groups(alloc);
    try testing.expectEqual(@as(usize, 2), groups.len);
    if (groups.len == 2) {
        try testing.expectEqualSlices(usize, &.{ 0, 3 }, groups[0]);
        try testing.expectEqualSlices(usize, &.{ 1, 2 }, groups[1]);
    }
    const dot = try analysis.conflictGraphToDot(alloc, &cg, &.{ "a", "b", "c", "d" });
    try expectContains(dot, "graph");
    try expectContains(dot, "--");

    // MemKey ordering: kind first, then target, then id.
    try testing.expect(MemKey.order(MemKey.varKey(0, 1), MemKey.varKey(0, 2)) == .lt);
    try testing.expect(MemKey.order(MemKey.varKey(9, 9), MemKey.listKey(0, 0)) == .lt);
    try testing.expect(MemKey.eql(MemKey.global(.pen), MemKey.global(.pen)));
    try testing.expect(!MemKey.eql(MemKey.makeField(1, .x), MemKey.makeField(1, .y)));

    // MemKey / SpawnKind JSON shapes.
    const vk = try analysis.memKeyToJson(alloc, MemKey.varKey(0, 7));
    try testing.expectEqualStrings("var", vk.get("kind").asString());
    try testing.expectEqual(@as(f64, 0), vk.get("target_id").asNumber());
    try testing.expectEqual(@as(f64, 7), vk.get("var_id").asNumber());
    const fk = try analysis.memKeyToJson(alloc, MemKey.makeField(2, .x));
    try testing.expectEqualStrings("field", fk.get("kind").asString());
    try testing.expectEqualStrings("x", fk.get("field").asString());
    const gk = try analysis.memKeyToJson(alloc, MemKey.global(.pen));
    try testing.expectEqualStrings("global", gk.get("kind").asString());
    try testing.expectEqualStrings("pen", gk.get("key").asString());
    const sk = try analysis.spawnKindToJson(alloc, .{ .kind = .broadcast, .value = "go" });
    try testing.expectEqualStrings("broadcast", sk.get("kind").asString());
    try testing.expectEqualStrings("go", sk.get("value").asString());
}

test "deps: summary conflicts, safety predicates, note dedup, graph JSON" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var a = analysis.ScriptSummary{ .writes = @constCast(&[_]MemKey{MemKey.varKey(0, 0)}) };
    var b = analysis.ScriptSummary{ .reads = @constCast(&[_]MemKey{MemKey.varKey(0, 0)}) };
    try testing.expect(a.conflictsMemory(&b)); // write-read
    var c = analysis.ScriptSummary{ .reads = @constCast(&[_]MemKey{MemKey.varKey(0, 0)}) };
    try testing.expect(!b.conflictsMemory(&c)); // read-read is fine
    try testing.expect(a.conflictsMemory(&a)); // write-write

    var s = analysis.ScriptSummary{};
    try testing.expect(s.safe());
    try testing.expect(s.workerSafe());
    s.main_thread = true;
    try testing.expect(s.safe());
    try testing.expect(!s.workerSafe());
    s.main_thread = false;
    s.has_unknown = true;
    try testing.expect(!s.safe());

    // Note dedup by (kind, op).
    var n = analysis.ScriptSummary{};
    try n.pushNote(alloc, .var_dynamic, "sensing_of", "d1");
    try n.pushNote(alloc, .var_dynamic, "sensing_of", "d2");
    try testing.expectEqual(@as(usize, 1), n.notes.len);

    // Whole-graph JSON: conflicts are [a,b] pairs.
    var graph = analysis.DependencyGraph{
        .scripts = dupSlice(analysis.ScriptSummary, &.{ a, b }),
        .conflicts = dupSlice(analysis.ConflictEdge, &.{.{ .a = 0, .b = 1, .keys = &.{} }}),
    };
    const gj = try analysis.dependencyGraphToJson(alloc, &graph);
    try testing.expect(gj.has("scripts"));
    try testing.expect(gj.has("conflicts"));
    try testing.expectEqual(@as(f64, 1), gj.get("conflicts").at(0).at(1).asNumber());
}

// ============================================================================
// 9. Analysis helpers: FlowGraph + cfg type hint
// ============================================================================

const flow = xyo.flow_graph;
const NavCtx = struct { blocks: []const flow.BlockNavInfo };
fn navLookup(ctx: *anyopaque, id: []const u8, out: *flow.BlockNavInfo) bool {
    const self: *const NavCtx = @ptrCast(@alignCast(ctx));
    for (self.blocks) |b| {
        if (strEql(b.id, id)) {
            out.* = b;
            return true;
        }
    }
    return false;
}
fn nav(id: []const u8, opcode: []const u8, next: []const u8) flow.BlockNavInfo {
    return .{ .id = id, .opcode = opcode, .next = next };
}
fn navSub(id: []const u8, opcode: []const u8, next: []const u8, substack: []const u8) flow.BlockNavInfo {
    return .{ .id = id, .opcode = opcode, .next = next, .substack = substack };
}
fn flowNodeOf(g: *const flow.FlowGraph, block_id: []const u8) ?u32 {
    const nodes = (g.block_nodes.get(block_id) orelse return null);
    if (nodes.len == 0) return null;
    return nodes[0];
}
fn flowHasKind(g: *const flow.FlowGraph, kind: flow.FlowNodeKind) bool {
    for (g.nodes) |n| {
        if (n.kind == kind) return true;
    }
    return false;
}

test "flow_graph: linear chain dominance" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var ctx = NavCtx{ .blocks = &.{
        nav("a", "looks_say", "b"),
        nav("b", "looks_show", "c"),
        nav("c", "looks_hide", ""),
    } };
    const g = try flow.buildFlowGraphFromLookup(alloc, @ptrCast(&ctx), navLookup, "a", 1024);
    try testing.expect(!g.truncated);
    const a = flowNodeOf(&g, "a").?;
    const b = flowNodeOf(&g, "b").?;
    const c = flowNodeOf(&g, "c").?;
    try testing.expect(g.dominates(g.entry, a));
    try testing.expect(g.dominates(g.entry, g.entry));
    try testing.expect(g.dominates(a, a));
    try testing.expect(g.dominates(a, b));
    try testing.expect(g.dominates(a, c));
    try testing.expect(!g.dominates(c, a));
    try testing.expect(!g.dominates(b, a));
    try testing.expect(g.dominates(b, c));
    // Out-of-range ids never dominate.
    try testing.expect(!g.dominates(9999, a));
    try testing.expect(!g.dominates(a, 9999));
}

test "flow_graph: loop latch wiring" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var ctx = NavCtx{ .blocks = &.{
        navSub("r", "control_repeat", "after", "body1"),
        nav("body1", "looks_say", "body2"),
        nav("body2", "looks_show", ""),
        nav("after", "looks_hide", ""),
    } };
    const g = try flow.buildFlowGraphFromLookup(alloc, @ptrCast(&ctx), navLookup, "r", 1024);
    try testing.expect(flowHasKind(&g, .loop_latch));
    const r = flowNodeOf(&g, "r").?;
    const body1 = flowNodeOf(&g, "body1").?;
    const body2 = flowNodeOf(&g, "body2").?;
    const after = flowNodeOf(&g, "after").?;
    var latch: ?u32 = null;
    for (g.nodes, 0..) |n, idx| {
        if (n.kind == .loop_latch) latch = @intCast(idx);
    }
    try testing.expect(latch != null);
    if (latch) |l| {
        try testing.expect(sliceContainsU32(g.nodes[l].successors, r));
        try testing.expect(sliceContainsU32(g.nodes[l].predecessors, body2));
        try testing.expect(g.dominates(g.entry, l));
    }
    try testing.expect(g.dominates(r, after)); // zero-iteration exit still passes r
    try testing.expect(!g.dominates(after, body1));
    try testing.expect(g.dominates(r, body1));
}

test "flow_graph: if branches and truncation" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    {
        var ctx = NavCtx{ .blocks = &.{
            navSub("i", "control_if", "after", "then1"),
            nav("then1", "looks_say", ""),
            nav("after", "looks_hide", ""),
        } };
        const g = try flow.buildFlowGraphFromLookup(alloc, @ptrCast(&ctx), navLookup, "i", 1024);
        const i = flowNodeOf(&g, "i").?;
        const then1 = flowNodeOf(&g, "then1").?;
        const after = flowNodeOf(&g, "after").?;
        try testing.expect(g.dominates(i, then1));
        try testing.expect(g.dominates(i, after));
        try testing.expect(!g.dominates(then1, after)); // after is also reached by skipping
        try testing.expect(!g.dominates(after, then1));
    }
    {
        var ctx = NavCtx{ .blocks = &.{
            nav("a", "looks_say", "b"),
            nav("b", "looks_say", "c"),
            nav("c", "looks_say", "d"),
            nav("d", "looks_say", "e"),
            nav("e", "looks_say", ""),
        } };
        const g = try flow.buildFlowGraphFromLookup(alloc, @ptrCast(&ctx), navLookup, "a", 4);
        try testing.expect(g.truncated);
        try testing.expect(flowHasKind(&g, .barrier));
        // Unknown first block: no statements, still a valid entry->exit graph.
        const g2 = try flow.buildFlowGraphFromLookup(alloc, @ptrCast(&ctx), navLookup, "zzz", 1024);
        try testing.expect(g2.truncated);
        try testing.expect(flowHasKind(&g2, .barrier));
        try testing.expect(g2.dominates(g2.entry, g2.entry));
    }
}

test "cfg: numeric shadow worth analyzing" {
    const worth = xyo.cfg_type_hint.cfgNumericShadowWorthAnalyzing;
    try testing.expect(worth(3, 1));
    try testing.expect(worth(6, 3));
    try testing.expect(worth(100, 2));
    try testing.expect(!worth(2, 1)); // too few numeric uses
    try testing.expect(!worth(5, 3)); // ratio < 2
    try testing.expect(!worth(10, 0)); // zero unknown writes
    try testing.expect(!worth(0, 1));
    try testing.expect(!worth(0, 0));
}

// ============================================================================
// 8. Dialect IR & passes
// ============================================================================

const dx = xyo.dialect;

const DialectFixture = struct {
    alloc: std.mem.Allocator,
    m: dx.Module,
    b: dx.Builder,
    func: *dx.Function,

    fn init(alloc: std.mem.Allocator) !*DialectFixture {
        // Heap-allocate: Builder holds a *Module into this fixture, so the
        // fixture must not move after the builder is bound to it.
        const fx = try alloc.create(DialectFixture);
        fx.alloc = alloc;
        fx.m = dx.Module.init(alloc);
        fx.b = dx.Builder.init(&fx.m);
        fx.func = try fx.m.createFunction("main", &.{}, &.{});
        fx.b.setBlock(fx.func.body);
        return fx;
    }
};

test "dialect: builder, verify, print, registry, types, attrs" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var fx = try DialectFixture.init(alloc);
    const a = try fx.b.cstNum(2.0);
    const bv = try fx.b.cstNum(3.0);
    const sum = try fx.b.add(a, bv);
    _ = try fx.b.createTerminator("func.return", &.{sum}, &.{});
    try testing.expect(dx.verify(&fx.m, null));
    var vr: dx.VerifyResult = .{};
    try testing.expect(dx.verifyWithResult(&fx.m, &vr));
    try testing.expect(vr.ok);
    try testing.expect(fx.m.function("main") != null);
    const out = try fx.m.print(alloc);
    try expectContains(out, "func.func @main");
    try expectContains(out, "\"xyo.add\"");
    try expectContains(out, "\"xyo.const\"");
    // Dialect registry predicates.
    try testing.expect(dx.isPure("xyo.add"));
    try testing.expect(!dx.isPure("xyo.getvar"));
    try testing.expect(dx.isReadOnly("xyo.getvar"));
    try testing.expect(dx.opinfo.isPure("xyo.mul"));
    try testing.expect(dx.isTerminator("func.return"));
    try testing.expectEqual(@as(usize, 2), dx.regionCount("xyo.if"));
    try testing.expectEqual(@as(usize, 0), dx.regionCount("xyo.add"));
    try testing.expect(dx.isRegionOp("xyo.repeat"));
    // Type names.
    try testing.expectEqualStrings("!xyo.value", dx.Type.value().name());
    try testing.expectEqualStrings("!xyo.f64", dx.Type.f64().name());
    try testing.expectEqualStrings("!xyo.bool", dx.Type.boolean().name());
    // Attr constructors.
    try testing.expect(dx.Attr.integer(4).isInt());
    try testing.expectEqual(@as(i64, 4), dx.Attr.integer(4).asInt(0));
    try testing.expect(dx.Attr.real(1.5).isDouble());
    try testing.expectEqualStrings("s", dx.Attr.string("s").asStr());
    // Builder var accessors + truthy identity on bool.
    const tv = try fx.b.truthy(dx.Value{});
    _ = tv;
    try testing.expect(fx.m.opCount() >= 4);
}

test "dialect: verify rejects invalid SSA use" {
    var arena = std.heap.ArenaAllocator.init(testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();
    var fx = try DialectFixture.init(alloc);
    const c = try fx.b.cstNum(1.0);
    _ = try fx.b.add(dx.Value{}, c); // empty operand: invalid SSA use
    _ = try fx.b.createTerminator("func.return", &.{c}, &.{});
    var errs = std.ArrayList(dx.Diagnostic).empty;
    try testing.expect(!dx.verify(&fx.m, &errs));
    try testing.expect(errs.items.len > 0);
}

test "dialect: canonicalize folds const add" {
    if (comptime @hasDecl(dx, "canonicalize")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        var fx = try DialectFixture.init(alloc);
        const a = try fx.b.cstNum(2.0);
        const bv = try fx.b.cstNum(3.0);
        const sum = try fx.b.add(a, bv);
        _ = try fx.b.createTerminator("func.return", &.{sum}, &.{});
        var st = dx.PassStats{};
        try dx.canonicalize(alloc, &fx.m, &st);
        try testing.expect(st.folded >= 1);
        try testing.expect(dx.verify(&fx.m, null));
        const out = try fx.m.print(alloc);
        try expectNotContains(out, "\"xyo.add\"");
        // Folded constant is the NaN-boxed bits of 5.0.
        const bits = try std.fmt.allocPrint(alloc, "{d}", .{@as(i64, @bitCast(xyo.val.numBits(5.0)))});
        try expectContains(out, bits);
    } else {
        return error.SkipZigTest;
    }
}

test "dialect: cse removes duplicates; dce removes dead pure ops" {
    if (comptime @hasDecl(dx, "cse") and @hasDecl(dx, "dce")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        {
            var fx = try DialectFixture.init(alloc);
            const one = try fx.b.cstNum(1.0);
            const s1 = try fx.b.add(one, one);
            const s2 = try fx.b.add(one, one);
            const total = try fx.b.add(s1, s2);
            _ = try fx.b.createTerminator("func.return", &.{total}, &.{});
            var st = dx.PassStats{};
            try dx.cse(alloc, &fx.m, &st);
            try testing.expect(st.cse >= 1);
            try testing.expect(dx.verify(&fx.m, null));
            const out = try fx.m.print(alloc);
            try testing.expectEqual(@as(usize, 2), countOccurrences(out, "\"xyo.add\""));
        }
        {
            var fx = try DialectFixture.init(alloc);
            const c = try fx.b.cstNum(7.0);
            const dead = try fx.b.add(c, c); // unused
            _ = dead;
            _ = try fx.b.createTerminator("func.return", &.{c}, &.{});
            var st = dx.PassStats{};
            try dx.dce(alloc, &fx.m, &st);
            try testing.expect(st.dce >= 1);
            try testing.expect(dx.verify(&fx.m, null));
            const out = try fx.m.print(alloc);
            try expectNotContains(out, "\"xyo.add\"");
        }
    } else {
        return error.SkipZigTest;
    }
}

test "dialect: hoist_if_duplicates" {
    if (comptime @hasDecl(dx, "hoistIfDuplicates")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        var fx = try DialectFixture.init(alloc);
        const x = try fx.b.getVar("v1", "counter");
        const dup = try fx.b.add(x, x); // parent-scope pure computation
        const cond = try fx.b.cst(xyo.val.kTrue);
        const if_op = try fx.b.createE("xyo.if", &.{cond}, &.{}, &.{});
        {
            const tr = try if_op.addRegion(alloc);
            const tb = try tr.addBlock(alloc);
            var hb = dx.Builder.init(&fx.m);
            hb.setBlock(tb);
            const v = try hb.add(x, x);
            try hb.setVar("y", "y", v);
            _ = try hb.createTerminator("xyo.yield", &.{}, &.{});
        }
        {
            const er = try if_op.addRegion(alloc);
            const eb = try er.addBlock(alloc);
            var eb2 = dx.Builder.init(&fx.m);
            eb2.setBlock(eb);
            const v = try eb2.add(x, x);
            try eb2.setVar("y", "y", v);
            _ = try eb2.createTerminator("xyo.yield", &.{}, &.{});
        }
        _ = try fx.b.createTerminator("func.return", &.{dup}, &.{});
        try testing.expect(dx.verify(&fx.m, null));
        var st = dx.PassStats{};
        try dx.hoist_if_duplicates(alloc, &fx.m, &st);
        try testing.expect(st.cse >= 2);
        try testing.expect(dx.verify(&fx.m, null));
        // Only the parent computation remains.
        const out = try fx.m.print(alloc);
        try testing.expectEqual(@as(usize, 1), countOccurrences(out, "\"xyo.add\""));
    } else {
        return error.SkipZigTest;
    }
}

test "dialect: promote_numeric_loop_vars" {
    if (comptime @hasDecl(dx, "promoteNumericLoopVars")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        var fx = try DialectFixture.init(alloc);
        const cnt = try fx.b.cstNum(10.0);
        const loop = try fx.b.createE("xyo.repeat", &.{cnt}, &.{}, &.{.{ .key = "warp", .value = dx.Attr.integer(1) }});
        const rg = try loop.addRegion(alloc);
        const body = try rg.addBlock(alloc);
        {
            var lb = dx.Builder.init(&fx.m);
            lb.setBlock(body);
            const v = try lb.getVar("v1", "counter");
            const one = try lb.cstNum(1.0);
            const s = try lb.add(v, one);
            try lb.setVar("v1", "counter", s);
            _ = try lb.createTerminator("xyo.loop_yield", &.{}, &.{});
            _ = try lb.createTerminator("xyo.yield", &.{}, &.{});
        }
        _ = try fx.b.createTerminator("func.return", &.{cnt}, &.{});
        try testing.expect(dx.verify(&fx.m, null));
        var st = dx.PassStats{};
        try dx.promote_numeric_loop_vars(alloc, &fx.m, &st);
        try testing.expect(st.promotedVars >= 1);
        try testing.expect(dx.verify(&fx.m, null));
    } else {
        return error.SkipZigTest;
    }
}

test "dialect: standard pipeline standalone" {
    if (comptime @hasDecl(dx, "runStandardPipeline")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        // No runtime hooks are registered anywhere in this TU: the pure default
        // evaluator must be in place (standalone mode).
        try testing.expect(dx.getEvalHooks().add != null);
        try testing.expect(dx.getEvalHooks().to_num != null);
        var fx = try DialectFixture.init(alloc);
        const a = try fx.b.cstNum(2.0);
        const bv = try fx.b.cstNum(3.0);
        const sum = try fx.b.add(a, bv);
        const dead = try fx.b.add(a, sum); // dead after folding
        _ = dead;
        _ = try fx.b.createTerminator("func.return", &.{sum}, &.{});
        var st = dx.PassStats{};
        try dx.run_standard_pipeline(alloc, &fx.m, &st);
        try testing.expect(st.folded >= 1);
        try testing.expect(dx.verify(&fx.m, null));
        const out = try fx.m.print(alloc);
        try expectNotContains(out, "\"xyo.add\"");
    } else {
        return error.SkipZigTest;
    }
}

fn addForEach(fx: *DialectFixture, count: f64, warp: bool) !*dx.Op {
    const n = try fx.b.cstNum(count);
    const attrs = [_]dx.AttrEntry{
        .{ .key = "id", .value = dx.Attr.string("i") },
        .{ .key = "name", .value = dx.Attr.string("i") },
    };
    // scratch_build attaches no warp attribute to for_each, only a warped
    // loop_yield; reproduce that actual IR shape.
    const loop = try fx.b.createE("xyo.for_each", &.{n}, &.{}, &attrs);
    const r = try loop.addRegion(fx.alloc);
    const body = try r.addBlock(fx.alloc);
    var lb = dx.Builder.init(&fx.m);
    lb.setBlock(body);
    const s = try lb.getVar("s", "s");
    const four = try lb.cstNum(4.0);
    try lb.setVar("s", "s", try lb.add(s, four));
    if (warp) {
        _ = try lb.createTerminator("xyo.loop_yield", &.{}, &.{.{ .key = "warp", .value = dx.Attr.integer(1) }});
    } else {
        _ = try lb.createTerminator("xyo.loop_yield", &.{}, &.{});
    }
    _ = try lb.createTerminator("xyo.yield", &.{}, &.{});
    return loop;
}

fn hasTopLevelConstSet(fx: *DialectFixture, id: []const u8, value: f64) bool {
    const want = xyo.val.numCanonicalBits(value);
    for (fx.func.body.?.ops.items) |op| {
        if (!strEql(op.name, "xyo.setvar")) continue;
        if (!strEql(op.attrStr("id"), id)) continue;
        if (op.operands.items.len == 0) continue;
        const operand_op = op.operands.items[0].op orelse continue;
        if (!strEql(operand_op.name, "xyo.const")) continue;
        if (@as(u64, @bitCast(operand_op.attrInt("bits", 0))) == want) return true;
    }
    return false;
}

test "dialect: constloop folds warp for_each, skips non-warp" {
    if (comptime @hasDecl(dx, "runStandardPipeline")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        {
            var fx = try DialectFixture.init(alloc);
            try fx.b.setVar("i", "i", try fx.b.cstNum(-87.0));
            try fx.b.setVar("s", "s", try fx.b.cstNum(0.0));
            const loop = try addForEach(fx, 82.0, true);
            _ = try fx.b.createTerminator("func.return", &.{loop.operands.items[0]}, &.{});
            try testing.expect(dx.verify(&fx.m, null));
            try dx.run_standard_pipeline(alloc, &fx.m, null);
            try testing.expect(dx.verify(&fx.m, null));
            const out = try fx.m.print(alloc);
            try expectNotContains(out, "\"xyo.for_each\"");
            try testing.expect(hasTopLevelConstSet(fx, "i", 82.0));
            try testing.expect(hasTopLevelConstSet(fx, "s", 328.0));
        }
        {
            var fx = try DialectFixture.init(alloc);
            try fx.b.setVar("i", "i", try fx.b.cstNum(-87.0));
            try fx.b.setVar("s", "s", try fx.b.cstNum(0.0));
            const loop = try addForEach(fx, 82.0, false);
            _ = try fx.b.createTerminator("func.return", &.{loop.operands.items[0]}, &.{});
            try testing.expect(dx.verify(&fx.m, null));
            try dx.run_standard_pipeline(alloc, &fx.m, null);
            try testing.expect(dx.verify(&fx.m, null));
            const out = try fx.m.print(alloc);
            try expectContains(out, "\"xyo.for_each\"");
        }
    } else {
        return error.SkipZigTest;
    }
}

test "dialect: constloop folds warp repeat" {
    if (comptime @hasDecl(dx, "runStandardPipeline")) {
        var arena = std.heap.ArenaAllocator.init(testing.allocator);
        defer arena.deinit();
        const alloc = arena.allocator();
        var fx = try DialectFixture.init(alloc);
        try fx.b.setVar("x", "x", try fx.b.cstNum(0.0));
        const count = try fx.b.cstNum(3.0);
        const loop = try fx.b.createE("xyo.repeat", &.{count}, &.{}, &.{.{ .key = "warp", .value = dx.Attr.integer(1) }});
        const body = try (try loop.addRegion(alloc)).addBlock(alloc);
        {
            var bb = dx.Builder.init(&fx.m);
            bb.setBlock(body);
            const x = try bb.getVar("x", "x");
            const one = try bb.cstNum(1.0);
            try bb.setVar("x", "x", try bb.add(x, one));
            _ = try bb.createTerminator("xyo.loop_yield", &.{}, &.{.{ .key = "warp", .value = dx.Attr.integer(1) }});
            _ = try bb.createTerminator("xyo.yield", &.{}, &.{});
        }
        _ = try fx.b.createTerminator("func.return", &.{count}, &.{});
        try testing.expect(dx.verify(&fx.m, null));
        try dx.run_standard_pipeline(alloc, &fx.m, null);
        try testing.expect(dx.verify(&fx.m, null));
        const out = try fx.m.print(alloc);
        try expectNotContains(out, "\"xyo.repeat\"");
        try testing.expect(hasTopLevelConstSet(fx, "x", 3.0));
    } else {
        return error.SkipZigTest;
    }
}
