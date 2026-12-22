//! xyo-mir: core IR type information (port of `xyo_mir/types.hpp`).
//!
//! ValType, the 14-bit TypeMask lattice, EffectMask, IntRange, VarFacts and
//! ListFacts. Pure data + pure functions: no allocator, no libc, WASM-safe.

const std = @import("std");

/// Concrete SSA value type.
pub const ValType = enum {
    any,
    f64,
    i64,
    bool,
    str,
    color,

    pub fn name(self: ValType) []const u8 {
        return switch (self) {
            .any => "any",
            .f64 => "f64",
            .i64 => "i64",
            .bool => "bool",
            .str => "str",
            .color => "color",
        };
    }

    pub fn fromName(s: []const u8) ?ValType {
        if (std.mem.eql(u8, s, "any")) return .any;
        if (std.mem.eql(u8, s, "f64")) return .f64;
        if (std.mem.eql(u8, s, "i64")) return .i64;
        if (std.mem.eql(u8, s, "bool")) return .bool;
        if (std.mem.eql(u8, s, "str")) return .str;
        if (std.mem.eql(u8, s, "color")) return .color;
        return null;
    }
};

pub fn valTypeName(ty: ValType) []const u8 {
    return ty.name();
}

pub fn valTypeToString(ty: ValType) []const u8 {
    return ty.name();
}

pub fn valTypeFromName(s: []const u8) ?ValType {
    return ValType.fromName(s);
}

pub fn valTypeFromString(s: []const u8) ?ValType {
    return ValType.fromName(s);
}

/// 14-bit Scratch/TurboWarp `InputType` lattice bitmask.
pub const TypeMask = struct {
    bits: u16 = 0,

    pub const NONE: TypeMask = .{ .bits = 0x0000 };
    pub const NUMBER_POS_INF: TypeMask = .{ .bits = 0x0001 };
    pub const NUMBER_POS_INT: TypeMask = .{ .bits = 0x0002 };
    pub const NUMBER_POS_FRACT: TypeMask = .{ .bits = 0x0004 };
    pub const NUMBER_POS_FRAC: TypeMask = .{ .bits = 0x0004 };
    pub const NUMBER_POS_REAL: TypeMask = .{ .bits = 0x0006 };
    pub const NUMBER_ZERO: TypeMask = .{ .bits = 0x0008 };
    pub const NUMBER_NEG_ZERO: TypeMask = .{ .bits = 0x0010 };
    pub const NUMBER_NEG_INT: TypeMask = .{ .bits = 0x0020 };
    pub const NUMBER_NEG_FRACT: TypeMask = .{ .bits = 0x0040 };
    pub const NUMBER_NEG_FRAC: TypeMask = .{ .bits = 0x0040 };
    pub const NUMBER_NEG_REAL: TypeMask = .{ .bits = 0x0060 };
    pub const NUMBER_NEG_INF: TypeMask = .{ .bits = 0x0080 };
    pub const NUMBER_NAN: TypeMask = .{ .bits = 0x0100 };
    pub const NUMBER_ANY_ZERO: TypeMask = .{ .bits = 0x0018 };
    pub const NUMBER_INF: TypeMask = .{ .bits = 0x0081 };
    pub const NUMBER_WHOLE: TypeMask = .{ .bits = 0x000A };
    pub const NUMBER_INT: TypeMask = .{ .bits = 0x003A };
    pub const NUMBER_REAL: TypeMask = .{ .bits = 0x007E };
    pub const NUMBER: TypeMask = .{ .bits = 0x00FF };
    pub const NUMBER_OR_NAN: TypeMask = .{ .bits = 0x01FF };
    pub const STRING_NUM: TypeMask = .{ .bits = 0x0200 };
    pub const STRING_NAN: TypeMask = .{ .bits = 0x0400 };
    pub const STRING_BOOLEAN: TypeMask = .{ .bits = 0x0800 };
    pub const STRING_BOOL: TypeMask = .{ .bits = 0x0800 };
    pub const STRING: TypeMask = .{ .bits = 0x0E00 };
    pub const BOOLEAN: TypeMask = .{ .bits = 0x1000 };
    pub const COLOR: TypeMask = .{ .bits = 0x2000 };
    pub const ANY: TypeMask = .{ .bits = 0x1FFF };

    pub fn eql(self: TypeMask, other: TypeMask) bool {
        return self.bits == other.bits;
    }

    pub fn value(self: TypeMask) u16 {
        return self.bits;
    }

    pub fn get(self: TypeMask) u16 {
        return self.bits;
    }

    pub fn isNone(self: TypeMask) bool {
        return self.bits == 0;
    }

    /// C++ `explicit operator bool`.
    pub fn truthy(self: TypeMask) bool {
        return self.bits != 0;
    }

    /// True when every possible value of `self` is covered by `want`.
    pub fn always(self: TypeMask, want: TypeMask) bool {
        return (self.bits & want.bits) == self.bits and self.bits != 0;
    }

    pub fn sometimes(self: TypeMask, want: TypeMask) bool {
        return (self.bits & want.bits) != 0;
    }

    pub fn contains(self: TypeMask, other: TypeMask) bool {
        return (self.bits & other.bits) == other.bits;
    }

    pub fn unionWith(self: TypeMask, other: TypeMask) TypeMask {
        return .{ .bits = self.bits | other.bits };
    }

    pub fn union_with(self: TypeMask, other: TypeMask) TypeMask {
        return self.unionWith(other);
    }

    pub fn intersect(self: TypeMask, other: TypeMask) TypeMask {
        return .{ .bits = self.bits & other.bits };
    }

    pub fn intersection(self: TypeMask, other: TypeMask) TypeMask {
        return self.intersect(other);
    }

    pub fn complement(self: TypeMask) TypeMask {
        return .{ .bits = ~self.bits };
    }

    pub fn fromF64(n: f64) TypeMask {
        if (n != n) return NUMBER_NAN;
        if (n == std.math.inf(f64)) return NUMBER_POS_INF;
        if (n == -std.math.inf(f64)) return NUMBER_NEG_INF;
        if (n == 0.0) {
            const negative = (@as(u64, @bitCast(n)) >> 63) != 0;
            return if (negative) NUMBER_NEG_ZERO else NUMBER_ZERO;
        }
        const whole = @trunc(n) == n;
        if (n > 0.0) return if (whole) NUMBER_POS_INT else NUMBER_POS_FRACT;
        return if (whole) NUMBER_NEG_INT else NUMBER_NEG_FRACT;
    }

    pub fn from_f64(n: f64) TypeMask {
        return fromF64(n);
    }

    pub fn fromValType(ty: ValType) TypeMask {
        return switch (ty) {
            .any => ANY,
            .f64 => NUMBER_OR_NAN,
            .i64 => NUMBER_INT,
            .bool => BOOLEAN,
            .str => STRING,
            .color => COLOR,
        };
    }

    pub fn from_val_type(ty: ValType) TypeMask {
        return fromValType(ty);
    }
};

/// Static side-effect classification bitmask.
pub const EffectMask = struct {
    bits: u16 = 0,

    pub const PURE: EffectMask = .{ .bits = 0x0000 };
    pub const NONE: EffectMask = .{ .bits = 0x0000 };
    pub const READS_VAR: EffectMask = .{ .bits = 0x0001 };
    pub const WRITES_VAR: EffectMask = .{ .bits = 0x0002 };
    pub const READS_LIST: EffectMask = .{ .bits = 0x0004 };
    pub const WRITES_LIST: EffectMask = .{ .bits = 0x0008 };
    pub const READS_HOST: EffectMask = .{ .bits = 0x0010 };
    pub const WRITES_HOST: EffectMask = .{ .bits = 0x0020 };
    pub const MAY_YIELD: EffectMask = .{ .bits = 0x0040 };
    pub const SPAWNS_OR_STOPS: EffectMask = .{ .bits = 0x0080 };
    pub const ALL: EffectMask = .{ .bits = 0x00FF };

    pub const kReadsMemory: u16 = 0x0015;
    pub const kWritesMemory: u16 = 0x002A;

    pub fn eql(self: EffectMask, other: EffectMask) bool {
        return self.bits == other.bits;
    }

    pub fn value(self: EffectMask) u16 {
        return self.bits;
    }

    pub fn get(self: EffectMask) u16 {
        return self.bits;
    }

    pub fn isPure(self: EffectMask) bool {
        return self.bits == 0;
    }

    pub fn is_pure(self: EffectMask) bool {
        return self.bits == 0;
    }

    pub fn contains(self: EffectMask, other: EffectMask) bool {
        return (self.bits & other.bits) == other.bits;
    }

    pub fn intersects(self: EffectMask, other: EffectMask) bool {
        return (self.bits & other.bits) != 0;
    }

    pub fn readsMemory(self: EffectMask) bool {
        return (self.bits & kReadsMemory) != 0;
    }

    pub fn reads_memory(self: EffectMask) bool {
        return self.readsMemory();
    }

    pub fn writesMemory(self: EffectMask) bool {
        return (self.bits & kWritesMemory) != 0;
    }

    pub fn writes_memory(self: EffectMask) bool {
        return self.writesMemory();
    }

    pub fn mayYield(self: EffectMask) bool {
        return self.contains(MAY_YIELD);
    }

    /// C++ `explicit operator bool`.
    pub fn truthy(self: EffectMask) bool {
        return self.bits != 0;
    }

    pub fn unionWith(self: EffectMask, other: EffectMask) EffectMask {
        return .{ .bits = self.bits | other.bits };
    }

    pub fn union_with(self: EffectMask, other: EffectMask) EffectMask {
        return self.unionWith(other);
    }

    pub fn intersect(self: EffectMask, other: EffectMask) EffectMask {
        return .{ .bits = self.bits & other.bits };
    }

    pub fn intersection(self: EffectMask, other: EffectMask) EffectMask {
        return self.intersect(other);
    }

    pub fn complement(self: EffectMask) EffectMask {
        return .{ .bits = ~self.bits };
    }
};

/// Closed integer range [min, max]. `intersect` may yield min > max (empty).
pub const IntRange = struct {
    min: i64 = 0,
    max: i64 = 0,

    pub fn eql(self: IntRange, other: IntRange) bool {
        return self.min == other.min and self.max == other.max;
    }

    pub fn exact(v: i64) IntRange {
        return .{ .min = v, .max = v };
    }

    pub fn exactValue(v: i64) IntRange {
        return exact(v);
    }

    pub fn isExact(self: IntRange) bool {
        return self.min == self.max;
    }

    pub fn containsValue(self: IntRange, v: i64) bool {
        return v >= self.min and v <= self.max;
    }

    pub fn containsRange(self: IntRange, other: IntRange) bool {
        return other.min >= self.min and other.max <= self.max;
    }

    pub fn unionWith(self: IntRange, other: IntRange) IntRange {
        return .{
            .min = if (self.min < other.min) self.min else other.min,
            .max = if (self.max > other.max) self.max else other.max,
        };
    }

    pub fn union_with(self: IntRange, other: IntRange) IntRange {
        return self.unionWith(other);
    }

    pub fn intersect(self: IntRange, other: IntRange) IntRange {
        return .{
            .min = if (self.min > other.min) self.min else other.min,
            .max = if (self.max < other.max) self.max else other.max,
        };
    }
};

pub const VarFacts = struct {
    type_mask: TypeMask = .{},
    int_range: ?IntRange = null,
    is_cloud: bool = false,
    is_monitored_slider: bool = false,

    pub fn eql(self: VarFacts, other: VarFacts) bool {
        if (!self.type_mask.eql(other.type_mask)) return false;
        if (self.int_range) |r| {
            const orr = other.int_range orelse return false;
            if (!r.eql(orr)) return false;
        } else if (other.int_range != null) {
            return false;
        }
        return self.is_cloud == other.is_cloud and
            self.is_monitored_slider == other.is_monitored_slider;
    }
};

pub const ListFacts = struct {
    elem_mask: TypeMask = .{},
    elem_int_range: ?IntRange = null,
    fixed_length: ?u32 = null,
    dense_numeric: bool = false,

    pub fn eql(self: ListFacts, other: ListFacts) bool {
        if (!self.elem_mask.eql(other.elem_mask)) return false;
        if (self.elem_int_range) |r| {
            const orr = other.elem_int_range orelse return false;
            if (!r.eql(orr)) return false;
        } else if (other.elem_int_range != null) {
            return false;
        }
        if (self.fixed_length) |fl| {
            const ofl = other.fixed_length orelse return false;
            if (fl != ofl) return false;
        } else if (other.fixed_length != null) {
            return false;
        }
        return self.dense_numeric == other.dense_numeric;
    }
};

test "ValType names round-trip" {
    const cases = [_]struct { ty: ValType, name: []const u8 }{
        .{ .ty = .any, .name = "any" },
        .{ .ty = .f64, .name = "f64" },
        .{ .ty = .i64, .name = "i64" },
        .{ .ty = .bool, .name = "bool" },
        .{ .ty = .str, .name = "str" },
        .{ .ty = .color, .name = "color" },
    };
    for (cases) |c| {
        try std.testing.expectEqualStrings(c.name, c.ty.name());
        try std.testing.expectEqualStrings(c.name, valTypeName(c.ty));
        try std.testing.expectEqual(c.ty, ValType.fromName(c.name).?);
        try std.testing.expectEqual(c.ty, valTypeFromName(c.name).?);
        try std.testing.expectEqual(c.ty, valTypeFromString(c.name).?);
    }
    try std.testing.expect(ValType.fromName("bogus") == null);
    try std.testing.expect(ValType.fromName("") == null);
}

test "TypeMask constants" {
    try std.testing.expectEqual(@as(u16, 0x0000), TypeMask.NONE.bits);
    try std.testing.expectEqual(@as(u16, 0x0001), TypeMask.NUMBER_POS_INF.bits);
    try std.testing.expectEqual(@as(u16, 0x0002), TypeMask.NUMBER_POS_INT.bits);
    try std.testing.expectEqual(@as(u16, 0x0004), TypeMask.NUMBER_POS_FRACT.bits);
    try std.testing.expectEqual(TypeMask.NUMBER_POS_FRACT, TypeMask.NUMBER_POS_FRAC);
    try std.testing.expectEqual(@as(u16, 0x0006), TypeMask.NUMBER_POS_REAL.bits);
    try std.testing.expectEqual(@as(u16, 0x0008), TypeMask.NUMBER_ZERO.bits);
    try std.testing.expectEqual(@as(u16, 0x0010), TypeMask.NUMBER_NEG_ZERO.bits);
    try std.testing.expectEqual(@as(u16, 0x0020), TypeMask.NUMBER_NEG_INT.bits);
    try std.testing.expectEqual(@as(u16, 0x0040), TypeMask.NUMBER_NEG_FRACT.bits);
    try std.testing.expectEqual(TypeMask.NUMBER_NEG_FRACT, TypeMask.NUMBER_NEG_FRAC);
    try std.testing.expectEqual(@as(u16, 0x0060), TypeMask.NUMBER_NEG_REAL.bits);
    try std.testing.expectEqual(@as(u16, 0x0080), TypeMask.NUMBER_NEG_INF.bits);
    try std.testing.expectEqual(@as(u16, 0x0100), TypeMask.NUMBER_NAN.bits);
    try std.testing.expectEqual(@as(u16, 0x0018), TypeMask.NUMBER_ANY_ZERO.bits);
    try std.testing.expectEqual(@as(u16, 0x0081), TypeMask.NUMBER_INF.bits);
    try std.testing.expectEqual(@as(u16, 0x000A), TypeMask.NUMBER_WHOLE.bits);
    try std.testing.expectEqual(@as(u16, 0x003A), TypeMask.NUMBER_INT.bits);
    try std.testing.expectEqual(@as(u16, 0x007E), TypeMask.NUMBER_REAL.bits);
    try std.testing.expectEqual(@as(u16, 0x00FF), TypeMask.NUMBER.bits);
    try std.testing.expectEqual(@as(u16, 0x01FF), TypeMask.NUMBER_OR_NAN.bits);
    try std.testing.expectEqual(@as(u16, 0x0200), TypeMask.STRING_NUM.bits);
    try std.testing.expectEqual(@as(u16, 0x0400), TypeMask.STRING_NAN.bits);
    try std.testing.expectEqual(TypeMask.STRING_BOOLEAN, TypeMask.STRING_BOOL);
    try std.testing.expectEqual(@as(u16, 0x0800), TypeMask.STRING_BOOLEAN.bits);
    try std.testing.expectEqual(@as(u16, 0x0E00), TypeMask.STRING.bits);
    try std.testing.expectEqual(@as(u16, 0x1000), TypeMask.BOOLEAN.bits);
    try std.testing.expectEqual(@as(u16, 0x2000), TypeMask.COLOR.bits);
    try std.testing.expectEqual(@as(u16, 0x1FFF), TypeMask.ANY.bits);
    // Composites are unions of their parts.
    try std.testing.expectEqual(TypeMask.NUMBER_INF, TypeMask.NUMBER_POS_INF.unionWith(TypeMask.NUMBER_NEG_INF));
    try std.testing.expectEqual(TypeMask.NUMBER_ANY_ZERO, TypeMask.NUMBER_ZERO.unionWith(TypeMask.NUMBER_NEG_ZERO));
    try std.testing.expectEqual(TypeMask.NUMBER_WHOLE, TypeMask.NUMBER_ZERO.unionWith(TypeMask.NUMBER_POS_INT));
    try std.testing.expectEqual(TypeMask.STRING, TypeMask.STRING_NUM.unionWith(TypeMask.STRING_NAN).unionWith(TypeMask.STRING_BOOLEAN));
}

test "TypeMask fromF64 classification" {
    const inf = std.math.inf(f64);
    const nan = std.math.nan(f64);
    try std.testing.expectEqual(TypeMask.NUMBER_NAN, TypeMask.fromF64(nan));
    try std.testing.expectEqual(TypeMask.NUMBER_POS_INF, TypeMask.fromF64(inf));
    try std.testing.expectEqual(TypeMask.NUMBER_NEG_INF, TypeMask.fromF64(-inf));
    try std.testing.expectEqual(TypeMask.NUMBER_ZERO, TypeMask.fromF64(0.0));
    const neg_zero: f64 = @bitCast(@as(u64, 0x8000_0000_0000_0000));
    try std.testing.expectEqual(TypeMask.NUMBER_NEG_ZERO, TypeMask.fromF64(neg_zero));
    try std.testing.expectEqual(TypeMask.NUMBER_POS_INT, TypeMask.fromF64(3.0));
    try std.testing.expectEqual(TypeMask.NUMBER_POS_INT, TypeMask.fromF64(1e20));
    try std.testing.expectEqual(TypeMask.NUMBER_POS_FRACT, TypeMask.fromF64(3.5));
    try std.testing.expectEqual(TypeMask.NUMBER_POS_FRACT, TypeMask.fromF64(0.25));
    try std.testing.expectEqual(TypeMask.NUMBER_NEG_INT, TypeMask.fromF64(-7.0));
    try std.testing.expectEqual(TypeMask.NUMBER_NEG_FRACT, TypeMask.fromF64(-0.5));
    try std.testing.expectEqual(TypeMask.fromF64(2.5), TypeMask.from_f64(2.5));
}

test "TypeMask lattice operations" {
    const m = TypeMask.NUMBER_POS_INT.unionWith(TypeMask.NUMBER_ZERO);
    try std.testing.expect(m.always(TypeMask.NUMBER));
    try std.testing.expect(!m.always(TypeMask.NUMBER_POS_INT));
    try std.testing.expect(m.sometimes(TypeMask.NUMBER_POS_INT));
    try std.testing.expect(!m.sometimes(TypeMask.STRING));
    try std.testing.expect(TypeMask.NUMBER.contains(TypeMask.NUMBER_POS_INT));
    try std.testing.expect(!TypeMask.NUMBER_POS_INT.contains(TypeMask.NUMBER));
    try std.testing.expectEqual(m, m.intersect(TypeMask.NUMBER));
    try std.testing.expectEqual(TypeMask.NUMBER_POS_INT, m.intersect(TypeMask.NUMBER_POS_INT));
    try std.testing.expectEqual(TypeMask.NONE, m.intersect(TypeMask.STRING));
    try std.testing.expectEqual(m, m.union_with(TypeMask.NONE));
    try std.testing.expectEqual(m, m.intersection(TypeMask.ANY));
    try std.testing.expect(TypeMask.NONE.isNone());
    try std.testing.expect(!m.isNone() and m.truthy());
    try std.testing.expect(!TypeMask.NONE.truthy());
    try std.testing.expectEqual(@as(u16, 0xFFFF), TypeMask.NONE.complement().bits);
    try std.testing.expectEqual(@as(u16, 0x00FF), TypeMask.NUMBER.value());
    try std.testing.expectEqual(@as(u16, 0x00FF), TypeMask.NUMBER.get());
    // Empty mask is never "always".
    try std.testing.expect(!TypeMask.NONE.always(TypeMask.ANY));
}

test "TypeMask fromValType" {
    try std.testing.expectEqual(TypeMask.ANY, TypeMask.fromValType(.any));
    try std.testing.expectEqual(TypeMask.NUMBER_OR_NAN, TypeMask.fromValType(.f64));
    try std.testing.expectEqual(TypeMask.NUMBER_INT, TypeMask.fromValType(.i64));
    try std.testing.expectEqual(TypeMask.BOOLEAN, TypeMask.fromValType(.bool));
    try std.testing.expectEqual(TypeMask.STRING, TypeMask.fromValType(.str));
    try std.testing.expectEqual(TypeMask.COLOR, TypeMask.fromValType(.color));
    try std.testing.expectEqual(TypeMask.fromValType(.str), TypeMask.from_val_type(.str));
}

test "EffectMask constants and queries" {
    try std.testing.expectEqual(@as(u16, 0x0000), EffectMask.PURE.bits);
    try std.testing.expectEqual(EffectMask.PURE, EffectMask.NONE);
    try std.testing.expectEqual(@as(u16, 0x0001), EffectMask.READS_VAR.bits);
    try std.testing.expectEqual(@as(u16, 0x0002), EffectMask.WRITES_VAR.bits);
    try std.testing.expectEqual(@as(u16, 0x0004), EffectMask.READS_LIST.bits);
    try std.testing.expectEqual(@as(u16, 0x0008), EffectMask.WRITES_LIST.bits);
    try std.testing.expectEqual(@as(u16, 0x0010), EffectMask.READS_HOST.bits);
    try std.testing.expectEqual(@as(u16, 0x0020), EffectMask.WRITES_HOST.bits);
    try std.testing.expectEqual(@as(u16, 0x0040), EffectMask.MAY_YIELD.bits);
    try std.testing.expectEqual(@as(u16, 0x0080), EffectMask.SPAWNS_OR_STOPS.bits);
    try std.testing.expectEqual(@as(u16, 0x00FF), EffectMask.ALL.bits);
    try std.testing.expectEqual(@as(u16, 0x0015), EffectMask.kReadsMemory);
    try std.testing.expectEqual(@as(u16, 0x002A), EffectMask.kWritesMemory);

    var e = EffectMask.PURE;
    try std.testing.expect(e.isPure() and e.is_pure());
    try std.testing.expect(!e.truthy() and !e.mayYield());
    e = e.unionWith(EffectMask.READS_VAR).unionWith(EffectMask.MAY_YIELD);
    try std.testing.expect(!e.isPure() and e.truthy());
    try std.testing.expect(e.contains(EffectMask.READS_VAR));
    try std.testing.expect(e.intersects(EffectMask.READS_VAR));
    try std.testing.expect(!e.intersects(EffectMask.WRITES_VAR));
    try std.testing.expect(e.mayYield());
    try std.testing.expect(e.readsMemory() and e.reads_memory());
    try std.testing.expect(!e.writesMemory());

    const w: EffectMask = .{ .bits = EffectMask.kWritesMemory };
    try std.testing.expect(w.writesMemory() and w.writes_memory());
    try std.testing.expect(EffectMask.READS_VAR.readsMemory());
    try std.testing.expect(!EffectMask.WRITES_VAR.readsMemory());
    try std.testing.expect(!EffectMask.READS_VAR.writesMemory());
    try std.testing.expect(EffectMask.SPAWNS_OR_STOPS.union_with(EffectMask.PURE).intersects(EffectMask.ALL));
    try std.testing.expectEqual(EffectMask.READS_VAR, EffectMask.ALL.intersect(EffectMask.READS_VAR));
    try std.testing.expectEqual(EffectMask.READS_VAR, EffectMask.ALL.intersection(EffectMask.READS_VAR));
    try std.testing.expectEqual(@as(u16, 0xFFFF), EffectMask.PURE.complement().bits);
    try std.testing.expectEqual(@as(u16, 0x00FF), EffectMask.ALL.value());
    try std.testing.expectEqual(@as(u16, 0x00FF), EffectMask.ALL.get());
}

test "IntRange operations" {
    const r = IntRange.exact(5);
    try std.testing.expectEqual(IntRange{ .min = 5, .max = 5 }, r);
    try std.testing.expectEqual(r, IntRange.exactValue(5));
    try std.testing.expect(r.isExact());
    try std.testing.expect(r.containsValue(5));
    try std.testing.expect(!r.containsValue(4));

    const a: IntRange = .{ .min = 0, .max = 10 };
    const b: IntRange = .{ .min = 5, .max = 20 };
    try std.testing.expect(a.containsValue(0) and a.containsValue(10));
    try std.testing.expect(!a.containsValue(-1) and !a.containsValue(11));
    try std.testing.expect(a.containsRange(.{ .min = 2, .max = 3 }));
    try std.testing.expect(!a.containsRange(b));
    try std.testing.expectEqual(IntRange{ .min = 0, .max = 20 }, a.unionWith(b));
    try std.testing.expectEqual(IntRange{ .min = 0, .max = 20 }, a.union_with(b));
    try std.testing.expectEqual(IntRange{ .min = 5, .max = 10 }, a.intersect(b));
    // Disjoint intersection is empty (min > max), as in C++.
    const empty = a.intersect(.{ .min = 20, .max = 30 });
    try std.testing.expect(empty.min > empty.max);
    try std.testing.expect(!empty.isExact());
    try std.testing.expect(!a.eql(b));
    const dflt: IntRange = .{};
    try std.testing.expectEqual(@as(i64, 0), dflt.min);
    try std.testing.expectEqual(@as(i64, 0), dflt.max);
}

test "VarFacts and ListFacts defaults and equality" {
    var v1: VarFacts = .{};
    try std.testing.expectEqual(TypeMask.NONE, v1.type_mask);
    try std.testing.expect(v1.int_range == null);
    try std.testing.expect(!v1.is_cloud and !v1.is_monitored_slider);
    try std.testing.expectEqual(VarFacts{}, v1);

    v1.type_mask = TypeMask.NUMBER_INT;
    v1.int_range = .{ .min = 0, .max = 9 };
    v1.is_cloud = true;
    const v2: VarFacts = .{
        .type_mask = TypeMask.NUMBER_INT,
        .int_range = .{ .min = 0, .max = 9 },
        .is_cloud = true,
    };
    try std.testing.expectEqual(v2, v1);

    var l1: ListFacts = .{};
    try std.testing.expectEqual(TypeMask.NONE, l1.elem_mask);
    try std.testing.expect(l1.elem_int_range == null);
    try std.testing.expect(l1.fixed_length == null);
    try std.testing.expect(!l1.dense_numeric);
    l1.elem_mask = TypeMask.NUMBER;
    l1.fixed_length = 3;
    l1.dense_numeric = true;
    const l2: ListFacts = .{
        .elem_mask = TypeMask.NUMBER,
        .fixed_length = 3,
        .dense_numeric = true,
    };
    try std.testing.expectEqual(l2, l1);
    try std.testing.expect(!l1.eql(ListFacts{}));
}
