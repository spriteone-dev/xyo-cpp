//! SVG logical-size extraction.
//! Zig port of `packages/wasm/src/sb3/svg-size.ts`.
//!
//! `svgLogicalSize` scans the raw bytes for the first `<svg ...>`
//! tag and resolves its logical size: the `width` / `height`
//! attributes win (each independently), falling back to the
//! `viewBox` dimensions. Lengths ending in `%` are rejected (the TS
//! `parseLength` returns null for them, which then falls back),
//! other lengths are read with JS `parseFloat` prefix semantics
//! (so "100px" is 100), and only finite results are accepted.
//! `viewBox` is trimmed, split on runs of whitespace/commas, and
//! must yield exactly four finite numbers; its 3rd/4th components
//! are the width/height.
//!
//! The TS original decodes the bytes with `TextDecoder` and applies
//! two regexes; this port scans bytes directly (all syntax
//! characters involved are ASCII, so UTF-8 input behaves the same)
//! with no allocation, keeping it usable on `wasm32-freestanding`.
//! As in the TS regexes, `.` in the attribute value does not cross
//! a line terminator (`\n` / `\r`), attribute matching is
//! case-insensitive, and the attribute name must be preceded by
//! the start of the tag or whitespace.

const std = @import("std");

pub const SvgLogicalSize = struct {
    width: f64,
    height: f64,
};

fn isWhitespace(c: u8) bool {
    // JS `\s` / `String.prototype.trim` ASCII set (the full Unicode
    // set behaves identically on the ASCII syntax scanned here).
    return c == ' ' or c == '\t' or c == '\n' or c == '\r' or c == 0x0b or c == 0x0c;
}

fn isWordChar(c: u8) bool {
    return std.ascii.isAlphanumeric(c) or c == '_';
}

/// JS `Number.parseFloat` semantics: leading whitespace and an
/// optional sign, then the longest valid numeric prefix
/// ("12px" -> 12, "1e" -> 1, ".5" -> 0.5, "Infinity" ->
/// +Infinity). Returns null when there is no numeric prefix.
fn parseFloatPrefix(s: []const u8) ?f64 {
    var i: usize = 0;
    while (i < s.len and isWhitespace(s[i])) i += 1;
    const start = i;
    var negative = false;
    if (i < s.len and (s[i] == '+' or s[i] == '-')) {
        negative = s[i] == '-';
        i += 1;
    }
    const rest = s[i..];
    if (rest.len >= 8 and std.mem.eql(u8, rest[0..8], "Infinity")) {
        return if (negative) -std.math.inf(f64) else std.math.inf(f64);
    }
    var any_digit = false;
    while (i < s.len and std.ascii.isDigit(s[i])) {
        i += 1;
        any_digit = true;
    }
    if (i < s.len and s[i] == '.') {
        i += 1;
        while (i < s.len and std.ascii.isDigit(s[i])) {
            i += 1;
            any_digit = true;
        }
    }
    if (!any_digit) return null;
    // An exponent is consumed only when digits follow the optional
    // exponent sign (JS: parseFloat(`1e`) == 1, parseFloat(`1e+`) == 1).
    if (i < s.len and (s[i] == 'e' or s[i] == 'E')) {
        var j = i + 1;
        if (j < s.len and (s[j] == '+' or s[j] == '-')) j += 1;
        var exp_digit = false;
        while (j < s.len and std.ascii.isDigit(s[j])) {
            j += 1;
            exp_digit = true;
        }
        if (exp_digit) i = j;
    }
    return std.fmt.parseFloat(f64, s[start..i]) catch return null;
}

fn trim(s: []const u8) []const u8 {
    return std.mem.trim(u8, s, " \t\n\r\x0b\x0c");
}

fn parseLength(value: ?[]const u8) ?f64 {
    const v = value orelse return null;
    if (v.len == 0) return null;
    const trimmed = trim(v);
    if (trimmed.len > 0 and trimmed[trimmed.len - 1] == '%') return null;
    const parsed = parseFloatPrefix(trimmed) orelse return null;
    return if (std.math.isFinite(parsed)) parsed else null;
}

/// TS `attribute(tag, name)`: regex
/// `(?:^|\s)name\s*=\s*(["'])(.*?)\1` with the `i` flag.
fn attribute(tag: []const u8, name: []const u8) ?[]const u8 {
    var i: usize = 0;
    while (i < tag.len) : (i += 1) {
        const boundary = i == 0 or isWhitespace(tag[i - 1]);
        if (!boundary) continue;
        if (i + name.len > tag.len) break;
        if (!std.ascii.eqlIgnoreCase(tag[i .. i + name.len], name)) continue;
        var j = i + name.len;
        while (j < tag.len and isWhitespace(tag[j])) j += 1;
        if (j >= tag.len or tag[j] != '=') continue;
        j += 1;
        while (j < tag.len and isWhitespace(tag[j])) j += 1;
        if (j >= tag.len or (tag[j] != '"' and tag[j] != '\'')) continue;
        const quote = tag[j];
        j += 1;
        const start = j;
        var closed = false;
        while (j < tag.len) : (j += 1) {
            // JS regex `.` does not match line terminators.
            if (tag[j] == '\n' or tag[j] == '\r') break;
            if (tag[j] == quote) {
                closed = true;
                break;
            }
        }
        if (closed) return tag[start..j];
    }
    return null;
}

fn parseViewBox(value: ?[]const u8) ?SvgLogicalSize {
    const raw = value orelse return null;
    if (raw.len == 0) return null;
    const v = trim(raw);
    // JS `v.trim().split(/[\s,]+/)` then parseFloat each part:
    // exactly four parts, every part finite. Splitting after a trim
    // still yields an empty first/last part for a leading/trailing
    // comma, which fails the finite check (parseFloat("") is NaN).
    var vals: [4]f64 = undefined;
    var count: usize = 0;
    var pos: usize = 0;
    while (true) {
        var end = pos;
        while (end < v.len and !isWhitespace(v[end]) and v[end] != ',') end += 1;
        const token = v[pos..end];
        const parsed = parseFloatPrefix(token) orelse return null;
        if (!std.math.isFinite(parsed)) return null;
        if (count < 4) vals[count] = parsed;
        count += 1;
        if (end >= v.len) break;
        // Skip the separator run; a trailing run produces a final
        // empty part in JS, which is invalid (and counted).
        while (end < v.len and (isWhitespace(v[end]) or v[end] == ',')) end += 1;
        pos = end;
        if (end >= v.len) {
            count += 1;
            break;
        }
    }
    if (count != 4) return null;
    return .{ .width = vals[2], .height = vals[3] };
}

/// First `<svg\b[^>]*>` tag (regex semantics, `i` flag).
fn svgTag(data: []const u8) ?[]const u8 {
    var i: usize = 0;
    while (i + 4 <= data.len) : (i += 1) {
        if (data[i] != '<') continue;
        if (!std.ascii.eqlIgnoreCase(data[i + 1 .. i + 4], "svg")) continue;
        const after = i + 4;
        // `\b` between `g` (a word char) and the next character:
        // the next character must be absent or a non-word char.
        if (after < data.len and isWordChar(data[after])) continue;
        const gt = std.mem.indexOfScalarPos(u8, data, after, '>') orelse return null;
        return data[i .. gt + 1];
    }
    return null;
}

pub fn svgLogicalSize(data: []const u8) ?SvgLogicalSize {
    const tag = svgTag(data) orelse return null;
    const view_box = parseViewBox(attribute(tag, "viewBox"));
    var width: ?f64 = parseLength(attribute(tag, "width"));
    if (width == null) {
        if (view_box) |vb| width = vb.width;
    }
    var height: ?f64 = parseLength(attribute(tag, "height"));
    if (height == null) {
        if (view_box) |vb| height = vb.height;
    }
    return .{
        .width = width orelse return null,
        .height = height orelse return null,
    };
}

pub const svg_logical_size = svgLogicalSize;

test "svgLogicalSize width/height attributes" {
    const s = svgLogicalSize("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"50\"></svg>").?;
    try std.testing.expectEqual(@as(f64, 100), s.width);
    try std.testing.expectEqual(@as(f64, 50), s.height);

    // px units and single quotes; parseFloat prefix semantics.
    const px = svgLogicalSize("<svg width='24px' height='24.5px'/>").?;
    try std.testing.expectEqual(@as(f64, 24), px.width);
    try std.testing.expectEqual(@as(f64, 24.5), px.height);
}

test "svgLogicalSize viewBox fallback" {
    const s = svgLogicalSize("<svg viewBox=\"0 0 480 360\"></svg>").?;
    try std.testing.expectEqual(@as(f64, 480), s.width);
    try std.testing.expectEqual(@as(f64, 360), s.height);

    // Commas, extra whitespace and a trimmed value.
    const c = svgLogicalSize("<svg viewBox=\" 10, 20, 300 , 200 \"></svg>").?;
    try std.testing.expectEqual(@as(f64, 300), c.width);
    try std.testing.expectEqual(@as(f64, 200), c.height);

    // Width attribute wins; height falls back independently.
    const mixed = svgLogicalSize("<svg width=\"111\" viewBox=\"0 0 480 360\"></svg>").?;
    try std.testing.expectEqual(@as(f64, 111), mixed.width);
    try std.testing.expectEqual(@as(f64, 360), mixed.height);

    // Percent lengths are rejected and fall back to the viewBox.
    const pct = svgLogicalSize("<svg width=\"100%\" height=\"50%\" viewBox=\"0 0 10 20\"></svg>").?;
    try std.testing.expectEqual(@as(f64, 10), pct.width);
    try std.testing.expectEqual(@as(f64, 20), pct.height);
}

test "svgLogicalSize case-insensitivity and spacing" {
    const s = svgLogicalSize("<SVG WIDTH = \"7\" HEIGHT= '8' VIEWBOX=\"0 0 1 2\"></SVG>").?;
    try std.testing.expectEqual(@as(f64, 7), s.width);
    try std.testing.expectEqual(@as(f64, 8), s.height);
}

test "svgLogicalSize rejects missing/invalid data" {
    try std.testing.expect(svgLogicalSize("") == null);
    try std.testing.expect(svgLogicalSize("no svg here") == null);
    try std.testing.expect(svgLogicalSize("<svg></svg>") == null);
    try std.testing.expect(svgLogicalSize("<svg width=\"100\"></svg>") == null);
    try std.testing.expect(svgLogicalSize("<svg width=\"100%\" height=\"50%\"></svg>") == null);
    try std.testing.expect(svgLogicalSize("<svg width=\"abc\" height=\"10\"></svg>") == null);
    // viewBox must have exactly four finite numbers.
    try std.testing.expect(svgLogicalSize("<svg viewBox=\"0 0 100\"></svg>") == null);
    try std.testing.expect(svgLogicalSize("<svg viewBox=\"0 0 100 100 100\"></svg>") == null);
    try std.testing.expect(svgLogicalSize("<svg viewBox=\"0 0 x 100\"></svg>") == null);
    // `<svgx` is not an svg tag (`\b` after `svg`).
    try std.testing.expect(svgLogicalSize("<svgx width=\"1\" height=\"2\"></svgx>") == null);
    // Non-finite lengths are rejected.
    try std.testing.expect(svgLogicalSize("<svg width=\"Infinity\" height=\"2\"></svg>") == null);
}

test "svgLogicalSize parseFloat edge cases" {
    // JS parseFloat prefix semantics: ".5px" -> 0.5, "5." -> 5.
    const s = svgLogicalSize("<svg width='.5px' height='5.'></svg>").?;
    try std.testing.expectEqual(@as(f64, 0.5), s.width);
    try std.testing.expectEqual(@as(f64, 5), s.height);

    // Surrounding whitespace is trimmed.
    const t = svgLogicalSize("<svg width=\" 42 \" height=\" 7 \"></svg>").?;
    try std.testing.expectEqual(@as(f64, 42), t.width);

    // The tag may span lines ([^>]* includes newlines).
    const m = svgLogicalSize("<svg\n  width=\"3\"\n  height=\"4\"\n></svg>").?;
    try std.testing.expectEqual(@as(f64, 3), m.width);
    try std.testing.expectEqual(@as(f64, 4), m.height);

    // A trailing comma leaves an empty final viewBox part (JS split
    // semantics), so the viewBox is rejected.
    try std.testing.expect(svgLogicalSize("<svg viewBox=\"0 0 100 100,\"></svg>") == null);
}

test "svgLogicalSize zero and negative pass through like TS" {
    const s = svgLogicalSize("<svg width=\"0\" height=\"-5\"></svg>").?;
    try std.testing.expectEqual(@as(f64, 0), s.width);
    try std.testing.expectEqual(@as(f64, -5), s.height);
}
