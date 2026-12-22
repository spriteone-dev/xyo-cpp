//! xyo-mir: plugin extension block specifications (port of `xyo_mir/ext.hpp`).
//!
//! `ExtBlockSpec` describes one extension opcode; `ExtensionRegistry` is an
//! opcode -> spec map. Ownership: a spec handed to `registerSpec` transfers
//! ownership of its slices (and their elements) to the registry, which frees
//! them on replace/clear/deinit. Use `ExtBlockSpec.clone` to deep-copy a
//! borrowed spec before registering it.

const std = @import("std");
const types = @import("types.zig");

pub const ValType = types.ValType;
pub const TypeMask = types.TypeMask;
pub const EffectMask = types.EffectMask;

pub const ExtBlockSpec = struct {
    /// Full Scratch opcode, e.g. "music_playNoteForBeats".
    opcode: []const u8,
    /// Ordered input names to lower into extension-call args.
    input_names: []const []const u8 = &.{},
    /// Ordered field names to capture into extension-call fields.
    field_names: []const []const u8 = &.{},
    /// Result type for reporter blocks (null for statement blocks).
    result_type: ?ResultType = null,
    /// Static side-effect classification.
    effects: EffectMask = .{},

    pub const ResultType = struct {
        val_type: ValType,
        mask: TypeMask,

        pub fn eql(self: ResultType, other: ResultType) bool {
            return self.val_type == other.val_type and self.mask.eql(other.mask);
        }
    };

    fn namesEql(a: []const []const u8, b: []const []const u8) bool {
        if (a.len != b.len) return false;
        for (a, b) |x, y| {
            if (!std.mem.eql(u8, x, y)) return false;
        }
        return true;
    }

    pub fn eql(self: ExtBlockSpec, other: ExtBlockSpec) bool {
        if (!std.mem.eql(u8, self.opcode, other.opcode)) return false;
        if (!namesEql(self.input_names, other.input_names)) return false;
        if (!namesEql(self.field_names, other.field_names)) return false;
        if (self.result_type) |rt| {
            const ort = other.result_type orelse return false;
            if (!rt.eql(ort)) return false;
        } else if (other.result_type != null) {
            return false;
        }
        return self.effects.eql(other.effects);
    }

    fn cloneNames(alloc: std.mem.Allocator, names: []const []const u8) ![]const []const u8 {
        const out = try alloc.alloc([]const u8, names.len);
        errdefer alloc.free(out);
        for (names, 0..) |name, i| {
            out[i] = try alloc.dupe(u8, name);
        }
        return out;
    }

    fn freeNames(alloc: std.mem.Allocator, names: []const []const u8) void {
        for (names) |name| alloc.free(name);
        alloc.free(names);
    }

    /// Deep-copy this spec (opcode and all name strings). Caller owns the
    /// result and must `deinit` it (or transfer it to a registry).
    pub fn clone(self: ExtBlockSpec, alloc: std.mem.Allocator) !ExtBlockSpec {
        const opcode = try alloc.dupe(u8, self.opcode);
        errdefer alloc.free(opcode);
        const input_names = try cloneNames(alloc, self.input_names);
        errdefer freeNames(alloc, input_names);
        const field_names = try cloneNames(alloc, self.field_names);
        return .{
            .opcode = opcode,
            .input_names = input_names,
            .field_names = field_names,
            .result_type = self.result_type,
            .effects = self.effects,
        };
    }

    /// Free the slices owned by this spec (as produced by `clone` or by
    /// hand with the same allocator).
    pub fn deinit(self: ExtBlockSpec, alloc: std.mem.Allocator) void {
        alloc.free(self.opcode);
        freeNames(alloc, self.input_names);
        freeNames(alloc, self.field_names);
    }
};

pub const ExtensionRegistry = struct {
    allocator: std.mem.Allocator,
    specs: std.StringHashMap(ExtBlockSpec),

    pub fn init(allocator: std.mem.Allocator) ExtensionRegistry {
        return .{
            .allocator = allocator,
            .specs = std.StringHashMap(ExtBlockSpec).init(allocator),
        };
    }

    /// Frees every registered spec (keys and spec slices).
    pub fn deinit(self: *ExtensionRegistry) void {
        self.clear();
        self.specs.deinit();
    }

    /// Register `spec` under its opcode, taking ownership of its slices.
    /// Replaces (and frees) any previous spec with the same opcode.
    pub fn registerSpec(self: *ExtensionRegistry, spec: ExtBlockSpec) !void {
        const alloc = self.allocator;
        const key = try alloc.dupe(u8, spec.opcode);
        errdefer alloc.free(key);
        const gop = try self.specs.getOrPut(key);
        if (gop.found_existing) {
            alloc.free(key);
            gop.value_ptr.deinit(alloc);
        }
        gop.value_ptr.* = spec;
    }

    /// Register spec/aliases matching the C++ convenience names; all take
    /// ownership of `spec`'s slices, exactly like `registerSpec`.
    pub fn addSpec(self: *ExtensionRegistry, spec: ExtBlockSpec) !void {
        return self.registerSpec(spec);
    }

    pub fn add(self: *ExtensionRegistry, spec: ExtBlockSpec) !void {
        return self.registerSpec(spec);
    }

    pub fn insert(self: *ExtensionRegistry, spec: ExtBlockSpec) !void {
        return self.registerSpec(spec);
    }

    /// Deep-copy `spec` and register the copy (leaves the caller's slices
    /// untouched).
    pub fn registerSpecCopy(self: *ExtensionRegistry, spec: ExtBlockSpec) !void {
        const copy = try spec.clone(self.allocator);
        errdefer copy.deinit(self.allocator);
        try self.registerSpec(copy);
    }

    pub fn get(self: *const ExtensionRegistry, opcode: []const u8) ?*const ExtBlockSpec {
        return self.specs.getPtr(opcode);
    }

    pub fn lookup(self: *const ExtensionRegistry, opcode: []const u8) ?*const ExtBlockSpec {
        return self.get(opcode);
    }

    pub fn find(self: *const ExtensionRegistry, opcode: []const u8) ?*const ExtBlockSpec {
        return self.get(opcode);
    }

    pub fn contains(self: *const ExtensionRegistry, opcode: []const u8) bool {
        return self.get(opcode) != null;
    }

    pub fn isEmpty(self: *const ExtensionRegistry) bool {
        return self.specs.count() == 0;
    }

    pub fn is_empty(self: *const ExtensionRegistry) bool {
        return self.isEmpty();
    }

    pub fn count(self: *const ExtensionRegistry) usize {
        return self.specs.count();
    }

    pub fn len(self: *const ExtensionRegistry) usize {
        return self.count();
    }

    /// Free all specs and empty the registry (capacity retained).
    pub fn clear(self: *ExtensionRegistry) void {
        var it = self.specs.iterator();
        while (it.next()) |entry| {
            self.allocator.free(entry.key_ptr.*);
            entry.value_ptr.deinit(self.allocator);
        }
        self.specs.clearRetainingCapacity();
    }

    pub fn eql(self: *const ExtensionRegistry, other: *const ExtensionRegistry) bool {
        if (self.specs.count() != other.specs.count()) return false;
        var it = self.specs.iterator();
        while (it.next()) |entry| {
            const ospec = other.get(entry.key_ptr.*) orelse return false;
            if (!entry.value_ptr.eql(ospec.*)) return false;
        }
        return true;
    }
};

fn makeSpec(alloc: std.mem.Allocator, opcode: []const u8, inputs: []const []const u8, fields: []const []const u8, result_type: ?ExtBlockSpec.ResultType, effects: EffectMask) !ExtBlockSpec {
    return .{
        .opcode = try alloc.dupe(u8, opcode),
        .input_names = try cloneNamesForTest(alloc, inputs),
        .field_names = try cloneNamesForTest(alloc, fields),
        .result_type = result_type,
        .effects = effects,
    };
}

fn cloneNamesForTest(alloc: std.mem.Allocator, names: []const []const u8) ![]const []const u8 {
    const out = try alloc.alloc([]const u8, names.len);
    for (names, 0..) |name, i| {
        out[i] = try alloc.dupe(u8, name);
    }
    return out;
}

test "register, get and replace specs" {
    const alloc = std.testing.allocator;
    var reg = ExtensionRegistry.init(alloc);
    defer reg.deinit();

    try std.testing.expect(reg.isEmpty());
    try std.testing.expect(reg.is_empty());
    try std.testing.expectEqual(@as(usize, 0), reg.count());

    const spec1 = try makeSpec(alloc, "music_playNoteForBeats", &.{ "NOTE", "BEATS" }, &.{}, null, .{ .bits = 0x10 });
    try reg.registerSpec(spec1);
    try std.testing.expect(!reg.isEmpty());
    try std.testing.expectEqual(@as(usize, 1), reg.count());
    try std.testing.expectEqual(@as(usize, 1), reg.len());
    try std.testing.expect(reg.contains("music_playNoteForBeats"));
    try std.testing.expect(!reg.contains("other_opcode"));

    const got = reg.get("music_playNoteForBeats").?;
    try std.testing.expectEqualStrings("music_playNoteForBeats", got.opcode);
    try std.testing.expectEqual(@as(usize, 2), got.input_names.len);
    try std.testing.expectEqualStrings("NOTE", got.input_names[0]);
    try std.testing.expectEqualStrings("BEATS", got.input_names[1]);
    try std.testing.expectEqual(@as(usize, 0), got.field_names.len);
    try std.testing.expect(got.result_type == null);
    try std.testing.expectEqual(@as(u16, 0x10), got.effects.bits);
    try std.testing.expect(reg.lookup("music_playNoteForBeats") != null);
    try std.testing.expect(reg.find("music_playNoteForBeats") != null);
    try std.testing.expect(reg.get("missing") == null);

    // Re-registering the same opcode replaces (and frees) the old spec.
    const spec2 = try makeSpec(alloc, "music_playNoteForBeats", &.{"NOTE"}, &.{"INSTRUMENT"}, .{ .val_type = .bool, .mask = TypeMask.BOOLEAN }, .{});
    try reg.add(spec2);
    try std.testing.expectEqual(@as(usize, 1), reg.count());
    const got2 = reg.get("music_playNoteForBeats").?;
    try std.testing.expectEqual(@as(usize, 1), got2.input_names.len);
    try std.testing.expectEqualStrings("INSTRUMENT", got2.field_names[0]);
    try std.testing.expect(got2.result_type != null);
    try std.testing.expectEqual(ValType.bool, got2.result_type.?.val_type);
    try std.testing.expectEqual(TypeMask.BOOLEAN, got2.result_type.?.mask);

    const spec3 = try makeSpec(alloc, "pen_setPenColorToColor", &.{"COLOR"}, &.{}, null, .{});
    try reg.insert(spec3);
    try std.testing.expectEqual(@as(usize, 2), reg.count());
    try std.testing.expect(reg.contains("pen_setPenColorToColor"));
}

test "registerSpecCopy leaves caller slices alone" {
    const alloc = std.testing.allocator;
    var reg = ExtensionRegistry.init(alloc);
    defer reg.deinit();

    const borrowed: ExtBlockSpec = .{
        .opcode = "event_whenflagclicked",
        .input_names = &.{ "A", "B" },
        .field_names = &.{"F"},
        .result_type = null,
        .effects = .{},
    };
    try reg.registerSpecCopy(borrowed);
    const spec = try makeSpec(alloc, "sound_playUntilDone", &.{}, &.{}, null, .{});
    try reg.addSpec(spec);

    try std.testing.expectEqual(@as(usize, 2), reg.count());
    try std.testing.expect(reg.get("event_whenflagclicked") != null);
    try std.testing.expectEqualStrings("A", reg.get("event_whenflagclicked").?.input_names[0]);
}

test "clear empties and registry equality" {
    const alloc = std.testing.allocator;
    var a = ExtensionRegistry.init(alloc);
    defer a.deinit();
    var b = ExtensionRegistry.init(alloc);
    defer b.deinit();

    try std.testing.expect(a.eql(&b));
    const s1 = try makeSpec(alloc, "op_a", &.{"X"}, &.{}, .{ .val_type = .f64, .mask = TypeMask.NUMBER_OR_NAN }, .{});
    try a.registerSpec(s1);
    try std.testing.expect(!a.eql(&b));

    const s2 = try makeSpec(alloc, "op_a", &.{"X"}, &.{}, .{ .val_type = .f64, .mask = TypeMask.NUMBER_OR_NAN }, .{});
    try b.registerSpec(s2);
    try std.testing.expect(a.eql(&b));

    a.clear();
    try std.testing.expect(a.isEmpty());
    try std.testing.expectEqual(@as(usize, 0), a.count());
    try std.testing.expect(a.get("op_a") == null);
    try std.testing.expect(!a.eql(&b));
}

test "spec clone and equality" {
    const alloc = std.testing.allocator;
    const orig = try makeSpec(alloc, "op_x", &.{ "IN1", "IN2" }, &.{"FLD"}, .{ .val_type = .str, .mask = TypeMask.STRING }, .{ .bits = 0x01 });
    defer orig.deinit(alloc);

    const copy = try orig.clone(alloc);
    defer copy.deinit(alloc);
    try std.testing.expect(orig.eql(copy));
    try std.testing.expect(copy.eql(orig));
    // Clone owns independent storage.
    try std.testing.expect(copy.opcode.ptr != orig.opcode.ptr);
    try std.testing.expect(copy.input_names[0].ptr != orig.input_names[0].ptr);

    const other: ExtBlockSpec = .{
        .opcode = "op_x",
        .input_names = &.{"IN1"},
        .field_names = &.{"FLD"},
        .result_type = .{ .val_type = .str, .mask = TypeMask.STRING },
        .effects = .{ .bits = 0x01 },
    };
    try std.testing.expect(!orig.eql(other));

    const stmt: ExtBlockSpec = .{ .opcode = "op_x" };
    try std.testing.expect(!stmt.eql(orig));
    try std.testing.expect(stmt.eql(.{ .opcode = "op_x" }));
}
