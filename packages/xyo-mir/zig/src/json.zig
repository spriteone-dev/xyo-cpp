// xyo-mir: minimal JSON DOM parser/serializer (UTF-8 input).
// Numbers are f64, strings are owned UTF-8 byte slices ([]u8).
// Port of packages/xyo-mir/include/xyo_mir/json.hpp + src/json.cpp
// (the hand-written native parser path; the C++ yyjson fast path has no
// Zig equivalent and is not reproduced).
//
// Ownership: a parsed JsonValue owns its strings, array slice and object
// map (keys included). Call `deinit(allocator)` to release. On any parse
// error the parser frees everything it built, so callers own nothing.

const std = @import("std");
const Allocator = std.mem.Allocator;
const testing = std.testing;

pub const JsonArray = []JsonValue;
pub const JsonObject = std.StringHashMap(JsonValue);

pub const ParseError = error{ InvalidJson, OutOfMemory };

pub const JsonValue = union(enum) {
    null,
    bool: bool,
    number: f64,
    string: []u8,
    array: JsonArray,
    object: JsonObject,

    /// Shared null returned by `get`/`at` for missing keys/indices
    /// (mirrors the C++ static kNull).
    pub const null_value: JsonValue = .null;

    pub fn deinit(self: *JsonValue, allocator: Allocator) void {
        switch (self.*) {
            .null, .bool, .number => {},
            .string => |s| allocator.free(s),
            .array => |a| {
                for (a) |*e| e.deinit(allocator);
                allocator.free(a);
            },
            .object => |*o| {
                var it = o.iterator();
                while (it.next()) |kv| {
                    allocator.free(kv.key_ptr.*);
                    kv.value_ptr.deinit(allocator);
                }
                o.deinit();
            },
        }
        self.* = .null;
    }

    pub fn isNull(self: *const JsonValue) bool {
        return self.* == .null;
    }
    pub fn isBool(self: *const JsonValue) bool {
        return self.* == .bool;
    }
    pub fn isNumber(self: *const JsonValue) bool {
        return self.* == .number;
    }
    pub fn isString(self: *const JsonValue) bool {
        return self.* == .string;
    }
    pub fn isArray(self: *const JsonValue) bool {
        return self.* == .array;
    }
    pub fn isObject(self: *const JsonValue) bool {
        return self.* == .object;
    }

    pub fn asBool(self: *const JsonValue) bool {
        return if (self.* == .bool) self.bool else false;
    }
    pub fn asNumber(self: *const JsonValue) f64 {
        return if (self.* == .number) self.number else 0.0;
    }
    pub fn asString(self: *const JsonValue) []const u8 {
        return if (self.* == .string) self.string else "";
    }
    pub fn asArray(self: *const JsonValue) []const JsonValue {
        return if (self.* == .array) self.array else &[_]JsonValue{};
    }
    /// For non-objects, a shared empty map (never mutated through this
    /// accessor; mirrors the C++ static kEmpty). Its allocator is never
    /// used to allocate: `init` stores the vtable only.
    pub fn asObject(self: *const JsonValue) *const JsonObject {
        if (self.* == .object) return &self.object;
        return emptyObject();
    }

    /// Mutable payload access (C++ arrayRef/objectRef). Asserts the tag,
    /// like std::get<> in the C++ original.
    pub fn arrayRef(self: *JsonValue) *JsonArray {
        std.debug.assert(self.* == .array);
        return &self.array;
    }
    pub fn objectRef(self: *JsonValue) *JsonObject {
        std.debug.assert(self.* == .object);
        return &self.object;
    }

    /// obj["key"]; null singleton when absent or not an object.
    pub fn get(self: *const JsonValue, key: []const u8) *const JsonValue {
        if (self.getPtr(key)) |v| return v;
        return &null_value;
    }
    pub fn getPtr(self: *const JsonValue, key: []const u8) ?*const JsonValue {
        if (self.* != .object) return null;
        return self.object.getPtr(key);
    }
    pub fn has(self: *const JsonValue, key: []const u8) bool {
        if (self.* != .object) return false;
        return self.object.contains(key);
    }
    /// Array element; null singleton when out of range or not an array.
    pub fn at(self: *const JsonValue, i: usize) *const JsonValue {
        const a = self.asArray();
        return if (i < a.len) &a[i] else &null_value;
    }
    pub fn size(self: *const JsonValue) usize {
        return switch (self.*) {
            .array => |a| a.len,
            .object => |*o| o.count(),
            else => 0,
        };
    }

    pub fn eql(self: *const JsonValue, other: *const JsonValue) bool {
        if (std.meta.activeTag(self.*) != std.meta.activeTag(other.*)) return false;
        return switch (self.*) {
            .null => true,
            .bool => |b| b == other.bool,
            .number => |n| n == other.number,
            .string => |s| std.mem.eql(u8, s, other.string),
            .array => |a| blk: {
                const b = other.array;
                if (a.len != b.len) break :blk false;
                for (a, b) |*ea, *eb| {
                    if (!ea.eql(eb)) break :blk false;
                }
                break :blk true;
            },
            .object => |*o| blk: {
                const oo = &other.object;
                if (o.count() != oo.count()) break :blk false;
                var it = o.iterator();
                while (it.next()) |kv| {
                    const ov = oo.getPtr(kv.key_ptr.*) orelse break :blk false;
                    if (!kv.value_ptr.eql(ov)) break :blk false;
                }
                break :blk true;
            },
        };
    }
};

/// Alias under the name sb3_parser.zig's adaptation helpers assume.
pub const Value = JsonValue;

var empty_object: ?JsonObject = null;
fn emptyObject() *const JsonObject {
    if (empty_object == null) {
        empty_object = JsonObject.init(std.heap.page_allocator);
    }
    return &empty_object.?;
}

// ---------------------------------------------------------------------------
// Parser (recursive descent; mirrors the C++ native Parser)
// ---------------------------------------------------------------------------

const Parser = struct {
    allocator: Allocator,
    text: []const u8,
    pos: usize = 0,

    fn ws(self: *Parser) void {
        while (self.pos < self.text.len) : (self.pos += 1) {
            switch (self.text[self.pos]) {
                ' ', '\t', '\n', '\r' => {},
                else => return,
            }
        }
    }

    fn eat(self: *Parser, c: u8) bool {
        self.ws();
        if (self.pos < self.text.len and self.text[self.pos] == c) {
            self.pos += 1;
            return true;
        }
        return false;
    }

    fn match(self: *Parser, lit: []const u8) bool {
        self.ws();
        if (self.text.len - self.pos < lit.len) return false;
        if (!std.mem.eql(u8, self.text[self.pos .. self.pos + lit.len], lit)) return false;
        self.pos += lit.len;
        return true;
    }

    fn peek(self: *Parser) ParseError!u8 {
        self.ws();
        if (self.pos >= self.text.len) return error.InvalidJson;
        return self.text[self.pos];
    }

    fn value(self: *Parser) ParseError!JsonValue {
        const c = try self.peek();
        return switch (c) {
            '{' => self.object(),
            '[' => self.array(),
            '"' => .{ .string = try self.string() },
            't' => if (self.match("true")) .{ .bool = true } else return error.InvalidJson,
            'f' => if (self.match("false")) .{ .bool = false } else return error.InvalidJson,
            'n' => if (self.match("null")) .null else return error.InvalidJson,
            else => self.number(),
        };
    }

    fn object(self: *Parser) ParseError!JsonValue {
        self.pos += 1; // '{'
        var map = JsonObject.init(self.allocator);
        errdefer {
            var it = map.iterator();
            while (it.next()) |kv| {
                self.allocator.free(kv.key_ptr.*);
                kv.value_ptr.deinit(self.allocator);
            }
            map.deinit();
        }
        self.ws();
        if (self.pos < self.text.len and self.text[self.pos] == '}') {
            self.pos += 1;
            return .{ .object = map };
        }
        while (true) {
            self.ws();
            if (self.pos >= self.text.len or self.text[self.pos] != '"') {
                return error.InvalidJson;
            }
            const key = try self.string();
            if (!self.eat(':')) {
                self.allocator.free(key);
                return error.InvalidJson;
            }
            const val = self.value() catch |err| {
                self.allocator.free(key);
                return err;
            };
            if (map.contains(key)) {
                // C++ std::map::emplace: first key wins, duplicate dropped.
                self.allocator.free(key);
                var v = val;
                v.deinit(self.allocator);
            } else {
                map.put(key, val) catch |err| {
                    self.allocator.free(key);
                    var v = val;
                    v.deinit(self.allocator);
                    return err;
                };
            }
            self.ws();
            if (self.pos < self.text.len and self.text[self.pos] == ',') {
                self.pos += 1;
                continue;
            }
            if (self.pos < self.text.len and self.text[self.pos] == '}') {
                self.pos += 1;
                return .{ .object = map };
            }
            return error.InvalidJson;
        }
    }

    fn array(self: *Parser) ParseError!JsonValue {
        self.pos += 1; // '['
        var list = std.ArrayList(JsonValue).empty;
        errdefer {
            for (list.items) |*e| e.deinit(self.allocator);
            list.deinit(self.allocator);
        }
        self.ws();
        if (self.pos < self.text.len and self.text[self.pos] == ']') {
            self.pos += 1;
            return .{ .array = try list.toOwnedSlice(self.allocator) };
        }
        while (true) {
            const val = try self.value();
            list.append(self.allocator, val) catch |err| {
                var v = val;
                v.deinit(self.allocator);
                return err;
            };
            self.ws();
            if (self.pos < self.text.len and self.text[self.pos] == ',') {
                self.pos += 1;
                continue;
            }
            if (self.pos < self.text.len and self.text[self.pos] == ']') {
                self.pos += 1;
                return .{ .array = try list.toOwnedSlice(self.allocator) };
            }
            return error.InvalidJson;
        }
    }

    fn appendUtf8(out: *std.ArrayList(u8), allocator: Allocator, cp: u32) ParseError!void {
        // Mirrors the C++ appendUtf8 exactly, including encoding lone
        // surrogate code points as their 3-byte UTF-8 form.
        if (cp < 0x80) {
            try out.append(allocator, @intCast(cp));
        } else if (cp < 0x800) {
            try out.append(allocator, @intCast(0xC0 | (cp >> 6)));
            try out.append(allocator, @intCast(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            try out.append(allocator, @intCast(0xE0 | (cp >> 12)));
            try out.append(allocator, @intCast(0x80 | ((cp >> 6) & 0x3F)));
            try out.append(allocator, @intCast(0x80 | (cp & 0x3F)));
        } else {
            try out.append(allocator, @intCast(0xF0 | (cp >> 18)));
            try out.append(allocator, @intCast(0x80 | ((cp >> 12) & 0x3F)));
            try out.append(allocator, @intCast(0x80 | ((cp >> 6) & 0x3F)));
            try out.append(allocator, @intCast(0x80 | (cp & 0x3F)));
        }
    }

    fn hex4(self: *Parser) ParseError!u32 {
        var r: u32 = 0;
        for (0..4) |_| {
            if (self.pos >= self.text.len) return error.InvalidJson;
            const c = self.text[self.pos];
            self.pos += 1;
            r <<= 4;
            if (c >= '0' and c <= '9') {
                r |= c - '0';
            } else if (c >= 'a' and c <= 'f') {
                r |= c - 'a' + 10;
            } else if (c >= 'A' and c <= 'F') {
                r |= c - 'A' + 10;
            } else {
                return error.InvalidJson;
            }
        }
        return r;
    }

    fn string(self: *Parser) ParseError![]u8 {
        self.pos += 1; // opening quote
        var out = std.ArrayList(u8).empty;
        errdefer out.deinit(self.allocator);
        while (self.pos < self.text.len) {
            const c = self.text[self.pos];
            self.pos += 1;
            switch (c) {
                '"' => return try out.toOwnedSlice(self.allocator),
                '\\' => {
                    if (self.pos >= self.text.len) return error.InvalidJson;
                    const e = self.text[self.pos];
                    self.pos += 1;
                    switch (e) {
                        '"' => try out.append(self.allocator, '"'),
                        '\\' => try out.append(self.allocator, '\\'),
                        '/' => try out.append(self.allocator, '/'),
                        'b' => try out.append(self.allocator, '\x08'),
                        'f' => try out.append(self.allocator, '\x0c'),
                        'n' => try out.append(self.allocator, '\n'),
                        'r' => try out.append(self.allocator, '\r'),
                        't' => try out.append(self.allocator, '\t'),
                        'u' => {
                            var cp = try self.hex4();
                            if (cp >= 0xD800 and cp <= 0xDBFF and
                                self.pos + 1 < self.text.len and
                                self.text[self.pos] == '\\' and self.text[self.pos + 1] == 'u')
                            {
                                self.pos += 2;
                                const lo = try self.hex4();
                                if (lo >= 0xDC00 and lo <= 0xDFFF) {
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                }
                                // Non-low-surrogate second escape is consumed
                                // and dropped, exactly as in the C++ parser.
                            }
                            try appendUtf8(&out, self.allocator, cp);
                        },
                        else => return error.InvalidJson,
                    }
                },
                else => try out.append(self.allocator, c),
            }
        }
        return error.InvalidJson;
    }

    fn number(self: *Parser) ParseError!JsonValue {
        // Same token scan as the C++ parser: [+-]? then [0-9.eE+-]*.
        // Conversion uses std.fmt.parseFloat (strtod counterpart: overflow
        // yields +/-inf, underflow yields +/-0, -0 keeps its sign bit).
        // Tokens strtod would partially accept ("1.2.3", "1e", ".") are
        // rejected here, matching the C++ yyjson path's strictness.
        const start = self.pos;
        if (self.pos < self.text.len and (self.text[self.pos] == '-' or self.text[self.pos] == '+')) {
            self.pos += 1;
        }
        while (self.pos < self.text.len) {
            const c = self.text[self.pos];
            const is_num_char = (c >= '0' and c <= '9') or c == '.' or
                c == 'e' or c == 'E' or c == '-' or c == '+';
            if (!is_num_char) break;
            self.pos += 1;
        }
        if (self.pos == start) return error.InvalidJson;
        const token = self.text[start..self.pos];
        const d = std.fmt.parseFloat(f64, token) catch return error.InvalidJson;
        return .{ .number = d };
    }
};

/// Parse JSON text. On malformed input, returns error.InvalidJson
/// (the C++ original returns a null JsonValue; see `jsonParseOrNull`).
pub fn jsonParse(allocator: Allocator, text: []const u8) ParseError!JsonValue {
    var ps = Parser{ .allocator = allocator, .text = text };
    var v = try ps.value();
    ps.ws();
    if (ps.pos != ps.text.len) {
        v.deinit(allocator);
        return error.InvalidJson;
    }
    return v;
}

/// C++-exact entry point: malformed input (or OOM) yields .null.
pub fn jsonParseOrNull(allocator: Allocator, text: []const u8) JsonValue {
    return jsonParse(allocator, text) catch .null;
}

/// Short-name aliases matching sb3_parser.zig's assumed API.
pub const parse = jsonParse;

// ---------------------------------------------------------------------------
// Serializer (compact + pretty; mirrors stringifyInto/stringifyPrettyInto)
// ---------------------------------------------------------------------------

fn appendEscaped(w: *std.Io.Writer, s: []const u8) !void {
    try w.writeByte('"');
    for (s) |uc| {
        switch (uc) {
            '"' => try w.writeAll("\\\""),
            '\\' => try w.writeAll("\\\\"),
            '\n' => try w.writeAll("\\n"),
            '\r' => try w.writeAll("\\r"),
            '\t' => try w.writeAll("\\t"),
            else => {
                if (uc < 0x20) {
                    var buf: [7]u8 = undefined;
                    const esc = try std.fmt.bufPrint(&buf, "\\u{x:0>4}", .{uc});
                    try w.writeAll(esc);
                } else {
                    try w.writeByte(uc);
                }
            },
        }
    }
    try w.writeByte('"');
}

/// Shortest-round-trip number formatting with the same fixed-vs-scientific
/// choice as C++ std::to_chars(..., chars_format::general) on libstdc++
/// (Ryu): render both forms, pick the shorter, ties go to fixed.
/// (Zig's `{d}` only emits fixed notation, e.g. 1e21 -> "1000...0" and
/// 1e-7 -> "0.0000001", where the C++ original emits "1e+21" / "1e-07".)
fn appendNumber(w: *std.Io.Writer, d: f64) !void {
    if (!std.math.isFinite(d)) {
        try w.writeAll("null");
        return;
    }
    if (d == 0) {
        try w.writeAll(if (std.math.signbit(d)) "-0" else "0");
        return;
    }
    var dec_buf: [512]u8 = undefined;
    const dec = std.fmt.bufPrint(&dec_buf, "{d}", .{d}) catch {
        try w.writeAll("null");
        return;
    };
    // Split into sign, digit string (no leading/trailing zeros) and the
    // decimal exponent X with value = D[0].D[1..] * 10^X.
    var neg = false;
    var body = dec;
    if (body[0] == '-') {
        neg = true;
        body = body[1..];
    }
    const dot_rel = std.mem.indexOfScalar(u8, body, '.') orelse body.len;
    var combined: [512]u8 = undefined;
    var clen: usize = 0;
    for (body) |c| {
        if (c == '.') continue;
        combined[clen] = c;
        clen += 1;
    }
    const digits_all = combined[0..clen];
    var z: usize = 0;
    while (digits_all[z] == '0') z += 1; // d != 0, so a nonzero digit exists
    var digits_end = clen;
    while (digits_end > z + 1 and digits_all[digits_end - 1] == '0') digits_end -= 1;
    const digits = digits_all[z..digits_end];
    const exp10: i64 = @as(i64, @intCast(dot_rel)) - 1 - @as(i64, @intCast(z));

    // Fixed rendering.
    var fixed_buf: [1024]u8 = undefined;
    var flen: usize = 0;
    if (exp10 >= 0) {
        const int_len: usize = @intCast(exp10 + 1);
        if (digits.len > int_len) {
            @memcpy(fixed_buf[0..int_len], digits[0..int_len]);
            flen += int_len;
            fixed_buf[flen] = '.';
            flen += 1;
            @memcpy(fixed_buf[flen .. flen + digits.len - int_len], digits[int_len..]);
            flen += digits.len - int_len;
        } else {
            @memcpy(fixed_buf[0..digits.len], digits);
            flen += digits.len;
            while (flen < int_len) {
                fixed_buf[flen] = '0';
                flen += 1;
            }
        }
    } else {
        fixed_buf[0] = '0';
        fixed_buf[1] = '.';
        flen = 2;
        var zeros: usize = @intCast(-exp10 - 1);
        while (zeros > 0) : (zeros -= 1) {
            fixed_buf[flen] = '0';
            flen += 1;
        }
        @memcpy(fixed_buf[flen .. flen + digits.len], digits);
        flen += digits.len;
    }
    const fixed_text = fixed_buf[0..flen];

    // Scientific rendering.
    var sci_buf: [64]u8 = undefined;
    var slen: usize = 0;
    sci_buf[slen] = digits[0];
    slen += 1;
    if (digits.len > 1) {
        sci_buf[slen] = '.';
        slen += 1;
        @memcpy(sci_buf[slen .. slen + digits.len - 1], digits[1..]);
        slen += digits.len - 1;
    }
    sci_buf[slen] = 'e';
    slen += 1;
    sci_buf[slen] = if (exp10 < 0) '-' else '+';
    slen += 1;
    const abs_exp: u32 = @intCast(if (exp10 < 0) -exp10 else exp10);
    var exp_buf: [16]u8 = undefined;
    const exp_digits = std.fmt.bufPrint(&exp_buf, "{d}", .{abs_exp}) catch "0";
    if (exp_digits.len == 1) {
        sci_buf[slen] = '0';
        slen += 1;
    }
    @memcpy(sci_buf[slen .. slen + exp_digits.len], exp_digits);
    slen += exp_digits.len;
    const sci_text = sci_buf[0..slen];

    if (neg) try w.writeByte('-');
    try w.writeAll(if (sci_text.len < fixed_text.len) sci_text else fixed_text);
}

fn sortedKeys(allocator: Allocator, o: *const JsonObject) Allocator.Error![][]const u8 {
    var list = std.ArrayList([]const u8).empty;
    errdefer list.deinit(allocator);
    var it = o.iterator();
    while (it.next()) |kv| try list.append(allocator, kv.key_ptr.*);
    std.mem.sort([]const u8, list.items, {}, struct {
        fn lt(_: void, a: []const u8, b: []const u8) bool {
            return std.mem.order(u8, a, b) == .lt;
        }
    }.lt);
    return list.toOwnedSlice(allocator);
}

fn stringifyInto(w: *std.Io.Writer, allocator: Allocator, v: *const JsonValue) !void {
    switch (v.*) {
        .null => try w.writeAll("null"),
        .bool => |b| try w.writeAll(if (b) "true" else "false"),
        .number => |n| try appendNumber(w, n),
        .string => |s| try appendEscaped(w, s),
        .array => |a| {
            try w.writeByte('[');
            for (a, 0..) |*e, i| {
                if (i != 0) try w.writeByte(',');
                try stringifyInto(w, allocator, e);
            }
            try w.writeByte(']');
        },
        .object => |*o| {
            const keys = try sortedKeys(allocator, o);
            defer allocator.free(keys);
            try w.writeByte('{');
            for (keys, 0..) |k, i| {
                if (i != 0) try w.writeByte(',');
                try appendEscaped(w, k);
                try w.writeByte(':');
                try stringifyInto(w, allocator, o.getPtr(k).?);
            }
            try w.writeByte('}');
        },
    }
}

fn appendIndent(w: *std.Io.Writer, indent: i32, depth: i32) !void {
    if (indent <= 0 or depth <= 0) return;
    const n: usize = @intCast(@as(i64, indent) * depth);
    var i: usize = 0;
    while (i < n) : (i += 1) try w.writeByte(' ');
}

fn stringifyPrettyInto(w: *std.Io.Writer, allocator: Allocator, v: *const JsonValue, indent: i32, depth: i32) !void {
    switch (v.*) {
        .null => try w.writeAll("null"),
        .bool => |b| try w.writeAll(if (b) "true" else "false"),
        .number => |n| try appendNumber(w, n),
        .string => |s| try appendEscaped(w, s),
        .array => |a| {
            if (a.len == 0) {
                try w.writeAll("[]");
                return;
            }
            try w.writeByte('[');
            for (a, 0..) |*e, i| {
                if (i != 0) try w.writeByte(',');
                try w.writeByte('\n');
                try appendIndent(w, indent, depth + 1);
                try stringifyPrettyInto(w, allocator, e, indent, depth + 1);
            }
            try w.writeByte('\n');
            try appendIndent(w, indent, depth);
            try w.writeByte(']');
        },
        .object => |*o| {
            if (o.count() == 0) {
                try w.writeAll("{}");
                return;
            }
            const keys = try sortedKeys(allocator, o);
            defer allocator.free(keys);
            try w.writeByte('{');
            for (keys, 0..) |k, i| {
                if (i != 0) try w.writeByte(',');
                try w.writeByte('\n');
                try appendIndent(w, indent, depth + 1);
                try appendEscaped(w, k);
                try w.writeAll(": ");
                try stringifyPrettyInto(w, allocator, o.getPtr(k).?, indent, depth + 1);
            }
            try w.writeByte('\n');
            try appendIndent(w, indent, depth);
            try w.writeByte('}');
        },
    }
}

/// Compact serialization (C++ jsonStringify).
pub fn jsonStringify(allocator: Allocator, v: *const JsonValue) Allocator.Error![]u8 {
    var aw: std.Io.Writer.Allocating = .init(allocator);
    defer aw.deinit();
    // An Allocating writer only ever fails with OutOfMemory; the other
    // names in the inferred set come from the generic Writer vtable.
    stringifyInto(&aw.writer, allocator, v) catch |err| switch (err) {
        error.OutOfMemory => return error.OutOfMemory,
        else => unreachable,
    };
    return aw.toOwnedSlice();
}

/// Short-name alias matching sb3_parser.zig's assumed API.
pub const stringify = jsonStringify;

/// Indented serialization (C++ jsonStringifyPretty). `indent` is the
/// number of spaces per level (C++ default 2); <= 0 keeps the newlines
/// but emits no indentation, exactly like the C++ appendIndent.
pub fn jsonStringifyPretty(allocator: Allocator, v: *const JsonValue, indent: i32) Allocator.Error![]u8 {
    var aw: std.Io.Writer.Allocating = .init(allocator);
    defer aw.deinit();
    stringifyPrettyInto(&aw.writer, allocator, v, indent, 0) catch |err| switch (err) {
        error.OutOfMemory => return error.OutOfMemory,
        else => unreachable,
    };
    return aw.toOwnedSlice();
}

/// Short-name alias matching sb3_parser.zig's assumed API.
pub const stringifyPretty = jsonStringifyPretty;

// ---------------------------------------------------------------------------
// Tests (mirrors test_json_* in packages/xyo-mir/tests/test_xyo_mir.cpp)
// ---------------------------------------------------------------------------

fn parseOwned(text: []const u8) !JsonValue {
    return jsonParse(testing.allocator, text);
}

test "json parse scalars" {
    const alloc = testing.allocator;
    {
        var v = try parseOwned("null");
        defer v.deinit(alloc);
        try testing.expect(v.isNull());
    }
    {
        var v = try parseOwned("true");
        defer v.deinit(alloc);
        try testing.expect(v.asBool());
    }
    {
        var v = try parseOwned("false");
        defer v.deinit(alloc);
        try testing.expect(!v.asBool());
    }
    {
        var v = try parseOwned("42");
        defer v.deinit(alloc);
        try testing.expectEqual(@as(f64, 42), v.asNumber());
    }
    {
        var v = try parseOwned("-2.5");
        defer v.deinit(alloc);
        try testing.expectEqual(@as(f64, -2.5), v.asNumber());
    }
    {
        var v = try parseOwned("1e3");
        defer v.deinit(alloc);
        try testing.expectEqual(@as(f64, 1000), v.asNumber());
    }
    {
        var v = try parseOwned("0");
        defer v.deinit(alloc);
        try testing.expectEqual(@as(f64, 0), v.asNumber());
        try testing.expect(!std.math.signbit(v.asNumber()));
    }
    {
        var v = try parseOwned("\"hello\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("hello", v.asString());
    }
    {
        var v = try parseOwned("  [ 1 , 2 ] ");
        defer v.deinit(alloc);
        try testing.expectEqual(@as(usize, 2), v.size());
    }
}

test "json parse nested and access" {
    const alloc = testing.allocator;
    var v = try parseOwned("{\"a\":[1,2,{\"b\":\"x\"}],\"c\":true,\"d\":null}");
    defer v.deinit(alloc);
    try testing.expect(v.isObject());
    try testing.expect(v.has("a"));
    try testing.expect(!v.has("zzz"));
    try testing.expectEqual(@as(usize, 3), v.size());
    try testing.expectEqual(@as(f64, 1), v.get("a").at(0).asNumber());
    try testing.expectEqualStrings("x", v.get("a").at(2).get("b").asString());
    try testing.expect(v.get("c").asBool());
    try testing.expect(v.get("d").isNull());
    try testing.expect(v.get("missing").isNull());
    try testing.expect(v.get("a").at(99).isNull());
    try testing.expectEqual(@as(usize, 3), v.get("a").size());

    var scalar = try parseOwned("5");
    defer scalar.deinit(alloc);
    try testing.expectEqual(@as(usize, 0), scalar.size());

    var dup = try parseOwned("{\"k\":1,\"k\":2}");
    defer dup.deinit(alloc);
    try testing.expect(dup.has("k"));
    try testing.expectEqual(@as(usize, 1), dup.size());
    // C++ std::map::emplace semantics: the first value wins.
    try testing.expectEqual(@as(f64, 1), dup.get("k").asNumber());
}

test "json escapes and unicode" {
    const alloc = testing.allocator;
    {
        var v = try parseOwned("\"a\\nb\\t\\\"q\\\"\\\\\\/\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("a\nb\t\"q\"\\/", v.asString());
    }
    {
        var v = try parseOwned("\"\\b\\f\\r\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("\x08\x0c\r", v.asString());
    }
    {
        var v = try parseOwned("\"\\u0041\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("A", v.asString());
    }
    {
        // Surrogate pair U+1F600 -> UTF-8 F0 9F 98 80.
        var v = try parseOwned("\"\\uD83D\\uDE00\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("\xf0\x9f\x98\x80", v.asString());
    }
    {
        // Non-ASCII BMP escape: U+00E9 -> C3 A9.
        var v = try parseOwned("\"\\u00e9\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("\xc3\xa9", v.asString());
    }
    {
        // Raw UTF-8 bytes pass through.
        var v = try parseOwned("\"caf\xc3\xa9\"");
        defer v.deinit(alloc);
        try testing.expectEqualStrings("caf\xc3\xa9", v.asString());
    }
    {
        // Stringify escapes control characters and quotes.
        var s: JsonValue = .{ .string = try alloc.dupe(u8, "a\"b\\c\nd\x01") };
        defer s.deinit(alloc);
        const out = try jsonStringify(alloc, &s);
        defer alloc.free(out);
        try testing.expectEqualStrings("\"a\\\"b\\\\c\\nd\\u0001\"", out);
        // Backslash-n pair checks: \b and \f are NOT short-escaped (C++ only
        // handles \" \\ \n \r \t), matching the original byte for byte.
    }
    {
        var s: JsonValue = .{ .string = try alloc.dupe(u8, "a/b") };
        defer s.deinit(alloc);
        const out = try jsonStringify(alloc, &s);
        defer alloc.free(out);
        // Slash is not escaped on output.
        try testing.expectEqualStrings("\"a/b\"", out);
    }
}

test "json stringify compact and pretty" {
    const alloc = testing.allocator;
    var v = try parseOwned("{\"b\":1,\"a\":[true,null,\"x\"]}");
    defer v.deinit(alloc);
    {
        const out = try jsonStringify(alloc, &v);
        defer alloc.free(out);
        // Keys sorted (C++ std::map ordering).
        try testing.expectEqualStrings("{\"a\":[true,null,\"x\"],\"b\":1}", out);
    }
    const scalar_cases = [_]struct { v: JsonValue, expect: []const u8 }{
        .{ .v = .{ .number = 1.5 }, .expect = "1.5" },
        .{ .v = .{ .number = 2.0 }, .expect = "2" },
        .{ .v = .{ .number = -0.0 }, .expect = "-0" },
        .{ .v = .{ .bool = true }, .expect = "true" },
        .{ .v = .null, .expect = "null" },
        .{ .v = .{ .number = std.math.inf(f64) }, .expect = "null" },
        .{ .v = .{ .number = std.math.nan(f64) }, .expect = "null" },
        // std::to_chars(general) parity beyond the C++ test table.
        .{ .v = .{ .number = 100.0 }, .expect = "100" },
        .{ .v = .{ .number = 1e15 }, .expect = "1e+15" },
        .{ .v = .{ .number = 1e20 }, .expect = "1e+20" },
        .{ .v = .{ .number = 1e-5 }, .expect = "1e-05" },
        .{ .v = .{ .number = 1e-7 }, .expect = "1e-07" },
        .{ .v = .{ .number = 0.000123 }, .expect = "0.000123" },
        .{ .v = .{ .number = 123456789.0 }, .expect = "123456789" },
    };
    for (scalar_cases) |c| {
        const val = c.v;
        const out = try jsonStringify(alloc, &val);
        defer alloc.free(out);
        try testing.expectEqualStrings(c.expect, out);
    }
    {
        const pretty = try jsonStringifyPretty(alloc, &v, 2);
        defer alloc.free(pretty);
        try testing.expect(std.mem.indexOf(u8, pretty, "\n  \"a\": ") != null);
    }
    {
        var empty_obj: JsonValue = .{ .object = JsonObject.init(alloc) };
        defer empty_obj.deinit(alloc);
        const out = try jsonStringifyPretty(alloc, &empty_obj, 2);
        defer alloc.free(out);
        try testing.expectEqualStrings("{}", out);

        var empty_arr: JsonValue = .{ .array = try alloc.alloc(JsonValue, 0) };
        defer empty_arr.deinit(alloc);
        const out2 = try jsonStringifyPretty(alloc, &empty_arr, 2);
        defer alloc.free(out2);
        try testing.expectEqualStrings("[]", out2);
    }
    {
        var arr = try parseOwned("[1,[2]]");
        defer arr.deinit(alloc);
        const pretty = try jsonStringifyPretty(alloc, &arr, 2);
        defer alloc.free(pretty);
        try testing.expect(std.mem.indexOf(u8, pretty, "\n    2") != null);
    }
    {
        // Round-trip: parse(stringify(w)) == w, compact and pretty.
        var w = try parseOwned("{\"k\":[1.5,-2,\"s\",false,null,{\"n\":[]}]}");
        defer w.deinit(alloc);
        const compact = try jsonStringify(alloc, &w);
        defer alloc.free(compact);
        var reparsed = try parseOwned(compact);
        defer reparsed.deinit(alloc);
        try testing.expect(w.eql(&reparsed));

        const pretty = try jsonStringifyPretty(alloc, &w, 2);
        defer alloc.free(pretty);
        var reparsed2 = try parseOwned(pretty);
        defer reparsed2.deinit(alloc);
        try testing.expect(w.eql(&reparsed2));
    }
}

test "json invalid input and negative zero" {
    const alloc = testing.allocator;
    const invalid = [_][]const u8{
        "",
        "{",
        "[1,]",
        "{\"a\":}",
        "tru",
        "1 2", // trailing junk
        "\"unterminated",
        "\"\\x\"", // bad escape
    };
    for (invalid) |text| {
        try testing.expectError(error.InvalidJson, jsonParse(alloc, text));
        // The C++-exact entry point yields null instead.
        var v = jsonParseOrNull(alloc, text);
        defer v.deinit(alloc);
        try testing.expect(v.isNull());
    }
    {
        var nz = try parseOwned("-0");
        defer nz.deinit(alloc);
        try testing.expect(nz.isNumber());
        try testing.expectEqual(@as(f64, 0), nz.asNumber());
        try testing.expect(std.math.signbit(nz.asNumber()));
    }
    {
        var nz2 = try parseOwned("[-0.0]");
        defer nz2.deinit(alloc);
        try testing.expect(std.math.signbit(nz2.at(0).asNumber()));
    }
    {
        // "-0" inside a string is untouched.
        var s = try parseOwned("\"-0\"");
        defer s.deinit(alloc);
        try testing.expectEqualStrings("-0", s.asString());
    }
}
