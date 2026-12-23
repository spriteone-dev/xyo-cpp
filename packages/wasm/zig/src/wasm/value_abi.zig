//! NaN-boxed 64-bit `Value` ABI + WASM linear-memory `WStr` layout.
//!
//! Port of `packages/wasm/src/wasm/value-abi.ts`. String payloads are
//! UTF-16 code units (`[]const u16`), mirroring JS strings exactly
//! (including surrogate pairs); `memory` parameters are slices of WASM
//! linear memory with little-endian layout.
//!
//! ```text
//! 64-bit Value (bigint / WASM i64):
//!   (v>>48) < 0x7FF8                        -> IEEE-754 f64 number
//!   (v>>48) == 0x7FF8                       -> tag space (payload 0..4)
//!   (v>>48) == 0x7FF9                       -> heap string pointer (low 32 bits)
//!   (v>>48) == 0x7FFA                       -> packed color (low 24 bits = RGB)
//! ```
//!
//! ```text
//! WStr in WASM linear memory (all integers little-endian):
//!   Flat WStr (16-byte header, 8-byte aligned):
//!   +0  u32  len   (UTF-16 code units)
//!   +4  u32  flags (bit0 LATIN1, bit1 NUM_CACHED, bits2..3 numState)
//!   +8  f64  numCache
//!   +16 u8[len] (Latin-1) or u16[len] LE (otherwise), zero-padded to 8 bytes
//!   Cons WStr (32 bytes, 8-byte aligned, WSTR_FLAG_CONS):
//!   +0  u32  len   (total UTF-16 code units = left.len + right.len)
//!   +4  u32  flags (WSTR_FLAG_CONS, plus LATIN1 if BOTH sides Latin-1,
//!   |             plus numCache flags)
//!   +8  f64  numCache
//!   +16 i32  leftPtr  (WASM ptr to left WStr)
//!   +20 i32  rightPtr (WASM ptr to right WStr)
//!   +24 i32  flatPtr  (0 if not yet flattened; else ptr to flat WStr)
//!   +28 i32  reserved (0)
//! ```

const std = @import("std");
const Allocator = std.mem.Allocator;

pub const Error = error{
    OutOfBounds,
    UnknownValueBits,
};

pub const TAG_BASE: u64 = 0x7ff8_0000_0000_0000;
pub const TAG_STR: u64 = 0x7ff9_0000_0000_0000;
pub const TAG_COLOR: u64 = 0x7ffa_0000_0000_0000;

pub const VAL_NAN: u64 = 0x7ff8_0000_0000_0000;
pub const VAL_FALSE: u64 = 0x7ff8_0000_0000_0001;
pub const VAL_TRUE: u64 = 0x7ff8_0000_0000_0002;
pub const VAL_EMPTY_STR: u64 = 0x7ff8_0000_0000_0003;
pub const VAL_UNDEFINED: u64 = 0x7ff8_0000_0000_0004;

/// Mask for the low 32 bits holding a WASM linear-memory pointer.
pub const PTR_MASK: u64 = 0xffff_ffff;
/// Mask for the low 24 bits holding packed RGB.
pub const COLOR_MASK: u64 = 0xff_ffff;
/// Top-16-bit tag-space discriminator, matching `Value::isNumber`.
const TAG_SPACE_PREFIX: u64 = 0x7ff8;
const TOP_TAG_MASK: u64 = 0xfff8;

pub const WSTR_HEADER_BYTES: u32 = 16;
pub const WSTR_ALIGN: u32 = 8;

pub const WSTR_FLAG_LATIN1: u32 = 0x1;
pub const WSTR_FLAG_NUM_CACHED: u32 = 0x2;
pub const WSTR_NUM_STATE_SHIFT: u32 = 2;
pub const WSTR_NUM_STATE_MASK: u32 = 0xc;
pub const WSTR_FLAG_CONS: u32 = 1 << 4;
pub const WSTR_CONS_BYTES: u32 = 32;
pub const WSTR_OFF_LEFT: u32 = 16;
pub const WSTR_OFF_RIGHT: u32 = 20;
pub const WSTR_OFF_FLAT: u32 = 24;
pub const WSTR_OFF_RESERVED: u32 = 28;

/// `numState` field values (bits 2..3 of `flags`).
pub const WSTR_NUM_UNCACHED: u32 = 0;
pub const WSTR_NUM_NUMBER: u32 = 1;
pub const WSTR_NUM_NAN: u32 = 2;
pub const WSTR_NUM_WHITESPACE_ZERO: u32 = 3;

/// Pre-populated small-integer string table range (`xyo-cpp`-style).
pub const SMALL_INT_MIN: i32 = -128;
pub const SMALL_INT_MAX: i32 = 1023;
pub const SMALL_INT_COUNT: u32 = @intCast(SMALL_INT_MAX - SMALL_INT_MIN + 1);
/// Flags for cached small-int WStrs: LATIN1 | NUM_CACHED | (NUMBER << SHIFT) = 7.
pub const SMALL_INT_WSTR_FLAGS: u32 = WSTR_FLAG_LATIN1 | WSTR_FLAG_NUM_CACHED | (WSTR_NUM_NUMBER << WSTR_NUM_STATE_SHIFT);

pub fn alignUp8(value: u32) u32 {
    return (value +% 7) & ~@as(u32, 7);
}

/// True when every UTF-16 code unit fits in a Latin-1 byte.
pub fn isLatin1Encodable(units: []const u16) bool {
    for (units) |unit| {
        if (unit > 0xff) return false;
    }
    return true;
}

/// Total WStr footprint (header + payload, padded to 8 bytes).
pub fn wstrByteSize(len: u32, latin1: bool) u32 {
    const payload: u64 = if (latin1) len else @as(u64, len) * 2;
    const aligned = (WSTR_HEADER_BYTES + payload + 7) & ~@as(u64, 7);
    return std.math.cast(u32, aligned) orelse std.math.maxInt(u32);
}

/// Total WStr footprint for a UTF-16 string.
pub fn wstrByteSizeFor(units: []const u16) u32 {
    return wstrByteSize(@intCast(units.len), isLatin1Encodable(units));
}

/// Encode an f64 number; every NaN canonicalizes to `VAL_NAN`.
pub fn encodeNumberValue(value: f64) u64 {
    if (std.math.isNan(value)) return VAL_NAN;
    const bits: u64 = @bitCast(value);
    return bits;
}

pub fn encodeBoolValue(value: bool) u64 {
    return if (value) VAL_TRUE else VAL_FALSE;
}

/// Encode a WASM linear-memory pointer as a tagged string value.
pub fn encodeStrPtrValue(ptr: u32) u64 {
    return TAG_STR | (@as(u64, ptr) & PTR_MASK);
}

pub fn encodeColorValue(r: u8, g: u8, b: u8) u64 {
    return TAG_COLOR | (@as(u64, r) << 16) | (@as(u64, g) << 8) | @as(u64, b);
}

/// Port of `Value::isNumber`: everything outside tag space, plus `kNan`.
pub fn isNumberValue(bits: u64) bool {
    if (bits == VAL_NAN) return true;
    return ((bits >> 48) & TOP_TAG_MASK) != TAG_SPACE_PREFIX;
}

/// Port of `Value::isString`: `TAG_STR` pointers plus the `""` singleton.
pub fn isStringValue(bits: u64) bool {
    return (bits >> 48) == 0x7ff9 or bits == VAL_EMPTY_STR;
}

pub fn isBoolValue(bits: u64) bool {
    return bits == VAL_FALSE or bits == VAL_TRUE;
}

pub fn isColorValue(bits: u64) bool {
    return (bits >> 48) == 0x7ffa;
}

pub fn isUndefinedValue(bits: u64) bool {
    return bits == VAL_UNDEFINED;
}

pub fn isEmptyStrValue(bits: u64) bool {
    return bits == VAL_EMPTY_STR;
}

pub fn isNaNValue(bits: u64) bool {
    return bits == VAL_NAN;
}

/// Reinterpret tagged bits as f64 (call only after `isNumberValue`).
pub fn decodeNumberValue(bits: u64) f64 {
    return @bitCast(bits);
}

/// Extract the low-32-bit WASM pointer (call only after `isStringValue` + not empty).
pub fn decodeStrPtr(bits: u64) u32 {
    return @intCast(bits & PTR_MASK);
}

pub const Color = struct {
    r: u8,
    g: u8,
    b: u8,
};

/// Extract packed `{ r, g, b }` (call only after `isColorValue`).
pub fn decodeColorValue(bits: u64) Color {
    const rgb: u32 = @intCast(bits & COLOR_MASK);
    return .{
        .r = @intCast((rgb >> 16) & 0xff),
        .g = @intCast((rgb >> 8) & 0xff),
        .b = @intCast(rgb & 0xff),
    };
}

pub const PooledString = struct {
    /// WASM linear-memory address of the `WStr` header.
    ptr: u32,
    /// NaN-boxed `TAG_STR` value (or `VAL_EMPTY_STR` for `""`).
    value: u64,
};

fn encodeWStrInto(out: *std.ArrayList(u8), allocator: Allocator, units: []const u16) !struct { latin1: bool, aligned_size: u32 } {
    const latin1 = isLatin1Encodable(units);
    const len: u32 = @intCast(units.len);
    var header: [WSTR_HEADER_BYTES]u8 = undefined;
    std.mem.writeInt(u32, header[0..4], len, .little);
    std.mem.writeInt(u32, header[4..8], if (latin1) WSTR_FLAG_LATIN1 else 0, .little);
    const zero: u64 = @bitCast(@as(f64, 0));
    std.mem.writeInt(u64, header[8..16], zero, .little);
    try out.appendSlice(allocator, &header);
    if (latin1) {
        for (units) |unit| try out.append(allocator, @intCast(unit & 0xff));
    } else {
        for (units) |unit| {
            try out.append(allocator, @intCast(unit & 0xff));
            try out.append(allocator, @intCast((unit >> 8) & 0xff));
        }
    }
    const aligned_size = wstrByteSize(len, latin1);
    const payload_bytes = aligned_size - WSTR_HEADER_BYTES;
    const written: u32 = if (latin1) len else len * 2;
    var i = written;
    while (i < payload_bytes) : (i += 1) try out.append(allocator, 0);
    return .{ .latin1 = latin1, .aligned_size = aligned_size };
}

/// Packs compile-time constant strings into one data segment payload.
///
/// Pre-populated with `"true"`, `"false"`, `"NaN"`, `"Infinity"`,
/// `"-Infinity"`, and the single-char ASCII 0..127 table. Identical strings
/// are deduplicated to a single `WStr`. `""` maps to `VAL_EMPTY_STR`
/// without consuming bytes.
pub const WasmStaticStringPool = struct {
    const Self = @This();
    pub const EntryMap = std.StringHashMapUnmanaged(PooledString);

    allocator: Allocator,
    base: u32,
    data: std.ArrayList(u8) = .empty,
    entries_map: EntryMap = .empty,
    /// Base address of the `i32[SMALL_INT_COUNT]` static pointer table
    /// (null until `internSmallInts()`).
    small_int_table_base: ?u32 = null,

    pub fn init(allocator: Allocator, base_offset: u32) !Self {
        var self: Self = .{
            .allocator = allocator,
            .base = alignUp8(base_offset),
        };
        errdefer self.deinit();
        for ([_][]const u16{
            &[_]u16{ 't', 'r', 'u', 'e' },
            &[_]u16{ 'f', 'a', 'l', 's', 'e' },
            &[_]u16{ 'N', 'a', 'N' },
            &[_]u16{ 'I', 'n', 'f', 'i', 'n', 'i', 't', 'y' },
            &[_]u16{ '-', 'I', 'n', 'f', 'i', 'n', 'i', 't', 'y' },
        }) |s| _ = try self.intern(s);
        var code: u16 = 0;
        while (code < 128) : (code += 1) {
            _ = try self.intern(&[_]u16{code});
        }
        return self;
    }

    pub fn initWithSmallInts(allocator: Allocator, base_offset: u32) !Self {
        var self = try init(allocator, base_offset);
        errdefer self.deinit();
        _ = try self.internSmallInts();
        return self;
    }

    pub fn deinit(self: *Self) void {
        var it = self.entries_map.iterator();
        while (it.next()) |entry| self.allocator.free(entry.key_ptr.*);
        self.entries_map.deinit(self.allocator);
        self.data.deinit(self.allocator);
    }

    pub fn byteLength(self: *const Self) usize {
        return self.data.items.len;
    }

    /// Packed data segment payload (place at `base`). The slice is
    /// invalidated by further `intern` calls.
    pub fn byteSlice(self: *Self) []u8 {
        return self.data.items;
    }

    pub fn size(self: *const Self) usize {
        return self.entries_map.count();
    }

    pub fn lookup(self: *Self, units: []const u16) ?PooledString {
        return self.entries_map.get(std.mem.sliceAsBytes(units));
    }

    pub fn has(self: *Self, units: []const u16) bool {
        return self.entries_map.contains(std.mem.sliceAsBytes(units));
    }

    pub fn entries(self: *Self) EntryMap.Iterator {
        return self.entries_map.iterator();
    }

    pub fn intern(self: *Self, units: []const u16) !PooledString {
        if (self.lookup(units)) |existing| return existing;
        if (units.len == 0) {
            const entry = PooledString{ .ptr = 0, .value = VAL_EMPTY_STR };
            const key = try self.allocator.dupe(u8, std.mem.sliceAsBytes(units));
            errdefer self.allocator.free(key);
            try self.entries_map.put(self.allocator, key, entry);
            return entry;
        }
        const ptr: u32 = @intCast(self.base + self.data.items.len);
        const before = self.data.items.len;
        const encoded = try encodeWStrInto(&self.data, self.allocator, units);
        std.debug.assert(encoded.aligned_size == wstrByteSizeFor(units));
        std.debug.assert(self.data.items.len - before == encoded.aligned_size);
        const entry = PooledString{ .ptr = ptr, .value = encodeStrPtrValue(ptr) };
        const key = try self.allocator.dupe(u8, std.mem.sliceAsBytes(units));
        errdefer self.allocator.free(key);
        try self.entries_map.put(self.allocator, key, entry);
        return entry;
    }

    /// Intern small integers `SMALL_INT_MIN..SMALL_INT_MAX` (1152 entries) and
    /// append an `i32[SMALL_INT_COUNT]` pointer table. Each `WStr` carries
    /// `SMALL_INT_WSTR_FLAGS` with `numCache` pre-seeded to its integer value.
    /// Idempotent: returns the existing table base on repeat calls.
    pub fn internSmallInts(self: *Self) !u32 {
        if (self.small_int_table_base) |existing_base| return existing_base;
        var ptrs: [SMALL_INT_COUNT]u32 = undefined;
        var idx: usize = 0;
        var i: i32 = SMALL_INT_MIN;
        while (i <= SMALL_INT_MAX) : (i += 1) {
            var buf: [16]u8 = undefined;
            const digits = try std.fmt.bufPrint(&buf, "{d}", .{i});
            var units_buf: [16]u16 = undefined;
            for (digits, 0..) |ch, k| units_buf[k] = ch;
            const units = units_buf[0..digits.len];
            if (self.lookup(units)) |existing| {
                if (existing.ptr != 0) {
                    const off: usize = existing.ptr - self.base;
                    std.mem.writeInt(u32, self.data.items[off + 4 ..][0..4], SMALL_INT_WSTR_FLAGS, .little);
                    const num_bits: u64 = @bitCast(@as(f64, @floatFromInt(i)));
                    std.mem.writeInt(u64, self.data.items[off + 8 ..][0..8], num_bits, .little);
                    ptrs[idx] = existing.ptr;
                    idx += 1;
                    continue;
                }
            }
            const ptr: u32 = @intCast(self.base + self.data.items.len);
            var header: [WSTR_HEADER_BYTES]u8 = undefined;
            std.mem.writeInt(u32, header[0..4], @intCast(digits.len), .little);
            std.mem.writeInt(u32, header[4..8], SMALL_INT_WSTR_FLAGS, .little);
            const num_bits: u64 = @bitCast(@as(f64, @floatFromInt(i)));
            std.mem.writeInt(u64, header[8..16], num_bits, .little);
            try self.data.appendSlice(self.allocator, &header);
            for (digits) |ch| try self.data.append(self.allocator, ch);
            const aligned_size = wstrByteSize(@intCast(digits.len), true);
            const written = WSTR_HEADER_BYTES + @as(u32, @intCast(digits.len));
            var k = written;
            while (k < aligned_size) : (k += 1) try self.data.append(self.allocator, 0);
            const entry = PooledString{ .ptr = ptr, .value = encodeStrPtrValue(ptr) };
            const key = try self.allocator.dupe(u8, std.mem.sliceAsBytes(units));
            errdefer self.allocator.free(key);
            try self.entries_map.put(self.allocator, key, entry);
            ptrs[idx] = ptr;
            idx += 1;
        }
        const table_base: u32 = @intCast(self.base + self.data.items.len);
        for (ptrs) |ptr| {
            var b: [4]u8 = undefined;
            std.mem.writeInt(u32, &b, ptr, .little);
            try self.data.appendSlice(self.allocator, &b);
        }
        self.small_int_table_base = table_base;
        return table_base;
    }

    /// Pointer to the pre-populated `WStr` for `n`, or null when out of
    /// range / not interned.
    pub fn smallIntPtr(self: *Self, n: i32) ?u32 {
        const table_base = self.small_int_table_base orelse return null;
        if (n < SMALL_INT_MIN or n > SMALL_INT_MAX) return null;
        const off: usize = table_base - self.base + @as(usize, @intCast(n - SMALL_INT_MIN)) * 4;
        return std.mem.readInt(u32, self.data.items[off..][0..4], .little);
    }
};

fn checkRange(memory: []const u8, ptr: u32, size: u32) Error!void {
    if (@as(u64, ptr) + size > memory.len) return error.OutOfBounds;
}

/// Total footprint of the `WStr` at `ptr` (32 for Cons, else flat size).
pub fn wstrByteSizeAt(memory: []const u8, ptr: u32) Error!u32 {
    try checkRange(memory, ptr, WSTR_HEADER_BYTES);
    const flags = std.mem.readInt(u32, memory[ptr + 4 ..][0..4], .little);
    if ((flags & WSTR_FLAG_CONS) != 0) {
        try checkRange(memory, ptr, WSTR_CONS_BYTES);
        return WSTR_CONS_BYTES;
    }
    const len = std.mem.readInt(u32, memory[ptr..][0..4], .little);
    const latin1 = (flags & WSTR_FLAG_LATIN1) != 0;
    const size = wstrByteSize(len, latin1);
    try checkRange(memory, ptr, size);
    return size;
}

fn appendFlatWStrPayload(out: *std.ArrayList(u16), allocator: Allocator, memory: []const u8, start: u32, len: u32, latin1: bool) !void {
    if (latin1) {
        var i: u32 = 0;
        while (i < len) : (i += 1) {
            try out.append(allocator, memory[start + i]);
        }
        return;
    }
    var i: u32 = 0;
    while (i < len) : (i += 1) {
        const off = start + i * 2;
        try out.append(allocator, std.mem.readInt(u16, memory[off..][0..2], .little));
    }
}

/// Read a `WStr` at `ptr` and decode it to UTF-16 code units.
/// Caller owns the returned slice.
pub fn readWStr(allocator: Allocator, memory: []const u8, ptr: u32) ![]u16 {
    try checkRange(memory, ptr, WSTR_HEADER_BYTES);
    var stack: std.ArrayList(u32) = .empty;
    defer stack.deinit(allocator);
    var parts: std.ArrayList(u16) = .empty;
    errdefer parts.deinit(allocator);
    try stack.append(allocator, ptr);
    while (stack.pop()) |cur| {
        try checkRange(memory, cur, WSTR_HEADER_BYTES);
        const cur_flags = std.mem.readInt(u32, memory[cur + 4 ..][0..4], .little);
        if ((cur_flags & WSTR_FLAG_CONS) != 0) {
            try checkRange(memory, cur, WSTR_CONS_BYTES);
            const flat_ptr = std.mem.readInt(u32, memory[cur + WSTR_OFF_FLAT ..][0..4], .little);
            if (flat_ptr != 0) {
                try stack.append(allocator, flat_ptr);
                continue;
            }
            const left_ptr = std.mem.readInt(u32, memory[cur + WSTR_OFF_LEFT ..][0..4], .little);
            const right_ptr = std.mem.readInt(u32, memory[cur + WSTR_OFF_RIGHT ..][0..4], .little);
            try stack.append(allocator, right_ptr);
            try stack.append(allocator, left_ptr);
            continue;
        }
        const len = std.mem.readInt(u32, memory[cur..][0..4], .little);
        const latin1 = (cur_flags & WSTR_FLAG_LATIN1) != 0;
        const payload: u32 = if (latin1) len else len * 2;
        try checkRange(memory, cur, WSTR_HEADER_BYTES + payload);
        try appendFlatWStrPayload(&parts, allocator, memory, cur + WSTR_HEADER_BYTES, len, latin1);
    }
    return parts.toOwnedSlice(allocator);
}

pub const WStrHeader = struct {
    len: u32,
    flags: u32,
    num_cache: f64,
};

/// Read a `WStr` header without decoding the payload.
pub fn readWStrHeader(memory: []const u8, ptr: u32) Error!WStrHeader {
    try checkRange(memory, ptr, WSTR_HEADER_BYTES);
    const num_bits = std.mem.readInt(u64, memory[ptr + 8 ..][0..8], .little);
    return .{
        .len = std.mem.readInt(u32, memory[ptr..][0..4], .little),
        .flags = std.mem.readInt(u32, memory[ptr + 4 ..][0..4], .little),
        .num_cache = @bitCast(num_bits),
    };
}

/// Write `units` as a `WStr` at `ptr` (header + payload + zero padding).
/// Returns the aligned footprint so callers can bump-allocate.
pub fn writeWStr(memory: []u8, ptr: u32, units: []const u16) Error!u32 {
    const latin1 = isLatin1Encodable(units);
    const size = wstrByteSizeFor(units);
    try checkRange(memory, ptr, size);
    std.mem.writeInt(u32, memory[ptr..][0..4], @intCast(units.len), .little);
    std.mem.writeInt(u32, memory[ptr + 4 ..][0..4], if (latin1) WSTR_FLAG_LATIN1 else 0, .little);
    const zero: u64 = @bitCast(@as(f64, 0));
    std.mem.writeInt(u64, memory[ptr + 8 ..][0..8], zero, .little);
    const start: usize = ptr + WSTR_HEADER_BYTES;
    if (latin1) {
        for (units, 0..) |unit, i| memory[start + i] = @intCast(unit & 0xff);
    } else {
        for (units, 0..) |unit, i| {
            memory[start + i * 2] = @intCast(unit & 0xff);
            memory[start + i * 2 + 1] = @intCast((unit >> 8) & 0xff);
        }
    }
    const written = if (latin1) units.len else units.len * 2;
    @memset(memory[start + written .. ptr + size], 0);
    return size;
}

/// Host value handed to `encodeValueToMemory`. `null_value` and
/// `undefined_value` both map to `VAL_UNDEFINED`.
pub const ScratchValue = union(enum) {
    number: f64,
    boolean: bool,
    string: []const u16,
    null_value,
    undefined_value,
};

/// Host value produced by `decodeValueFromMemory`. Colors surface as
/// `"#rrggbb"` strings (UTF-16 units), matching the TypeScript port.
pub const DecodedValue = union(enum) {
    number: f64,
    boolean: bool,
    string: []u16,
    undefined_value,
};

/// Bump-allocator callback: returns a WASM pointer for `bytes` bytes.
pub const AllocFn = *const fn (ctx: *anyopaque, bytes: u32) u32;

fn toCssHexUnits(allocator: Allocator, r: u8, g: u8, b: u8) ![]u16 {
    const hex_digits = "0123456789abcdef";
    const channels = [_]u8{ r, g, b };
    var out: [7]u16 = undefined;
    out[0] = '#';
    for (channels, 0..) |channel, i| {
        out[1 + i * 2] = hex_digits[channel >> 4];
        out[2 + i * 2] = hex_digits[channel & 0xf];
    }
    const result = try allocator.alloc(u16, 7);
    @memcpy(result, &out);
    return result;
}

/// Decode tagged `bits` to a host value. Caller owns any returned string.
pub fn decodeValueFromMemory(allocator: Allocator, memory: []const u8, bits: u64) !DecodedValue {
    if (bits == VAL_FALSE) return .{ .boolean = false };
    if (bits == VAL_TRUE) return .{ .boolean = true };
    if (bits == VAL_EMPTY_STR) return .{ .string = try allocator.alloc(u16, 0) };
    if (bits == VAL_UNDEFINED) return .{ .undefined_value = {} };
    if (isColorValue(bits)) {
        const color = decodeColorValue(bits);
        return .{ .string = try toCssHexUnits(allocator, color.r, color.g, color.b) };
    }
    if (isStringValue(bits)) return .{ .string = try readWStr(allocator, memory, decodeStrPtr(bits)) };
    if (isNumberValue(bits)) return .{ .number = decodeNumberValue(bits) };
    return error.UnknownValueBits;
}

/// Encode a host value to tagged `bits`, allocating/writing a `WStr` for
/// non-empty strings. `null`/`undefined` map to `VAL_UNDEFINED`.
pub fn encodeValueToMemory(memory: []u8, alloc_ctx: *anyopaque, alloc_fn: AllocFn, value: ScratchValue) !u64 {
    switch (value) {
        .number => |n| return encodeNumberValue(n),
        .boolean => |b| return encodeBoolValue(b),
        .string => |units| {
            if (units.len == 0) return VAL_EMPTY_STR;
            const size = wstrByteSizeFor(units);
            const ptr = alloc_fn(alloc_ctx, size);
            _ = try writeWStr(memory, ptr, units);
            return encodeStrPtrValue(ptr);
        },
        .null_value, .undefined_value => return VAL_UNDEFINED,
    }
}

// ---------------------------------------------------------------------------
// Tests (ported from value-abi.test.ts). WASM-memory tests use a plain
// byte slice in place of `WebAssembly.Memory`.
// ---------------------------------------------------------------------------

const testing = std.testing;

fn unitsFromUtf8(allocator: Allocator, s: []const u8) ![]u16 {
    var list: std.ArrayList(u16) = .empty;
    errdefer list.deinit(allocator);
    var view = try std.unicode.Utf8View.init(s);
    var it = view.iterator();
    while (it.nextCodepoint()) |cp| {
        if (cp <= 0xffff) {
            try list.append(allocator, @intCast(cp));
        } else {
            const v = cp - 0x10000;
            try list.append(allocator, @intCast(0xd800 + (v >> 10)));
            try list.append(allocator, @intCast(0xdc00 + (v & 0x3ff)));
        }
    }
    return list.toOwnedSlice(allocator);
}

test "constants: tag and singleton values" {
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0000), TAG_BASE);
    try testing.expectEqual(@as(u64, 0x7ff9_0000_0000_0000), TAG_STR);
    try testing.expectEqual(@as(u64, 0x7ffa_0000_0000_0000), TAG_COLOR);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0000), VAL_NAN);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0001), VAL_FALSE);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0002), VAL_TRUE);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0003), VAL_EMPTY_STR);
    try testing.expectEqual(@as(u64, 0x7ff8_0000_0000_0004), VAL_UNDEFINED);
    try testing.expectEqual(@as(u64, 0xffff_ffff), PTR_MASK);
    try testing.expectEqual(@as(u64, 0xff_ffff), COLOR_MASK);
}

test "number bit helpers" {
    const cases = [_]f64{ 0, -0.0, 1, -1, 0.5, 123.456, 1e300, -1e-300, std.math.inf(f64), -std.math.inf(f64) };
    for (cases) |n| {
        const bits = encodeNumberValue(n);
        try testing.expect(isNumberValue(bits));
        const back = decodeNumberValue(bits);
        // Object.is semantics: -0 sign and infinities must round-trip exactly.
        try testing.expectEqual(@as(u64, @bitCast(n)), @as(u64, @bitCast(back)));
    }
    try testing.expectEqual(VAL_NAN, encodeNumberValue(std.math.nan(f64)));
    try testing.expect(isNumberValue(VAL_NAN));
    try testing.expect(!isNumberValue(0x7ff8_0000_0000_0005));
    try testing.expect(std.math.isNan(decodeNumberValue(VAL_NAN)));

    try testing.expect(!isNumberValue(VAL_FALSE));
    try testing.expect(!isNumberValue(VAL_TRUE));
    try testing.expect(!isNumberValue(VAL_EMPTY_STR));
    try testing.expect(!isNumberValue(VAL_UNDEFINED));
    try testing.expect(!isNumberValue(TAG_STR | 0x1234));
    try testing.expect(!isNumberValue(TAG_COLOR | 0xff));
    try testing.expect(isNumberValue(encodeNumberValue(-std.math.inf(f64))));
    try testing.expect(isNumberValue(0x7ff0_0000_0000_0000)); // +Inf bits
    try testing.expect(isNumberValue(0xfff0_0000_0000_0000)); // -Inf bits
}

test "bool/str/color predicates" {
    try testing.expectEqual(VAL_TRUE, encodeBoolValue(true));
    try testing.expectEqual(VAL_FALSE, encodeBoolValue(false));
    try testing.expect(isBoolValue(VAL_TRUE));
    try testing.expect(isBoolValue(VAL_FALSE));
    try testing.expect(!isBoolValue(VAL_NAN));
    try testing.expect(!isBoolValue(encodeNumberValue(1)));

    const bits = encodeStrPtrValue(0x1234);
    try testing.expectEqual(TAG_STR | 0x1234, bits);
    try testing.expect(isStringValue(bits));
    try testing.expect(isStringValue(VAL_EMPTY_STR));
    try testing.expect(!isStringValue(VAL_TRUE));
    try testing.expectEqual(@as(u32, 0x1234), decodeStrPtr(bits));
    try testing.expectEqual(@as(u32, 0xffff_ffff), decodeStrPtr(TAG_STR | PTR_MASK));

    const color_bits = encodeColorValue(0x12, 0x34, 0x56);
    try testing.expectEqual(TAG_COLOR | 0x123456, color_bits);
    try testing.expect(isColorValue(color_bits));
    try testing.expect(!isColorValue(VAL_TRUE));
    try testing.expectEqual(Color{ .r = 0x12, .g = 0x34, .b = 0x56 }, decodeColorValue(color_bits));

    try testing.expect(isNaNValue(VAL_NAN));
    try testing.expect(!isNaNValue(encodeNumberValue(1)));
    try testing.expect(isEmptyStrValue(VAL_EMPTY_STR));
    try testing.expect(isUndefinedValue(VAL_UNDEFINED));
    try testing.expect(!isUndefinedValue(VAL_NAN));
}

test "WStr helpers" {
    const alloc = testing.allocator;
    try testing.expect(isLatin1Encodable(&[_]u16{ 'h', 'e', 'l', 'l', 'o' }));
    try testing.expect(isLatin1Encodable(&[_]u16{ 'c', 'a', 'f', 0x00e9 }));
    try testing.expect(!isLatin1Encodable(&[_]u16{0x3042}));
    try testing.expect(!isLatin1Encodable(&[_]u16{ 0xd83d, 0xde00 }));
    try testing.expectEqual(@as(u32, 16), WSTR_HEADER_BYTES);
    try testing.expectEqual(@as(u32, 16), wstrByteSize(0, true));
    try testing.expectEqual(@as(u32, 24), wstrByteSize(4, true));
    try testing.expectEqual(@as(u32, 24), wstrByteSize(4, false));
    try testing.expectEqual(@as(u32, 24), wstrByteSize(1, true));
    try testing.expectEqual(@as(u32, 16), wstrByteSizeFor(&[_]u16{}));
    try testing.expectEqual(@as(u32, 24), alignUp8(17));

    const memory = try alloc.alloc(u8, 65536);
    defer alloc.free(memory);
    @memset(memory, 0);

    const hello = try unitsFromUtf8(alloc, "hello");
    defer alloc.free(hello);
    try testing.expectEqual(@as(u32, 24), try writeWStr(memory, 0, hello));
    const header = try readWStrHeader(memory, 0);
    try testing.expectEqual(@as(u32, 5), header.len);
    try testing.expectEqual(@as(u32, 1), header.flags & WSTR_FLAG_LATIN1);
    try testing.expectEqual(@as(f64, 0), header.num_cache);
    const back = try readWStr(alloc, memory, 0);
    defer alloc.free(back);
    try testing.expectEqualSlices(u16, hello, back);
    try testing.expectEqualSlices(u8, &[_]u8{ 0, 0, 0 }, memory[16 + 5 .. 24]);

    const jp = try unitsFromUtf8(alloc, "あいう😀x");
    defer alloc.free(jp);
    const size = try writeWStr(memory, 8, jp);
    try testing.expectEqual(wstrByteSize(@intCast(jp.len), false), size);
    try testing.expectEqual(@as(u32, 0), size % 8);
    const header2 = try readWStrHeader(memory, 8);
    try testing.expectEqual(@as(u32, @intCast(jp.len)), header2.len);
    try testing.expectEqual(@as(u32, 0), header2.flags & WSTR_FLAG_LATIN1);
    const back2 = try readWStr(alloc, memory, 8);
    defer alloc.free(back2);
    try testing.expectEqualSlices(u16, jp, back2);

    try testing.expectEqual(@as(u32, 16), try writeWStr(memory, 0, &[_]u16{}));
    const empty_back = try readWStr(alloc, memory, 0);
    defer alloc.free(empty_back);
    try testing.expectEqual(@as(usize, 0), empty_back.len);
    try testing.expectError(error.OutOfBounds, readWStr(alloc, memory, 65536));
    try testing.expectError(error.OutOfBounds, writeWStr(memory, 65536, &[_]u16{'x'}));
}

test "WasmStaticStringPool" {
    const alloc = testing.allocator;
    var pool = try WasmStaticStringPool.init(alloc, 0);
    defer pool.deinit();
    for ([_][]const u8{ "true", "false", "NaN", "Infinity", "-Infinity", "a", "Z", "0" }) |s| {
        const units = try unitsFromUtf8(alloc, s);
        defer alloc.free(units);
        const entry = pool.lookup(units).?;
        try testing.expectEqual(encodeStrPtrValue(entry.ptr), entry.value);
    }
    const hello = try unitsFromUtf8(alloc, "hello");
    defer alloc.free(hello);
    const a = try pool.intern(hello);
    const b = try pool.intern(hello);
    try testing.expectEqual(a, b);
    try testing.expectEqual(@as(u32, 0), a.ptr % 8);
    const before = pool.byteLength();
    const empty_entry = try pool.intern(&[_]u16{});
    try testing.expectEqual(PooledString{ .ptr = 0, .value = VAL_EMPTY_STR }, empty_entry);
    try testing.expectEqual(before, pool.byteLength());

    var pool2 = try WasmStaticStringPool.init(alloc, 1024);
    defer pool2.deinit();
    try testing.expectEqual(@as(u32, 1024), pool2.base);
    var code: u16 = 0;
    while (code < 128) : (code += 1) {
        const entry = pool2.lookup(&[_]u16{code}).?;
        try testing.expectEqual(@as(u32, 0), entry.ptr % 8);
    }
    const jp_units = try unitsFromUtf8(alloc, "あ");
    defer alloc.free(jp_units);
    try testing.expect(pool2.lookup(jp_units) == null);

    var pool3 = try WasmStaticStringPool.init(alloc, 3);
    defer pool3.deinit();
    try testing.expectEqual(@as(u32, 8), pool3.base);
    const t = try unitsFromUtf8(alloc, "true");
    defer alloc.free(t);
    try testing.expectEqual(@as(u32, 8), pool3.lookup(t).?.ptr);
    var it = pool3.entries();
    while (it.next()) |entry| {
        if (entry.value_ptr.*.value == VAL_EMPTY_STR) continue;
        try testing.expectEqual(@as(u32, 0), entry.value_ptr.*.ptr % 8);
    }
    try testing.expectEqual(@as(usize, 0), pool3.byteLength() % 8);

    var pool4 = try WasmStaticStringPool.init(alloc, 64);
    defer pool4.deinit();
    const hello2 = try unitsFromUtf8(alloc, "hello");
    defer alloc.free(hello2);
    _ = try pool4.intern(hello2);
    const jp2 = try unitsFromUtf8(alloc, "あいう");
    defer alloc.free(jp2);
    _ = try pool4.intern(jp2);
    const memory = try alloc.alloc(u8, 65536);
    defer alloc.free(memory);
    @memset(memory, 0);
    @memcpy(memory[pool4.base .. pool4.base + pool4.byteLength()], pool4.byteSlice());
    const checks = [_]struct { s: []const u8 }{
        .{ .s = "hello" },
        .{ .s = "あいう" },
        .{ .s = "Infinity" },
        .{ .s = "A" },
    };
    for (checks) |check| {
        const units = try unitsFromUtf8(alloc, check.s);
        defer alloc.free(units);
        const got = try readWStr(alloc, memory, pool4.lookup(units).?.ptr);
        defer alloc.free(got);
        try testing.expectEqualSlices(u16, units, got);
    }
}

test "WasmStaticStringPool small ints" {
    const alloc = testing.allocator;
    var pool = try WasmStaticStringPool.initWithSmallInts(alloc, 0);
    defer pool.deinit();
    try testing.expectEqual(SMALL_INT_COUNT, @as(u32, 1152));
    const again = try pool.internSmallInts();
    try testing.expectEqual(pool.small_int_table_base.?, again);
    try testing.expectEqual(@as(u32, 0), again % 4);
    try testing.expect(pool.smallIntPtr(-129) == null);
    try testing.expect(pool.smallIntPtr(1024) == null);
    const ptr_42 = pool.smallIntPtr(42).?;
    // smallIntPtr returns an absolute pointer; decode via a memory image
    // placed at `base`.
    const memory = try alloc.alloc(u8, pool.base + pool.byteLength());
    defer alloc.free(memory);
    @memset(memory, 0);
    @memcpy(memory[pool.base .. pool.base + pool.byteLength()], pool.byteSlice());
    try testing.expectEqual(@as(u32, SMALL_INT_WSTR_FLAGS), (try readWStrHeader(memory, ptr_42)).flags);
    try testing.expectEqual(@as(f64, 42), (try readWStrHeader(memory, ptr_42)).num_cache);
    const got = try readWStr(alloc, memory, ptr_42);
    defer alloc.free(got);
    const want = try unitsFromUtf8(alloc, "42");
    defer alloc.free(want);
    try testing.expectEqualSlices(u16, want, got);
    const ptr_neg = pool.smallIntPtr(-128).?;
    const neg = try readWStr(alloc, memory, ptr_neg);
    defer alloc.free(neg);
    const want_neg = try unitsFromUtf8(alloc, "-128");
    defer alloc.free(want_neg);
    try testing.expectEqualSlices(u16, want_neg, neg);
}

const BumpAlloc = struct {
    cursor: u32 = 0,
    limit: u32,
    calls: usize = 0,

    pub fn allocFn(ctx: *anyopaque, bytes: u32) u32 {
        const self: *BumpAlloc = @ptrCast(@alignCast(ctx));
        self.calls += 1;
        const ptr = alignUp8(self.cursor);
        self.cursor = ptr + alignUp8(bytes);
        return ptr;
    }
};

test "value <-> memory round-trip" {
    const alloc = testing.allocator;
    const memory = try alloc.alloc(u8, 65536);
    defer alloc.free(memory);
    @memset(memory, 0);
    var bump = BumpAlloc{ .limit = 65536 };

    const hi = try unitsFromUtf8(alloc, "hi");
    defer alloc.free(hi);
    const cafe = try unitsFromUtf8(alloc, "café");
    defer alloc.free(cafe);
    const jp = try unitsFromUtf8(alloc, "日本語😀");
    defer alloc.free(jp);

    const cases = [_]struct { input: ScratchValue, want_num: f64 = 0, want_str: []const u16 = &[_]u16{}, want_bool: bool = false }{
        .{ .input = .{ .number = 42 }, .want_num = 42 },
        .{ .input = .{ .number = -0.0 }, .want_num = -0.0 },
        .{ .input = .{ .number = std.math.inf(f64) }, .want_num = std.math.inf(f64) },
        .{ .input = .{ .boolean = true }, .want_bool = true },
        .{ .input = .{ .boolean = false }, .want_bool = false },
        .{ .input = .{ .string = hi }, .want_str = hi },
        .{ .input = .{ .string = cafe }, .want_str = cafe },
        .{ .input = .{ .string = jp }, .want_str = jp },
        .{ .input = .{ .string = &[_]u16{} }, .want_str = &[_]u16{} },
        .{ .input = .undefined_value },
        .{ .input = .null_value },
    };
    for (cases) |c| {
        const bits = try encodeValueToMemory(memory, @ptrCast(&bump), BumpAlloc.allocFn, c.input);
        const back = try decodeValueFromMemory(alloc, memory, bits);
        switch (back) {
            .number => |n| {
                try testing.expectEqual(@as(u64, @bitCast(c.want_num)), @as(u64, @bitCast(n)));
            },
            .boolean => |b| try testing.expectEqual(c.want_bool, b),
            .string => |s| {
                defer alloc.free(s);
                try testing.expectEqualSlices(u16, c.want_str, s);
            },
            .undefined_value => {},
        }
    }

    // NaN round-trips as a NaN number.
    const nan_bits = try encodeValueToMemory(memory, @ptrCast(&bump), BumpAlloc.allocFn, .{ .number = std.math.nan(f64) });
    const nan_back = try decodeValueFromMemory(alloc, memory, nan_bits);
    try testing.expect(nan_back == .number);
    try testing.expect(std.math.isNan(nan_back.number));

    // Empty string must not consume the bump allocator.
    var bump2 = BumpAlloc{ .limit = 65536 };
    try testing.expectEqual(VAL_EMPTY_STR, try encodeValueToMemory(memory, @ptrCast(&bump2), BumpAlloc.allocFn, .{ .string = &[_]u16{} }));
    try testing.expectEqual(@as(usize, 0), bump2.calls);

    // Color decodes to css hex.
    const color_back = try decodeValueFromMemory(alloc, memory, encodeColorValue(255, 0, 128));
    defer switch (color_back) {
        .string => |s| alloc.free(s),
        else => {},
    };
    const want_hex = try unitsFromUtf8(alloc, "#ff0080");
    defer alloc.free(want_hex);
    try testing.expectEqualSlices(u16, want_hex, color_back.string);

    try testing.expectError(error.UnknownValueBits, decodeValueFromMemory(alloc, memory, TAG_BASE | 99));
}

fn writeCons(memory: []u8, ptr: u32, len: u32, latin1: bool, left_ptr: u32, right_ptr: u32, flat_ptr: u32) void {
    std.mem.writeInt(u32, memory[ptr..][0..4], len, .little);
    std.mem.writeInt(u32, memory[ptr + 4 ..][0..4], WSTR_FLAG_CONS | (if (latin1) WSTR_FLAG_LATIN1 else 0), .little);
    const zero: u64 = @bitCast(@as(f64, 0));
    std.mem.writeInt(u64, memory[ptr + 8 ..][0..8], zero, .little);
    std.mem.writeInt(u32, memory[ptr + WSTR_OFF_LEFT ..][0..4], left_ptr, .little);
    std.mem.writeInt(u32, memory[ptr + WSTR_OFF_RIGHT ..][0..4], right_ptr, .little);
    std.mem.writeInt(u32, memory[ptr + WSTR_OFF_FLAT ..][0..4], flat_ptr, .little);
    std.mem.writeInt(u32, memory[ptr + WSTR_OFF_RESERVED ..][0..4], 0, .little);
}

test "WSTR_FLAG_CONS rope" {
    const alloc = testing.allocator;
    try testing.expectEqual(@as(u32, 16), WSTR_FLAG_CONS);
    try testing.expectEqual(@as(u32, 32), WSTR_CONS_BYTES);

    const memory = try alloc.alloc(u8, 65536 * 64);
    defer alloc.free(memory);
    @memset(memory, 0);
    var cursor: u32 = 0;
    const flat_ptr = blk: {
        const p = cursor;
        cursor += 32;
        break :blk p;
    };
    const hello = try unitsFromUtf8(alloc, "hello");
    defer alloc.free(hello);
    _ = try writeWStr(memory, flat_ptr, hello);
    try testing.expectEqual(wstrByteSizeFor(hello), try wstrByteSizeAt(memory, flat_ptr));

    const hello_sp = try unitsFromUtf8(alloc, "hello ");
    defer alloc.free(hello_sp);
    const world = try unitsFromUtf8(alloc, "world");
    defer alloc.free(world);
    const left = cursor;
    cursor += 32;
    _ = try writeWStr(memory, left, hello_sp);
    const right = cursor;
    cursor += 32;
    _ = try writeWStr(memory, right, world);
    const cons = cursor;
    cursor += 32;
    writeCons(memory, cons, 11, true, left, right, 0);
    try testing.expectEqual(@as(u32, 32), try wstrByteSizeAt(memory, cons));

    const flat_full = cursor;
    cursor += 64;
    const hello_world = try unitsFromUtf8(alloc, "hello world");
    defer alloc.free(hello_world);
    _ = try writeWStr(memory, flat_full, hello_world);
    const cons2 = cursor;
    cursor += 32;
    writeCons(memory, cons2, 11, true, left, right, flat_full);
    const via_flat = try readWStr(alloc, memory, cons2);
    defer alloc.free(via_flat);
    try testing.expectEqualSlices(u16, hello_world, via_flat);

    // 10000x left-leaning rope decodes iteratively without overflow.
    const leaf_a_units = try unitsFromUtf8(alloc, "a");
    defer alloc.free(leaf_a_units);
    const leaf_a = cursor;
    cursor += 32;
    _ = try writeWStr(memory, leaf_a, leaf_a_units);
    var seed_buf: [15]u16 = undefined;
    @memset(&seed_buf, 'a');
    const seed_ptr = cursor;
    cursor += 64;
    _ = try writeWStr(memory, seed_ptr, &seed_buf);
    var root = seed_ptr;
    var len: u32 = 15;
    const N = 10000;
    var i: u32 = 0;
    while (i < N) : (i += 1) {
        const node = cursor;
        cursor += WSTR_CONS_BYTES;
        writeCons(memory, node, len + 1, true, root, leaf_a, 0);
        root = node;
        len += 1;
    }
    const got = try readWStr(alloc, memory, root);
    defer alloc.free(got);
    try testing.expectEqual(@as(usize, @intCast(len)), got.len);
    for (got) |u| try testing.expectEqual(@as(u16, 'a'), u);
    try testing.expectEqual(@as(u32, 32), try wstrByteSizeAt(memory, root));

    const uni = try unitsFromUtf8(alloc, "日本");
    defer alloc.free(uni);
    const uni_ptr = cursor;
    cursor += 64;
    _ = try writeWStr(memory, uni_ptr, uni);
    const mixed = cursor;
    cursor += 32;
    writeCons(memory, mixed, len + 2, false, root, uni_ptr, 0);
    const mixed_text = try readWStr(alloc, memory, mixed);
    defer alloc.free(mixed_text);
    try testing.expectEqualSlices(u16, uni, mixed_text[mixed_text.len - 2 ..]);
    try testing.expectEqual(@as(usize, @intCast(len + 2)), mixed_text.len);
    const hdr = try readWStrHeader(memory, mixed);
    try testing.expect((hdr.flags & WSTR_FLAG_CONS) != 0);
    try testing.expectEqual(@as(u32, 0), hdr.flags & WSTR_FLAG_LATIN1);
}
