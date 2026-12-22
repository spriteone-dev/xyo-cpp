// xyo-mir dialect IR (Zig port of `xyo_mir/dialect_ir.hpp` +
// `src/dialect/dialect_ir.cpp`).
//
// MLIR-style IR for Scratch: dialect/op/region/block-argument SSA,
// verifier, printer, builder, and the pure default EvalHooks used for
// constant folding. Runtime/GC/LLVM independent and WASM-compatible
// (pure Zig: no libc, no env access, no threads).
//
// Port notes vs the C++ original:
//  * Ownership is explicit: a Module owns every Op/Region/Block it
//    allocates (individually allocated, so pointers stay stable for
//    the module's lifetime, like C++ unique_ptr in a deque). Call
//    `Module.deinit` to release everything.
//  * String keys inserted into the Module-owned analysis maps
//    (int_eligible_vars, int_list_ranges, ...) must be duplicated
//    with `Module.dupeString`; `deinit` frees them. Attr/op names
//    passed to `Module.create` are duplicated internally.
//  * C++ getenv debug gates (XYO_MLIR_VDBG) are dropped; pass-level
//    toggles live in `dialect_passes.PassOptions` instead.
//  * `Function*` returned by createFunction points into the module's
//    function list and is invalidated by a later createFunction;
//    re-look-up with `Module.function` / `functionAt`.

const std = @import("std");
pub const Allocator = std.mem.Allocator;

// ============================================================ NaN-boxed bits ====

/// NaN-boxed Value bit layout (port of `xyo_mir/value_bits.hpp`).
pub const val = struct {
    pub const kTagBase: u64 = 0x7FF8_0000_0000_0000;
    pub const kTagStr: u64 = 0x7FF9_0000_0000_0000;
    pub const kTagColor: u64 = 0x7FFA_0000_0000_0000;
    pub const kPtrMask: u64 = 0x0000_FFFF_FFFF_FFFF;
    pub const kNan: u64 = kTagBase | 0;
    pub const kFalse: u64 = kTagBase | 1;
    pub const kTrue: u64 = kTagBase | 2;
    pub const kEmptyStr: u64 = kTagBase | 3;
    pub const kUndefined: u64 = kTagBase | 4;

    pub fn isNumberBits(bits: u64) bool {
        return ((bits >> 48) & 0xFFF8) != 0x7FF8 or bits == kNan;
    }
    pub fn isStringBits(bits: u64) bool {
        return (bits >> 48) == 0x7FF9 or bits == kEmptyStr;
    }
    pub fn isBoolBits(bits: u64) bool {
        return bits == kFalse or bits == kTrue;
    }
    pub fn isColorBits(bits: u64) bool {
        return (bits >> 48) == 0x7FFA;
    }
    pub fn isNaNBits(bits: u64) bool {
        return bits == kNan;
    }
    pub fn numBits(d: f64) u64 {
        return @bitCast(d);
    }
    pub fn numCanonicalBits(d: f64) u64 {
        return if (std.math.isNan(d)) kNan else numBits(d);
    }
    pub fn bitsToDoubleUnchecked(bits: u64) f64 {
        if (bits == kNan) return @bitCast(kNan);
        return @bitCast(bits);
    }
    pub fn bitsToDouble(bits: u64) f64 {
        if (bits == kNan) return @bitCast(kNan);
        return @bitCast(bits);
    }
};

// ============================================================ Scratch casts ====

/// Pure Scratch / ECMAScript cast semantics (port of `xyo_mir/cast.hpp`
/// + `src/cast.cpp`). String values borrow their slices.
pub const cast = struct {
    pub const ScratchVal = union(enum) {
        number: f64,
        string: []const u8,
        boolean: bool,

        pub fn makeNumber(d: f64) ScratchVal {
            return .{ .number = d };
        }
        pub fn makeString(s: []const u8) ScratchVal {
            return .{ .string = s };
        }
        pub fn makeBoolean(b: bool) ScratchVal {
            return .{ .boolean = b };
        }
        pub fn isNumber(self: ScratchVal) bool {
            return self == .number;
        }
        pub fn isString(self: ScratchVal) bool {
            return self == .string;
        }
        pub fn isBool(self: ScratchVal) bool {
            return self == .boolean;
        }
        pub fn asNumber(self: ScratchVal) f64 {
            return self.number;
        }
        pub fn asString(self: ScratchVal) []const u8 {
            return self.string;
        }
        pub fn asBool(self: ScratchVal) bool {
            return self.boolean;
        }
    };

    fn isEsWhitespace(cp: u32) bool {
        return switch (cp) {
            0x0009, 0x000A, 0x000B, 0x000C, 0x0020, 0x00A0, 0x1680, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000, 0xFEFF => true,
            else => false,
        };
    }

    const Decoded = struct { cp: u32, len: usize };

    fn decodeNext(s: []const u8, pos: usize) ?Decoded {
        if (pos >= s.len) return null;
        const b0 = s[pos];
        if (b0 < 0x80) return .{ .cp = b0, .len = 1 };
        var need: usize = 0;
        var v: u32 = 0;
        if ((b0 & 0xE0) == 0xC0) {
            need = 1;
            v = b0 & 0x1F;
        } else if ((b0 & 0xF0) == 0xE0) {
            need = 2;
            v = b0 & 0x0F;
        } else if ((b0 & 0xF8) == 0xF0) {
            need = 3;
            v = b0 & 0x07;
        } else {
            return .{ .cp = b0, .len = 1 };
        }
        var i: usize = 1;
        while (i <= need) : (i += 1) {
            if (pos + i >= s.len) return .{ .cp = b0, .len = 1 };
            const bi = s[pos + i];
            if ((bi & 0xC0) != 0x80) return .{ .cp = b0, .len = 1 };
            v = (v << 6) | (bi & 0x3F);
        }
        return .{ .cp = v, .len = need + 1 };
    }

    fn decodePrev(s: []const u8, end_pos: usize) ?Decoded {
        if (end_pos == 0 or end_pos > s.len) return null;
        var start = end_pos - 1;
        var n: usize = 0;
        while (n < 3 and start > 0) : (n += 1) {
            const b = s[start];
            if ((b & 0xC0) == 0x80) {
                start -= 1;
            } else break;
        }
        const d = decodeNext(s, start) orelse return null;
        if (start + d.len != end_pos) return .{ .cp = s[end_pos - 1], .len = 1 };
        return d;
    }

    fn trimEs(s: []const u8) []const u8 {
        var t = s;
        while (t.len > 0) {
            const d = decodeNext(t, 0) orelse break;
            if (!isEsWhitespace(d.cp)) break;
            t = t[d.len..];
        }
        while (t.len > 0) {
            const d = decodePrev(t, t.len) orelse break;
            if (!isEsWhitespace(d.cp)) break;
            t = t[0 .. t.len - d.len];
        }
        return t;
    }

    fn isDigit(c: u8) bool {
        return c >= '0' and c <= '9';
    }

    fn digitVal(c: u8) i32 {
        if (c >= '0' and c <= '9') return c - '0';
        if (c >= 'a' and c <= 'f') return c - 'a' + 10;
        if (c >= 'A' and c <= 'F') return c - 'A' + 10;
        return -1;
    }

    fn lowerAsciiByte(c: u8) u8 {
        return if (c >= 'A' and c <= 'Z') c - 'A' + 'a' else c;
    }

    fn isWhitespaceStr(v: ScratchVal) bool {
        if (!v.isString()) return false;
        return trimEs(v.asString()).len == 0;
    }

    /// ECMAScript string-to-number (hex/bin/oct/Infinity/trim).
    /// Invalid input yields NaN.
    pub fn parseEsNumber(s: []const u8) f64 {
        const t = trimEs(s);
        if (t.len == 0) return 0.0;
        if (std.mem.eql(u8, t, "Infinity") or std.mem.eql(u8, t, "+Infinity"))
            return std.math.inf(f64);
        if (std.mem.eql(u8, t, "-Infinity")) return -std.math.inf(f64);

        if (t.len >= 2 and t[0] == '0' and
            (t[1] == 'x' or t[1] == 'X' or t[1] == 'b' or t[1] == 'B' or
                t[1] == 'o' or t[1] == 'O'))
        {
            const base: u64 = if (t[1] == 'x' or t[1] == 'X')
                16
            else if (t[1] == 'b' or t[1] == 'B') 2 else 8;
            const rest = t[2..];
            if (rest.len == 0) return std.math.nan(f64);
            var exact: u64 = 0;
            var overflow = false;
            const shift: u6 = if (base == 16) 4 else if (base == 8) 3 else 1;
            var wide: f64 = 0.0;
            for (rest) |c| {
                const d = digitVal(c);
                if (d < 0 or @as(u64, @intCast(d)) >= base)
                    return std.math.nan(f64);
                wide = wide * @as(f64, @floatFromInt(base)) +
                    @as(f64, @floatFromInt(d));
                if (!overflow) {
                    if (exact > (@as(u64, std.math.maxInt(u64)) >> shift)) {
                        overflow = true;
                    } else {
                        exact = (exact << shift) | @as(u64, @intCast(d));
                    }
                }
            }
            if (!overflow) return @floatFromInt(exact);
            return wide;
        }

        // StrDecimalLiteral grammar validation.
        var i: usize = 0;
        const n = t.len;
        if (i < n and (t[i] == '+' or t[i] == '-')) i += 1;
        var any_digit = false;
        while (i < n and isDigit(t[i])) : (i += 1) {
            any_digit = true;
        }
        if (i < n and t[i] == '.') {
            i += 1;
            while (i < n and isDigit(t[i])) : (i += 1) {
                any_digit = true;
            }
        }
        if (!any_digit) return std.math.nan(f64);
        if (i < n and (t[i] == 'e' or t[i] == 'E')) {
            i += 1;
            if (i < n and (t[i] == '+' or t[i] == '-')) i += 1;
            if (i >= n or !isDigit(t[i])) return std.math.nan(f64);
            while (i < n and isDigit(t[i])) : (i += 1) {}
        }
        if (i != n) return std.math.nan(f64);
        return std.fmt.parseFloat(f64, t) catch std.math.nan(f64);
    }

    pub fn toNumberOrNaN(v: ScratchVal) f64 {
        return switch (v) {
            .number => |d| d,
            .boolean => |b| if (b) 1.0 else 0.0,
            .string => |s| parseEsNumber(s),
        };
    }

    /// Scratch toNumber: NaN collapses to 0.
    pub fn toNumber(v: ScratchVal) f64 {
        const x = toNumberOrNaN(v);
        return if (std.math.isNan(x)) 0.0 else x;
    }

    pub fn toBoolean(v: ScratchVal) bool {
        return switch (v) {
            .boolean => |b| b,
            .number => |x| x != 0.0 and !std.math.isNan(x),
            .string => |s| blk: {
                if (s.len == 0 or std.mem.eql(u8, s, "0")) break :blk false;
                if (s.len == 5) {
                    var eq = true;
                    for (s, "false") |c, k| {
                        if (lowerAsciiByte(c) != k) {
                            eq = false;
                            break;
                        }
                    }
                    if (eq) break :blk false;
                }
                break :blk true;
            },
        };
    }

    fn fmtSci(buf: *[64]u8, n: f64, prec: u5) []const u8 {
        // `prec` counts digits after the decimal point in scientific
        // notation (like printf "%.*e").
        return switch (prec) {
            0 => std.fmt.bufPrint(buf, "{e:.0}", .{n}) catch "0",
            1 => std.fmt.bufPrint(buf, "{e:.1}", .{n}) catch "0",
            2 => std.fmt.bufPrint(buf, "{e:.2}", .{n}) catch "0",
            3 => std.fmt.bufPrint(buf, "{e:.3}", .{n}) catch "0",
            4 => std.fmt.bufPrint(buf, "{e:.4}", .{n}) catch "0",
            5 => std.fmt.bufPrint(buf, "{e:.5}", .{n}) catch "0",
            6 => std.fmt.bufPrint(buf, "{e:.6}", .{n}) catch "0",
            7 => std.fmt.bufPrint(buf, "{e:.7}", .{n}) catch "0",
            8 => std.fmt.bufPrint(buf, "{e:.8}", .{n}) catch "0",
            9 => std.fmt.bufPrint(buf, "{e:.9}", .{n}) catch "0",
            10 => std.fmt.bufPrint(buf, "{e:.10}", .{n}) catch "0",
            11 => std.fmt.bufPrint(buf, "{e:.11}", .{n}) catch "0",
            12 => std.fmt.bufPrint(buf, "{e:.12}", .{n}) catch "0",
            13 => std.fmt.bufPrint(buf, "{e:.13}", .{n}) catch "0",
            14 => std.fmt.bufPrint(buf, "{e:.14}", .{n}) catch "0",
            15 => std.fmt.bufPrint(buf, "{e:.15}", .{n}) catch "0",
            16 => std.fmt.bufPrint(buf, "{e:.16}", .{n}) catch "0",
            else => std.fmt.bufPrint(buf, "{e:.17}", .{n}) catch "0",
        };
    }

    /// ECMAScript Number-to-String into a caller buffer (ES layout).
    pub fn numberToStringBuf(buf: *[128]u8, n_in: f64) []const u8 {
        if (std.math.isNan(n_in)) return "NaN";
        if (n_in == 0.0) return "0";
        if (std.math.isInf(n_in)) return if (n_in > 0) "Infinity" else "-Infinity";
        const kMaxExact = 9007199254740992.0;
        if (n_in >= -kMaxExact and n_in <= kMaxExact) {
            const iv: i64 = @intFromFloat(n_in);
            if (@as(f64, @floatFromInt(iv)) == n_in) {
                return std.fmt.bufPrint(buf, "{d}", .{iv}) catch "0";
            }
        }
        if (n_in < 0.0) {
            const pos = numberToStringBuf(buf, -n_in);
            // Rebuild "-digits" in a scratch area of the same buffer:
            // `pos` already lives in buf, so shift it right by one.
            const len = pos.len;
            if (len + 1 < buf.len) {
                std.mem.copyBackwards(u8, buf[1 .. len + 1], pos);
                buf[0] = '-';
                return buf[0 .. len + 1];
            }
            return pos;
        }
        // Shortest round-trip scientific digits (1..17 significant).
        var sci_buf: [64]u8 = undefined;
        var sci: []const u8 = blk: {
            var p: u5 = 1;
            while (p <= 17) : (p += 1) {
                const cand = fmtSci(&sci_buf, n_in, p - 1);
                const back = std.fmt.parseFloat(f64, cand) catch continue;
                if (back == n_in) break :blk cand;
            }
            break :blk fmtSci(&sci_buf, n_in, 16);
        };
        _ = &sci;
        // Parse mantissa/exponent.
        var exp10: i32 = 0;
        var mant: []const u8 = sci;
        if (std.mem.indexOfScalar(u8, sci, 'e')) |epos| {
            mant = sci[0..epos];
            var es = sci[epos + 1 ..];
            var eneg = false;
            if (es.len > 0 and (es[0] == '+' or es[0] == '-')) {
                eneg = es[0] == '-';
                es = es[1..];
            }
            exp10 = std.fmt.parseInt(i32, es, 10) catch 0;
            if (eneg) exp10 = -exp10;
        }
        const dot = std.mem.indexOfScalar(u8, mant, '.');
        const frac_len: i32 = if (dot) |d|
            @intCast(mant.len - d - 1)
        else
            0;
        var digits: [32]u8 = undefined;
        var k: usize = 0;
        for (mant) |c| {
            if (c == '.') continue;
            if (k == 0 and c == '0') continue;
            digits[k] = c;
            k += 1;
        }
        if (k == 0) return "0";
        const ndig: i32 = exp10 - frac_len + @as(i32, @intCast(k));
        var wpos: usize = 0;
        const emit = struct {
            fn byte(b: *[128]u8, pos: *usize, c: u8) void {
                if (pos.* < b.len) {
                    b[pos.*] = c;
                    pos.* += 1;
                }
            }
            fn slice(b: *[128]u8, pos: *usize, s: []const u8) void {
                for (s) |c| byte(b, pos, c);
            }
        };
        if (k <= @as(usize, @intCast(ndig)) and ndig <= 21 and ndig >= 0) {
            emit.slice(buf, &wpos, digits[0..k]);
            var z: i32 = 0;
            while (z < ndig - @as(i32, @intCast(k))) : (z += 1)
                emit.byte(buf, &wpos, '0');
        } else if (ndig > 0 and ndig <= 21) {
            const nd: usize = @intCast(ndig);
            emit.slice(buf, &wpos, digits[0..nd]);
            emit.byte(buf, &wpos, '.');
            emit.slice(buf, &wpos, digits[nd..k]);
        } else if (ndig > -6 and ndig <= 0) {
            emit.slice(buf, &wpos, "0.");
            var z: i32 = 0;
            while (z < -ndig) : (z += 1) emit.byte(buf, &wpos, '0');
            emit.slice(buf, &wpos, digits[0..k]);
        } else {
            emit.byte(buf, &wpos, digits[0]);
            if (k > 1) {
                emit.byte(buf, &wpos, '.');
                emit.slice(buf, &wpos, digits[1..k]);
            }
            emit.byte(buf, &wpos, 'e');
            const ex = ndig - 1;
            emit.byte(buf, &wpos, if (ex < 0) '-' else '+');
            var eb: [16]u8 = undefined;
            const es = std.fmt.bufPrint(&eb, "{d}", .{@abs(ex)}) catch "";
            emit.slice(buf, &wpos, es);
        }
        return buf[0..wpos];
    }

    pub fn numberToStringAlloc(alloc: Allocator, n: f64) ![]u8 {
        var buf: [128]u8 = undefined;
        return alloc.dupe(u8, numberToStringBuf(&buf, n));
    }

    fn repOf(v: ScratchVal, buf: *[128]u8) []const u8 {
        return switch (v) {
            .string => |s| s,
            .boolean => |b| if (b) "true" else "false",
            .number => |x| numberToStringBuf(buf, x),
        };
    }

    pub fn toStringAlloc(alloc: Allocator, v: ScratchVal) ![]u8 {
        return switch (v) {
            .string => |s| alloc.dupe(u8, s),
            .boolean => |b| alloc.dupe(u8, if (b) "true" else "false"),
            .number => |x| numberToStringAlloc(alloc, x),
        };
    }

    fn lowerRepCompare(a: ScratchVal, b: ScratchVal) i32 {
        var ba: [128]u8 = undefined;
        var bb: [128]u8 = undefined;
        const sa = repOf(a, &ba);
        const sb = repOf(b, &bb);
        const n = @min(sa.len, sb.len);
        var i: usize = 0;
        while (i < n) : (i += 1) {
            const ca = lowerAsciiByte(sa[i]);
            const cb = lowerAsciiByte(sb[i]);
            if (ca < cb) return -1;
            if (ca > cb) return 1;
        }
        if (sa.len < sb.len) return -1;
        if (sa.len > sb.len) return 1;
        return 0;
    }

    /// Scratch compare: numeric when both parse (and neither is a
    /// whitespace-only string), else case-insensitive lexicographic.
    pub fn compare(a: ScratchVal, b: ScratchVal) i32 {
        return compareBuf(a, b);
    }

    pub fn compareBuf(a: ScratchVal, b: ScratchVal) i32 {
        var n1 = toNumberOrNaN(a);
        var n2 = toNumberOrNaN(b);
        if (n1 == 0.0 and isWhitespaceStr(a)) {
            n1 = std.math.nan(f64);
        } else if (n2 == 0.0 and isWhitespaceStr(b)) {
            n2 = std.math.nan(f64);
        }
        if (std.math.isNan(n1) or std.math.isNan(n2)) {
            return lowerRepCompare(a, b);
        }
        if (n1 == n2) return 0;
        if (n1 < n2) return -1;
        return 1;
    }

    /// Scratch remainder: sign follows the divisor; x mod 0 is NaN.
    pub fn scratchMod(a: f64, b: f64) f64 {
        if (b == 0.0 or !std.math.isFinite(a)) return std.math.nan(f64);
        if (!std.math.isFinite(b)) {
            // fmod(a, ±inf) == a; the sign patch below still applies
            // (a/inf == ±0, never < 0), so return a directly.
            return a;
        }
        var r = @rem(a, b);
        if (r / b < 0.0) r += b;
        return r;
    }

    pub fn scratchSin(deg: f64) f64 {
        const raw = std.math.sin(std.math.pi * deg / 180.0);
        return @round(raw * 1e10) / 1e10;
    }
    pub fn scratchCos(deg: f64) f64 {
        const raw = std.math.cos(std.math.pi * deg / 180.0);
        return @round(raw * 1e10) / 1e10;
    }
    pub fn scratchTan(deg: f64) f64 {
        const angle = @rem(deg, 360.0);
        if (angle == -270.0 or angle == 90.0) return std.math.inf(f64);
        if (angle == -90.0 or angle == 270.0) return -std.math.inf(f64);
        const raw = std.math.tan(std.math.pi * angle / 180.0);
        return @round(raw * 1e10) / 1e10;
    }

    /// JS Math.round (half rounds toward +inf).
    pub fn jsRound(x: f64) f64 {
        if (!std.math.isFinite(x) or x == 0.0) return x;
        if (x > 0.0 and x < 0.5) return 0.0;
        if (x < 0.0 and x >= -0.5) return -0.0;
        const kNoFraction = 4503599627370496.0;
        if (x >= kNoFraction or x <= -kNoFraction) return x;
        return @floor(x + 0.5);
    }

    /// Exact signed-32-bit integer representability.
    pub fn intExactOk(x: f64) bool {
        if (!std.math.isFinite(x)) return false;
        if (@trunc(x) != x) return false;
        return x >= -2147483648.0 and x <= 2147483647.0;
    }
};

// ================================================================ types ====

pub const TypeKind = enum(u8) { none, value, f64, bool, i64, i32, ptr, ctx };

pub const Type = struct {
    kind: TypeKind = .none,

    pub fn make(k: TypeKind) Type {
        return .{ .kind = k };
    }
    pub fn value() Type {
        return .{ .kind = .value };
    }
    pub fn @"f64"() Type {
        return .{ .kind = .f64 };
    }
    pub fn boolean() Type {
        return .{ .kind = .bool };
    }
    pub fn @"i64"() Type {
        return .{ .kind = .i64 };
    }
    pub fn @"i32"() Type {
        return .{ .kind = .i32 };
    }
    pub fn ptr() Type {
        return .{ .kind = .ptr };
    }
    pub fn ctx() Type {
        return .{ .kind = .ctx };
    }
    pub fn eql(a: Type, b: Type) bool {
        return a.kind == b.kind;
    }
    pub fn valid(self: Type) bool {
        return self.kind != .none;
    }
    pub fn name(self: Type) []const u8 {
        return switch (self.kind) {
            .value => "!xyo.value",
            .f64 => "!xyo.f64",
            .bool => "!xyo.bool",
            .i64 => "!xyo.i64",
            .i32 => "!xyo.i32",
            .ptr => "!xyo.ptr",
            .ctx => "!xyo.ctx",
            .none => "<none>",
        };
    }
};

// ============================================================== attributes ====

pub const Attr = union(enum) {
    none,
    int: i64,
    double: f64,
    str: []const u8,

    pub const Kind = enum(u8) { none, int, double, str };

    pub fn integer(v: i64) Attr {
        return .{ .int = v };
    }
    pub fn real(v: f64) Attr {
        return .{ .double = v };
    }
    pub fn string(s: []const u8) Attr {
        return .{ .str = s };
    }
    pub fn kind(self: Attr) Kind {
        return switch (self) {
            .none => .none,
            .int => .int,
            .double => .double,
            .str => .str,
        };
    }
    pub fn isInt(self: Attr) bool {
        return self == .int;
    }
    pub fn isDouble(self: Attr) bool {
        return self == .double;
    }
    pub fn isStr(self: Attr) bool {
        return self == .str;
    }
    pub fn asInt(self: Attr, fallback: i64) i64 {
        return if (self == .int) self.int else fallback;
    }
    pub fn asDouble(self: Attr, fallback: f64) f64 {
        return if (self == .double) self.double else fallback;
    }
    pub fn asStr(self: Attr) []const u8 {
        return if (self == .str) self.str else "";
    }
};

/// Insertion-ordered string -> Attr map. The printer and CSE keys
/// sort keys themselves to mirror C++ `std::map` ordering.
pub const AttrMap = std.StringArrayHashMapUnmanaged(Attr);

pub const AttrEntry = struct { key: []const u8, value: Attr };

pub fn makeAttrMap(alloc: Allocator, entries: []const AttrEntry) !AttrMap {
    var m: AttrMap = .empty;
    errdefer m.deinit(alloc);
    for (entries) |e| try m.put(alloc, e.key, e.value);
    return m;
}

pub fn freeAttrMap(alloc: Allocator, m: *AttrMap) void {
    m.deinit(alloc);
}

/// Sorted key list (borrowed slices) for deterministic iteration.
pub fn sortedAttrKeys(alloc: Allocator, m: *const AttrMap) ![][]const u8 {
    var keys = try alloc.alloc([]const u8, m.count());
    var it = m.iterator();
    var i: usize = 0;
    while (it.next()) |e| : (i += 1) {
        keys[i] = e.key_ptr.*;
    }
    std.mem.sort([]const u8, keys, {}, struct {
        fn lt(_: void, a: []const u8, b: []const u8) bool {
            return std.mem.order(u8, a, b) == .lt;
        }
    }.lt);
    return keys;
}

// ============================================================ values / ops ====

pub const Op = struct {
    name: []const u8 = "",
    operands: std.ArrayList(Value) = .empty,
    result_types: std.ArrayList(Type) = .empty,
    attrs: AttrMap = .empty,
    regions: std.ArrayList(*Region) = .empty,
    parent: ?*Block = null,
    debug_id: i64 = 0,

    pub fn addRegion(self: *Op, alloc: Allocator) !*Region {
        const r = try alloc.create(Region);
        r.* = .{ .owner = self };
        try self.regions.append(alloc, r);
        return r;
    }
    pub fn regionAt(self: *const Op, i: usize) ?*Region {
        return if (i < self.regions.items.len) self.regions.items[i] else null;
    }
    pub fn hasAttr(self: *const Op, key: []const u8) bool {
        return self.attrs.contains(key);
    }
    pub fn attr(self: *const Op, key: []const u8) ?*const Attr {
        return self.attrs.getPtr(key);
    }
    pub fn attrStr(self: *const Op, key: []const u8) []const u8 {
        const a = self.attr(key) orelse return "";
        return a.asStr();
    }
    pub fn attrInt(self: *const Op, key: []const u8, fallback: i64) i64 {
        const a = self.attr(key) orelse return fallback;
        return a.asInt(fallback);
    }
    pub fn result(self: *Op, i: usize) Value {
        return .{
            .op = self,
            .index = @intCast(i),
            .type = if (i < self.result_types.items.len)
                self.result_types.items[i]
            else
                Type{},
        };
    }
};

pub const Block = struct {
    args: std.ArrayList(Value) = .empty,
    ops: std.ArrayList(*Op) = .empty,
    parent: ?*Region = null,
    index: u32 = 0,

    pub fn lastOp(self: *const Block) ?*Op {
        return if (self.ops.items.len == 0) null else self.ops.items[self.ops.items.len - 1];
    }
    pub fn isEmpty(self: *const Block) bool {
        return self.ops.items.len == 0;
    }
};

pub const Region = struct {
    blocks: std.ArrayList(*Block) = .empty,
    owner: ?*Op = null,

    pub fn entry(self: *const Region) ?*Block {
        return if (self.blocks.items.len == 0) null else self.blocks.items[0];
    }
    pub fn addBlock(self: *Region, alloc: Allocator) !*Block {
        const b = try alloc.create(Block);
        b.* = .{ .parent = self, .index = @intCast(self.blocks.items.len) };
        try self.blocks.append(alloc, b);
        return b;
    }
};

/// SSA value: an op result or a block argument.
pub const Value = struct {
    op: ?*Op = null,
    index: u32 = 0,
    block: ?*Block = null,
    arg_index: u32 = 0,
    type: Type = .{},

    pub fn valid(self: Value) bool {
        return self.op != null or self.block != null;
    }
    pub fn isBlockArg(self: Value) bool {
        return self.block != null;
    }
    pub fn eql(a: Value, b: Value) bool {
        return a.op == b.op and a.index == b.index and a.block == b.block and
            a.arg_index == b.arg_index and a.type.eql(b.type);
    }
};

// ============================================================ op properties ====

fn nameIn(name: []const u8, list: []const []const u8) bool {
    for (list) |n| {
        if (std.mem.eql(u8, name, n)) return true;
    }
    return false;
}

pub fn isTerminator(name: []const u8) bool {
    return nameIn(name, &.{ "xyo.yield", "xyo.condition", "func.return" });
}

pub fn isPure(name: []const u8) bool {
    return nameIn(name, &.{
        "xyo.const",        "xyo.const.f64", "xyo.add",          "xyo.sub",
        "xyo.mul",          "xyo.div",       "xyo.mod",          "xyo.add.f",
        "xyo.sub.f",        "xyo.mul.f",     "xyo.div.f",        "xyo.mod.f",
        "xyo.round",        "xyo.round.f",   "xyo.mathop",       "xyo.mathop.f",
        "xyo.lt",           "xyo.gt",        "xyo.eq",           "xyo.truthy",
        "xyo.arg",          "xyo.and",       "xyo.or",           "xyo.not",
        "xyo.select",       "xyo.cmp.f",     "xyo.to_num",       "xyo.from_num",
        "xyo.join",         "xyo.letterof",  "xyo.strlen",       "xyo.strcontains",
        "xyo.band",         "xyo.bor",       "xyo.bnot",         "xyo.boolval",
        "xyo.num_ok",       "xyo.box.f",     "xyo.cmp.guarded",  "xyo.const.i",
        "xyo.add.i",        "xyo.sub.i",     "xyo.mul.i",        "xyo.mod.i",
        "xyo.div.i",        "xyo.cmp.i",     "xyo.from_int",     "xyo.to_int",
        "xyo.int_exact_ok", "xyo.days2000",  "xyo.days2000.f64",
    });
}

pub fn isReadOnly(name: []const u8) bool {
    return nameIn(name, &.{ "xyo.getvar", "xyo.list.ptr" });
}

pub fn isRegionOp(name: []const u8) bool {
    return nameIn(name, &.{
        "xyo.if",         "xyo.while", "xyo.repeat", "xyo.forever",
        "xyo.parfor.try", "func.func",
    });
}

pub fn regionCount(name: []const u8) usize {
    if (std.mem.eql(u8, name, "xyo.if") or std.mem.eql(u8, name, "xyo.while"))
        return 2;
    if (nameIn(name, &.{
        "xyo.repeat",     "xyo.forever",    "xyo.all_at_once", "xyo.for_each",
        "xyo.wait_until", "xyo.parfor.try", "func.func",
    })) return 1;
    return 0;
}

const isPureFn = isPure;
const isReadOnlyFn = isReadOnly;
const isRegionOpFn = isRegionOp;
const isTerminatorFn = isTerminator;
const regionCountFn = regionCount;

/// Alias namespace mirroring C++ `opinfo`.
pub const opinfo = struct {
    pub const isPure = isPureFn;
    pub const isReadOnly = isReadOnlyFn;
    pub const isRegionOp = isRegionOpFn;
    pub const isTerminator = isTerminatorFn;
    pub const regionCount = regionCountFn;
};

// ============================================================ eval hooks ====

fn isHeapStringBits(bits: u64) bool {
    return (bits >> 48) == (val.kTagStr >> 48);
}

/// Interpret NaN-boxed bits purely where possible. String results may
/// borrow `buf` (colour) or be literals; heap strings with opaque
/// payloads return null.
fn pureVal(bits: u64, buf: *[32]u8) ?cast.ScratchVal {
    if (bits == val.kEmptyStr) return .makeString("");
    if (bits == val.kUndefined) return .makeString("undefined");
    if (val.isBoolBits(bits)) return .makeBoolean(bits == val.kTrue);
    if (val.isNumberBits(bits))
        return .makeNumber(val.bitsToDouble(bits));
    if (val.isColorBits(bits)) {
        const rgb = bits & 0xFFFFFF;
        const s = std.fmt.bufPrint(buf, "{d},{d},{d}", .{
            (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF,
        }) catch "";
        return .makeString(s);
    }
    if (isHeapStringBits(bits)) {
        if ((bits & val.kPtrMask) == 0) return .makeString("");
        return null;
    }
    return null;
}

fn pureToNumber(bits: u64) f64 {
    var buf: [32]u8 = undefined;
    const v = pureVal(bits, &buf) orelse return 0.0;
    return cast.toNumber(v);
}

fn pureNum(d: f64) u64 {
    return val.numCanonicalBits(d);
}
fn pureAdd(a: u64, b: u64) u64 {
    return pureNum(pureToNumber(a) + pureToNumber(b));
}
fn pureSub(a: u64, b: u64) u64 {
    return pureNum(pureToNumber(a) - pureToNumber(b));
}
fn pureMul(a: u64, b: u64) u64 {
    return pureNum(pureToNumber(a) * pureToNumber(b));
}
fn pureDiv(a: u64, b: u64) u64 {
    return pureNum(pureToNumber(a) / pureToNumber(b));
}
fn pureMod(a: u64, b: u64) u64 {
    return pureNum(cast.scratchMod(pureToNumber(a), pureToNumber(b)));
}

fn pureCompare(a: u64, b: u64) i32 {
    if (a == b) return 0;
    var ba: [32]u8 = undefined;
    var bb: [32]u8 = undefined;
    const va = pureVal(a, &ba) orelse return 0;
    const vb = pureVal(b, &bb) orelse return 0;
    return cast.compareBuf(va, vb);
}
fn pureLt(a: u64, b: u64) i32 {
    return if (pureCompare(a, b) < 0) 1 else 0;
}
fn pureGt(a: u64, b: u64) i32 {
    return if (pureCompare(a, b) > 0) 1 else 0;
}
fn pureEq(a: u64, b: u64) i32 {
    if (a == b) return 1;
    var ba: [32]u8 = undefined;
    var bb: [32]u8 = undefined;
    const va = pureVal(a, &ba);
    const vb = pureVal(b, &bb);
    if (va == null or vb == null) return 0;
    return if (pureCompare(a, b) == 0) 1 else 0;
}
fn pureTruthy(bits: u64) i32 {
    if (bits == val.kUndefined) return 0;
    if (isHeapStringBits(bits) and (bits & val.kPtrMask) != 0) return 1;
    var buf: [32]u8 = undefined;
    const v = pureVal(bits, &buf) orelse return 0;
    return if (cast.toBoolean(v)) 1 else 0;
}
fn pureToNum(bits: u64) f64 {
    return pureToNumber(bits);
}
fn pureIntExactOk(bits: u64, nonneg: i32) i32 {
    if (!val.isNumberBits(bits)) return 0;
    const number = val.bitsToDouble(bits);
    if (!std.math.isFinite(number) or @trunc(number) != number) return 0;
    if (number == 0.0 and std.math.signbit(number)) return 0;
    const kBound = 1073741824.0; // 2^30
    if (nonneg != 0) {
        return if (number >= 0.0 and number <= kBound) 1 else 0;
    }
    return if (@abs(number) <= kBound) 1 else 0;
}
fn pureRound(x: f64) f64 {
    return cast.jsRound(x);
}
fn repIsEmpty(v: cast.ScratchVal) bool {
    return switch (v) {
        .string => |s| s.len == 0,
        .boolean => false,
        .number => false,
    };
}
fn pureJoin(a: u64, b: u64) u64 {
    var ba: [32]u8 = undefined;
    var bb: [32]u8 = undefined;
    const va = pureVal(a, &ba) orelse return val.kUndefined;
    const vb = pureVal(b, &bb) orelse return val.kUndefined;
    if (repIsEmpty(va) and repIsEmpty(vb)) return val.kEmptyStr;
    return val.kUndefined;
}
fn pureIntLiteralBitsImpl(bits: u64, out: *i64) bool {
    if (@as(i64, @bitCast(bits)) >= @as(i64, @bitCast(val.kNan))) return false;
    const d: f64 = @bitCast(bits);
    if (std.math.isNan(d) or d < -2147483648.0 or d > 2147483647.0) return false;
    if (@trunc(d) != d) return false;
    out.* = @intFromFloat(d);
    return true;
}

/// Runtime evaluator hook table for constant folding. The default
/// (pure) implementation handles numbers, booleans and the empty
/// string exactly; heap strings are treated conservatively (see
/// `pureJoin`'s kUndefined sentinel). Hosts register real runtime
/// evaluators with `setEvalHooks`.
pub const EvalHooks = struct {
    add: ?*const fn (u64, u64) u64 = null,
    sub: ?*const fn (u64, u64) u64 = null,
    mul: ?*const fn (u64, u64) u64 = null,
    div: ?*const fn (u64, u64) u64 = null,
    mod: ?*const fn (u64, u64) u64 = null,
    lt: ?*const fn (u64, u64) i32 = null,
    gt: ?*const fn (u64, u64) i32 = null,
    eq: ?*const fn (u64, u64) i32 = null,
    truthy: ?*const fn (u64) i32 = null,
    to_num: ?*const fn (u64) f64 = null,
    int_exact_ok: ?*const fn (u64, i32) i32 = null,
    num: ?*const fn (f64) u64 = null,
    round: ?*const fn (f64) f64 = null,
    /// String-concat fold. The pure default returns kEmptyStr only
    /// for an empty result, otherwise the kUndefined sentinel
    /// ("cannot fold").
    join: ?*const fn (u64, u64) u64 = null,
    int_literal_bits: ?*const fn (u64, *i64) bool = null,

    pub fn pureDefaults() EvalHooks {
        return .{
            .add = pureAdd,
            .sub = pureSub,
            .mul = pureMul,
            .div = pureDiv,
            .mod = pureMod,
            .lt = pureLt,
            .gt = pureGt,
            .eq = pureEq,
            .truthy = pureTruthy,
            .to_num = pureToNum,
            .int_exact_ok = pureIntExactOk,
            .num = pureNum,
            .round = pureRound,
            .join = pureJoin,
            .int_literal_bits = pureIntLiteralBitsImpl,
        };
    }
};

var g_hooks: EvalHooks = EvalHooks.pureDefaults();

pub fn setEvalHooks(hooks: EvalHooks) void {
    g_hooks = hooks;
}
pub fn getEvalHooks() *EvalHooks {
    return &g_hooks;
}

var g_pair_kinds_supported: bool = false;
pub fn setPairKindsSupported(enabled: bool) void {
    g_pair_kinds_supported = enabled;
}
pub fn pairKindsSupported() bool {
    return g_pair_kinds_supported;
}

/// True when constant bits denote an i32-range integer. Delegates to
/// the registered hook when present, else the pure double check.
pub fn intLiteralBits(bits: u64, out: *i64) bool {
    const h = getEvalHooks();
    if (h.int_literal_bits) |f| return f(bits, out);
    return pureIntLiteralBitsImpl(bits, out);
}

// ================================================================ module ====

pub const IntRange = struct { lo: i64, hi: i64 };
pub const ValuePair = struct { first: Value = .{}, second: Value = .{} };
pub const BlockArgKey = struct { block: *Block, arg_index: u32 };

pub const Function = struct {
    op: ?*Op = null,
    name: []const u8 = "",
    body: ?*Block = null,
    arg_types: []Type = &.{},

    pub fn warp(self: *const Function) bool {
        const op = self.op orelse return false;
        return op.attrInt("warp", 0) != 0;
    }
};

pub const OpVisitor = *const fn (ctx: ?*anyopaque, op: *Op) void;

const CollectCtx = struct {
    list: *std.ArrayList(*Op),
    alloc: Allocator,
};

fn collectVisit(ctx: ?*anyopaque, op: *Op) void {
    const c: *CollectCtx = @ptrCast(@alignCast(ctx.?));
    c.list.append(c.alloc, op) catch {};
}

pub const Module = struct {
    alloc: Allocator,
    ops_: std.ArrayList(*Op) = .empty,
    functions_: std.ArrayList(Function) = .empty,
    next_debug_id_: i64 = 1,

    /// Integer-promotion eligible variable ids (frontend-set).
    int_eligible_vars: std.StringHashMapUnmanaged(void) = .empty,
    int_non_literal_writes: std.StringHashMapUnmanaged(i32) = .empty,
    int_non_literal_write_roots: std.StringHashMapUnmanaged(
        std.StringHashMapUnmanaged(void),
    ) = .empty,
    script_root_id: []const u8 = "",
    int_clean_vars: std.StringHashMapUnmanaged(void) = .empty,
    int_list_ranges: std.StringHashMapUnmanaged(IntRange) = .empty,
    int_valued_lists: std.StringHashMapUnmanaged(void) = .empty,
    /// Opaque pointers of strings folded at compile time (host-owned).
    pinned_strings: std.ArrayList(*anyopaque) = .empty,
    numeric_vars: std.StringHashMapUnmanaged(void) = .empty,
    numeric_lists: std.StringHashMapUnmanaged(void) = .empty,
    single_spawn: bool = false,
    atomic_loop_backend: bool = false,
    loop_int_ranges: std.AutoHashMapUnmanaged(
        *Op,
        std.StringHashMapUnmanaged(IntRange),
    ) = .empty,
    loop_nested_vals: std.AutoHashMapUnmanaged(
        *Op,
        std.StringHashMapUnmanaged(ValuePair),
    ) = .empty,
    block_arg_var: std.AutoHashMapUnmanaged(BlockArgKey, []const u8) = .empty,

    pub fn init(alloc: Allocator) Module {
        return .{ .alloc = alloc };
    }

    pub fn dupeString(self: *Module, s: []const u8) ![]u8 {
        return self.alloc.dupe(u8, s);
    }

    fn freeStringMap(self: *Module, map: anytype) void {
        var it = map.iterator();
        while (it.next()) |e| self.alloc.free(e.key_ptr.*);
        map.deinit(self.alloc);
    }

    pub fn deinit(self: *Module) void {
        const alloc = self.alloc;
        for (self.ops_.items) |op| freeOpTree(alloc, op);
        self.ops_.deinit(alloc);
        for (self.functions_.items) |*f| {
            alloc.free(f.name);
            if (f.arg_types.len > 0) alloc.free(f.arg_types);
        }
        self.functions_.deinit(alloc);
        self.freeStringMap(&self.int_eligible_vars);
        self.freeStringMap(&self.int_non_literal_writes);
        var roots_it = self.int_non_literal_write_roots.iterator();
        while (roots_it.next()) |e| {
            alloc.free(e.key_ptr.*);
            var inner = e.value_ptr.*;
            self.freeStringMap(&inner);
        }
        self.int_non_literal_write_roots.deinit(alloc);
        if (self.script_root_id.len > 0) alloc.free(self.script_root_id);
        self.freeStringMap(&self.int_clean_vars);
        self.freeStringMap(&self.int_list_ranges);
        self.freeStringMap(&self.int_valued_lists);
        self.pinned_strings.deinit(alloc);
        self.freeStringMap(&self.numeric_vars);
        self.freeStringMap(&self.numeric_lists);
        var lr_it = self.loop_int_ranges.iterator();
        while (lr_it.next()) |e| {
            var inner = e.value_ptr.*;
            self.freeStringMap(&inner);
        }
        self.loop_int_ranges.deinit(alloc);
        var ln_it = self.loop_nested_vals.iterator();
        while (ln_it.next()) |e| {
            var inner = e.value_ptr.*;
            self.freeStringMap(&inner);
        }
        self.loop_nested_vals.deinit(alloc);
        var bv_it = self.block_arg_var.iterator();
        while (bv_it.next()) |e| alloc.free(e.value_ptr.*);
        self.block_arg_var.deinit(alloc);
    }

    /// Allocate a fresh op in the arena (stable pointer).
    pub fn allocOp(self: *Module) !*Op {
        const op = try self.alloc.create(Op);
        op.* = .{ .debug_id = self.next_debug_id_ };
        self.next_debug_id_ += 1;
        try self.ops_.append(self.alloc, op);
        return op;
    }

    fn dupAttrs(self: *Module, dst: *AttrMap, src: *const AttrMap) !void {
        var it = src.iterator();
        while (it.next()) |e| {
            const key = try self.alloc.dupe(u8, e.key_ptr.*);
            errdefer self.alloc.free(key);
            var v = e.value_ptr.*;
            if (v == .str) v = .{ .str = try self.alloc.dupe(u8, v.str) };
            try dst.put(self.alloc, key, v);
        }
    }

    /// Create an op in the arena. `attrs` may be null (empty map).
    pub fn create(
        self: *Module,
        name: []const u8,
        operands: []const Value,
        result_types: []const Type,
        attrs: ?*const AttrMap,
    ) !*Op {
        const op = try self.allocOp();
        op.name = try self.alloc.dupe(u8, name);
        for (operands) |v| try op.operands.append(self.alloc, v);
        for (result_types) |t| try op.result_types.append(self.alloc, t);
        if (attrs) |a| try self.dupAttrs(&op.attrs, a);
        return op;
    }

    /// Convenience create from literal attr entries.
    pub fn createE(
        self: *Module,
        name: []const u8,
        operands: []const Value,
        result_types: []const Type,
        entries: []const AttrEntry,
    ) !*Op {
        var m = try makeAttrMap(self.alloc, entries);
        defer freeAttrMap(self.alloc, &m);
        return self.create(name, operands, result_types, &m);
    }

    pub fn createFunction(
        self: *Module,
        name: []const u8,
        arg_types: []const Type,
        entries: []const AttrEntry,
    ) !*Function {
        var m = try makeAttrMap(self.alloc, entries);
        defer freeAttrMap(self.alloc, &m);
        try m.put(self.alloc, "sym_name", Attr.string(name));
        const fn_op = try self.create("func.func", &.{}, &.{}, &m);
        const body_region = try fn_op.addRegion(self.alloc);
        const entry = try body_region.addBlock(self.alloc);
        for (arg_types, 0..) |t, i| {
            try entry.args.append(self.alloc, .{
                .block = entry,
                .arg_index = @intCast(i),
                .type = t,
            });
        }
        const owned_types = try self.alloc.dupe(Type, arg_types);
        try self.functions_.append(self.alloc, .{
            .op = fn_op,
            .name = try self.alloc.dupe(u8, name),
            .body = entry,
            .arg_types = owned_types,
        });
        return &self.functions_.items[self.functions_.items.len - 1];
    }

    pub fn functionAt(self: *Module, i: usize) ?*Function {
        if (i >= self.functions_.items.len) return null;
        return &self.functions_.items[i];
    }
    pub fn functionCount(self: *Module) usize {
        return self.functions_.items.len;
    }
    pub fn function(self: *Module, name: []const u8) ?*Function {
        for (self.functions_.items) |*f| {
            if (std.mem.eql(u8, f.name, name)) return f;
        }
        return null;
    }

    fn walkBlock(block: *Block, ctx: ?*anyopaque, visitor: OpVisitor) void {
        for (block.ops.items) |op| {
            visitor(ctx, op);
            for (op.regions.items) |r| {
                for (r.blocks.items) |child| walkBlock(child, ctx, visitor);
            }
        }
    }

    pub fn forEachOp(self: *Module, ctx: ?*anyopaque, visitor: OpVisitor) void {
        for (self.functions_.items) |*f| {
            if (f.body) |b| walkBlock(b, ctx, visitor);
        }
    }

    pub fn opCount(self: *Module) usize {
        const Counter = struct {
            fn visit(ctx: ?*anyopaque, _: *Op) void {
                const n: *usize = @ptrCast(@alignCast(ctx.?));
                n.* += 1;
            }
        };
        var n: usize = 0;
        self.forEachOp(&n, Counter.visit);
        return n;
    }

    /// Collect every op in walk order (caller owns the slice).
    pub fn collectOps(self: *Module) ![]*Op {
        var list: std.ArrayList(*Op) = .empty;
        errdefer list.deinit(self.alloc);
        var c = CollectCtx{ .list = &list, .alloc = self.alloc };
        self.forEachOp(&c, collectVisit);
        return list.toOwnedSlice(self.alloc);
    }

    /// MLIR-generic-style text (see C++ `Module::print`).
    pub fn print(self: *Module, alloc: Allocator) ![]u8 {
        return printModule(self, alloc);
    }
};

fn freeAttrs(alloc: Allocator, m: *AttrMap) void {
    var it = m.iterator();
    while (it.next()) |e| {
        alloc.free(e.key_ptr.*);
        if (e.value_ptr.* == .str) alloc.free(e.value_ptr.*.str);
    }
    m.deinit(alloc);
}

fn freeBlock(alloc: Allocator, b: *Block) void {
    b.args.deinit(alloc);
    b.ops.deinit(alloc);
    alloc.destroy(b);
}

/// Free one op and its regions/blocks (the op's nested ops are freed
/// through their own arena entries by Module.deinit's loop over all
/// ops, so here we only release structural ownership: name, lists,
/// attrs, regions, blocks).
fn freeOpTree(alloc: Allocator, op: *Op) void {
    if (op.name.len > 0) alloc.free(op.name);
    op.operands.deinit(alloc);
    op.result_types.deinit(alloc);
    freeAttrs(alloc, &op.attrs);
    for (op.regions.items) |r| {
        for (r.blocks.items) |b| freeBlock(alloc, b);
        r.blocks.deinit(alloc);
        alloc.destroy(r);
    }
    op.regions.deinit(alloc);
    alloc.destroy(op);
}

// ================================================================ builder ====

pub const Builder = struct {
    module: *Module,
    block: ?*Block = null,

    pub fn init(module: *Module) Builder {
        return .{ .module = module };
    }
    pub fn setBlock(self: *Builder, b: ?*Block) void {
        self.block = b;
    }
    pub fn blockPtr(self: *Builder) ?*Block {
        return self.block;
    }

    pub fn create(
        self: *Builder,
        name: []const u8,
        operands: []const Value,
        result_types: []const Type,
        attrs: ?*const AttrMap,
    ) !*Op {
        const op = try self.module.create(name, operands, result_types, attrs);
        op.parent = self.block;
        if (self.block) |b| try b.ops.append(self.module.alloc, op);
        return op;
    }
    pub fn createE(
        self: *Builder,
        name: []const u8,
        operands: []const Value,
        result_types: []const Type,
        entries: []const AttrEntry,
    ) !*Op {
        const op = try self.module.createE(name, operands, result_types, entries);
        op.parent = self.block;
        if (self.block) |b| try b.ops.append(self.module.alloc, op);
        return op;
    }
    pub fn createTerminator(
        self: *Builder,
        name: []const u8,
        operands: []const Value,
        entries: []const AttrEntry,
    ) !void {
        _ = try self.createE(name, operands, &.{}, entries);
    }
    pub fn unary(
        self: *Builder,
        name: []const u8,
        a: Value,
        result: Type,
        entries: []const AttrEntry,
    ) !Value {
        const op = try self.createE(name, &.{a}, &.{result}, entries);
        return op.result(0);
    }
    pub fn binary(
        self: *Builder,
        name: []const u8,
        a: Value,
        b: Value,
        result: Type,
        entries: []const AttrEntry,
    ) !Value {
        const op = try self.createE(name, &.{ a, b }, &.{result}, entries);
        return op.result(0);
    }

    pub fn cst(self: *Builder, bits: u64) !Value {
        const op = try self.createE("xyo.const", &.{}, &.{Type.value()}, &.{
            .{ .key = "bits", .value = Attr.integer(@bitCast(bits)) },
        });
        return op.result(0);
    }
    pub fn cstNum(self: *Builder, d: f64) !Value {
        return self.cst(val.numCanonicalBits(d));
    }
    pub fn cstF64(self: *Builder, d: f64) !Value {
        const op = try self.createE("xyo.const.f64", &.{}, &.{Type.f64()}, &.{
            .{ .key = "d", .value = Attr.real(d) },
        });
        return op.result(0);
    }
    pub fn getVar(self: *Builder, id: []const u8, name: []const u8) !Value {
        const op = try self.createE("xyo.getvar", &.{}, &.{Type.value()}, &.{
            .{ .key = "id", .value = Attr.string(id) },
            .{ .key = "name", .value = Attr.string(name) },
        });
        return op.result(0);
    }
    pub fn setVar(self: *Builder, id: []const u8, name: []const u8, v: Value) !void {
        _ = try self.createE("xyo.setvar", &.{v}, &.{}, &.{
            .{ .key = "id", .value = Attr.string(id) },
            .{ .key = "name", .value = Attr.string(name) },
        });
    }

    pub fn add(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.add", a, b, Type.value(), &.{});
    }
    pub fn sub(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.sub", a, b, Type.value(), &.{});
    }
    pub fn mul(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.mul", a, b, Type.value(), &.{});
    }
    pub fn div(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.div", a, b, Type.value(), &.{});
    }
    pub fn mod(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.mod", a, b, Type.value(), &.{});
    }
    pub fn lt(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.lt", a, b, Type.boolean(), &.{});
    }
    pub fn gt(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.gt", a, b, Type.boolean(), &.{});
    }
    pub fn eq(self: *Builder, a: Value, b: Value) !Value {
        return self.binary("xyo.eq", a, b, Type.boolean(), &.{});
    }
    pub fn truthy(self: *Builder, a: Value) !Value {
        if (a.type.eql(Type.boolean())) return a;
        if (a.op) |op| {
            if (std.mem.eql(u8, op.name, "xyo.boolval") and
                op.operands.items.len > 0)
                return op.operands.items[0];
        }
        return self.unary("xyo.truthy", a, Type.boolean(), &.{});
    }
    pub fn toNum(self: *Builder, a: Value) !Value {
        return self.unary("xyo.to_num", a, Type.f64(), &.{});
    }
};

// ================================================================ verifier ====

pub const Diagnostic = struct {
    message: []u8 = "",
    op: ?*Op = null,
};

pub const VerifyResult = struct {
    ok: bool = true,
    errors: std.ArrayList(Diagnostic) = .empty,

    pub fn deinit(self: *VerifyResult, alloc: Allocator) void {
        for (self.errors.items) |*d| alloc.free(d.message);
        self.errors.deinit(alloc);
    }
};

pub fn freeDiagnostics(alloc: Allocator, errors: *std.ArrayList(Diagnostic)) void {
    for (errors.items) |*d| alloc.free(d.message);
    errors.deinit(alloc);
}

const Verifier = struct {
    alloc: Allocator,
    errors: ?*std.ArrayList(Diagnostic),
    count: u64 = 0,

    fn fail(self: *Verifier, op: ?*Op, msg: []const u8) void {
        self.count += 1;
        if (self.errors) |list| {
            const owned = self.alloc.dupe(u8, msg) catch return;
            list.append(self.alloc, .{ .message = owned, .op = op }) catch
                self.alloc.free(owned);
        }
    }
    fn failFmt(self: *Verifier, op: ?*Op, comptime fmt: []const u8, args: anytype) void {
        self.count += 1;
        if (self.errors) |list| {
            const owned = std.fmt.allocPrint(self.alloc, fmt, args) catch return;
            list.append(self.alloc, .{ .message = owned, .op = op }) catch
                self.alloc.free(owned);
        }
    }

    fn contains(ancestor: *const Block, blk: *const Block) bool {
        var b: ?*const Block = blk;
        while (b) |cur| {
            if (cur == ancestor) return true;
            const region = cur.parent orelse return false;
            const owner = region.owner orelse return false;
            b = owner.parent;
        }
        return false;
    }

    fn opIndex(b: *const Block, op: *const Op) ?usize {
        for (b.ops.items, 0..) |o, i| {
            if (o == op) return i;
        }
        return null;
    }

    fn visible(self: *Verifier, v: Value, cur: *Block, cur_index: usize, user: *Op) bool {
        if (!v.valid()) {
            var ctx: std.ArrayList(u8) = .empty;
            defer ctx.deinit(self.alloc);
            var pb: ?*Block = cur;
            var depth: usize = 0;
            while (depth < 3 and pb != null) : (depth += 1) {
                const ow = if (pb.?.parent) |r| r.owner else null;
                var part_buf: [128]u8 = undefined;
                const part: []const u8 = if (ow) |o|
                    std.fmt.bufPrint(&part_buf, " <{s}>", .{o.name}) catch " <top>"
                else
                    " <top>";
                ctx.appendSlice(self.alloc, part) catch {};
                pb = if (ow) |o| o.parent else null;
            }
            self.failFmt(user, "operand is empty for {s} idx={d} ctx:{s}", .{
                user.name, user.operands.items.len, ctx.items,
            });
            return false;
        }
        if (!v.type.valid()) {
            self.fail(user, "operand has no type");
            return false;
        }
        if (v.isBlockArg()) {
            if (!contains(v.block.?, cur)) {
                self.fail(user, "block argument used outside its region");
                return false;
            }
            return true;
        }
        const def_op = v.op.?;
        if (def_op.parent == null) {
            self.fail(user, "operand result has no parent block");
            return false;
        }
        if (v.index >= def_op.result_types.items.len) {
            self.fail(user, "operand result index out of range");
            return false;
        }
        if (def_op.parent.? == cur) {
            const idx = opIndex(cur, def_op);
            if (idx == null or idx.? >= cur_index) {
                self.fail(user, "use before definition in block");
                return false;
            }
            return true;
        }
        if (!contains(def_op.parent.?, cur)) {
            self.fail(user, "value defined in a sibling/dead region");
            return false;
        }
        return true;
    }

    fn block(self: *Verifier, b: *Block, is_function_entry: bool) void {
        for (b.ops.items, 0..) |op, i| {
            if (op.parent != b) self.fail(op, "op parent block mismatch");
            const last = i + 1 == b.ops.items.len;
            if (isTerminator(op.name) and !last)
                self.fail(op, "terminator is not the last op");
            if (!isTerminator(op.name) and last and !is_function_entry and
                b.ops.items.len > 0)
                self.fail(op, "region block has no terminator");
            if (regionCount(op.name) != op.regions.items.len)
                self.failFmt(op, "region count mismatch for {s}", .{op.name});
            for (op.operands.items) |v| {
                _ = self.visible(v, b, i, op);
            }
            for (op.regions.items) |r| {
                if (r.blocks.items.len == 0) {
                    self.fail(op, "region has no block");
                    continue;
                }
                for (r.blocks.items) |child| {
                    self.block(child, std.mem.eql(u8, op.name, "func.func"));
                }
            }
        }
    }
};

/// Verify SSA dominance, regions, terminators and types.
/// Returns true when there are no errors.
pub fn verify(module: *Module, errors: ?*std.ArrayList(Diagnostic)) bool {
    var v = Verifier{ .alloc = module.alloc, .errors = errors };
    for (module.functions_.items) |*f| {
        if (f.op == null or f.op.?.regions.items.len != 1) {
            v.fail(f.op, "function has no body region");
            continue;
        }
        if (f.body == null) {
            v.fail(f.op, "function has no entry block");
            continue;
        }
        v.block(f.body.?, true);
        if (f.body.?.args.items.len != f.arg_types.len)
            v.fail(f.op, "function signature/entry args mismatch");
    }
    return v.count == 0;
}

pub fn verifyWithResult(module: *Module, out: *VerifyResult) bool {
    for (out.errors.items) |*d| module.alloc.free(d.message);
    out.errors.clearRetainingCapacity();
    out.ok = verify(module, &out.errors);
    return out.ok;
}

// ================================================================ printer ====

const PrinterKey = struct {
    owner: usize,
    index: u32,
    block_arg: bool,
};

const Printer = struct {
    alloc: Allocator,
    names: std.AutoHashMapUnmanaged(PrinterKey, []u8) = .empty,
    next: u64 = 0,
    out: std.ArrayList(u8) = .empty,

    fn deinit(self: *Printer) void {
        var it = self.names.iterator();
        while (it.next()) |e| self.alloc.free(e.value_ptr.*);
        self.names.deinit(self.alloc);
        self.out.deinit(self.alloc);
    }

    fn keyOf(self: *Printer, v: Value) PrinterKey {
        _ = self;
        if (v.isBlockArg()) {
            return .{
                .owner = @intFromPtr(v.block.?),
                .index = v.arg_index,
                .block_arg = true,
            };
        }
        return .{
            .owner = if (v.op) |o| @intFromPtr(o) else 0,
            .index = v.index,
            .block_arg = false,
        };
    }

    fn nameOf(self: *Printer, v: Value) []const u8 {
        return self.names.get(self.keyOf(v)) orelse "%?";
    }

    fn freshName(self: *Printer) ![]u8 {
        const s = try std.fmt.allocPrint(self.alloc, "%{d}", .{self.next});
        self.next += 1;
        return s;
    }

    fn assignBlock(self: *Printer, b: *Block) error{OutOfMemory}!void {
        for (b.args.items) |arg| {
            try self.names.put(self.alloc, self.keyOf(arg), try self.freshName());
        }
        for (b.ops.items) |op| try self.assignOp(op);
    }
    fn assignOp(self: *Printer, op: *Op) error{OutOfMemory}!void {
        for (0..op.result_types.items.len) |i| {
            try self.names.put(self.alloc, .{
                .owner = @intFromPtr(op),
                .index = @intCast(i),
                .block_arg = false,
            }, try self.freshName());
        }
        for (op.regions.items) |r| {
            for (r.blocks.items) |b| try self.assignBlock(b);
        }
    }

    fn attrsToString(alloc: Allocator, out: *std.ArrayList(u8), attrs: *const AttrMap) !void {
        if (attrs.count() == 0) return;
        const keys = try sortedAttrKeys(alloc, attrs);
        defer alloc.free(keys);
        try out.appendSlice(alloc, " {");
        for (keys, 0..) |k, i| {
            if (i > 0) try out.appendSlice(alloc, ", ");
            try out.appendSlice(alloc, k);
            try out.appendSlice(alloc, " = ");
            const a = attrs.get(k).?;
            switch (a) {
                .int => |v| try out.print(alloc, "{d} : i64", .{v}),
                .double => |v| try out.print(alloc, "{d} : f64", .{v}),
                .str => |s| {
                    try out.append(alloc, '"');
                    for (s) |c| {
                        if (c == '"' or c == '\\') try out.append(alloc, '\\');
                        try out.append(alloc, c);
                    }
                    try out.append(alloc, '"');
                },
                .none => try out.appendSlice(alloc, "none"),
            }
        }
        try out.append(alloc, '}');
    }

    fn pad(out: *std.ArrayList(u8), alloc: Allocator, indent: i32) !void {
        var i: i32 = 0;
        while (i < indent * 2) : (i += 1) try out.append(alloc, ' ');
    }

    fn printOp(self: *Printer, op: *Op, indent: i32) error{OutOfMemory}!void {
        const alloc = self.alloc;
        try pad(&self.out, alloc, indent);
        if (op.result_types.items.len > 0) {
            for (0..op.result_types.items.len) |i| {
                if (i > 0) try self.out.appendSlice(alloc, ", ");
                try self.out.appendSlice(alloc, self.nameOf(op.result(i)));
            }
            try self.out.appendSlice(alloc, " = ");
        }
        try self.out.append(alloc, '"');
        try self.out.appendSlice(alloc, op.name);
        try self.out.append(alloc, '"');
        try self.out.append(alloc, '(');
        for (op.operands.items, 0..) |v, i| {
            if (i > 0) try self.out.appendSlice(alloc, ", ");
            try self.out.appendSlice(alloc, self.nameOf(v));
        }
        try self.out.append(alloc, ')');
        try attrsToString(alloc, &self.out, &op.attrs);
        if (op.regions.items.len > 0) {
            try self.out.appendSlice(alloc, " (");
            for (op.regions.items, 0..) |r, ri| {
                if (ri > 0) try self.out.appendSlice(alloc, ", ");
                try self.out.appendSlice(alloc, "{\n");
                for (r.blocks.items) |b| try self.printBlock(b, indent + 1);
                try pad(&self.out, alloc, indent);
                try self.out.appendSlice(alloc, "  }");
            }
            try self.out.append(alloc, ')');
        }
        try self.out.appendSlice(alloc, " : (");
        for (op.operands.items, 0..) |v, i| {
            if (i > 0) try self.out.appendSlice(alloc, ", ");
            try self.out.appendSlice(alloc, v.type.name());
        }
        try self.out.appendSlice(alloc, ") -> (");
        for (op.result_types.items, 0..) |t, i| {
            if (i > 0) try self.out.appendSlice(alloc, ", ");
            try self.out.appendSlice(alloc, t.name());
        }
        try self.out.appendSlice(alloc, ")\n");
    }

    fn printBlock(self: *Printer, b: *Block, indent: i32) error{OutOfMemory}!void {
        try pad(&self.out, self.alloc, indent);
        try self.out.print(self.alloc, "^bb{d}(", .{b.index});
        for (b.args.items, 0..) |arg, i| {
            if (i > 0) try self.out.appendSlice(self.alloc, ", ");
            try self.out.appendSlice(self.alloc, self.nameOf(arg));
            try self.out.appendSlice(self.alloc, ": ");
            try self.out.appendSlice(self.alloc, arg.type.name());
        }
        try self.out.appendSlice(self.alloc, "):\n");
        for (b.ops.items) |op| try self.printOp(op, indent + 1);
    }
};

fn printModule(module: *Module, alloc: Allocator) ![]u8 {
    var p = Printer{ .alloc = alloc };
    defer p.deinit();
    for (module.functions_.items) |*f| {
        if (f.op) |op| try p.assignOp(op);
    }
    for (module.functions_.items) |*f| {
        try p.out.appendSlice(alloc, "func.func @");
        try p.out.appendSlice(alloc, f.name);
        try p.out.append(alloc, '(');
        if (f.body) |body| {
            for (body.args.items, 0..) |arg, i| {
                if (i > 0) try p.out.appendSlice(alloc, ", ");
                try p.out.appendSlice(alloc, p.nameOf(arg));
                try p.out.appendSlice(alloc, ": ");
                try p.out.appendSlice(alloc, arg.type.name());
            }
        }
        try p.out.appendSlice(alloc, ") {\n");
        if (f.body) |body| {
            for (body.ops.items) |op| try p.printOp(op, 1);
        }
        try p.out.appendSlice(alloc, "}\n");
    }
    return p.out.toOwnedSlice(alloc);
}

// ================================================================ pass stats ====

pub const PassStats = struct {
    folded: u64 = 0,
    cse: u64 = 0,
    dce: u64 = 0,
    promotedVars: u64 = 0,
    promotedLoops: u64 = 0,
    guardedLoops: u64 = 0,
    intLoops: u64 = 0,
};

// Dialect passes live in dialect_passes.zig; re-exported here so the
// bare `dialect` namespace exposes the full C++ dialect_ir.hpp surface.
const dialect_passes = @import("dialect_passes.zig");
pub const canonicalize = dialect_passes.canonicalize;
pub const cse = dialect_passes.cse;
pub const dce = dialect_passes.dce;
pub const hoistIfDuplicates = dialect_passes.hoistIfDuplicates;
pub const promoteNumericLoopVars = dialect_passes.promoteNumericLoopVars;
pub const runStandardPipeline = dialect_passes.runStandardPipeline;
pub const inlineSmallProcedures = dialect_passes.inlineSmallProcedures;
pub const hoist_if_duplicates = dialect_passes.hoist_if_duplicates;
pub const promote_numeric_loop_vars = dialect_passes.promote_numeric_loop_vars;
pub const run_standard_pipeline = dialect_passes.run_standard_pipeline;
pub const inline_small_procedures = dialect_passes.inline_small_procedures;
pub const PassOptions = dialect_passes.PassOptions;
pub const foldConstantRepeatLoops = dialect_passes.foldConstantRepeatLoops;
pub const hoistInvariantListSearch = dialect_passes.hoistInvariantListSearch;
pub const fuseNumericListToNum = dialect_passes.fuseNumericListToNum;
pub const promoteNumericArith = dialect_passes.promoteNumericArith;

// ================================================================ tests ====

test "types and predicates" {
    try std.testing.expectEqualStrings("!xyo.value", Type.value().name());
    try std.testing.expectEqualStrings("!xyo.f64", Type.f64().name());
    try std.testing.expectEqualStrings("<none>", (Type{}).name());
    try std.testing.expect(isPure("xyo.add.f"));
    try std.testing.expect(!isPure("xyo.getvar"));
    try std.testing.expect(isReadOnly("xyo.getvar"));
    try std.testing.expect(isTerminator("xyo.yield"));
    try std.testing.expectEqual(@as(usize, 2), regionCount("xyo.if"));
    try std.testing.expectEqual(@as(usize, 0), regionCount("xyo.add"));
}

test "val bits and cast" {
    try std.testing.expect(val.isNumberBits(val.numCanonicalBits(1.5)));
    try std.testing.expect(val.isBoolBits(val.kTrue));
    try std.testing.expect(!val.isNumberBits(val.kTrue));
    try std.testing.expectEqual(@as(f64, 1500.0), cast.parseEsNumber(" 1.5e3 "));
    try std.testing.expectEqual(@as(f64, 16.0), cast.parseEsNumber("0x10"));
    try std.testing.expect(std.math.isNan(cast.parseEsNumber("abc")));
    try std.testing.expectEqual(@as(f64, 0.0), cast.toNumber(.makeString("abc")));
    try std.testing.expect(!cast.toBoolean(.makeString("false")));
    try std.testing.expectEqual(@as(i32, -1), cast.compareBuf(.makeString("a"), .makeString("b")));
    var buf: [128]u8 = undefined;
    try std.testing.expectEqualStrings("0.1", cast.numberToStringBuf(&buf, 0.1));
    try std.testing.expectEqualStrings("42", cast.numberToStringBuf(&buf, 42.0));
    try std.testing.expectEqual(@as(f64, 3.0), cast.jsRound(2.5));
    try std.testing.expectEqual(@as(f64, -0.0), cast.jsRound(-0.4));
}

test "build verify and print" {
    var gpa = std.testing.allocator;
    var m = Module.init(gpa);
    defer m.deinit();
    const f = try m.createFunction("main", &.{Type.ctx()}, &.{});
    var b = Builder.init(&m);
    b.setBlock(f.body);
    const one = try b.cstNum(1.0);
    const two = try b.cstNum(2.0);
    const s = try b.add(one, two);
    try b.createTerminator("func.return", &.{s}, &.{});
    var errors: std.ArrayList(Diagnostic) = .empty;
    defer freeDiagnostics(gpa, &errors);
    try std.testing.expect(verify(&m, &errors));
    const text = try m.print(gpa);
    defer gpa.free(text);
    try std.testing.expect(std.mem.indexOf(u8, text, "func.func @main") != null);
    try std.testing.expect(std.mem.indexOf(u8, text, "xyo.add") != null);
}

test "pure hooks" {
    var out: i64 = 0;
    try std.testing.expect(intLiteralBits(val.numCanonicalBits(7.0), &out));
    try std.testing.expectEqual(@as(i64, 7), out);
    try std.testing.expect(!intLiteralBits(val.kEmptyStr, &out));
    const h = getEvalHooks();
    try std.testing.expectEqual(@as(u64, val.numCanonicalBits(3.0)), h.add.?(val.numCanonicalBits(1.0), val.numCanonicalBits(2.0)));
    try std.testing.expectEqual(val.kUndefined, h.join.?(val.kEmptyStr, val.numCanonicalBits(1.0)));
    try std.testing.expectEqual(val.kEmptyStr, h.join.?(val.kEmptyStr, val.kEmptyStr));
}
