//! xyo-mir: NaN-boxed Value bit layout (port of `xyo_mir/value_bits.hpp`).
//!
//! GC- and runtime-independent: tag constants and pure bit predicates over
//! the 64-bit boxed representation.

const std = @import("std");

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

/// Canonical NaN-boxed bits for `d`: any NaN payload collapses to `kNan`.
pub fn numCanonicalBits(d: f64) u64 {
    return if (d != d) kNan else numBits(d);
}

pub fn bitsToDoubleUnchecked(bits: u64) f64 {
    return @bitCast(bits);
}

test "tag constants" {
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0000), kTagBase);
    try std.testing.expectEqual(@as(u64, 0x7FF9_0000_0000_0000), kTagStr);
    try std.testing.expectEqual(@as(u64, 0x7FFA_0000_0000_0000), kTagColor);
    try std.testing.expectEqual(@as(u64, 0x0000_FFFF_FFFF_FFFF), kPtrMask);
    try std.testing.expectEqual(kTagBase, kNan);
    try std.testing.expectEqual(kTagBase | 1, kFalse);
    try std.testing.expectEqual(kTagBase | 2, kTrue);
    try std.testing.expectEqual(kTagBase | 3, kEmptyStr);
    try std.testing.expectEqual(kTagBase | 4, kUndefined);
}

test "number bits round-trip" {
    const vals = [_]f64{ 0.0, -0.0, 1.0, -2.5, 3.14159, 1e300, 5e-324, 1.7976931348623157e308 };
    for (vals) |v| {
        try std.testing.expectEqual(v, bitsToDoubleUnchecked(numBits(v)));
        try std.testing.expect(isNumberBits(numBits(v)));
        try std.testing.expect(!isStringBits(numBits(v)));
        try std.testing.expect(!isBoolBits(numBits(v)));
        try std.testing.expect(!isColorBits(numBits(v)));
    }
    try std.testing.expectEqual(@as(u64, 0x3FF0_0000_0000_0000), numBits(1.0));
    try std.testing.expectEqual(@as(u64, 0x8000_0000_0000_0000), numBits(-0.0));
    try std.testing.expectEqual(@as(u64, 0x7FF0_0000_0000_0000), numBits(std.math.inf(f64)));
    try std.testing.expectEqual(@as(u64, 0xFFF0_0000_0000_0000), numBits(-std.math.inf(f64)));
}

test "NaN canonicalization" {
    const nan = std.math.nan(f64);
    try std.testing.expect(numCanonicalBits(nan) == kNan);
    // A NaN with a payload still canonicalizes.
    const payload_nan: f64 = @bitCast(@as(u64, 0x7FF8_0000_0000_0001));
    try std.testing.expect(payload_nan != payload_nan);
    try std.testing.expect(numCanonicalBits(payload_nan) == kNan);
    // Non-NaN values pass through unchanged.
    try std.testing.expectEqual(numBits(42.5), numCanonicalBits(42.5));
    try std.testing.expect(isNumberBits(kNan));
    try std.testing.expect(isNaNBits(kNan));
    try std.testing.expect(!isNaNBits(numBits(1.0)));
    try std.testing.expect(bitsToDoubleUnchecked(kNan) != bitsToDoubleUnchecked(kNan));
    try std.testing.expectEqual(kNan, numBits(bitsToDoubleUnchecked(kNan)));
}

test "string, bool and color tags" {
    try std.testing.expect(isStringBits(kEmptyStr));
    try std.testing.expect(isStringBits(kTagStr | 0x1234));
    try std.testing.expect(isStringBits(kTagStr | kPtrMask));
    try std.testing.expect(!isStringBits(kTagColor | 0x1234));
    try std.testing.expect(!isStringBits(numBits(0.0)));

    try std.testing.expect(isBoolBits(kFalse));
    try std.testing.expect(isBoolBits(kTrue));
    try std.testing.expect(!isBoolBits(kNan));
    try std.testing.expect(!isBoolBits(kTagBase | 5));
    try std.testing.expect(!isBoolBits(kEmptyStr));

    try std.testing.expect(isColorBits(kTagColor | 0x1234));
    try std.testing.expect(isColorBits(kTagColor));
    try std.testing.expect(!isColorBits(kTagStr));
    try std.testing.expect(!isColorBits(numBits(-1.0)));

    // Pointer payload extraction mirrors the C++ mask usage.
    const ptr: u64 = 0x0000_1234_5678_9ABC;
    try std.testing.expectEqual(ptr, (kTagStr | ptr) & kPtrMask);
    try std.testing.expectEqual(ptr, (kTagColor | ptr) & kPtrMask);
    // Undefined is neither number, string, bool nor color.
    try std.testing.expect(!isNumberBits(kUndefined));
    try std.testing.expect(!isStringBits(kUndefined));
    try std.testing.expect(!isBoolBits(kUndefined));
    try std.testing.expect(!isColorBits(kUndefined));
}

test "number predicate matches raw f64 patterns" {
    // Infinities and ordinary numbers (incl. negative NaN payloads other
    // than the canonical kNan) follow ((bits>>48)&0xFFF8)!=0x7FF8.
    try std.testing.expect(isNumberBits(numBits(std.math.inf(f64))));
    try std.testing.expect(isNumberBits(numBits(-std.math.inf(f64))));
    try std.testing.expect(isNumberBits(numBits(0.0)));
    try std.testing.expect(isNumberBits(numBits(-0.0)));
    // kNan is the one canonical NaN counted as a number.
    try std.testing.expect(isNumberBits(kNan));
}
