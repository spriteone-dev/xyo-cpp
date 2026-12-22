// xyo-mir: minimal ZIP reader/writer (sb3 = zip container).
// Stored / deflate only. Compression uses Zig stdlib flate (raw streams),
// so there are no C/zlib dependencies and it works on wasm32-freestanding.
// Port of packages/xyo-mir/include/xyo_mir/zip.hpp + src/zip.cpp.
//
// Ownership: ZipReader owns its entry names; call `deinit`. ZipWriter owns
// copies of everything added; call `deinit`. `extract` and `finish` return
// allocator-owned slices the caller must free.

const std = @import("std");
const Allocator = std.mem.Allocator;
const testing = std.testing;

pub const ZipError = error{ InvalidZip, UnsupportedMethod, CorruptData, OutOfMemory };

pub const ZipEntry = struct {
    name: []u8 = "",
    method: u32 = 0, // 0 = stored, 8 = deflate
    compressed_size: u32 = 0,
    uncompressed_size: u32 = 0,
    local_header_offset: u32 = 0,
};

fn rd16(data: []const u8, off: usize) u16 {
    return std.mem.readInt(u16, data[off..][0..2], .little);
}
fn rd32(data: []const u8, off: usize) u32 {
    return std.mem.readInt(u32, data[off..][0..4], .little);
}

/// ZIP archive over an in-memory buffer (lazy extraction).
/// The buffer `data` passed to `open` must outlive the reader.
pub const ZipReader = struct {
    allocator: Allocator,
    data: []const u8,
    entries_data: []ZipEntry,

    pub fn open(allocator: Allocator, data: []const u8) ZipError!ZipReader {
        if (data.len < 22) return error.InvalidZip;
        // Scan backwards for the EOCD record (comment is at most 0xFFFF).
        const scan_start: usize = if (data.len > 22 + 0xFFFF) data.len - 22 - 0xFFFF else 0;
        var pos: ?usize = null;
        var i: usize = data.len - 22;
        while (true) {
            if (data[i] == 0x50 and data[i + 1] == 0x4B and data[i + 2] == 0x05 and data[i + 3] == 0x06) {
                pos = i;
                break;
            }
            if (i == scan_start) break;
            i -= 1;
        }
        const eocd = pos orelse return error.InvalidZip;
        const cd_count = rd16(data, eocd + 10);
        const cd_offset: usize = rd32(data, eocd + 16);
        if (cd_offset > data.len) return error.InvalidZip;

        var entry_list = std.ArrayList(ZipEntry).empty;
        errdefer {
            for (entry_list.items) |e| allocator.free(e.name);
            entry_list.deinit(allocator);
        }
        var p: usize = cd_offset;
        var idx: u32 = 0;
        while (idx < cd_count) : (idx += 1) {
            if (p > data.len or data.len - p < 46) return error.InvalidZip;
            if (rd32(data, p) != 0x02014B50) return error.InvalidZip;
            const name_len: usize = rd16(data, p + 28);
            const extra_len: usize = rd16(data, p + 30);
            const comment_len: usize = rd16(data, p + 32);
            if (data.len - p < 46 + name_len) return error.InvalidZip;
            const name = try allocator.dupe(u8, data[p + 46 .. p + 46 + name_len]);
            errdefer allocator.free(name);
            try entry_list.append(allocator, .{
                .name = name,
                .method = rd16(data, p + 10),
                .compressed_size = rd32(data, p + 20),
                .uncompressed_size = rd32(data, p + 24),
                .local_header_offset = rd32(data, p + 42),
            });
            p += 46 + name_len + extra_len + comment_len;
        }
        return .{
            .allocator = allocator,
            .data = data,
            .entries_data = try entry_list.toOwnedSlice(allocator),
        };
    }

    pub fn deinit(self: *ZipReader) void {
        for (self.entries_data) |e| self.allocator.free(e.name);
        self.allocator.free(self.entries_data);
        self.* = undefined;
    }

    pub fn entries(self: *const ZipReader) []const ZipEntry {
        return self.entries_data;
    }

    pub fn find(self: *const ZipReader, name: []const u8) ?*const ZipEntry {
        for (self.entries_data) |*e| {
            if (std.mem.eql(u8, e.name, name)) return e;
        }
        return null;
    }

    /// Decompress one entry into a fresh allocation (caller frees).
    /// The entry is taken by value, mirroring the C++ const-ref parameter
    /// (callers pass `find(..).?*` dereferenced, or a hand-built entry).
    pub fn extract(self: *const ZipReader, allocator: Allocator, e: ZipEntry) ZipError![]u8 {
        const data = self.data;
        const lh: usize = e.local_header_offset;
        if (lh > data.len or data.len - lh < 30) return error.CorruptData;
        if (rd32(data, lh) != 0x04034B50) return error.CorruptData;
        const name_len: usize = rd16(data, lh + 26);
        const extra_len: usize = rd16(data, lh + 28);
        const src = lh + 30 + name_len + extra_len;
        if (src > data.len or data.len - src < e.compressed_size) return error.CorruptData;
        const comp = data[src .. src + e.compressed_size];

        switch (e.method) {
            0 => { // stored
                if (e.compressed_size != e.uncompressed_size) return error.CorruptData;
                return allocator.dupe(u8, comp);
            },
            8 => { // deflate (raw stream)
                const out = try allocator.alloc(u8, e.uncompressed_size);
                errdefer allocator.free(out);
                var in: std.Io.Reader = .fixed(comp);
                var decomp: std.compress.flate.Decompress = .init(&in, .raw, &.{});
                var out_w: std.Io.Writer = .fixed(out);
                const n = decomp.reader.streamRemaining(&out_w) catch return error.CorruptData;
                if (n != e.uncompressed_size) return error.CorruptData;
                return out;
            },
            else => return error.UnsupportedMethod,
        }
    }
};

/// Whether an entry name suits deflate compression (scratch-vm's
/// COMPRESSABLE_FORMATS = .json/.svg/.wav/.ttf/.otf).
pub fn zipShouldCompress(name: []const u8) bool {
    const dot = std.mem.lastIndexOfScalar(u8, name, '.') orelse return false;
    if (dot + 1 >= name.len) return false;
    const ext = name[dot + 1 ..];
    const candidates = [_][]const u8{ "json", "svg", "wav", "ttf", "otf" };
    for (candidates) |cand| {
        if (ext.len != cand.len) continue;
        var match = true;
        for (ext, cand) |a, b| {
            if (std.ascii.toLower(a) != b) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

/// Raw deflate (zip method 8 has no zlib header). Returns null when the
/// C++ original returns {}: empty input, level outside 1..9, or any
/// compressor failure. OutOfMemory from the scratch buffers propagates.
fn deflateRaw(allocator: Allocator, in: []const u8, level: i32) Allocator.Error!?[]u8 {
    if (in.len == 0) return null;
    const opts: std.compress.flate.Compress.Options = switch (level) {
        1 => .level_1,
        2 => .level_2,
        3 => .level_3,
        4 => .level_4,
        5 => .level_5,
        6 => .level_6,
        7 => .level_7,
        8 => .level_8,
        9 => .level_9,
        else => return null,
    };
    var out: std.Io.Writer.Allocating = .init(allocator);
    defer out.deinit();
    // Compress.init asserts the output writer has > 8 bytes of buffer.
    out.writer.rebase(0, 8192) catch return null;
    const buf = try allocator.alloc(u8, std.compress.flate.max_window_len);
    defer allocator.free(buf);
    // The generic Writer error set collapses failures to WriteFailed, so
    // an allocation failure inside the compressor also lands here and
    // degrades to the stored fallback, like the C++ {} return.
    var comp = std.compress.flate.Compress.init(&out.writer, buf, .raw, opts) catch return null;
    comp.writer.writeAll(in) catch return null;
    comp.finish() catch return null;
    const owned = try out.toOwnedSlice();
    return owned;
}

/// Minimal ZIP writer (sb3 saving). Stored and deflate supported.
pub const ZipWriter = struct {
    allocator: Allocator,
    entries_list: std.ArrayList(Entry),

    const Entry = struct {
        name: []u8,
        data: []u8, // stored: raw bytes; deflate: compressed stream
        crc: u32,
        uncompressed_size: u32,
        method: u16,
    };

    pub fn init(allocator: Allocator) ZipWriter {
        return .{ .allocator = allocator, .entries_list = .empty };
    }

    pub fn deinit(self: *ZipWriter) void {
        for (self.entries_list.items) |e| {
            self.allocator.free(e.name);
            self.allocator.free(e.data);
        }
        self.entries_list.deinit(self.allocator);
        self.* = undefined;
    }

    /// Add uncompressed (stored). Name and data are copied.
    pub fn addFile(self: *ZipWriter, name: []const u8, data: []const u8) Allocator.Error!void {
        const name_dup = try self.allocator.dupe(u8, name);
        errdefer self.allocator.free(name_dup);
        const data_dup = try self.allocator.dupe(u8, data);
        errdefer self.allocator.free(data_dup);
        try self.entries_list.append(self.allocator, .{
            .name = name_dup,
            .data = data_dup,
            .crc = std.hash.Crc32.hash(data),
            .uncompressed_size = @intCast(data.len),
            .method = 0,
        });
    }

    /// Add deflated at level 6 (C++ default). See addFileCompressedLevel.
    pub fn addFileCompressed(self: *ZipWriter, name: []const u8, data: []const u8) Allocator.Error!void {
        return self.addFileCompressedLevel(name, data, 6);
    }

    /// Add deflated. Level 0, an invalid level, or a result that is not
    /// smaller than the input falls back to stored, so the stored size is
    /// always <= the raw size (C++ addFileCompressed semantics).
    pub fn addFileCompressedLevel(self: *ZipWriter, name: []const u8, data: []const u8, level: i32) Allocator.Error!void {
        const name_dup = try self.allocator.dupe(u8, name);
        errdefer self.allocator.free(name_dup);
        const comp = try deflateRaw(self.allocator, data, level);
        var stored_data: []u8 = undefined;
        var method: u16 = 0;
        if (comp) |c| {
            if (c.len < data.len) {
                stored_data = c;
                method = 8;
            } else {
                self.allocator.free(c);
                stored_data = try self.allocator.dupe(u8, data);
            }
        } else {
            stored_data = try self.allocator.dupe(u8, data);
        }
        errdefer self.allocator.free(stored_data);
        try self.entries_list.append(self.allocator, .{
            .name = name_dup,
            .data = stored_data,
            .crc = std.hash.Crc32.hash(data),
            .uncompressed_size = @intCast(data.len),
            .method = method,
        });
    }

    pub fn entryCount(self: *const ZipWriter) usize {
        return self.entries_list.items.len;
    }

    /// Number of entries actually written deflated.
    pub fn compressedCount(self: *const ZipWriter) usize {
        var n: usize = 0;
        for (self.entries_list.items) |e| {
            if (e.method == 8) n += 1;
        }
        return n;
    }

    /// Finalize into a ZIP byte string (caller frees). The writer stays
    /// usable afterwards, matching the C++ finish().
    pub fn finish(self: *const ZipWriter) Allocator.Error![]u8 {
        const allocator = self.allocator;
        var out = std.ArrayList(u8).empty;
        errdefer out.deinit(allocator);
        var offsets = std.ArrayList(u32).empty;
        defer offsets.deinit(allocator);

        for (self.entries_list.items) |e| {
            try offsets.append(allocator, @intCast(out.items.len));
            // Local file header.
            try wr32(&out, allocator, 0x04034B50);
            try wr16(&out, allocator, 20); // version needed
            try wr16(&out, allocator, 0); // flags
            try wr16(&out, allocator, e.method);
            try wr16(&out, allocator, 0); // time
            try wr16(&out, allocator, 0x21); // date (1980-01-01)
            try wr32(&out, allocator, e.crc);
            try wr32(&out, allocator, @intCast(e.data.len));
            try wr32(&out, allocator, e.uncompressed_size);
            try wr16(&out, allocator, @intCast(e.name.len));
            try wr16(&out, allocator, 0); // extra len
            try out.appendSlice(allocator, e.name);
            try out.appendSlice(allocator, e.data);
        }
        const cd_offset: u32 = @intCast(out.items.len);
        for (self.entries_list.items, 0..) |e, i| {
            try wr32(&out, allocator, 0x02014B50);
            try wr16(&out, allocator, 20); // version made by
            try wr16(&out, allocator, 20); // version needed
            try wr16(&out, allocator, 0); // flags
            try wr16(&out, allocator, e.method);
            try wr16(&out, allocator, 0); // time
            try wr16(&out, allocator, 0x21); // date
            try wr32(&out, allocator, e.crc);
            try wr32(&out, allocator, @intCast(e.data.len));
            try wr32(&out, allocator, e.uncompressed_size);
            try wr16(&out, allocator, @intCast(e.name.len));
            try wr16(&out, allocator, 0); // extra
            try wr16(&out, allocator, 0); // comment
            try wr16(&out, allocator, 0); // disk
            try wr16(&out, allocator, 0); // internal attrs
            try wr32(&out, allocator, 0); // external attrs
            try wr32(&out, allocator, offsets.items[i]);
            try out.appendSlice(allocator, e.name);
        }
        const cd_size: u32 = @intCast(out.items.len - cd_offset);
        try wr32(&out, allocator, 0x06054B50);
        try wr16(&out, allocator, 0); // disk
        try wr16(&out, allocator, 0); // cd disk
        try wr16(&out, allocator, @intCast(self.entries_list.items.len));
        try wr16(&out, allocator, @intCast(self.entries_list.items.len));
        try wr32(&out, allocator, cd_size);
        try wr32(&out, allocator, cd_offset);
        try wr16(&out, allocator, 0); // comment len
        return out.toOwnedSlice(allocator);
    }
};

fn wr16(list: *std.ArrayList(u8), allocator: Allocator, v: u16) Allocator.Error!void {
    var b: [2]u8 = undefined;
    std.mem.writeInt(u16, &b, v, .little);
    try list.appendSlice(allocator, &b);
}
fn wr32(list: *std.ArrayList(u8), allocator: Allocator, v: u32) Allocator.Error!void {
    var b: [4]u8 = undefined;
    std.mem.writeInt(u32, &b, v, .little);
    try list.appendSlice(allocator, &b);
}

// ---------------------------------------------------------------------------
// Tests (mirrors test_zip_* in packages/xyo-mir/tests/test_xyo_mir.cpp)
// ---------------------------------------------------------------------------

test "zip stored roundtrip" {
    const alloc = testing.allocator;
    var w = ZipWriter.init(alloc);
    defer w.deinit();
    try w.addFile("a.txt", "hello stored world");
    try w.addFile("empty.bin", &[_]u8{});
    try testing.expectEqual(@as(usize, 2), w.entryCount());
    try testing.expectEqual(@as(usize, 0), w.compressedCount());
    const bytes = try w.finish();
    defer alloc.free(bytes);
    try testing.expect(bytes.len > 0);

    var r = try ZipReader.open(alloc, bytes);
    defer r.deinit();
    try testing.expectEqual(@as(usize, 2), r.entries().len);
    try testing.expectEqual(@as(u32, 0), r.entries()[0].method); // stored

    const e = r.find("a.txt").?;
    const out = try r.extract(alloc, e.*);
    defer alloc.free(out);
    try testing.expectEqualStrings("hello stored world", out);

    const empty = r.find("empty.bin").?;
    const out2 = try r.extract(alloc, empty.*);
    defer alloc.free(out2);
    try testing.expectEqual(@as(usize, 0), out2.len);

    try testing.expect(r.find("missing.txt") == null);

    // Garbage is not a zip.
    const junk = [_]u8{ 1, 2, 3, 4, 5, 6, 7, 8 };
    try testing.expectError(error.InvalidZip, ZipReader.open(alloc, &junk));
    try testing.expectError(error.InvalidZip, ZipReader.open(alloc, &[_]u8{}));
}

test "zip deflate roundtrip" {
    const alloc = testing.allocator;
    var big = std.ArrayList(u8).empty;
    defer big.deinit(alloc);
    for (0..500) |_| try big.appendSlice(alloc, "The quick brown fox jumps. ");

    var w = ZipWriter.init(alloc);
    defer w.deinit();
    try w.addFileCompressed("project.json", big.items);
    // Incompressible-ish / tiny payloads fall back to stored.
    try w.addFileCompressed("tiny.txt", "x");
    try testing.expectEqual(@as(usize, 2), w.entryCount());
    try testing.expectEqual(@as(usize, 1), w.compressedCount());

    const bytes = try w.finish();
    defer alloc.free(bytes);
    try testing.expect(bytes.len < big.items.len); // actually compressed

    var r = try ZipReader.open(alloc, bytes);
    defer r.deinit();
    const e = r.find("project.json").?;
    try testing.expectEqual(@as(u32, 8), e.method); // deflate
    try testing.expect(e.compressed_size < e.uncompressed_size);
    const out = try r.extract(alloc, e.*);
    defer alloc.free(out);
    try testing.expectEqualSlices(u8, big.items, out);

    const tiny = r.find("tiny.txt").?;
    const out2 = try r.extract(alloc, tiny.*);
    defer alloc.free(out2);
    try testing.expectEqualStrings("x", out2);
}

test "zip deflate level zero falls back to stored" {
    const alloc = testing.allocator;
    var big = std.ArrayList(u8).empty;
    defer big.deinit(alloc);
    for (0..500) |_| try big.appendSlice(alloc, "The quick brown fox jumps. ");

    var w = ZipWriter.init(alloc);
    defer w.deinit();
    // Level 0 falls back to stored (C++ deflateRaw contract), as does a
    // level outside 1..9.
    try w.addFileCompressedLevel("raw0.json", big.items, 0);
    try w.addFileCompressedLevel("rawbad.json", big.items, 42);
    try testing.expectEqual(@as(usize, 0), w.compressedCount());

    const bytes = try w.finish();
    defer alloc.free(bytes);
    var r = try ZipReader.open(alloc, bytes);
    defer r.deinit();
    const e = r.find("raw0.json").?;
    try testing.expectEqual(@as(u32, 0), e.method);
    const out = try r.extract(alloc, e.*);
    defer alloc.free(out);
    try testing.expectEqualSlices(u8, big.items, out);
}

test "zip extract rejects unsupported method and corruption" {
    const alloc = testing.allocator;
    var w = ZipWriter.init(alloc);
    defer w.deinit();
    try w.addFile("a.txt", "payload");
    const bytes = try w.finish();
    defer alloc.free(bytes);

    var r = try ZipReader.open(alloc, bytes);
    defer r.deinit();
    var nm = [_]u8{ 'a', '.', 't', 'x', 't' };
    const bad_method: ZipEntry = .{
        .name = &nm,
        .method = 99,
        .compressed_size = 7,
        .uncompressed_size = 7,
        .local_header_offset = 0,
    };
    try testing.expectError(error.UnsupportedMethod, r.extract(alloc, bad_method));

    const bad_offset: ZipEntry = .{
        .name = &nm,
        .method = 0,
        .compressed_size = 7,
        .uncompressed_size = 7,
        .local_header_offset = 0xFFFFFF00,
    };
    try testing.expectError(error.CorruptData, r.extract(alloc, bad_offset));
}

test "zip should compress" {
    try testing.expect(zipShouldCompress("project.json"));
    try testing.expect(zipShouldCompress("costume.svg"));
    try testing.expect(zipShouldCompress("sound.wav"));
    try testing.expect(zipShouldCompress("font.ttf"));
    try testing.expect(zipShouldCompress("font.otf"));
    try testing.expect(zipShouldCompress("UPPER.JSON")); // case-insensitive extension
    try testing.expect(!zipShouldCompress("image.png"));
    try testing.expect(!zipShouldCompress("audio.mp3"));
    try testing.expect(!zipShouldCompress("noextension"));
    try testing.expect(!zipShouldCompress("trailingdot."));
    try testing.expect(!zipShouldCompress("json")); // no dot
    try testing.expect(!zipShouldCompress("dir.json/file"));
}
