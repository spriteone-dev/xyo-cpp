//! xyo-mir: pure Scratch / ECMAScript type conversion and arithmetic
//! semantics (port of `xyo_mir/cast.hpp` + `src/cast.cpp`).
//!
//! No GC, no libc: number parsing/formatting use only `std.fmt` pure-Zig
//! routines, `scratchMod` uses an exact software `fmod`, and the degree
//! trig wrappers use exact software sin/cos/tan (Payne-Hanek reduction +
//! Taylor polynomials) — no libm symbols on any target, including
//! wasm32-freestanding.

const std = @import("std");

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

    pub fn makeBool(b: bool) ScratchVal {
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
        return switch (self) {
            .number => |v| v,
            else => unreachable,
        };
    }

    pub fn asString(self: ScratchVal) []const u8 {
        return switch (self) {
            .string => |v| v,
            else => unreachable,
        };
    }

    pub fn asBool(self: ScratchVal) bool {
        return switch (self) {
            .boolean => |v| v,
            else => unreachable,
        };
    }
};

fn quietNaN() f64 {
    return @bitCast(@as(u64, 0x7FF8_0000_0000_0000));
}

fn isInfF(x: f64) bool {
    return x == std.math.inf(f64) or x == -std.math.inf(f64);
}

fn isFiniteF(x: f64) bool {
    return x == x and !isInfF(x);
}

fn signBitF(x: f64) bool {
    return (@as(u64, @bitCast(x)) >> 63) != 0;
}

const Decoded = struct { cp: u32, len: usize };

fn isEsWhitespace(cp: u32) bool {
    return switch (cp) {
        0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x0020, 0x00A0, 0x1680, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000, 0xFEFF => true,
        else => false,
    };
}

/// Lenient UTF-8 decode of the next code point (invalid bytes decode as
/// themselves with length 1), matching the C++ reference.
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
    var i: usize = 0;
    while (i < 3 and start > 0) : (i += 1) {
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
    while (decodeNext(t, 0)) |d| {
        if (!isEsWhitespace(d.cp)) break;
        t = t[d.len..];
    }
    while (decodePrev(t, t.len)) |d| {
        if (!isEsWhitespace(d.cp)) break;
        t = t[0 .. t.len - d.len];
    }
    return t;
}

fn isDigit(c: u8) bool {
    return c >= '0' and c <= '9';
}

fn digitVal(c: u8) i32 {
    if (c >= '0' and c <= '9') return @intCast(c - '0');
    if (c >= 'a' and c <= 'f') return @intCast(c - 'a' + 10);
    if (c >= 'A' and c <= 'F') return @intCast(c - 'A' + 10);
    return -1;
}

fn isWhitespaceStr(v: ScratchVal) bool {
    if (!v.isString()) return false;
    return trimEs(v.asString()).len == 0;
}

/// Correctly-rounded conversion of a validated radix-2^k digit string that
/// overflowed u64. Digits are power-of-two based (k in {1,3,4}), so the
/// integer's bits are the concatenated digit bits; the top 53 bits plus
/// round/sticky bits give the nearest f64 (round-to-nearest-even).
fn radixToF64(rest: []const u8, shift: u6) f64 {
    var first: usize = rest.len;
    for (rest, 0..) |c, i| {
        if (digitVal(c) != 0) {
            first = i;
            break;
        }
    }
    if (first == rest.len) return 0.0;
    const top_digit: u32 = @intCast(digitVal(rest[first]));
    const top_bits: i64 = @intCast(64 - @clz(@as(u64, top_digit)));
    const total_bits: i64 = @as(i64, @intCast((rest.len - 1 - first) * shift)) + top_bits;
    // Caller guarantees u64 overflow, so total_bits > 64 and s >= 12.
    const s: i64 = total_bits - 53;

    var mantissa: u64 = 0;
    var round_bit = false;
    var sticky = false;
    for (rest, 0..) |c, i| {
        const d = digitVal(c);
        if (d == 0) continue;
        const du: u64 = @intCast(d);
        const lo: i64 = @intCast((rest.len - 1 - i) * shift);
        const hi: i64 = lo + shift;
        const wlo = @max(lo, s);
        const whi = @min(hi, s + 53);
        if (whi > wlo) {
            const nbits: u6 = @intCast(whi - wlo);
            const mask: u64 = (@as(u64, 1) << nbits) - 1;
            const part = (du >> @intCast(wlo - lo)) & mask;
            mantissa |= part << @intCast(wlo - s);
        }
        if (s - 1 >= lo and s - 1 < hi) {
            round_bit = ((du >> @intCast(s - 1 - lo)) & 1) == 1;
        }
        const shi = @min(hi, s - 1);
        if (shi > lo) {
            const nbits: u6 = @intCast(shi - lo);
            const mask: u64 = (@as(u64, 1) << nbits) - 1;
            if ((du & mask) != 0) sticky = true;
        }
    }

    var exp_unbiased: i64 = total_bits - 1;
    if (round_bit and (sticky or (mantissa & 1) == 1)) {
        mantissa += 1;
        if (mantissa == (@as(u64, 1) << 53)) {
            mantissa >>= 1;
            exp_unbiased += 1;
        }
    }
    if (exp_unbiased > 1023) return std.math.inf(f64);
    const bits: u64 = (@as(u64, @intCast(exp_unbiased + 1023)) << 52) |
        (mantissa & 0x000F_FFFF_FFFF_FFFF);
    return @bitCast(bits);
}

/// ECMAScript-conformant string-to-number conversion (hex/bin/oct/Infinity/
/// ES-whitespace trim). Failures yield NaN; empty/whitespace-only yields 0.
pub fn parseEsNumber(s: []const u8) f64 {
    const t = trimEs(s);
    if (t.len == 0) return 0.0;
    if (std.mem.eql(u8, t, "Infinity") or std.mem.eql(u8, t, "+Infinity")) {
        return std.math.inf(f64);
    }
    if (std.mem.eql(u8, t, "-Infinity")) return -std.math.inf(f64);

    if (t.len >= 2 and t[0] == '0' and
        (t[1] == 'x' or t[1] == 'X' or t[1] == 'b' or t[1] == 'B' or
            t[1] == 'o' or t[1] == 'O'))
    {
        const base: u32 = if (t[1] == 'x' or t[1] == 'X') 16 else if (t[1] == 'b' or t[1] == 'B') 2 else 8;
        const shift: u6 = if (base == 16) 4 else if (base == 8) 3 else 1;
        const rest = t[2..];
        if (rest.len == 0) return quietNaN();
        var exact: u64 = 0;
        var overflow = false;
        for (rest) |c| {
            const d = digitVal(c);
            if (d < 0 or @as(u32, @intCast(d)) >= base) return quietNaN();
            if (!overflow) {
                if (exact > (@as(u64, std.math.maxInt(u64)) >> shift)) {
                    overflow = true;
                } else {
                    exact = (exact << shift) | @as(u64, @intCast(d));
                }
            }
        }
        if (!overflow) return @floatFromInt(exact);
        return radixToF64(rest, shift);
    }

    // StrDecimalLiteral: [+-]? (Digits [. Digits?]? | . Digits) ([eE][+-]? Digits)?
    var i: usize = 0;
    const n = t.len;
    if (i < n and (t[i] == '+' or t[i] == '-')) i += 1;
    var any_digit = false;
    while (i < n and isDigit(t[i])) {
        i += 1;
        any_digit = true;
    }
    if (i < n and t[i] == '.') {
        i += 1;
        while (i < n and isDigit(t[i])) {
            i += 1;
            any_digit = true;
        }
    }
    if (!any_digit) return quietNaN();
    if (i < n and (t[i] == 'e' or t[i] == 'E')) {
        i += 1;
        if (i < n and (t[i] == '+' or t[i] == '-')) i += 1;
        if (i >= n or !isDigit(t[i])) return quietNaN();
        while (i < n and isDigit(t[i])) i += 1;
    }
    if (i != n) return quietNaN();

    // Input is validated ES decimal; std.fmt.parseFloat is correctly rounded
    // and maps overflow to +/-Inf and underflow to +/-0 like strtod.
    if (std.fmt.parseFloat(f64, t)) |v| return v else |_| {
        // Defensive fallback (e.g. a leading '+' some parsers reject).
        if (t.len > 1 and t[0] == '+') {
            if (std.fmt.parseFloat(f64, t[1..])) |v| return v else |_| {}
        }
        return quietNaN();
    }
}

/// Scratch number conversion, keeping NaN.
pub fn toNumberOrNaN(v: ScratchVal) f64 {
    return switch (v) {
        .number => |x| x,
        .boolean => |b| if (b) 1.0 else 0.0,
        .string => |s| parseEsNumber(s),
    };
}

/// Scratch number conversion, collapsing NaN to 0.0.
pub fn toNumber(v: ScratchVal) f64 {
    const n = toNumberOrNaN(v);
    return if (n != n) 0.0 else n;
}

/// Scratch truthiness: "", "0", "false" (ASCII case-insensitive), 0, -0 and
/// NaN are false; everything else is true.
pub fn toBoolean(v: ScratchVal) bool {
    return switch (v) {
        .boolean => |b| b,
        .number => |x| x != 0.0 and x == x,
        .string => |s| blk: {
            if (s.len == 0 or std.mem.eql(u8, s, "0")) break :blk false;
            if (std.ascii.eqlIgnoreCase(s, "false")) break :blk false;
            break :blk true;
        },
    };
}

fn appendBytes(buf: []u8, w: *usize, s: []const u8) void {
    @memcpy(buf[w.*..][0..s.len], s);
    w.* += s.len;
}

fn appendByte(buf: []u8, w: *usize, c: u8) void {
    buf[w.*] = c;
    w.* += 1;
}

fn appendZeros(buf: []u8, w: *usize, count: usize) void {
    @memset(buf[w.*..][0..count], '0');
    w.* += count;
}

fn appendDecimal(buf: []u8, w: *usize, v: i32) void {
    var tmp: [16]u8 = undefined;
    const s = std.fmt.bufPrint(&tmp, "{d}", .{v}) catch return;
    appendBytes(buf, w, s);
}

fn formatSciPrecision(buf: []u8, prec: usize, n: f64) ?[]const u8 {
    return switch (prec) {
        0 => std.fmt.bufPrint(buf, "{e:.0}", .{n}) catch null,
        1 => std.fmt.bufPrint(buf, "{e:.1}", .{n}) catch null,
        2 => std.fmt.bufPrint(buf, "{e:.2}", .{n}) catch null,
        3 => std.fmt.bufPrint(buf, "{e:.3}", .{n}) catch null,
        4 => std.fmt.bufPrint(buf, "{e:.4}", .{n}) catch null,
        5 => std.fmt.bufPrint(buf, "{e:.5}", .{n}) catch null,
        6 => std.fmt.bufPrint(buf, "{e:.6}", .{n}) catch null,
        7 => std.fmt.bufPrint(buf, "{e:.7}", .{n}) catch null,
        8 => std.fmt.bufPrint(buf, "{e:.8}", .{n}) catch null,
        9 => std.fmt.bufPrint(buf, "{e:.9}", .{n}) catch null,
        10 => std.fmt.bufPrint(buf, "{e:.10}", .{n}) catch null,
        11 => std.fmt.bufPrint(buf, "{e:.11}", .{n}) catch null,
        12 => std.fmt.bufPrint(buf, "{e:.12}", .{n}) catch null,
        13 => std.fmt.bufPrint(buf, "{e:.13}", .{n}) catch null,
        14 => std.fmt.bufPrint(buf, "{e:.14}", .{n}) catch null,
        15 => std.fmt.bufPrint(buf, "{e:.15}", .{n}) catch null,
        16 => std.fmt.bufPrint(buf, "{e:.16}", .{n}) catch null,
        else => null,
    };
}

fn copyLit(buf: []u8, s: []const u8) []const u8 {
    @memcpy(buf[0..s.len], s);
    return buf[0..s.len];
}

/// JS `Number.prototype.toString` formatting into a caller buffer
/// (buf must hold at least 64 bytes for any f64).
fn formatNumber(buf: []u8, n_in: f64) []const u8 {
    if (n_in != n_in) return copyLit(buf, "NaN");
    if (n_in == 0.0) return copyLit(buf, "0");
    if (isInfF(n_in)) return copyLit(buf, if (n_in > 0) "Infinity" else "-Infinity");

    const kMaxExactInt: f64 = 9007199254740992.0;
    if (n_in >= -kMaxExactInt and n_in <= kMaxExactInt and @trunc(n_in) == n_in) {
        const iv: i64 = @intFromFloat(n_in);
        return std.fmt.bufPrint(buf, "{d}", .{iv}) catch copyLit(buf, "0");
    }
    if (n_in < 0) {
        const inner = formatNumber(buf, -n_in);
        // Shift the digits right by one (overlapping, dst after src).
        std.mem.copyBackwards(u8, buf[1 .. inner.len + 1], inner);
        buf[0] = '-';
        return buf[0 .. inner.len + 1];
    }

    // Shortest correctly-rounded decimal digits that round-trip to n_in.
    var sci_buf: [64]u8 = undefined;
    var sv: ?[]const u8 = null;
    for (0..17) |prec| {
        const s = formatSciPrecision(&sci_buf, prec, n_in) orelse continue;
        const back = std.fmt.parseFloat(f64, s) catch continue;
        if (@as(u64, @bitCast(back)) == @as(u64, @bitCast(n_in))) {
            sv = s;
            break;
        }
    }
    const sci = sv orelse return copyLit(buf, "0");

    const epos = std.mem.indexOfScalar(u8, sci, 'e') orelse return copyLit(buf, "0");
    const mant = sci[0..epos];
    const exp: i32 = std.fmt.parseInt(i32, sci[epos + 1 ..], 10) catch 0;
    const dot = std.mem.indexOfScalar(u8, mant, '.');
    const frac_len: i32 = if (dot) |d| @intCast(mant.len - d - 1) else 0;

    var digits: [32]u8 = undefined;
    var k: usize = 0;
    for (mant) |c| {
        if (c == '.') continue;
        if (k == 0 and c == '0') continue;
        digits[k] = c;
        k += 1;
    }
    const k_full: i32 = @intCast(k);
    // Fixed-precision formatting pads trailing zeros; strip them from the
    // digit string (ndig below still uses the full count, as in C++).
    while (k > 1 and digits[k - 1] == '0') k -= 1;
    const ndig: i32 = exp - frac_len + k_full;

    var w: usize = 0;
    if (@as(i32, @intCast(k)) <= ndig and ndig <= 21) {
        appendBytes(buf, &w, digits[0..k]);
        appendZeros(buf, &w, @intCast(ndig - @as(i32, @intCast(k))));
    } else if (ndig > 0 and ndig <= 21) {
        const nd: usize = @intCast(ndig);
        appendBytes(buf, &w, digits[0..nd]);
        appendByte(buf, &w, '.');
        appendBytes(buf, &w, digits[nd..k]);
    } else if (ndig > -6 and ndig <= 0) {
        appendBytes(buf, &w, "0.");
        appendZeros(buf, &w, @intCast(-ndig));
        appendBytes(buf, &w, digits[0..k]);
    } else {
        appendByte(buf, &w, digits[0]);
        if (k > 1) {
            appendByte(buf, &w, '.');
            appendBytes(buf, &w, digits[1..k]);
        }
        appendByte(buf, &w, 'e');
        const ex = ndig - 1;
        appendByte(buf, &w, if (ex < 0) '-' else '+');
        appendDecimal(buf, &w, if (ex < 0) -ex else ex);
    }
    return buf[0..w];
}

/// JS number-to-string conversion. Caller owns the returned slice.
pub fn numberToString(allocator: std.mem.Allocator, n: f64) ![]u8 {
    var buf: [64]u8 = undefined;
    return allocator.dupe(u8, formatNumber(&buf, n));
}

/// Scratch string conversion. Caller owns the returned slice.
pub fn toString(allocator: std.mem.Allocator, v: ScratchVal) ![]u8 {
    return switch (v) {
        .string => |s| allocator.dupe(u8, s),
        .boolean => |b| allocator.dupe(u8, if (b) "true" else "false"),
        .number => |x| numberToString(allocator, x),
    };
}

fn stringForm(v: ScratchVal, buf: []u8) []const u8 {
    return switch (v) {
        .string => |s| s,
        .boolean => |b| if (b) "true" else "false",
        .number => |x| formatNumber(buf, x),
    };
}

fn lowerByte(c: u8) u8 {
    return if (c >= 'A' and c <= 'Z') c - 'A' + 'a' else c;
}

/// Lexicographic compare of the ASCII-lowercased forms (no allocation).
fn compareLowerAscii(a: []const u8, b: []const u8) i32 {
    const n = @min(a.len, b.len);
    var i: usize = 0;
    while (i < n) : (i += 1) {
        const ca = lowerByte(a[i]);
        const cb = lowerByte(b[i]);
        if (ca < cb) return -1;
        if (ca > cb) return 1;
    }
    if (a.len < b.len) return -1;
    if (a.len > b.len) return 1;
    return 0;
}

/// Scratch comparison: numeric when both sides interpret as numbers (with
/// the whitespace-string NaN quirk), otherwise ASCII-case-insensitive
/// lexicographic string comparison. Returns -1, 0 or 1.
pub fn compare(a: ScratchVal, b: ScratchVal) i32 {
    var n1 = toNumberOrNaN(a);
    var n2 = toNumberOrNaN(b);
    if (n1 == 0.0 and isWhitespaceStr(a)) {
        n1 = quietNaN();
    } else if (n2 == 0.0 and isWhitespaceStr(b)) {
        n2 = quietNaN();
    }
    if (n1 != n1 or n2 != n2) {
        var buf1: [64]u8 = undefined;
        var buf2: [64]u8 = undefined;
        return compareLowerAscii(stringForm(a, &buf1), stringForm(b, &buf2));
    }
    if (n1 < n2) return -1;
    if (n1 > n2) return 1;
    return 0;
}

/// Exact IEEE `fmod` (truncated remainder) computed with integer mantissas,
/// avoiding any libm/libc `fmod` call so wasm32-freestanding stays clean.
fn fmodExact(a: f64, b: f64) f64 {
    if (b == 0.0 or a != a or b != b or isInfF(a)) return quietNaN();
    if (isInfF(b)) return a;
    if (a == 0.0) return a;

    const fa = std.math.frexp(@abs(a));
    const fb = std.math.frexp(@abs(b));
    const ma: u64 = @intFromFloat(fa.significand * 9007199254740992.0);
    const mb: u64 = @intFromFloat(fb.significand * 9007199254740992.0);
    const e = fa.exponent - fb.exponent;
    if (e < 0) return a; // |a| < |b| since ma/mb < 2

    var r: u64 = ma % mb;
    var i: i32 = 0;
    while (i < e and r != 0) : (i += 1) {
        r = (r * 2) % mb;
    }

    var bits: u64 = 0;
    if (signBitF(a)) bits = @as(u64, 1) << 63;
    if (r == 0) return @bitCast(bits);

    // Remainder magnitude is r * 2^(fb.exponent - 53).
    const e2: i64 = @intCast(fb.exponent - 53);
    const bl: i64 = @intCast(64 - @clz(r));
    const exp: i64 = e2 + bl - 1;
    if (exp >= -1022) {
        const mant53: u64 = r << @intCast(53 - bl);
        bits |= (@as(u64, @intCast(exp + 1023)) << 52) | (mant53 & 0x000F_FFFF_FFFF_FFFF);
    } else {
        const s: i64 = e2 + 1074;
        const frac: u64 = if (s >= 0)
            r << @intCast(s)
        else
            r >> @intCast(-s);
        bits |= frac;
    }
    return @bitCast(bits);
}

/// Scratch modulo: result takes the divisor's sign; b == 0 yields NaN.
pub fn scratchMod(a: f64, b: f64) f64 {
    var r = fmodExact(a, b);
    if (r / b < 0) r += b;
    return r;
}

/// Round half away from zero (C `round` semantics), pure Zig so that no
/// libm `round` call is pulled in on freestanding targets.
fn roundHalfAway(x: f64) f64 {
    if (!isFiniteF(x) or x == 0.0) return x;
    if (@abs(x) >= 4503599627370496.0) return x;
    const t = @trunc(x);
    const f = x - t;
    if (@abs(f) >= 0.5) return if (x < 0) t - 1.0 else t + 1.0;
    return t;
}

fn round1e10(x: f64) f64 {
    return roundHalfAway(x * 1e10) / 1e10;
}

// ---------------------------------------------------------------------------
// Pure-Zig sin/cos/tan.
//
// `std.math.sin`/`cos`/`tan` lower to libm calls (`sin`/`cos`/`tan`) on
// wasm32-freestanding, which would break the zero-C-dependency rule. These
// implementations use exact Payne-Hanek style argument reduction modulo
// pi/2 (multi-precision 2/pi constant, error < 2^-160 of a quadrant for
// every finite input) plus Taylor polynomials on [-pi/4, pi/4].
// ---------------------------------------------------------------------------

/// (2/pi) * 2^1216, little-endian limbs. Rounding error <= 0.5 ulp of the
/// scale, far below the 160 fractional bits consumed by the reduction.
const C2PI_LIMBS: [19]u64 = .{
    0x56033046FC7B6BAC, 0x6BFB5FB11F8D5D08, 0x3D0739F78A5292EA,
    0x7527BAC7EBE5F17B, 0x4F463F669E5FEA2D, 0x6D367ECF27CB09B7,
    0xEF2F118B5A0A6D1F, 0x1FF897FFDE05980F, 0x9C845F8BBDF9283B,
    0x3991D639835339F4, 0xE99C7026B45F7E41, 0xE88235F52EBB4484,
    0xFE1DEB1CB129A73E, 0x06492EEA09D1921C, 0xB7246E3A424DD2E0,
    0xFE5163ABDEBBC561, 0xDB6295993C439041, 0xFC2757D1F534DDC0,
    0xA2F9836E4E441529,
};

/// (pi/2) * 2^160, little-endian limbs.
const PIO2_LIMBS: [3]u64 = .{
    0x01B839A252049C11,
    0x42D18469898CC517,
    0x00000001921FB544,
};

const REDUCE_SCALE: usize = 1216;
const REDUCE_FRAC_BITS: usize = 160;

fn mulU64Limbs(m: u64, limbs: []const u64, out: []u64) void {
    var carry: u128 = 0;
    for (limbs, 0..) |limb, i| {
        const wide: u128 = @as(u128, m) * limb + carry;
        out[i] = @truncate(wide);
        carry = wide >> 64;
    }
    out[limbs.len] = @truncate(carry);
}

fn mulLimbs(a: []const u64, b: []const u64, out: []u64) void {
    @memset(out, 0);
    for (a, 0..) |av, i| {
        if (av == 0) continue;
        var carry: u128 = 0;
        for (b, 0..) |bv, j| {
            const wide: u128 = @as(u128, av) * bv + out[i + j] + carry;
            out[i + j] = @truncate(wide);
            carry = wide >> 64;
        }
        var k = i + b.len;
        while (carry != 0) {
            const wide: u128 = @as(u128, out[k]) + carry;
            out[k] = @truncate(wide);
            carry = wide >> 64;
            k += 1;
        }
    }
}

fn bitLenLimbs(limbs: []const u64) usize {
    var i = limbs.len;
    while (i > 0) {
        i -= 1;
        const l = limbs[i];
        if (l != 0) return i * 64 + (64 - @clz(l));
    }
    return 0;
}

fn limbBit(limbs: []const u64, pos: usize) bool {
    return ((limbs[pos / 64] >> @intCast(pos % 64)) & 1) == 1;
}

fn anyBitBelow(limbs: []const u64, pos: usize) bool {
    const full = pos / 64;
    const rem = pos % 64;
    const nfull = @min(full, limbs.len);
    for (limbs[0..nfull]) |l| {
        if (l != 0) return true;
    }
    if (rem != 0 and full < limbs.len) {
        const mask: u64 = (@as(u64, 1) << @intCast(rem)) - 1;
        if (limbs[full] & mask != 0) return true;
    }
    return false;
}

/// out[i] = bits [start + 64i, start + 64(i+1)) of the little-endian integer.
fn extractWindow(limbs: []const u64, start: usize, out: []u64) void {
    const limb_idx = start / 64;
    const off = start % 64;
    for (out, 0..) |*o, i| {
        var v: u64 = 0;
        if (limb_idx + i < limbs.len) {
            v = limbs[limb_idx + i] >> @intCast(off);
            if (off != 0 and limb_idx + i + 1 < limbs.len) {
                v |= limbs[limb_idx + i + 1] << @intCast(64 - off);
            }
        }
        o.* = v;
    }
}

fn cmpLimbs3(a: [3]u64, b: [3]u64) i32 {
    if (a[2] != b[2]) return if (a[2] < b[2]) -1 else 1;
    if (a[1] != b[1]) return if (a[1] < b[1]) -1 else 1;
    if (a[0] != b[0]) return if (a[0] < b[0]) -1 else 1;
    return 0;
}

fn subLimbs3(a: [3]u64, b: [3]u64) [3]u64 {
    var out: [3]u64 = undefined;
    var borrow = false;
    for (0..3) |i| {
        const ai: u128 = a[i];
        const bi: u128 = @as(u128, b[i]) + @intFromBool(borrow);
        if (ai >= bi) {
            out[i] = @truncate(ai - bi);
            borrow = false;
        } else {
            out[i] = @truncate((@as(u128, 1) << 64) + ai - bi);
            borrow = true;
        }
    }
    return out;
}

fn pow2i(k: i64) f64 {
    var r: f64 = 1.0;
    var b: f64 = 2.0;
    var n: u64 = @intCast(if (k < 0) -k else k);
    while (n > 0) {
        if (n & 1 == 1) r *= b;
        n >>= 1;
        if (n > 0) b *= b;
    }
    return if (k < 0) 1.0 / r else r;
}

/// Correctly-rounded (round-to-nearest-even) f64 for N * 2^-scale, N >= 0
/// given as little-endian limbs. The normal-range construction is exact;
/// the pow2i fallback only guards ranges the sole caller never produces.
fn limbsToF64Scaled(limbs: []const u64, scale: i32) f64 {
    const bl = bitLenLimbs(limbs);
    if (bl == 0) return 0.0;
    var exp: i64 = @as(i64, @intCast(bl)) - 1 - scale;
    var mant: u64 = undefined;
    var round_bit = false;
    var sticky = false;
    if (bl <= 53) {
        // Bit length <= 53 means all limbs above limbs[0] are zero.
        mant = limbs[0] << @intCast(53 - bl);
    } else {
        var win: [1]u64 = undefined;
        extractWindow(limbs, bl - 53, &win);
        mant = win[0];
        round_bit = limbBit(limbs, bl - 54);
        sticky = anyBitBelow(limbs, bl - 54);
    }
    if (round_bit and (sticky or (mant & 1) == 1)) {
        mant += 1;
        if (mant == (@as(u64, 1) << 53)) {
            mant >>= 1;
            exp += 1;
        }
    }
    if (exp >= -1022 and exp <= 1023) {
        const bits: u64 = (@as(u64, @intCast(exp + 1023)) << 52) |
            (mant & 0x000F_FFFF_FFFF_FFFF);
        return @bitCast(bits);
    }
    return @as(f64, @floatFromInt(mant)) * pow2i(exp - 52);
}

const Reduced = struct { r: f64, q: u2 };

/// Reduce xa (>= pi/4, finite, positive) modulo pi/2: returns r in
/// [-pi/4, pi/4] with xa ~= k*(pi/2) + r and quadrant q = k mod 4.
fn reducePi2(xa: f64) Reduced {
    const fr = std.math.frexp(xa);
    const m: u64 = @intFromFloat(fr.significand * 9007199254740992.0);
    const ee: i64 = @as(i64, @intCast(fr.exponent)) - 53;
    var prod: [20]u64 = undefined;
    mulU64Limbs(m, &C2PI_LIMBS, &prod);
    const shift_i: i64 = @as(i64, REDUCE_SCALE) - ee;
    const shift: usize = @intCast(shift_i);

    var frac: [3]u64 = undefined;
    extractWindow(&prod, shift - REDUCE_FRAC_BITS, &frac);
    frac[2] &= 0x0000_0000_FFFF_FFFF; // keep exactly 160 bits
    const sticky = anyBitBelow(&prod, shift - REDUCE_FRAC_BITS);
    const half: [3]u64 = .{ 0, 0, @as(u64, 1) << 31 }; // 2^159
    const cmp = cmpLimbs3(frac, half);
    const round_up = cmp > 0 or (cmp == 0 and sticky);

    var kwin: [1]u64 = undefined;
    extractWindow(&prod, shift, &kwin);
    var qval: u64 = kwin[0] & 3;
    if (round_up) qval = (qval + 1) & 3;

    var dmag = frac;
    var neg = false;
    if (round_up) {
        neg = true;
        dmag = subLimbs3(.{ 0, 0, @as(u64, 1) << 32 }, frac); // 2^160 - frac
    }

    var p2: [6]u64 = undefined;
    mulLimbs(&dmag, &PIO2_LIMBS, &p2);
    var rr = limbsToF64Scaled(&p2, 320);
    if (neg) rr = -rr;
    return .{ .r = rr, .q = @intCast(qval) };
}

fn sinPoly(r: f64) f64 {
    // 1/3!, 1/5!, ..., 1/17! (nearest f64).
    const c = [_]f64{
        0.16666666666666666,    0.008333333333333333,   0.0001984126984126984,
        2.7557319223985893e-06, 2.505210838544172e-08,  1.6059043836821613e-10,
        7.647163731819816e-13,  2.8114572543455206e-15,
    };
    const r2 = r * r;
    var p: f64 = 0;
    var i: usize = 8;
    while (i > 0) {
        i -= 1;
        const term: f64 = if (i % 2 == 0) -c[i] else c[i];
        p = p * r2 + term;
    }
    return r * (1.0 + p * r2);
}

fn cosPoly(r: f64) f64 {
    // 1/2!, 1/4!, ..., 1/18! (nearest f64).
    const c = [_]f64{
        0.5,                    0.041666666666666664,  0.001388888888888889,
        2.48015873015873e-05,   2.755731922398589e-07, 2.08767569878681e-09,
        1.1470745597729725e-11, 4.779477332387385e-14, 1.5619206968586225e-16,
    };
    const r2 = r * r;
    var p: f64 = 0;
    var i: usize = 9;
    while (i > 0) {
        i -= 1;
        const term: f64 = if (i % 2 == 0) -c[i] else c[i];
        p = p * r2 + term;
    }
    return 1.0 + p * r2;
}

const SinCos = struct { s: f64, c: f64 };

fn sinCosImpl(x: f64) SinCos {
    if (!isFiniteF(x)) return .{ .s = quietNaN(), .c = quietNaN() };
    const ax = @abs(x);
    var q: u2 = 0;
    var r: f64 = ax;
    const pio4: f64 = std.math.pi / 4.0;
    if (ax >= pio4) {
        const red = reducePi2(ax);
        q = red.q;
        r = red.r;
    }
    const sr = sinPoly(r);
    const cr = cosPoly(r);
    const qsc: SinCos = switch (q) {
        0 => .{ .s = sr, .c = cr },
        1 => .{ .s = cr, .c = -sr },
        2 => .{ .s = -sr, .c = -cr },
        3 => .{ .s = -cr, .c = sr },
    };
    if (signBitF(x)) return .{ .s = -qsc.s, .c = qsc.c };
    return qsc;
}

fn sinImpl(x: f64) f64 {
    return sinCosImpl(x).s;
}

fn cosImpl(x: f64) f64 {
    return sinCosImpl(x).c;
}

fn tanImpl(x: f64) f64 {
    const sc = sinCosImpl(x);
    return sc.s / sc.c;
}

/// Scratch degree-based sine (rounded to 10 decimal places).
pub fn scratchSin(deg: f64) f64 {
    const raw = sinImpl(std.math.pi * deg / 180.0);
    return round1e10(raw);
}

/// Scratch degree-based cosine (rounded to 10 decimal places).
pub fn scratchCos(deg: f64) f64 {
    const raw = cosImpl(std.math.pi * deg / 180.0);
    return round1e10(raw);
}

/// Scratch degree-based tangent (rounded to 10 decimal places; axis angles
/// give signed infinities, matching Scratch).
pub fn scratchTan(deg: f64) f64 {
    const angle = fmodExact(deg, 360.0);
    if (angle == -270.0 or angle == 90.0) return std.math.inf(f64);
    if (angle == -90.0 or angle == 270.0) return -std.math.inf(f64);
    const raw = tanImpl(std.math.pi * angle / 180.0);
    return round1e10(raw);
}

/// JS `Math.round(x)`: halves round toward +Infinity; preserves -0, NaN
/// and infinities.
pub fn jsRound(x: f64) f64 {
    if (!isFiniteF(x) or x == 0.0) return x;
    if (x > 0.0 and x < 0.5) return 0.0;
    if (x < 0.0 and x >= -0.5) return @bitCast(@as(u64, 0x8000_0000_0000_0000));
    const kNoFraction: f64 = 4503599627370496.0;
    if (x >= kNoFraction or x <= -kNoFraction) return x;
    return @floor(x + 0.5);
}

/// True when `x` is exactly representable as a signed 32-bit integer.
pub fn intExactOk(x: f64) bool {
    if (!isFiniteF(x)) return false;
    if (@trunc(x) != x) return false;
    return x >= -2147483648.0 and x <= 2147483647.0;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

fn expectNumStr(alloc: std.mem.Allocator, n: f64, expected: []const u8) !void {
    const s = try numberToString(alloc, n);
    defer alloc.free(s);
    try std.testing.expectEqualStrings(expected, s);
}

test "ScratchVal accessors" {
    const num = ScratchVal.makeNumber(2.5);
    try std.testing.expect(num.isNumber());
    try std.testing.expect(!num.isString());
    try std.testing.expectEqual(@as(f64, 2.5), num.asNumber());

    const str = ScratchVal.makeString("hi");
    try std.testing.expect(str.isString());
    try std.testing.expectEqualStrings("hi", str.asString());

    const boo = ScratchVal.makeBool(true);
    try std.testing.expect(boo.isBool());
    try std.testing.expect(boo.asBool());
}

test "parseEsNumber basics" {
    try std.testing.expectEqual(@as(f64, 0), parseEsNumber(""));
    try std.testing.expectEqual(@as(f64, 0), parseEsNumber("   "));
    try std.testing.expectEqual(@as(f64, 42), parseEsNumber("42"));
    try std.testing.expectEqual(@as(f64, 42), parseEsNumber("  42  "));
    try std.testing.expectEqual(@as(f64, -17.5), parseEsNumber("-17.5"));
    try std.testing.expectEqual(@as(f64, 1000), parseEsNumber("1e3"));
    try std.testing.expectEqual(@as(f64, 1000), parseEsNumber("1E+3"));
    try std.testing.expectEqual(@as(f64, 0.5), parseEsNumber(".5"));
    try std.testing.expectEqual(@as(f64, 5), parseEsNumber("5."));
    try std.testing.expectEqual(@as(f64, 5000), parseEsNumber("5.e3"));
    try std.testing.expectEqual(@as(f64, 50), parseEsNumber(".5e2"));
    try std.testing.expectEqual(@as(f64, 0.5), parseEsNumber("+.5"));
    try std.testing.expectEqual(@as(f64, 0), parseEsNumber("-0") + 0.0); // sign checked below
    const neg_zero_bits = @as(u64, @bitCast(parseEsNumber("-0")));
    try std.testing.expectEqual(@as(u64, 0x8000_0000_0000_0000), neg_zero_bits);
    // ES whitespace, incl. NBSP, ideographic space and BOM.
    try std.testing.expectEqual(@as(f64, 42), parseEsNumber("\u{00A0}42\u{3000}"));
    try std.testing.expectEqual(@as(f64, 7), parseEsNumber("\u{FEFF}\t7\n"));
    try std.testing.expectEqual(@as(f64, 0), parseEsNumber("\u{2003}"));
}

test "parseEsNumber radix and Infinity" {
    try std.testing.expectEqual(@as(f64, 31), parseEsNumber("0x1F"));
    try std.testing.expectEqual(@as(f64, 255), parseEsNumber("0Xff"));
    try std.testing.expectEqual(@as(f64, 5), parseEsNumber("0b101"));
    try std.testing.expectEqual(@as(f64, 15), parseEsNumber("0o17"));
    try std.testing.expectEqual(@as(f64, 0), parseEsNumber("0x0"));
    try std.testing.expectEqual(std.math.inf(f64), parseEsNumber("Infinity"));
    try std.testing.expectEqual(std.math.inf(f64), parseEsNumber("+Infinity"));
    try std.testing.expectEqual(-std.math.inf(f64), parseEsNumber("-Infinity"));
    try std.testing.expectEqual(std.math.inf(f64), parseEsNumber("  Infinity  "));
}

test "parseEsNumber invalid forms are NaN" {
    const bad = [_][]const u8{
        "abc",  "infinity", "INFINITY", "12a",  "1e",    "1e+",   ".",     "+",     "-",
        "0x",   "0b",       "0o",       "0xG",  "0b102", "0o89",  "-0x10", "+0x10", "1.2.3",
        "1..2", "e5",       ".e5",      "1e5x", "0x1.5", "1_000", " 1 2 ",
    };
    for (bad) |s| {
        const v = parseEsNumber(s);
        try std.testing.expect(v != v);
    }
}

test "parseEsNumber extremes and exactness" {
    try std.testing.expectEqual(std.math.inf(f64), parseEsNumber("1e400"));
    try std.testing.expectEqual(-std.math.inf(f64), parseEsNumber("-1e400"));
    try std.testing.expectEqual(@as(u64, 0), @as(u64, @bitCast(parseEsNumber("1e-400"))));
    try std.testing.expectEqual(@as(f64, 1.7976931348623157e308), parseEsNumber("17976931348623157e292"));
    try std.testing.expectEqual(@as(u64, 1), @as(u64, @bitCast(parseEsNumber("5e-324"))));
    try std.testing.expectEqual(@as(u64, 0), @as(u64, @bitCast(parseEsNumber("2.4e-324"))));
    // u64-exact radix values round like a JS engine.
    try std.testing.expectEqual(@as(u64, 0x43F0_0000_0000_0000), @as(u64, @bitCast(parseEsNumber("0xFFFFFFFFFFFFFFFF"))));
    try std.testing.expectEqual(@as(u64, 0x43E0_0000_0000_0000), @as(u64, @bitCast(parseEsNumber("0x8000000000000001"))));
    // Beyond u64: correctly-rounded big-radix conversion.
    try std.testing.expectEqual(@as(u64, 0x4430_0000_0000_0000), @as(u64, @bitCast(parseEsNumber("0xFFFFFFFFFFFFFFFFF"))));
}

test "parseEsNumber huge radix strings" {
    var buf: [202]u8 = undefined;
    buf[0] = '0';
    buf[1] = 'x';
    @memset(buf[2..], 'F');
    // 200 F's = 2^800 - 1, rounds to 2^800 (biased exp 1823 = 0x71F).
    try std.testing.expectEqual(@as(u64, 0x71F0_0000_0000_0000), @as(u64, @bitCast(parseEsNumber(&buf))));
    var buf2: [2002]u8 = undefined;
    buf2[0] = '0';
    buf2[1] = 'x';
    @memset(buf2[2..], 'F');
    try std.testing.expectEqual(std.math.inf(f64), parseEsNumber(&buf2));
    // Binary overflow path as well: 65 ones rounds to 2^65.
    const ones65 = "0b" ++ [_]u8{'1'} ** 65;
    try std.testing.expectEqual(@as(u64, 0x4400_0000_0000_0000), @as(u64, @bitCast(parseEsNumber(ones65))));
}

test "toNumberOrNaN and toNumber" {
    try std.testing.expectEqual(@as(f64, 3.25), toNumberOrNaN(.{ .number = 3.25 }));
    try std.testing.expectEqual(@as(f64, 42), toNumberOrNaN(.{ .string = "42" }));
    try std.testing.expectEqual(@as(f64, 1), toNumberOrNaN(.{ .boolean = true }));
    try std.testing.expectEqual(@as(f64, 0), toNumberOrNaN(.{ .boolean = false }));
    const nan_v = toNumberOrNaN(.{ .string = "abc" });
    try std.testing.expect(nan_v != nan_v);
    try std.testing.expectEqual(@as(f64, 0), toNumber(.{ .string = "abc" }));
    try std.testing.expectEqual(@as(f64, 42), toNumber(.{ .string = "42" }));
    try std.testing.expectEqual(@as(f64, 0), toNumber(.{ .number = quietNaN() }));
}

test "toBoolean Scratch truthiness" {
    try std.testing.expect(!toBoolean(.{ .string = "" }));
    try std.testing.expect(!toBoolean(.{ .string = "0" }));
    try std.testing.expect(!toBoolean(.{ .string = "false" }));
    try std.testing.expect(!toBoolean(.{ .string = "FALSE" }));
    try std.testing.expect(!toBoolean(.{ .string = "False" }));
    try std.testing.expect(toBoolean(.{ .string = "00" }));
    try std.testing.expect(toBoolean(.{ .string = "true" }));
    try std.testing.expect(toBoolean(.{ .string = " " }));
    try std.testing.expect(toBoolean(.{ .string = "0.0" }));
    try std.testing.expect(!toBoolean(.{ .number = 0.0 }));
    try std.testing.expect(!toBoolean(.{ .number = -0.0 }));
    try std.testing.expect(!toBoolean(.{ .number = quietNaN() }));
    try std.testing.expect(toBoolean(.{ .number = 0.5 }));
    try std.testing.expect(toBoolean(.{ .number = -1 }));
    try std.testing.expect(toBoolean(.{ .boolean = true }));
    try std.testing.expect(!toBoolean(.{ .boolean = false }));
}

test "numberToString JS formatting" {
    const alloc = std.testing.allocator;
    try expectNumStr(alloc, 0, "0");
    try expectNumStr(alloc, -0.0, "0");
    try expectNumStr(alloc, quietNaN(), "NaN");
    try expectNumStr(alloc, std.math.inf(f64), "Infinity");
    try expectNumStr(alloc, -std.math.inf(f64), "-Infinity");
    try expectNumStr(alloc, 100, "100");
    try expectNumStr(alloc, -42, "-42");
    try expectNumStr(alloc, 1.5, "1.5");
    try expectNumStr(alloc, -2.5, "-2.5");
    try expectNumStr(alloc, 0.1, "0.1");
    try expectNumStr(alloc, 123.456, "123.456");
    try expectNumStr(alloc, 1.0 / 3.0, "0.3333333333333333");
    try expectNumStr(alloc, 1e20, "100000000000000000000");
    try expectNumStr(alloc, 1e21, "1e+21");
    try expectNumStr(alloc, 123456789012345680000.0, "123456789012345680000");
    try expectNumStr(alloc, 1e-6, "0.000001");
    try expectNumStr(alloc, 1e-7, "1e-7");
    try expectNumStr(alloc, 2.5e-10, "2.5e-10");
    try expectNumStr(alloc, 5e-324, "5e-324");
    try expectNumStr(alloc, 1.7976931348623157e308, "1.7976931348623157e+308");
    try expectNumStr(alloc, 0.000001234, "0.000001234");
    try expectNumStr(alloc, 123456789.123456789, "123456789.12345679");
}

test "numberToString round-trips through parseEsNumber" {
    const alloc = std.testing.allocator;
    const vals = [_]f64{
        0.1,                     1.0 / 3.0,               3.141592653589793,      2.718281828459045,  1e-7,                1e21,
        123456789012345680000.0, 5e-324,                  1.7976931348623157e308, 9007199254740993.0, 0.30000000000000004, 7.038531e-26,
        4.9e-324,                2.2250738585072014e-308, 123.456,                1e100,              6.02e23,             -987654.321,
    };
    for (vals) |v| {
        const s = try numberToString(alloc, v);
        defer alloc.free(s);
        const back = parseEsNumber(s);
        try std.testing.expectEqual(@as(u64, @bitCast(v)), @as(u64, @bitCast(back)));
    }
}

test "toString conversions" {
    const alloc = std.testing.allocator;
    {
        const s = try toString(alloc, .{ .string = "hello" });
        defer alloc.free(s);
        try std.testing.expectEqualStrings("hello", s);
    }
    {
        const s = try toString(alloc, .{ .boolean = true });
        defer alloc.free(s);
        try std.testing.expectEqualStrings("true", s);
    }
    {
        const s = try toString(alloc, .{ .boolean = false });
        defer alloc.free(s);
        try std.testing.expectEqualStrings("false", s);
    }
    {
        const s = try toString(alloc, .{ .number = 1.5 });
        defer alloc.free(s);
        try std.testing.expectEqualStrings("1.5", s);
    }
}

test "compare Scratch semantics" {
    try std.testing.expectEqual(@as(i32, -1), compare(.{ .number = 2 }, .{ .string = "10" }));
    try std.testing.expectEqual(@as(i32, 1), compare(.{ .string = "10" }, .{ .number = 9 }));
    try std.testing.expectEqual(@as(i32, 0), compare(.{ .number = 1.5 }, .{ .number = 1.5 }));
    try std.testing.expectEqual(@as(i32, -1), compare(.{ .string = "a" }, .{ .string = "B" }));
    try std.testing.expectEqual(@as(i32, 1), compare(.{ .string = "B" }, .{ .string = "a" }));
    try std.testing.expectEqual(@as(i32, -1), compare(.{ .string = "abc" }, .{ .string = "abd" }));
    try std.testing.expectEqual(@as(i32, 0), compare(.{ .string = "AbC" }, .{ .string = "aBc" }));
    try std.testing.expectEqual(@as(i32, 0), compare(.{ .boolean = true }, .{ .number = 1 }));
    try std.testing.expectEqual(@as(i32, 0), compare(.{ .number = quietNaN() }, .{ .string = "NaN" }));
    // Whitespace-only strings are NaN-forced, then compared as strings.
    try std.testing.expectEqual(@as(i32, -1), compare(.{ .string = "" }, .{ .string = "0" }));
    try std.testing.expectEqual(@as(i32, -1), compare(.{ .string = "  " }, .{ .number = 0 }));
    try std.testing.expectEqual(@as(i32, 0), compare(.{ .number = std.math.inf(f64) }, .{ .number = std.math.inf(f64) }));
    try std.testing.expectEqual(@as(i32, 1), compare(.{ .string = "Infinity" }, .{ .number = 1e308 }));
    try std.testing.expectEqual(@as(i32, -1), compare(.{ .number = -5 }, .{ .string = "3" }));
}

test "scratchMod sign rules and exactness" {
    try std.testing.expectEqual(@as(f64, 2), scratchMod(5, 3));
    try std.testing.expectEqual(@as(f64, 1), scratchMod(-5, 3));
    try std.testing.expectEqual(@as(f64, -1), scratchMod(5, -3));
    try std.testing.expectEqual(@as(f64, -2), scratchMod(-5, -3));
    try std.testing.expectEqual(@as(f64, 1.5), scratchMod(5.5, 2));
    try std.testing.expectEqual(@as(f64, 1.5), scratchMod(-5.5, -2) * -1);
    try std.testing.expectEqual(@as(f64, 7), scratchMod(7, 8));
    try std.testing.expectEqual(@as(f64, 7), scratchMod(-7, -8) * -1);
    const nan_v = scratchMod(3, 0);
    try std.testing.expect(nan_v != nan_v);
    const nan_inf = scratchMod(std.math.inf(f64), 3);
    try std.testing.expect(nan_inf != nan_inf);
    try std.testing.expectEqual(@as(f64, 5), scratchMod(5, std.math.inf(f64)));
    // Exact for large quotients (fmod, not trunc-remainder approximation).
    try std.testing.expectEqual(@as(f64, 1), scratchMod(1e20, 3));
    try std.testing.expectEqual(@as(f64, 0), scratchMod(7, 7));
    // -7 mod 7 is -0 (sign of dividend preserved by fmod; no adjustment).
    const neg_zero = scratchMod(-7, 7);
    try std.testing.expect(neg_zero == 0 and signBitF(neg_zero));
    // Subnormal divisor: smallest subnormal remainder stays exact.
    const tiny: f64 = 5e-324;
    try std.testing.expectEqual(tiny * 3, scratchMod(tiny * 3, tiny * 2) + tiny * 2);
    try std.testing.expectEqual(@as(f64, 0), scratchMod(tiny * 4, tiny * 2));
}

test "scratchMod matches trunc quotient on ordinary values" {
    try std.testing.expectEqual(@as(f64, 1), scratchMod(10, 3));
    try std.testing.expectEqual(@as(f64, 2), scratchMod(-10, 3));
    try std.testing.expectEqual(@as(f64, -2), scratchMod(10, -3));
    try std.testing.expectEqual(@as(f64, -1), scratchMod(-10, -3));
    try std.testing.expectEqual(@as(f64, 0), scratchMod(5, 2.5));
    // JS: 0.3 % 0.1 === 0.09999999999999998 (exact fmod of the f64 operands).
    try std.testing.expectEqual(@as(f64, 0.09999999999999998), scratchMod(0.3, 0.1));
    const cases = [_][2]f64{
        .{ 0.3, 0.1 }, .{ 123.456, 7.89 }, .{ 1e15, 99991 }, .{ -987.654, 12.34 },
    };
    for (cases) |c| {
        const a = c[0];
        const b = c[1];
        const r = scratchMod(a, b);
        // Invariant: |r| < |b| (or r == 0) for finite non-zero divisor.
        try std.testing.expect(r == 0 or @abs(r) < @abs(b));
        // Sign rule: a non-zero r takes b's sign.
        try std.testing.expect(r == 0 or r / b > 0);
    }
}

test "scratchSin scratchCos scratchTan" {
    try std.testing.expectEqual(@as(f64, 0), scratchSin(0));
    try std.testing.expectEqual(@as(f64, 1), scratchSin(90));
    try std.testing.expectEqual(@as(f64, 0.5), scratchSin(30));
    try std.testing.expectEqual(@as(f64, -1), scratchSin(-90));
    try std.testing.expectEqual(@as(f64, 0), scratchSin(180));

    try std.testing.expectEqual(@as(f64, 1), scratchCos(0));
    try std.testing.expectEqual(@as(f64, 0), scratchCos(90));
    try std.testing.expectEqual(@as(f64, -1), scratchCos(180));
    try std.testing.expectEqual(@as(f64, 0.5), scratchCos(60));

    try std.testing.expectEqual(@as(f64, 0), scratchTan(0));
    try std.testing.expectEqual(@as(f64, 1), scratchTan(45));
    try std.testing.expectEqual(std.math.inf(f64), scratchTan(90));
    try std.testing.expectEqual(-std.math.inf(f64), scratchTan(-90));
    try std.testing.expectEqual(-std.math.inf(f64), scratchTan(270));
    try std.testing.expectEqual(std.math.inf(f64), scratchTan(-270));
    try std.testing.expectEqual(std.math.inf(f64), scratchTan(450));
}

test "sinImpl cosImpl tanImpl edge cases" {
    // Signed zero parity with libm.
    try std.testing.expect(signBitF(sinImpl(-0.0)));
    try std.testing.expect(!signBitF(sinImpl(0.0)));
    try std.testing.expectEqual(@as(f64, 1), cosImpl(-0.0));
    try std.testing.expectEqual(@as(f64, 0), tanImpl(0.0));
    // Non-finite inputs are NaN, like libm.
    try std.testing.expect(sinImpl(std.math.inf(f64)) != sinImpl(std.math.inf(f64)));
    try std.testing.expect(cosImpl(-std.math.inf(f64)) != cosImpl(-std.math.inf(f64)));
    try std.testing.expect(tanImpl(std.math.inf(f64)) != tanImpl(std.math.inf(f64)));
    try std.testing.expect(sinImpl(quietNaN()) != sinImpl(quietNaN()));
    // Exact axis values.
    const half_pi: f64 = std.math.pi / 2.0;
    try std.testing.expectEqual(@as(f64, 1), sinImpl(half_pi));
    try std.testing.expectEqual(@as(f64, -1), cosImpl(std.math.pi));
}

test "sinImpl cosImpl match libm within 1e-12 (native)" {
    const vals = [_]f64{
        0.0,   1e-320,            5e-324,      0.5,               -0.5, 1.0,    -3.7,  100.0, 12345.6789,
        1e6,   1e9,               1e12,        1e15,              1e20, -1e20,  1e30,  -1e30, 1e100,
        1e300, std.math.pi / 2.0, std.math.pi, 2.0 * std.math.pi, 90.0, -270.0, 360.0, 720.5, 1e7 + 0.25,
    };
    for (vals) |x| {
        try std.testing.expectApproxEqAbs(std.math.sin(x), sinImpl(x), 1e-12);
        try std.testing.expectApproxEqAbs(std.math.cos(x), cosImpl(x), 1e-12);
        try std.testing.expectApproxEqAbs(std.math.tan(x), tanImpl(x), 1e-9);
    }
}

test "scratch trig matches rounded libm incl. huge degrees (native)" {
    const degs = [_]f64{ 0, 30, 45, 90, 180, 270, 123.456, -789.0, 1e6, 1e12, 1e15, 123456789.0 };
    for (degs) |d| {
        const rad: f64 = std.math.pi * d / 180.0;
        try std.testing.expectEqual(round1e10(std.math.sin(rad)), scratchSin(d));
        try std.testing.expectEqual(round1e10(std.math.cos(rad)), scratchCos(d));
    }
}

test "jsRound halves toward +Infinity" {
    try std.testing.expectEqual(@as(f64, 3), jsRound(2.5));
    try std.testing.expectEqual(@as(f64, -2), jsRound(-2.5));
    try std.testing.expectEqual(@as(f64, 1), jsRound(1.49));
    try std.testing.expectEqual(@as(f64, 2), jsRound(1.5));
    try std.testing.expectEqual(@as(f64, 0), jsRound(0.4));
    const mz = jsRound(-0.4);
    try std.testing.expect(mz == 0 and signBitF(mz));
    const mz2 = jsRound(-0.5);
    try std.testing.expect(mz2 == 0 and signBitF(mz2));
    try std.testing.expectEqual(@as(f64, 0), jsRound(-0.0));
    try std.testing.expect(signBitF(jsRound(-0.0)));
    try std.testing.expectEqual(@as(f64, 4503599627370496.0), jsRound(4503599627370496.0));
    try std.testing.expectEqual(std.math.inf(f64), jsRound(std.math.inf(f64)));
    const nan_v = jsRound(quietNaN());
    try std.testing.expect(nan_v != nan_v);
}

test "intExactOk" {
    try std.testing.expect(intExactOk(5));
    try std.testing.expect(intExactOk(-2147483648.0));
    try std.testing.expect(intExactOk(2147483647.0));
    try std.testing.expect(intExactOk(0));
    try std.testing.expect(!intExactOk(2147483648.0));
    try std.testing.expect(!intExactOk(-2147483649.0));
    try std.testing.expect(!intExactOk(5.5));
    try std.testing.expect(!intExactOk(quietNaN()));
    try std.testing.expect(!intExactOk(std.math.inf(f64)));
}
