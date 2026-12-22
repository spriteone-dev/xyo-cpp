//! xyo-mir: SB2 (Scratch 2.0 project.json) -> normalized Sb3Project.
//! Port of `packages/xyo-mir/include/xyo_mir/sb2_parser.hpp` and
//! `packages/xyo-mir/src/sb2_parser.cpp`. Conversion rules follow
//! packages/xyo-cpp/src/load/sb2.cpp (the sb2.js serialization port)
//! and the sb2_specmap.zig table. Blocks are emitted in SB3 form
//! (inputs = [info-code, blockId, shadowId?], fields = [value, id?]).
//!
//! Ownership follows sb3_parser.zig: allocations come from the
//! supplied allocator (use an arena), strings/JSON are deep-copied.

const std = @import("std");
const json = @import("json.zig");
const cast = @import("cast.zig");
const specmap = @import("sb2_specmap.zig");
const sb3 = @import("sb3_parser.zig");

const Allocator = std.mem.Allocator;
const Block = sb3.Block;
const Target = sb3.Target;
const Project = sb3.Project;

/// Shared parse error set and messages (defined in sb3_parser.zig so
/// SB3->SB2 delegation keeps one error surface).
pub const Error = sb3.Error;
pub const errorMessage = sb3.errorMessage;

/// SB2 detection. Same function as sb3_parser.isSb2Json (a raw
/// project.json with objName/children and no targets).
pub const isSb2Json = sb3.isSb2Json;

// ---------------------------------------------------------------------
// Small string helpers (sb2.cpp equivalents).

/// StringUtil.replaceUnsafeChars.
fn replaceUnsafeStr(gpa: Allocator, s: []const u8) Allocator.Error![]u8 {
    var out = std.ArrayList(u8).empty;
    for (s) |c| {
        switch (c) {
            '<' => try out.appendSlice(gpa, "lt"),
            '>' => try out.appendSlice(gpa, "gt"),
            '&' => try out.appendSlice(gpa, "amp"),
            '\'' => try out.appendSlice(gpa, "apos"),
            '"' => try out.appendSlice(gpa, "quot"),
            else => try out.append(gpa, c),
        }
    }
    return out.toOwnedSlice(gpa);
}

/// toDisplayString: numbers via JS formatting, bools as
/// "true"/"false", strings as-is.
fn toDisplayString(gpa: Allocator, v: json.Value) Error![]const u8 {
    if (v.isNumber()) return cast.numberToString(gpa, v.asNumber());
    if (v.isBool()) return if (v.asBool()) "true" else "false";
    return v.asString();
}

fn lowerAscii(gpa: Allocator, s: []const u8) Allocator.Error![]u8 {
    const out = try gpa.dupe(u8, s);
    for (out) |*c| {
        if (c.* >= 'A' and c.* <= 'Z') c.* += 'a' - 'A';
    }
    return out;
}

fn upperAscii(gpa: Allocator, s: []const u8) Allocator.Error![]u8 {
    const out = try gpa.dupe(u8, s);
    for (out) |*c| {
        if (c.* >= 'a' and c.* <= 'z') c.* -= 'a' - 'A';
    }
    return out;
}

fn fieldArrayOf(gpa: Allocator, value: json.Value, id: []const u8) Error!json.Value {
    var list = std.ArrayList(json.Value).empty;
    try list.append(gpa, value);
    if (id.len > 0) try list.append(gpa, sb3.jsonString(id));
    return .{ .array = try list.toOwnedSlice(gpa) };
}

/// SB3 input encoding: [1, shadow] same-block shadow,
/// [2, block] no shadow, [3, block, shadow] both. Empty block is null.
fn encodeInput(gpa: Allocator, block_id: []const u8, shadow_id: []const u8) Error!json.Value {
    var list = std.ArrayList(json.Value).empty;
    if (shadow_id.len > 0) {
        if (std.mem.eql(u8, block_id, shadow_id)) {
            try list.append(gpa, sb3.jsonNumber(1));
            try list.append(gpa, sb3.jsonString(block_id));
        } else {
            try list.append(gpa, sb3.jsonNumber(3));
            try list.append(gpa, sb3.jsonString(block_id));
            try list.append(gpa, sb3.jsonString(shadow_id));
        }
    } else {
        try list.append(gpa, sb3.jsonNumber(2));
        try list.append(gpa, if (block_id.len == 0) .null else sb3.jsonString(block_id));
    }
    return .{ .array = try list.toOwnedSlice(gpa) };
}

/// Owned field clone: scalars pass through (deep-copied), anything
/// else becomes "" (sb2.cpp toValue/toU16 equivalent).
fn cloneFieldValue(gpa: Allocator, v: json.Value) Error!json.Value {
    if (v.isNumber() or v.isBool() or v.isString()) {
        return sb3.cloneJsonValue(gpa, v);
    }
    return sb3.jsonString("");
}

// Variable-type names (same values as xyo-cpp variable.hpp constants).
const kScalarType: []const u8 = "";
const kListType: []const u8 = "list";

const PaneOrder = struct { index: usize, pane: f64 };

const Sb2Ctx = struct {
    gpa: Allocator,
    counter: i32 = 0,
    // lowercased broadcast name -> id (shared across targets)
    broadcast_msg_map: std.array_hash_map.String([]const u8) = .empty,
    empty_msg_name: []const u8 = "",
    // "name-type" -> id (stage variables)
    global_var_ids: std.array_hash_map.String([]const u8) = .empty,
    stage_orig_name: []const u8 = "",
    // project.targets index -> indexInLibrary (NaN = undefined)
    pane_order: std.ArrayList(PaneOrder) = .empty,

    fn nextUid(self: *Sb2Ctx) Error![]const u8 {
        self.counter += 1;
        return std.fmt.allocPrint(self.gpa, "sb2-{d}", .{self.counter});
    }

    fn addBroadcastMsg(self: *Sb2Ctx, name: []const u8) Error![]const u8 {
        var key: []const u8 = try lowerAscii(self.gpa, name);
        if (key.len == 0) key = self.empty_msg_name;
        const id = try std.fmt.allocPrint(self.gpa, "broadcastMsgId-{s}", .{try replaceUnsafeStr(self.gpa, key)});
        try self.broadcast_msg_map.put(self.gpa, key, id);
        return id;
    }
};

const VarIdGetter = struct {
    ctx: *Sb2Ctx,
    target_id: []const u8,
    top_level: bool,

    fn get(self: VarIdGetter, name: []const u8, variable_type: []const u8) Error![]const u8 {
        const gpa = self.ctx.gpa;
        const key = try std.fmt.allocPrint(gpa, "{s}-{s}", .{ name, variable_type });
        if (self.top_level) {
            const id = try std.fmt.allocPrint(gpa, "{s}-{s}-{s}", .{ self.target_id, try replaceUnsafeStr(gpa, name), variable_type });
            try self.ctx.global_var_ids.put(gpa, key, id);
            return id;
        }
        if (self.ctx.global_var_ids.get(key)) |id| return id;
        return std.fmt.allocPrint(gpa, "{s}-{s}-{s}", .{ self.target_id, try replaceUnsafeStr(gpa, name), variable_type });
    }
};

/// In-progress block (children flattened before insertion).
const PB = struct {
    block: Block,
    children: std.ArrayList(PB) = .empty,
};

fn newPB() PB {
    return .{ .block = .{ .id = "" } };
}

fn parseBlockList(ctx: *Sb2Ctx, getter: VarIdGetter, block_list: json.Value, expected_arg: ?*const specmap.ArgSpec, result: *std.ArrayList(PB)) Error!void {
    var prev: ?usize = null;
    for (block_list.asArray()) |jblock| {
        var pb = newPB();
        if (!try parseBlock(ctx, getter, jblock, expected_arg, &pb)) continue;
        try result.append(ctx.gpa, pb);
        const last = result.items.len - 1;
        if (prev) |p| {
            result.items[last].block.parent = result.items[p].block.id;
            result.items[p].block.next = result.items[last].block.id;
        }
        prev = last;
    }
}

fn parseBlock(ctx: *Sb2Ctx, getter: VarIdGetter, sb2block: json.Value, parent_expected_arg: ?*const specmap.ArgSpec, out: *PB) Error!bool {
    if (!sb2block.isArray() or sb2block.asArray().len == 0) return false;
    const arr = sb2block.asArray();
    const old_opcode = arr[0].asString();

    const spec = try normalizeSb2OpSpec(ctx.gpa, old_opcode, sb2block);
    const new_opcode = spec.opcode orelse return false; // unknown op: skip

    out.block.id = try ctx.nextUid();
    out.block.opcode = new_opcode;

    for (spec.arg_map, 0..) |expected_arg, i| {
        const provided: json.Value = if (i + 1 < arr.len) arr[i + 1] else .null;
        var shadow_obscured = false;

        if (expected_arg.typ != null and std.mem.eql(u8, expected_arg.typ.?, "input")) {
            const gpa = ctx.gpa;
            const input_uid = try ctx.nextUid();
            const input_name = expected_arg.input_name orelse "";
            var input_block_id: []const u8 = "";

            if (provided.isArray()) {
                var inner_blocks = std.ArrayList(PB).empty;
                const p_arr = provided.asArray();
                if (p_arr.len > 0 and p_arr[0].isArray()) {
                    try parseBlockList(ctx, getter, provided, &expected_arg, &inner_blocks);
                } else {
                    var ib = newPB();
                    if (try parseBlock(ctx, getter, provided, &expected_arg, &ib)) {
                        try inner_blocks.append(gpa, ib);
                    }
                }
                if (inner_blocks.items.len > 0) {
                    for (inner_blocks.items, 0..) |*ib, j| {
                        ib.block.parent = if (j == 0) out.block.id else inner_blocks.items[j - 1].block.id;
                    }
                    input_block_id = inner_blocks.items[0].block.id;
                    for (inner_blocks.items) |*ib| try out.children.append(gpa, ib.*);
                }
                shadow_obscured = true;
            }

            const input_op_c = expected_arg.input_op;
            if (input_op_c == null or
                std.mem.eql(u8, input_op_c.?, "boolean") or
                std.mem.eql(u8, input_op_c.?, "substack"))
            {
                try out.block.inputs.put(gpa, input_name, try encodeInput(gpa, input_block_id, ""));
                continue;
            }
            const input_op = input_op_c.?;
            var field_name: []const u8 = input_name;
            var field_value: json.Value = provided;
            if (std.mem.eql(u8, input_op, "math_number") or
                std.mem.eql(u8, input_op, "math_whole_number") or
                std.mem.eql(u8, input_op, "math_positive_number") or
                std.mem.eql(u8, input_op, "math_integer") or
                std.mem.eql(u8, input_op, "math_angle"))
            {
                field_name = "NUM";
                if (shadow_obscured) field_value = sb3.jsonNumber(10);
            } else if (std.mem.eql(u8, input_op, "text")) {
                field_name = "TEXT";
                if (shadow_obscured) field_value = sb3.jsonString("");
            } else if (std.mem.eql(u8, input_op, "colour_picker")) {
                field_name = "COLOUR";
                if (shadow_obscured) {
                    field_value = sb3.jsonString("#990000");
                } else {
                    const raw_i = sb3.f64ToI64(if (provided.isNumber()) provided.asNumber() else 0);
                    const c: u32 = @as(u32, @intCast(@mod(raw_i, 0x100000000))) & 0xFFFFFF;
                    field_value = sb3.jsonString(try std.fmt.allocPrint(gpa, "#{x:0>6}", .{c}));
                }
            } else if (std.mem.eql(u8, input_op, "event_broadcast_menu")) {
                field_name = "BROADCAST_OPTION";
                if (shadow_obscured) field_value = sb3.jsonString("");
            } else if (std.mem.eql(u8, input_op, "sensing_of_object_menu")) {
                if (shadow_obscured) {
                    field_value = sb3.jsonString("_stage_");
                } else if (std.mem.eql(u8, field_value.asString(), "Stage")) {
                    field_value = sb3.jsonString("_stage_");
                }
            } else if (std.mem.eql(u8, input_op, "note")) {
                if (shadow_obscured) field_value = sb3.jsonNumber(60);
            } else if (std.mem.eql(u8, input_op, "music.menu.DRUM")) {
                if (shadow_obscured) field_value = sb3.jsonNumber(1);
            } else if (std.mem.eql(u8, input_op, "music.menu.INSTRUMENT")) {
                if (shadow_obscured) field_value = sb3.jsonNumber(1);
            } else if (std.mem.eql(u8, input_op, "videoSensing.menu.ATTRIBUTE")) {
                if (shadow_obscured) field_value = sb3.jsonString("motion");
            } else if (std.mem.eql(u8, input_op, "videoSensing.menu.SUBJECT")) {
                if (shadow_obscured) field_value = sb3.jsonString("this sprite");
            } else if (std.mem.eql(u8, input_op, "videoSensing.menu.VIDEO_STATE")) {
                if (shadow_obscured) field_value = sb3.jsonString("on");
            } else if (shadow_obscured) {
                field_value = sb3.jsonString("");
            }

            var shadow = newPB();
            shadow.block.id = input_uid;
            shadow.block.opcode = input_op;
            shadow.block.shadow = true;
            shadow.block.parent = out.block.id;
            var field_id: []const u8 = "";
            const fv = try cloneFieldValue(gpa, field_value);
            if (std.mem.eql(u8, input_op, "event_broadcast_menu")) {
                field_id = try ctx.addBroadcastMsg(try toDisplayString(gpa, field_value));
            }
            try shadow.block.fields.put(gpa, field_name, try fieldArrayOf(gpa, fv, field_id));
            try out.children.append(gpa, shadow);

            const blk = if (input_block_id.len == 0) input_uid else input_block_id;
            try out.block.inputs.put(gpa, input_name, try encodeInput(gpa, blk, input_uid));
        } else if (expected_arg.typ != null and std.mem.eql(u8, expected_arg.typ.?, "field")) {
            const gpa = ctx.gpa;
            const field_name = expected_arg.field_name orelse "";
            var fv = try cloneFieldValue(gpa, provided);
            var field_id: []const u8 = "";
            if (std.mem.eql(u8, field_name, "CURRENTMENU")) {
                var v: []const u8 = try upperAscii(gpa, try toDisplayString(gpa, provided));
                if (std.mem.eql(u8, v, "day of week")) {
                    v = "DAYOFWEEK";
                } else if (provided.isString() and std.mem.eql(u8, provided.asString(), "day of week")) {
                    v = "DAYOFWEEK";
                }
                fv = sb3.jsonString(v);
            }
            if (std.mem.eql(u8, field_name, "VARIABLE")) {
                field_id = try getter.get(try toDisplayString(gpa, provided), kScalarType);
            } else if (std.mem.eql(u8, field_name, "LIST")) {
                field_id = try getter.get(try toDisplayString(gpa, provided), kListType);
            } else if (std.mem.eql(u8, field_name, "BROADCAST_OPTION")) {
                field_id = try ctx.addBroadcastMsg(try toDisplayString(gpa, provided));
            }
            try out.block.fields.put(gpa, field_name, try fieldArrayOf(gpa, fv, field_id));
        }
    }

    // Extra fields for blocks that gained new menus (same as sb2.cpp).
    if (std.mem.eql(u8, old_opcode, "comeToFront")) {
        try out.block.fields.put(ctx.gpa, "FRONT_BACK", try fieldArrayOf(ctx.gpa, sb3.jsonString("front"), ""));
    } else if (std.mem.eql(u8, old_opcode, "goBackByLayers:")) {
        try out.block.fields.put(ctx.gpa, "FORWARD_BACKWARD", try fieldArrayOf(ctx.gpa, sb3.jsonString("backward"), ""));
    } else if (std.mem.eql(u8, old_opcode, "backgroundIndex") or std.mem.eql(u8, old_opcode, "costumeIndex")) {
        try out.block.fields.put(ctx.gpa, "NUMBER_NAME", try fieldArrayOf(ctx.gpa, sb3.jsonString("number"), ""));
    } else if (std.mem.eql(u8, old_opcode, "sceneName") or std.mem.eql(u8, old_opcode, "costumeName")) {
        try out.block.fields.put(ctx.gpa, "NUMBER_NAME", try fieldArrayOf(ctx.gpa, sb3.jsonString("name"), ""));
    }

    // Mutations.
    if (std.mem.eql(u8, old_opcode, "stopScripts")) {
        const opt = if (arr.len > 1) arr[1].asString() else "";
        if (std.mem.eql(u8, opt, "other scripts in sprite") or std.mem.eql(u8, opt, "other scripts in stage")) {
            var m: sb3.Mutation = .{};
            m.tag_name = "mutation";
            m.has_next = true;
            m.raw = sb3.newJsonObject(ctx.gpa);
            try sb3.jsonObjectPut(&m.raw, "tagName", sb3.jsonString("mutation"));
            try sb3.jsonObjectPut(&m.raw, "hasnext", sb3.jsonString("true"));
            out.block.mutation = m;
        }
    } else if (std.mem.eql(u8, old_opcode, "procDef")) {
        try handleProcDef(ctx, arr, out);
    } else if (std.mem.eql(u8, old_opcode, "call")) {
        const proc_code = if (arr.len > 1) arr[1].asString() else "";
        var m: sb3.Mutation = .{};
        m.tag_name = "mutation";
        m.proccode = try sb3.dupBytes(ctx.gpa, proc_code);
        m.argument_ids = try sb2ProcedureArgIds(ctx.gpa, proc_code);
        m.raw = sb3.newJsonObject(ctx.gpa);
        try sb3.jsonObjectPut(&m.raw, "tagName", sb3.jsonString("mutation"));
        try sb3.jsonObjectPut(&m.raw, "proccode", sb3.jsonString(m.proccode));
        try sb3.jsonObjectPut(&m.raw, "argumentids", sb3.jsonString(try stringArrayJson(ctx.gpa, m.argument_ids)));
        out.block.mutation = m;
    } else if (std.mem.eql(u8, old_opcode, "getParam")) {
        var return_code: []const u8 = if (arr.len > 2) arr[2].asString() else "r";
        if (parent_expected_arg) |pe| {
            if (pe.input_op) |iop| {
                if (std.mem.eql(u8, iop, "boolean") and !std.mem.eql(u8, return_code, "b")) {
                    return_code = "b";
                }
            }
        }
        out.block.opcode = if (std.mem.eql(u8, return_code, "b"))
            "argument_reporter_boolean"
        else
            "argument_reporter_string_number";
    }
    return true;
}

fn stringArrayJson(gpa: Allocator, items: []const []const u8) Allocator.Error![]u8 {
    var list = std.ArrayList(json.Value).empty;
    for (items) |s| try list.append(gpa, sb3.jsonString(s));
    const arr_value: json.Value = .{ .array = try list.toOwnedSlice(gpa) };
    return json.stringify(gpa, &arr_value);
}

fn handleProcDef(ctx: *Sb2Ctx, arr: []const json.Value, out: *PB) Error!void {
    const gpa = ctx.gpa;
    const proc_code = if (arr.len > 1) arr[1].asString() else "";
    const input_uid = try ctx.nextUid();
    try out.block.inputs.put(gpa, "custom_block", try encodeInput(gpa, input_uid, input_uid));

    var proto = newPB();
    proto.block.id = input_uid;
    proto.block.opcode = "procedures_prototype";
    proto.block.shadow = true;
    proto.block.parent = out.block.id;

    var m: sb3.Mutation = .{};
    m.tag_name = "mutation";
    m.proccode = try sb3.dupBytes(gpa, proc_code);
    if (arr.len > 2 and arr[2].isArray()) {
        var names = std.ArrayList([]const u8).empty;
        for (arr[2].asArray()) |e| {
            try names.append(gpa, try sb3.dupBytes(gpa, if (e.isString()) e.asString() else ""));
        }
        m.argument_names = try names.toOwnedSlice(gpa);
    }
    m.argument_ids = try sb2ProcedureArgIds(gpa, proc_code);
    if (arr.len > 3 and arr[3].isArray()) {
        var defaults = std.ArrayList([]const u8).empty;
        for (arr[3].asArray()) |e| {
            const d: []const u8 = if (e.isNumber())
                try cast.numberToString(gpa, e.asNumber())
            else if (e.isBool())
                (if (e.asBool()) "true" else "false")
            else if (e.isString())
                try sb3.dupBytes(gpa, e.asString())
            else
                "";
            try defaults.append(gpa, d);
        }
        m.argument_defaults = try defaults.toOwnedSlice(gpa);
    }
    m.warp = arr.len > 4 and arr[4].isBool() and arr[4].asBool();
    m.raw = sb3.newJsonObject(gpa);
    try sb3.jsonObjectPut(&m.raw, "tagName", sb3.jsonString("mutation"));
    try sb3.jsonObjectPut(&m.raw, "proccode", sb3.jsonString(m.proccode));
    try sb3.jsonObjectPut(&m.raw, "argumentnames", sb3.jsonString(try stringArrayJson(gpa, m.argument_names)));
    try sb3.jsonObjectPut(&m.raw, "argumentids", sb3.jsonString(try stringArrayJson(gpa, m.argument_ids)));
    try sb3.jsonObjectPut(&m.raw, "argumentdefaults", sb3.jsonString(try stringArrayJson(gpa, m.argument_defaults)));
    try sb3.jsonObjectPut(&m.raw, "warp", sb3.jsonString(if (m.warp) "true" else "false"));
    proto.block.mutation = m;
    try out.children.append(gpa, proto);
}

fn flattenInto(gpa: Allocator, out_blocks: *std.array_hash_map.String(Block), pbs: *std.ArrayList(PB)) Error!void {
    for (pbs.items) |*pb| {
        try out_blocks.put(gpa, pb.block.id, pb.block);
        try flattenInto(gpa, out_blocks, &pb.children);
    }
}

fn dataFormatFromMd5(md5: []const u8) []const u8 {
    if (std.mem.lastIndexOfScalar(u8, md5, '.')) |dot| {
        if (dot + 1 < md5.len) return md5[dot + 1 ..];
    }
    return "png";
}

fn hasVariableId(vars: []const sb3.Variable, id: []const u8) bool {
    for (vars) |v| {
        if (std.mem.eql(u8, v.id, id)) return true;
    }
    return false;
}

fn hasListId(lists: []const sb3.List, id: []const u8) bool {
    for (lists) |l| {
        if (std.mem.eql(u8, l.id, id)) return true;
    }
    return false;
}

// parseScratchObject equivalent. Returns the targets index (null on failure).
fn parseScratchObject(ctx: *Sb2Ctx, object: json.Value, top_level: bool, targets: *std.ArrayList(Target)) Error!?usize {
    if (!object.isObject() or !object.has("objName")) return null;
    const gpa = ctx.gpa;

    var obj_name = object.get("objName").asString();
    if (top_level and !std.mem.eql(u8, obj_name, "Stage")) {
        ctx.stage_orig_name = obj_name;
        obj_name = "Stage";
    }
    // Variable-id base: C++ xyo-cpp uses the generated target id; the
    // AST uses a deterministic name ("Stage" or the sprite name).
    const target_id = obj_name;

    var t: Target = .{};
    t.is_stage = top_level;
    t.name = try sb3.dupBytes(gpa, obj_name);

    if (object.get("costumes").isArray()) {
        var costumes = std.ArrayList(sb3.Costume).empty;
        for (object.get("costumes").asArray()) |c| {
            if (!c.isObject()) continue;
            const md5ext = try sb3.dupBytes(gpa, c.get("baseLayerMD5").asString());
            try costumes.append(gpa, .{
                .name = try sb3.dupBytes(gpa, c.get("costumeName").asString()),
                .md5ext = md5ext,
                .asset_id = md5ext,
                .bitmap_resolution = if (c.get("bitmapResolution").isNumber()) c.get("bitmapResolution").asNumber() else 1.0,
                .rotation_center_x = c.get("rotationCenterX").asNumber(),
                .rotation_center_y = c.get("rotationCenterY").asNumber(),
                .data_format = try sb3.dupBytes(gpa, dataFormatFromMd5(md5ext)),
            });
        }
        t.costumes = try costumes.toOwnedSlice(gpa);
    }
    if (object.get("sounds").isArray()) {
        var sounds = std.ArrayList(sb3.Sound).empty;
        for (object.get("sounds").asArray()) |s| {
            if (!s.isObject()) continue;
            const md5ext = try sb3.dupBytes(gpa, s.get("md5").asString());
            try sounds.append(gpa, .{
                .name = try sb3.dupBytes(gpa, s.get("soundName").asString()),
                .md5ext = md5ext,
                .asset_id = md5ext,
                .rate = s.get("rate").asNumber(),
                .sample_count = s.get("sampleCount").asNumber(),
                .data_format = try sb3.dupBytes(gpa, dataFormatFromMd5(md5ext)),
            });
        }
        t.sounds = try sounds.toOwnedSlice(gpa);
    }

    const getter = VarIdGetter{ .ctx = ctx, .target_id = target_id, .top_level = top_level };

    if (object.get("variables").isArray()) {
        var variables = std.ArrayList(sb3.Variable).empty;
        for (object.get("variables").asArray()) |var_obj| {
            if (!var_obj.isObject()) continue;
            const vname = try sb3.dupBytes(gpa, var_obj.get("name").asString());
            const v: sb3.Variable = .{
                .id = try getter.get(vname, kScalarType),
                .name = vname,
                .is_cloud = var_obj.get("isPersistent").asBool() and top_level,
                .value = try cloneFieldValue(gpa, var_obj.get("value").*),
            };
            if (!hasVariableId(variables.items, v.id)) try variables.append(gpa, v);
        }
        t.variables = try variables.toOwnedSlice(gpa);
    }

    if (object.get("scripts").isArray()) {
        for (object.get("scripts").asArray()) |script| {
            if (!script.isArray()) continue;
            const s = script.asArray();
            if (s.len < 3 or !s[2].isArray()) continue;
            var parsed = std.ArrayList(PB).empty;
            try parseBlockList(ctx, getter, s[2], null, &parsed);
            if (parsed.items.len > 0) {
                parsed.items[0].block.x = s[0].asNumber() * 1.5;
                parsed.items[0].block.y = s[1].asNumber() * 2.2;
                parsed.items[0].block.top_level = true;
                parsed.items[0].block.parent = null;
            }
            try flattenInto(gpa, &t.blocks, &parsed);
        }
    }

    // Stage/sprite-specific block conversion.
    var bit = t.blocks.iterator();
    while (bit.next()) |e| {
        if (top_level and std.mem.eql(u8, e.value_ptr.opcode, "event_whenthisspriteclicked")) {
            e.value_ptr.opcode = "event_whenstageclicked";
        } else if (!top_level and std.mem.eql(u8, e.value_ptr.opcode, "event_whenstageclicked")) {
            e.value_ptr.opcode = "event_whenthisspriteclicked";
        }
    }

    if (object.get("lists").isArray()) {
        var lists = std.ArrayList(sb3.List).empty;
        for (object.get("lists").asArray()) |list_obj| {
            if (!list_obj.isObject()) continue;
            const lname = try sb3.dupBytes(gpa, list_obj.get("listName").asString());
            var v: sb3.List = .{
                .id = try getter.get(lname, kListType),
                .name = lname,
            };
            if (list_obj.get("contents").isArray()) {
                var values = std.ArrayList(json.Value).empty;
                for (list_obj.get("contents").asArray()) |e| {
                    try values.append(gpa, try cloneFieldValue(gpa, e));
                }
                v.values = try values.toOwnedSlice(gpa);
            }
            if (!hasListId(lists.items, v.id)) try lists.append(gpa, v);
        }
        t.lists = try lists.toOwnedSlice(gpa);
    }

    if (object.has("scratchX")) t.x = object.get("scratchX").asNumber();
    if (object.has("scratchY")) t.y = object.get("scratchY").asNumber();
    if (object.has("direction")) {
        const dd = object.get("direction").asNumber();
        t.direction = dd - std.math.floor((dd + 179) / 360) * 360;
    }
    if (object.has("isDraggable")) t.draggable = object.get("isDraggable").asBool();
    if (object.has("scale")) t.size = object.get("scale").asNumber() * 100;
    if (object.has("visible")) t.visible = object.get("visible").asBool();
    if (object.has("currentCostumeIndex")) {
        const n = std.math.floor(object.get("currentCostumeIndex").asNumber());
        const hi: i32 = @intCast(@as(i64, @intCast(t.costumes.len)) - 1);
        const cur_f = @min(std.math.clamp(n, 0, std.math.inf(f64)), @as(f64, @floatFromInt(hi)));
        const cur: i32 = sb3.f64ToI32(cur_f);
        t.current_costume = if (cur < 0) 0 else cur;
    }
    if (object.has("rotationStyle")) {
        const rs = object.get("rotationStyle").asString();
        t.rotation_style = if (std.mem.eql(u8, rs, "none"))
            "don't rotate"
        else if (std.mem.eql(u8, rs, "leftRight"))
            "left-right"
        else
            "all around";
    }
    if (object.has("tempoBPM")) t.tempo = object.get("tempoBPM").asNumber();
    if (object.has("videoAlpha")) {
        t.video_transparency = 100 - 100 * object.get("videoAlpha").asNumber();
    }
    if (object.has("info") and object.get("info").isObject() and object.get("info").has("videoOn")) {
        t.video_state = if (object.get("info").get("videoOn").asBool()) "on" else "off";
    }

    var po: f64 = std.math.nan(f64);
    if (object.has("indexInLibrary")) po = object.get("indexInLibrary").asNumber();

    const index = targets.items.len;
    try targets.append(gpa, t);
    try ctx.pane_order.append(gpa, .{ .index = index, .pane = po });
    return index;
}

fn parseMonitorObject(ctx: *Sb2Ctx, object: json.Value, targets: *std.ArrayList(Target), monitors: *std.ArrayList(json.Value)) Error!void {
    const gpa = ctx.gpa;
    var cmd = object.get("cmd").asString();
    var param = object.get("param");
    if (cmd.len == 0 and object.has("listName")) {
        cmd = "contentsOfList:";
        param = object.get("listName");
    }
    const spec = try normalizeSb2OpSpec(gpa, cmd, null);
    const opcode = spec.opcode orelse return;

    var ext_id: []const u8 = "";
    if (std.mem.indexOfScalar(u8, opcode, '_')) |us| ext_id = opcode[0..us];
    const core_ext = [_][]const u8{ "argument", "control", "data", "event", "looks", "math", "motion", "operator", "procedures", "sensing", "sound" };
    var is_core = false;
    for (core_ext) |ce| {
        if (std.mem.eql(u8, ext_id, ce)) is_core = true;
    }
    if (std.mem.eql(u8, ext_id, "videoSensing")) return;
    if (ext_id.len > 0 and !is_core and !object.get("visible").asBool()) return;

    var target_index: ?usize = null;
    if (!object.has("target")) {
        const list_name = try toDisplayString(gpa, object.get("listName").*);
        for (targets.items, 0..) |*t, ti| {
            var found = false;
            for (t.lists) |l| {
                if (std.mem.eql(u8, l.name, list_name)) {
                    found = true;
                    break;
                }
            }
            if (found) {
                target_index = ti;
                break;
            }
        }
    }
    if (target_index == null) {
        var tname = try toDisplayString(gpa, object.get("target").*);
        if (ctx.stage_orig_name.len > 0 and std.mem.eql(u8, tname, ctx.stage_orig_name)) {
            tname = "Stage";
        }
        for (targets.items, 0..) |*t, ti| {
            if (std.mem.eql(u8, t.name, tname)) {
                target_index = ti;
                break;
            }
        }
    }
    const ti = target_index orelse return;
    const target_name = targets.items[ti].name;
    const target_is_stage = targets.items[ti].is_stage;

    const getter = VarIdGetter{ .ctx = ctx, .target_id = target_name, .top_level = false };
    const blk_json = try sb3.makeJsonArray(gpa, &.{ sb3.jsonString(cmd), param.* });
    var pb = newPB();
    if (!try parseBlock(ctx, getter, blk_json, null, &pb)) return;

    if (std.mem.eql(u8, cmd, "getVar:")) {
        pb.block.id = try getter.get(try toDisplayString(gpa, param.*), kScalarType);
    } else if (std.mem.eql(u8, cmd, "contentsOfList:")) {
        pb.block.id = try getter.get(try toDisplayString(gpa, param.*), kListType);
    } else {
        pb.block.id = pb.block.opcode;
    }

    var mon = sb3.newJsonObject(gpa);
    try sb3.jsonObjectPut(&mon, "id", sb3.jsonString(pb.block.id));
    try sb3.jsonObjectPut(&mon, "opcode", sb3.jsonString(opcode));
    var params = sb3.newJsonObject(gpa);
    var fit = pb.block.fields.iterator();
    while (fit.next()) |e| {
        const fval = e.value_ptr.*;
        if (fval.isArray() and fval.asArray().len > 0) {
            const pv = fval.asArray()[0];
            if (pv.isNumber() or pv.isString()) {
                try sb3.jsonObjectPut(&params, e.key_ptr.*, try sb3.cloneJsonValue(gpa, pv));
            }
        }
    }
    try sb3.jsonObjectPut(&mon, "params", params);
    try sb3.jsonObjectPut(&mon, "spriteName", sb3.jsonString(if (target_is_stage) "" else target_name));
    try sb3.jsonObjectPut(&mon, "targetId", sb3.jsonString(if (target_is_stage) "" else target_name));
    const mode_num = object.get("mode").asNumber();
    try sb3.jsonObjectPut(&mon, "mode", sb3.jsonString(if (mode_num == 2) "large" else if (mode_num == 3) "slider" else "default"));
    try sb3.jsonObjectPut(&mon, "sliderMin", sb3.jsonNumber(object.get("sliderMin").asNumber()));
    try sb3.jsonObjectPut(&mon, "sliderMax", sb3.jsonNumber(object.get("sliderMax").asNumber()));
    try sb3.jsonObjectPut(&mon, "isDiscrete", sb3.jsonBool(!object.has("isDiscrete") or object.get("isDiscrete").asBool()));
    try sb3.jsonObjectPut(&mon, "x", sb3.jsonNumber(object.get("x").asNumber()));
    try sb3.jsonObjectPut(&mon, "y", sb3.jsonNumber(object.get("y").asNumber()));
    try sb3.jsonObjectPut(&mon, "width", sb3.jsonNumber(object.get("width").asNumber()));
    try sb3.jsonObjectPut(&mon, "height", sb3.jsonNumber(object.get("height").asNumber()));
    try sb3.jsonObjectPut(&mon, "visible", sb3.jsonBool(object.get("visible").asBool()));
    try monitors.append(gpa, mon);
}

// ---------------------------------------------------------------------
// Public API.

/// Scalar pass-through: numbers/bools/strings are returned as-is;
/// anything else becomes "" (sb2.cpp toValue/toU16 equivalent).
pub fn sb2FieldValue(v: json.Value) json.Value {
    if (v.isNumber() or v.isBool() or v.isString()) return v;
    return sb3.jsonString("");
}

/// Generate an arg spec from a proccode's %n/%s/%b placeholders
/// (parseProcedureArgMap equivalent; element 0 is a dummy).
/// The returned slice, and the generated input names in it, are
/// allocated from `gpa`.
pub fn parseSb2ProcedureArgMap(gpa: Allocator, proc_code: []const u8) Allocator.Error![]specmap.ArgSpec {
    var arg_map = std.ArrayList(specmap.ArgSpec).empty;
    try arg_map.append(gpa, .{}); // [0] = op dummy
    var bounds = std.ArrayList(usize).empty;
    var i: usize = 0;
    while (i + 2 < proc_code.len) : (i += 1) {
        const c = proc_code[i];
        if (!std.ascii.isDigit(c) and proc_code[i + 1] == '%' and
            (proc_code[i + 2] == 'n' or proc_code[i + 2] == 's' or proc_code[i + 2] == 'b'))
        {
            try bounds.append(gpa, i);
        }
    }
    var input_count: usize = 0;
    for (0..bounds.items.len + 1) |bi| {
        const lo = if (bi == 0) 0 else bounds.items[bi - 1];
        const hi = if (bi == bounds.items.len) proc_code.len else bounds.items[bi];
        const part = std.mem.trim(u8, proc_code[lo..hi], " \t\r\n");
        if (part.len == 0) continue;
        if (part[0] != '%' or part.len < 2) continue;
        const arg: specmap.ArgSpec = .{
            .typ = "input",
            .input_name = try std.fmt.allocPrint(gpa, "input{d}", .{input_count}),
            .input_op = switch (part[1]) {
                'n' => "math_number",
                's' => "text",
                'b' => "boolean",
                else => null,
            },
        };
        input_count += 1;
        try arg_map.append(gpa, arg);
    }
    return arg_map.toOwnedSlice(gpa);
}

/// argumentids JSON list: ["input0","input1",...]
/// (parseProcedureArgIdsJson equivalent).
pub fn sb2ProcedureArgIds(gpa: Allocator, proc_code: []const u8) Allocator.Error![]const []const u8 {
    var out = std.ArrayList([]const u8).empty;
    for (try parseSb2ProcedureArgMap(gpa, proc_code)) |a| {
        if (a.input_name) |name| try out.append(gpa, name);
    }
    return out.toOwnedSlice(gpa);
}

pub fn sb2ProcedureArgIdsJson(gpa: Allocator, proc_code: []const u8) Allocator.Error![]u8 {
    return stringArrayJson(gpa, try sb2ProcedureArgIds(gpa, proc_code));
}

/// Normalize an old opcode's spec (parseBlock head equivalent).
/// - whenSensorGreaterThan forks on the sensor name (block element 2)
///   to videoSensing_whenMotionGreaterThan / event_whengreaterthan.
/// - call builds its argMap dynamically from the proccode (block
///   element 2); that arg_map slice is gpa-allocated.
/// With a null block, only the static table is consulted.
pub fn normalizeSb2OpSpec(gpa: Allocator, old_opcode: []const u8, block: ?json.Value) Allocator.Error!specmap.BlockSpec {
    if (std.mem.eql(u8, old_opcode, "whenSensorGreaterThan")) {
        var sensor: json.Value = .null;
        if (block) |b| {
            if (b.isArray() and b.asArray().len > 1) sensor = b.asArray()[1];
        }
        if (std.mem.eql(u8, sensor.asString(), "video motion")) {
            return .{
                .opcode = "videoSensing_whenMotionGreaterThan",
                .arg_map = &.{
                    .{},
                    .{ .typ = "input", .input_op = "math_number", .input_name = "REFERENCE" },
                },
            };
        }
        return .{
            .opcode = "event_whengreaterthan",
            .arg_map = &.{
                .{ .typ = "field", .field_name = "WHENGREATERTHANMENU" },
                .{ .typ = "input", .input_op = "math_number", .input_name = "VALUE" },
            },
        };
    }
    var spec = specmap.lookup(old_opcode) orelse return .{ .opcode = null, .arg_map = &.{} };
    if (std.mem.eql(u8, old_opcode, "call")) {
        var proc_code: []const u8 = "";
        if (block) |b| {
            if (b.isArray() and b.asArray().len > 1) proc_code = b.asArray()[1].asString();
        }
        spec.arg_map = try parseSb2ProcedureArgMap(gpa, proc_code);
    }
    return spec;
}

pub fn parseSb2Json(gpa: Allocator, root: json.Value, name: []const u8) Error!Project {
    if (!root.isObject()) return error.Sb2RootNotObject;
    if (!isSb2Json(root)) return error.NotSb2Project;

    var ctx = Sb2Ctx{ .gpa = gpa };
    ctx.empty_msg_name = try ctx.nextUid();

    var project: Project = .{};
    project.name = try sb3.dupBytes(gpa, name);
    project.raw_json = try sb3.cloneJsonValue(gpa, root);

    var monitor_objects = std.ArrayList(json.Value).empty;
    var sprite_objects = std.ArrayList(json.Value).empty;
    if (root.get("children").isArray()) {
        for (root.get("children").asArray()) |child| {
            if (child.isObject() and child.has("objName")) {
                try sprite_objects.append(gpa, child);
            } else if (child.isObject()) {
                try monitor_objects.append(gpa, child);
            }
        }
    }

    var targets = std.ArrayList(Target).empty;
    const stage_idx = (try parseScratchObject(&ctx, root, true, &targets)) orelse return error.Sb2NoStage;
    for (sprite_objects.items) |*child| {
        _ = try parseScratchObject(&ctx, child.*, false, &targets);
    }

    // Empty broadcast message rename (same as sb2.cpp loadSb2).
    if (ctx.broadcast_msg_map.get(ctx.empty_msg_name)) |old_id| {
        var rename_idx: usize = 1;
        var fresh: []const u8 = "";
        while (true) {
            fresh = try std.fmt.allocPrint(gpa, "message{d}", .{rename_idx});
            if (!ctx.broadcast_msg_map.contains(fresh)) break;
            rename_idx += 1;
        }
        _ = ctx.broadcast_msg_map.orderedRemove(ctx.empty_msg_name);
        try ctx.broadcast_msg_map.put(gpa, fresh, old_id);
        for (targets.items) |*t| {
            var bit = t.blocks.iterator();
            while (bit.next()) |be| {
                var fit = be.value_ptr.fields.iterator();
                while (fit.next()) |fe| {
                    if (std.mem.eql(u8, fe.key_ptr.*, "BROADCAST_OPTION") and fe.value_ptr.isArray()) {
                        const arr = fe.value_ptr.asArray();
                        if (arr.len > 0 and arr[0].isString() and arr[0].asString().len == 0) {
                            fe.value_ptr.arrayRef().*[0] = sb3.jsonString(fresh);
                        }
                    }
                }
            }
        }
    }
    {
        const stage = &targets.items[stage_idx];
        var emit = ctx.broadcast_msg_map.iterator();
        while (emit.next()) |e| {
            if (!stage.broadcasts.contains(e.value_ptr.*)) {
                try stage.broadcasts.put(gpa, e.value_ptr.*, e.key_ptr.*);
            }
        }
    }

    var monitors = std.ArrayList(json.Value).empty;
    for (monitor_objects.items) |*m| {
        try parseMonitorObject(&ctx, m.*, &targets, &monitors);
    }
    project.monitors = try monitors.toOwnedSlice(gpa);

    // Pane order (indexInLibrary); NaN compares false both ways,
    // preserving original order (stable insertion sort).
    {
        var order = std.ArrayList(usize).empty;
        for (targets.items, 0..) |_, idx| try order.append(gpa, idx);
        const pane_of = try gpa.alloc(f64, targets.items.len);
        for (pane_of) |*x| x.* = std.math.nan(f64);
        for (ctx.pane_order.items) |po| {
            if (po.index < pane_of.len) pane_of[po.index] = po.pane;
        }
        var i: usize = 1;
        while (i < order.items.len) : (i += 1) {
            var j = i;
            while (j > 0 and pane_of[order.items[j]] < pane_of[order.items[j - 1]]) {
                const tmp = order.items[j];
                order.items[j] = order.items[j - 1];
                order.items[j - 1] = tmp;
                j -= 1;
            }
        }
        var reordered = std.ArrayList(Target).empty;
        for (order.items) |idx| try reordered.append(gpa, targets.items[idx]);
        project.targets = try reordered.toOwnedSlice(gpa);
    }

    const meta_v = root.get("meta");
    if (meta_v.isObject() or meta_v.isArray()) {
        project.meta = try sb3.cloneJsonValue(gpa, meta_v.*);
    }
    return project;
}

/// Structured wrapper around parseSb2Json (also keeps the raw JSON).
pub const Sb2Project = struct {
    name: []const u8,
    project: Project,
    raw_json: json.Value,
};

pub const Sb2Parsed = Sb2Project;

pub fn parseSb2Project(gpa: Allocator, root: json.Value, name: []const u8) Error!Sb2Project {
    const parsed = try parseSb2Json(gpa, root, name);
    return .{
        .name = parsed.name,
        .raw_json = try sb3.cloneJsonValue(gpa, root),
        .project = parsed,
    };
}

// =====================================================================
// Tests (ported from packages/xyo-mir/tests/test_xyo_mir.cpp).
// =====================================================================

const sb2_json =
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

fn testArena() std.heap.ArenaAllocator {
    return std.heap.ArenaAllocator.init(std.testing.allocator);
}

fn targetHasOpcode(t: Target, opcode: []const u8) bool {
    var it = t.blocks.iterator();
    while (it.next()) |e| {
        if (std.mem.eql(u8, e.value_ptr.opcode, opcode)) return true;
    }
    return false;
}

test "sb2 is_sb2 and specmap" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const root = (try sb3.parseJsonOrNull(gpa, sb2_json)).?;
    try std.testing.expect(isSb2Json(root));
    try std.testing.expect(isSb2Json((try sb3.parseJsonOrNull(gpa, "{\"children\":[]}")).?));
    try std.testing.expect(!isSb2Json((try sb3.parseJsonOrNull(gpa, "{\"objName\":\"x\",\"targets\":[]}")).?));
    try std.testing.expect(!isSb2Json((try sb3.parseJsonOrNull(gpa, "{\"foo\":1}")).?));
    try std.testing.expect(!isSb2Json(sb3.jsonNumber(3)));

    try std.testing.expectEqualStrings("motion_movesteps", (try normalizeSb2OpSpec(gpa, "forward:", null)).opcode.?);
    try std.testing.expectEqualStrings("control_repeat", (try normalizeSb2OpSpec(gpa, "doRepeat", null)).opcode.?);
    try std.testing.expectEqualStrings("event_whenflagclicked", (try normalizeSb2OpSpec(gpa, "whenGreenFlag", null)).opcode.?);
    try std.testing.expectEqualStrings("procedures_definition", (try normalizeSb2OpSpec(gpa, "procDef", null)).opcode.?);
    try std.testing.expect((try normalizeSb2OpSpec(gpa, "no_such_opcode_xyz", null)).opcode == null);

    // whenSensorGreaterThan forks on the sensor name (second element).
    const loud = try sb3.makeJsonArray(gpa, &.{
        sb3.jsonString("whenSensorGreaterThan"),
        sb3.jsonString("loudness"),
        sb3.jsonNumber(50),
    });
    try std.testing.expectEqualStrings("event_whengreaterthan", (try normalizeSb2OpSpec(gpa, "whenSensorGreaterThan", loud)).opcode.?);
    const video = try sb3.makeJsonArray(gpa, &.{
        sb3.jsonString("whenSensorGreaterThan"),
        sb3.jsonString("video motion"),
        sb3.jsonNumber(10),
    });
    try std.testing.expectEqualStrings("videoSensing_whenMotionGreaterThan", (try normalizeSb2OpSpec(gpa, "whenSensorGreaterThan", video)).opcode.?);

    try std.testing.expect(specmap.lookup("forward:") != null);
    try std.testing.expect(specmap.lookup("setVar:to:") != null);
    try std.testing.expectEqualStrings("operator_add", specmap.lookup("+").?.opcode.?);

    const ids = try sb2ProcedureArgIds(gpa, "move %n by %s and %b");
    try std.testing.expectEqual(@as(usize, 3), ids.len);
    try std.testing.expectEqualStrings("input0", ids[0]);
    try std.testing.expectEqualStrings("input1", ids[1]);
    try std.testing.expectEqualStrings("input2", ids[2]);
    try std.testing.expectEqualStrings("[\"input0\"]", try sb2ProcedureArgIdsJson(gpa, "x %n"));

    const amap = try parseSb2ProcedureArgMap(gpa, "x %n %s %b");
    try std.testing.expectEqual(@as(usize, 4), amap.len); // dummy head + 3 args
    try std.testing.expectEqualStrings("math_number", amap[1].input_op.?);
    try std.testing.expectEqualStrings("text", amap[2].input_op.?);
    try std.testing.expectEqualStrings("boolean", amap[3].input_op.?);

    // Field value coercion: scalars pass, containers become "".
    try std.testing.expectEqual(@as(f64, 3.5), sb2FieldValue(sb3.jsonNumber(3.5)).asNumber());
    try std.testing.expect(sb2FieldValue(sb3.jsonBool(true)).asBool());
    try std.testing.expectEqualStrings("s", sb2FieldValue(sb3.jsonString("s")).asString());
    try std.testing.expectEqualStrings("", sb2FieldValue(.null).asString());
    const arr_val = (try sb3.parseJsonOrNull(gpa, "[1]")).?;
    try std.testing.expectEqualStrings("", sb2FieldValue(arr_val).asString());
}

test "sb2 stage sprite scripts monitors" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const root = (try sb3.parseJsonOrNull(gpa, sb2_json)).?;
    const proj = try parseSb2Json(gpa, root, "sb2test");
    try std.testing.expectEqual(@as(usize, 2), proj.targets.len);
    const stage = proj.targets[0];
    try std.testing.expect(stage.is_stage);
    try std.testing.expectEqualStrings("Stage", stage.name);
    try std.testing.expectEqual(@as(usize, 1), stage.variables.len);
    try std.testing.expectEqualStrings("score", stage.variables[0].name);
    try std.testing.expectEqual(@as(f64, 5), stage.variables[0].value.asNumber());
    try std.testing.expect(stage.variables[0].is_cloud);
    try std.testing.expectEqual(@as(usize, 1), stage.lists.len);
    try std.testing.expectEqualStrings("my list", stage.lists[0].name);
    try std.testing.expectEqual(@as(usize, 2), stage.lists[0].values.len);
    try std.testing.expectEqual(@as(f64, 2), stage.lists[0].values[1].asNumber());
    try std.testing.expectEqual(@as(usize, 1), stage.costumes.len);
    try std.testing.expectEqualStrings("svg", stage.costumes[0].data_format);
    try std.testing.expectEqualStrings("all around", stage.rotation_style);
    try std.testing.expectEqual(@as(f64, 120), stage.tempo);

    // Script conversion: hat + movesteps + setvar/add (+ readVariable var).
    try std.testing.expect(targetHasOpcode(stage, "event_whenflagclicked"));
    try std.testing.expect(targetHasOpcode(stage, "motion_movesteps"));
    try std.testing.expect(targetHasOpcode(stage, "data_setvariableto"));
    try std.testing.expect(targetHasOpcode(stage, "operator_add"));
    try std.testing.expect(targetHasOpcode(stage, "data_variable"));
    // The movesteps shadow carries the numeric literal 10.
    var saw_shadow = false;
    var bit = stage.blocks.iterator();
    while (bit.next()) |e| {
        if (!std.mem.eql(u8, e.value_ptr.opcode, "motion_movesteps")) continue;
        const inp = e.value_ptr.inputs.get("STEPS") orelse continue;
        const sid = inp.at(1).asString();
        const shadow = stage.blocks.get(sid) orelse continue;
        try std.testing.expectEqualStrings("math_number", shadow.opcode);
        const num_field = shadow.fields.get("NUM") orelse continue;
        try std.testing.expectEqual(@as(f64, 10), num_field.at(0).asNumber());
        saw_shadow = true;
    }
    try std.testing.expect(saw_shadow);

    const sprite = proj.targets[1];
    try std.testing.expect(!sprite.is_stage);
    try std.testing.expectEqualStrings("Sprite1", sprite.name);
    try std.testing.expectEqual(@as(f64, 10), sprite.x);
    try std.testing.expectEqual(@as(f64, 20), sprite.y);
    try std.testing.expect(targetHasOpcode(sprite, "event_whenthisspriteclicked"));
    try std.testing.expect(targetHasOpcode(sprite, "control_repeat"));
    try std.testing.expect(targetHasOpcode(sprite, "data_changevariableby"));

    // Monitor object converted to an SB3 monitor entry.
    try std.testing.expectEqual(@as(usize, 1), proj.monitors.len);
    const mon = proj.monitors[0];
    try std.testing.expectEqualStrings("data_variable", mon.get("opcode").asString());
    try std.testing.expectEqualStrings("score", mon.get("params").get("VARIABLE").asString());
    try std.testing.expectEqualStrings("", mon.get("spriteName").asString());

    // parseSb3Json delegates SB2 roots transparently.
    const via_sb3 = try sb3.parseSb3Json(gpa, root, "sb2via3");
    try std.testing.expectEqual(@as(usize, 2), via_sb3.targets.len);
    // Structured wrapper agrees.
    const wrapped = try parseSb2Project(gpa, root, "wrapped");
    try std.testing.expectEqual(@as(usize, 2), wrapped.project.targets.len);
    // Non-SB2 root rejected by parseSb2Json.
    const sb3root = (try sb3.parseJsonOrNull(gpa, "{\"targets\":[]}")).?;
    try std.testing.expectError(error.NotSb2Project, parseSb2Json(gpa, sb3root, "x"));
    try std.testing.expectEqualStrings(
        "sb2: not an SB2 project.json (no objName/children, or has targets)",
        errorMessage(error.NotSb2Project),
    );
}

test "sb2 custom blocks, getParam, broadcast rename, pen color" {
    var arena = testArena();
    defer arena.deinit();
    const gpa = arena.allocator();

    const text =
        \\{
        \\  "objName": "Stage", "indexInLibrary": 0,
        \\  "variables": [], "lists": [], "costumes": [], "sounds": [],
        \\  "scripts": [
        \\    [0, 0, [
        \\      ["procDef", "myblock %n %s %b", ["a", "b", "c"], [1, "x", true], true]
        \\    ]],
        \\    [0, 100, [
        \\      ["whenGreenFlag"],
        \\      ["call", "myblock %n %s %b", 5, "hi", true],
        \\      ["doIf", ["getParam", "flag", "r"], [["penColor:", 16711680]]],
        \\      ["broadcast:", ""],
        \\      ["broadcast:", "Go"]
        \\    ]]
        \\  ],
        \\  "children": [], "info": {}
        \\}
    ;
    const root = (try sb3.parseJsonOrNull(gpa, text)).?;
    const proj = try parseSb2Json(gpa, root, "sb2custom");
    const stage = proj.targets[0];

    // procDef + prototype mutation.
    var saw_def = false;
    var saw_proto = false;
    var saw_call = false;
    var saw_bool_param = false;
    var saw_colour = false;
    var saw_empty_broadcast_field = false;
    var bit = stage.blocks.iterator();
    while (bit.next()) |e| {
        const b = e.value_ptr;
        if (std.mem.eql(u8, b.opcode, "procedures_definition")) {
            saw_def = true;
            // The mutation lives on the prototype block (C++ parity).
            try std.testing.expect(b.mutation == null);
        } else if (std.mem.eql(u8, b.opcode, "procedures_prototype")) {
            saw_proto = true;
            try std.testing.expect(b.shadow);
            const m = b.mutation.?;
            try std.testing.expectEqualStrings("myblock %n %s %b", m.proccode);
            try std.testing.expect(m.warp);
            try std.testing.expectEqual(@as(usize, 3), m.argument_ids.len);
            try std.testing.expectEqualStrings("input0", m.argument_ids[0]);
            try std.testing.expectEqualStrings("input2", m.argument_ids[2]);
            try std.testing.expectEqualStrings("b", m.argument_names[1]);
            try std.testing.expectEqualStrings("1", m.argument_defaults[0]);
            try std.testing.expectEqualStrings("x", m.argument_defaults[1]);
            try std.testing.expectEqualStrings("true", m.argument_defaults[2]);
            try std.testing.expectEqualStrings("[\"input0\",\"input1\",\"input2\"]", m.raw.get("argumentids").asString());
            try std.testing.expectEqualStrings("true", m.raw.get("warp").asString());
        } else if (std.mem.eql(u8, b.opcode, "procedures_call")) {
            saw_call = true;
            try std.testing.expectEqual(@as(usize, 3), b.mutation.?.argument_ids.len);
            try std.testing.expectEqualStrings("[\"input0\",\"input1\",\"input2\"]", b.mutation.?.raw.get("argumentids").asString());
        } else if (std.mem.eql(u8, b.opcode, "argument_reporter_boolean")) {
            // getParam inside a boolean input is retyped to boolean.
            saw_bool_param = true;
        } else if (std.mem.eql(u8, b.opcode, "colour_picker")) {
            saw_colour = true;
            try std.testing.expectEqualStrings("#ff0000", b.fields.get("COLOUR").?.at(0).asString());
        }
        if (b.fields.get("BROADCAST_OPTION")) |f| {
            if (f.at(0).isString() and std.mem.eql(u8, f.at(0).asString(), "message1")) {
                saw_empty_broadcast_field = true;
            }
        }
    }
    try std.testing.expect(saw_def);
    try std.testing.expect(saw_proto);
    try std.testing.expect(saw_call);
    try std.testing.expect(saw_bool_param);
    try std.testing.expect(saw_colour);
    // The empty broadcast name is renamed to "message1" afterwards.
    try std.testing.expect(saw_empty_broadcast_field);
    var found_msg1 = false;
    var found_go = false;
    var bcast_it = stage.broadcasts.iterator();
    while (bcast_it.next()) |e| {
        if (std.mem.eql(u8, e.value_ptr.*, "message1")) found_msg1 = true;
        if (std.mem.eql(u8, e.value_ptr.*, "go")) found_go = true;
    }
    try std.testing.expect(found_msg1);
    try std.testing.expect(found_go);
}
