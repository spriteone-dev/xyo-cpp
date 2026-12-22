// xyo-mir: SB3 project -> MIR lowering (port of `src/lower_sb3.cpp`,
// itself a port of Rust `src/lower/sb3_to_ir.rs`).
//
// Sibling modules used (all in this directory):
//   mir.zig        Module/Op/OpNode/Region/... (snake_case fields, Op
//                  factories, child regions as *Region, StrPair fields,
//                  JsonValue aliased from json.zig)
//   types.zig      ValType, TypeMask (.fromF64, NUMBER_OR_NAN, ...),
//                  EffectMask, VarFacts/ListFacts (snake_case fields)
//   host_ops.zig   HostOp, hostOpResultType, hostOpMayYield, hostOpEffects
//   json.zig       JsonValue (= Value) DOM + jsonStringify
//   cast.zig       parseEsNumber (ECMAScript StringToNumber)
//   sb3_parser.zig Sb3Project/Sb3Target/Sb3Block/Sb3Mutation/
//                  Sb3Variable/Sb3List (snake_case fields mirroring C++:
//                  is_stage/top_level/argument_ids/is_cloud; inputs/
//                  fields/blocks/broadcasts are array_hash_map.String
//                  maps, variables/lists/targets are slices, JSON values
//                  are json.Value)
//   ext.zig        ExtBlockSpec {opcode, input_names, field_names,
//                  result_type: ?{val_type, mask}, effects} and
//                  ExtensionRegistry.get(opcode) ?*const ExtBlockSpec
//
// Pure Zig (std.mem/std.fmt/hash maps only): WASM-compatible.

const std = @import("std");
const Allocator = std.mem.Allocator;

const mir = @import("mir.zig");
const cast = @import("cast.zig");
const types = @import("types.zig");
const host_ops = @import("host_ops.zig");
const json_mod = @import("json.zig");
const sb3 = @import("sb3_parser.zig");
const ext = @import("ext.zig");

const JsonValue = json_mod.JsonValue;
const ValType = types.ValType;
const TypeMask = types.TypeMask;
const EffectMask = types.EffectMask;
const HostOp = host_ops.HostOp;
const ValueId = mir.ValueId;

// ---------------------------------------------------------------------------
// small helpers (C++ anonymous-namespace helpers)
// ---------------------------------------------------------------------------

fn eqIgnoreCase(a: []const u8, b: []const u8) bool {
    if (a.len != b.len) return false;
    for (a, b) |ca, cb| {
        const la = if (ca >= 'A' and ca <= 'Z') ca - 'A' + 'a' else ca;
        const lb = if (cb >= 'A' and cb <= 'Z') cb - 'A' + 'a' else cb;
        if (la != lb) return false;
    }
    return true;
}

fn eql(a: []const u8, b: []const u8) bool {
    return std.mem.eql(u8, a, b);
}

fn startsWithIgnoreCase(s: []const u8, prefix: []const u8) bool {
    return s.len >= prefix.len and eqIgnoreCase(s[0..prefix.len], prefix);
}

fn endsWithIgnoreCase(s: []const u8, suffix: []const u8) bool {
    return s.len >= suffix.len and eqIgnoreCase(s[s.len - suffix.len ..], suffix);
}

fn containsIgnoreCase(haystack: []const u8, needle: []const u8) bool {
    if (needle.len == 0) return true;
    if (haystack.len < needle.len) return false;
    var i: usize = 0;
    while (i + needle.len <= haystack.len) : (i += 1) {
        if (eqIgnoreCase(haystack[i .. i + needle.len], needle)) return true;
    }
    return false;
}

/// ECMAScript StringToNumber, via cast.zig (port of cast.cpp).
fn parseEsNumber(s: []const u8) f64 {
    return cast.parseEsNumber(s);
}

fn jsonToF64(v: JsonValue) f64 {
    return switch (v) {
        .number => |n| n,
        .string => |s| parseEsNumber(s),
        .bool => |b| if (b) 1.0 else 0.0,
        else => 0.0,
    };
}

/// C++ `jsonStringify(number)` (shortest round-trip, non-finite -> "null").
fn jsonNumberToString(allocator: Allocator, v: JsonValue) Allocator.Error![]u8 {
    return json_mod.jsonStringify(allocator, &v);
}

// --- Sb3Block field/input access -------------------------------------------

fn fieldArray(block: *const sb3.Sb3Block, key: []const u8) ?[]const JsonValue {
    const v = block.fields.get(key) orelse return null;
    return switch (v) {
        .array => |a| a,
        else => null,
    };
}

fn inputArray(block: *const sb3.Sb3Block, key: []const u8) ?[]const JsonValue {
    const v = block.inputs.get(key) orelse return null;
    return switch (v) {
        .array => |a| a,
        else => null,
    };
}

fn fieldStr(allocator: Allocator, block: *const sb3.Sb3Block, key: []const u8, idx: usize) Allocator.Error!?[]const u8 {
    const arr = fieldArray(block, key) orelse return null;
    if (idx >= arr.len) return null;
    return switch (arr[idx]) {
        .string => |s| s,
        .number => try jsonNumberToString(allocator, arr[idx]),
        else => null,
    };
}

fn fieldId(block: *const sb3.Sb3Block, key: []const u8) ?[]const u8 {
    const arr = fieldArray(block, key) orelse return null;
    if (arr.len >= 2) {
        switch (arr[1]) {
            .string => |s| return s,
            else => {},
        }
    }
    if (arr.len > 0) {
        switch (arr[0]) {
            .string => |s| return s,
            else => {},
        }
    }
    return null;
}

fn substackId(block: *const sb3.Sb3Block, key: []const u8) ?[]const u8 {
    const arr = inputArray(block, key) orelse return null;
    if (arr.len < 2) return null;
    switch (arr[1]) {
        .string => |s| {
            if (s.len == 0) return null;
            return s;
        },
        else => return null,
    }
}

fn isHatOpcode(op: []const u8) bool {
    return eql(op, "event_whenflagclicked") or eql(op, "event_whenkeypressed") or
        eql(op, "event_whenthisspriteclicked") or eql(op, "event_whenstageclicked") or
        eql(op, "event_whenbackdropswitchesto") or eql(op, "event_whenbroadcastreceived") or
        eql(op, "event_whengreaterthan") or eql(op, "control_start_as_clone");
}

fn isMenuOpcode(op: []const u8) bool {
    if (endsWithIgnoreCase(op, "_menu") or endsWithIgnoreCase(op, "menu")) return true;
    const list = [_][]const u8{
        "motion_goto_menu",           "motion_glideto_menu",
        "motion_pointtowards_menu",   "looks_costume",
        "looks_backdrops",            "sound_sounds_menu",
        "sensing_touchingobjectmenu", "sensing_distancetomenu",
        "sensing_keyoptions",         "sensing_of_object_menu",
        "control_create_clone_of_menu", "pen_menu_colorParam",
        "pen_menu_colorparam",
    };
    for (list) |m| {
        if (eql(op, m)) return true;
    }
    return false;
}

const StrPairKV = struct { key: []const u8, name: []const u8 };

/// Sorted keys of a string map (C++ std::map iteration order), for any
/// map type exposing iterator() with key_ptr entries.
fn sortedKeys(allocator: Allocator, map: anytype) Allocator.Error![][]const u8 {
    var list: std.ArrayList([]const u8) = .empty;
    errdefer list.deinit(allocator);
    var it = map.iterator();
    while (it.next()) |entry| {
        try list.append(allocator, entry.key_ptr.*);
    }
    std.mem.sort([]const u8, list.items, {}, struct {
        fn lt(_: void, a: []const u8, b: []const u8) bool {
            return std.mem.order(u8, a, b) == .lt;
        }
    }.lt);
    return list.toOwnedSlice(allocator);
}

fn menuValue(allocator: Allocator, block: *const sb3.Sb3Block) Allocator.Error!?[]const u8 {
    const keys = try sortedKeys(allocator, block.fields);
    defer allocator.free(keys);
    for (keys) |k| {
        const arr = fieldArray(block, k) orelse continue;
        if (arr.len > 0) {
            switch (arr[0]) {
                .string => |s| return s,
                .number => return try jsonNumberToString(allocator, arr[0]),
                else => {},
            }
        }
        if (arr.len >= 2) {
            switch (arr[1]) {
                .string => |s| return s,
                else => {},
            }
        }
    }
    return null;
}

fn hatKind(allocator: Allocator, block: *const sb3.Sb3Block, broadcasts: *std.ArrayList(StrPairKV)) Allocator.Error!mir.HatKind {
    const op = block.opcode;
    if (eql(op, "event_whenflagclicked")) return mir.HatKind.green_flag();
    if (eql(op, "event_whenkeypressed")) {
        return mir.HatKind.key_pressed((try fieldStr(allocator, block, "KEY_OPTION", 0)) orelse "space");
    }
    if (eql(op, "event_whenthisspriteclicked")) return mir.HatKind.sprite_clicked();
    if (eql(op, "event_whenstageclicked")) return mir.HatKind.stage_clicked();
    if (eql(op, "event_whenbackdropswitchesto")) {
        return mir.HatKind.backdrop_switch((try fieldStr(allocator, block, "BACKDROP", 0)) orelse "backdrop1");
    }
    if (eql(op, "event_whenbroadcastreceived")) {
        var name_opt = try fieldStr(allocator, block, "BROADCAST_OPTION", 0);
        if (name_opt == null) name_opt = fieldId(block, "BROADCAST_OPTION");
        const name = name_opt orelse "message1";
        const bid = fieldId(block, "BROADCAST_OPTION") orelse name;
        var exists = false;
        for (broadcasts.items) |p| {
            if (eql(p.key, bid)) {
                exists = true;
                break;
            }
        }
        if (!exists) try broadcasts.append(allocator, .{ .key = bid, .name = name });
        return mir.HatKind.broadcast(name);
    }
    if (eql(op, "event_whengreaterthan")) {
        return mir.HatKind.when_greater_than((try fieldStr(allocator, block, "WHENGREATERTHANMENU", 0)) orelse "LOUDNESS");
    }
    if (eql(op, "control_start_as_clone")) return mir.HatKind.clone_start();
    return mir.HatKind.unknown(op);
}

fn isKnownReporterOpcode(op: []const u8) bool {
    const ops = [_][]const u8{
        "procedures_call",       "operator_add",       "operator_subtract",
        "operator_multiply",     "operator_divide",    "operator_mod",
        "operator_round",        "operator_mathop",    "operator_equals",
        "operator_lt",           "operator_gt",        "operator_and",
        "operator_or",           "operator_not",       "operator_join",
        "operator_random",       "operator_letter_of", "operator_length",
        "operator_contains",     "data_itemoflist",    "data_lengthoflist",
        "data_variable",         "data_itemnumoflist", "data_listcontainsitem",
        "data_listcontents",     "motion_xposition",   "motion_yposition",
        "motion_direction",      "looks_costumenumbername",
        "looks_backdropnumbername", "looks_size",      "sound_volume",
        "control_get_counter",   "sensing_touchingobject",
        "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_distanceto",    "sensing_answer",     "sensing_keypressed",
        "sensing_mousedown",     "sensing_mousex",     "sensing_mousey",
        "sensing_loudness",      "sensing_loud",       "sensing_timer",
        "sensing_of",            "sensing_current",    "sensing_dayssince2000",
        "sensing_username",      "argument_reporter_string_number",
        "argument_reporter_boolean",
    };
    for (ops) |s| {
        if (eql(op, s)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// contexts (C++ ProcInfo / TargetCtx / ProcEmitCtx)
// ---------------------------------------------------------------------------

const ProcInfo = struct {
    procId: u32 = 0,
    proccode: []const u8 = "",
    proccodeSid: mir.StrId = 0,
    warp: bool = false,
    argIds: []const []const u8 = &.{},
    argNames: []const []const u8 = &.{},
    defBlockId: []const u8 = "",
    bodyStart: ?[]const u8 = null,
};

const TargetCtx = struct {
    name: []const u8 = "",
    varMap: std.StringHashMap(u32),
    listMap: std.StringHashMap(u32),
    varNameMap: std.StringHashMap(u32),
    listNameMap: std.StringHashMap(u32),
    procs: std.ArrayList(ProcInfo),
    procByCode: std.StringHashMap(u32),
};

const ProcEmitCtx = struct {
    params: std.ArrayList(ValueId),
    byArgId: std.StringHashMap(ValueId),
    byArgName: std.StringHashMap(ValueId),
};

// ---------------------------------------------------------------------------
// yield / recursion analysis over emitted regions
// ---------------------------------------------------------------------------

fn regionHasYield(region: *const mir.Region) bool {
    for (region.ops) |*n| {
        if (n.effects.intersects(EffectMask.MAY_YIELD)) return true;
        const o = &n.op;
        switch (o.kind) {
            .yield => return true,
            .host => {
                if (host_ops.hostOpMayYield(o.host_op)) return true;
            },
            .ctrl_if => {
                if (regionHasYield(o.then_region)) return true;
                if (o.else_region) |er| {
                    if (regionHasYield(er)) return true;
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                if (regionHasYield(o.body)) return true;
            },
            .ctrl_while => {
                if (regionHasYield(o.cond_region) or regionHasYield(o.body_region)) return true;
            },
            else => {},
        }
    }
    return false;
}

fn regionCallsProc(region: *const mir.Region, pid: u32) bool {
    for (region.ops) |*n| {
        const o = &n.op;
        switch (o.kind) {
            .ctrl_call => {
                if (o.proc_id == pid) return true;
            },
            .ctrl_if => {
                if (regionCallsProc(o.then_region, pid)) return true;
                if (o.else_region) |er| {
                    if (regionCallsProc(er, pid)) return true;
                }
            },
            .ctrl_repeat, .ctrl_forever, .ctrl_for_each => {
                if (regionCallsProc(o.body, pid)) return true;
            },
            .ctrl_while => {
                if (regionCallsProc(o.cond_region, pid) or regionCallsProc(o.body_region, pid)) return true;
            },
            else => {},
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Lowerer (generic over the target's blocks map type)
// ---------------------------------------------------------------------------

fn Lowerer(comptime BlocksMap: type) type {
    return struct {
        const Self = @This();

        allocator: Allocator,
        module: *mir.Module,
        ctx: *const TargetCtx,
        blocks: *const BlocksMap,
        registry: ?*const ext.ExtensionRegistry,

        fn getBlock(self: *const Self, id: []const u8) ?sb3.Sb3Block {
            return self.blocks.get(id);
        }

        fn sourceRef(self: *const Self, block: *const sb3.Sb3Block) mir.SourceRef {
            return .{ .target = self.ctx.name, .block_id = block.id, .opcode = block.opcode };
        }

        fn extSpec(self: *const Self, opcode: []const u8) ?*const ext.ExtBlockSpec {
            const reg = self.registry orelse return null;
            return reg.get(opcode);
        }

        // const emission ----------------------------------------------------

        fn emitConstF64(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, n: f64) Allocator.Error!ValueId {
            const id = next_id.*;
            next_id.* += 1;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, mir.Op.constF64(n), id, .f64, TypeMask.fromF64(n)));
            return id;
        }

        fn emitConstBool(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, b: bool) Allocator.Error!ValueId {
            const id = next_id.*;
            next_id.* += 1;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, mir.Op.constBool(b), id, .bool, TypeMask.BOOLEAN));
            return id;
        }

        fn emitConstStr(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, s: []const u8) Allocator.Error!ValueId {
            const sid = try self.module.internString(self.allocator, s);
            const id = next_id.*;
            next_id.* += 1;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, mir.Op.constStr(sid), id, .str, TypeMask.STRING));
            return id;
        }

        fn emitCastBool(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, v: ValueId) Allocator.Error!ValueId {
            const id = next_id.*;
            next_id.* += 1;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, mir.Op.castToBool(v), id, .bool, TypeMask.BOOLEAN));
            return id;
        }

        fn emitCastNum(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, v: ValueId) Allocator.Error!ValueId {
            const id = next_id.*;
            next_id.* += 1;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, mir.Op.castToNum(v), id, .f64, TypeMask.NUMBER_OR_NAN));
            return id;
        }

        fn pushSingle(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, op: mir.Op, ty: ValType, mask: TypeMask) Allocator.Error!ValueId {
            const id = next_id.*;
            next_id.* += 1;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, op, id, ty, mask));
            return id;
        }

        fn emitHostReporter(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, op: HostOp, args: []const ValueId) Allocator.Error!ValueId {
            const id = next_id.*;
            next_id.* += 1;
            const owned_args = try self.allocator.dupe(ValueId, args);
            const rt = host_ops.hostOpResultType(op);
            const ty: ValType = if (rt) |r| r.ty else .any;
            const mask: TypeMask = if (rt) |r| r.mask else TypeMask.ANY;
            try ops.append(self.allocator, try mir.OpNode.single(self.allocator, mir.Op.host(op, owned_args), id, ty, mask));
            return id;
        }

        fn emitHostStmt(self: *Self, ops: *std.ArrayList(mir.OpNode), op: HostOp, args: []const ValueId, src: ?mir.SourceRef) Allocator.Error!void {
            const owned_args = try self.allocator.dupe(ValueId, args);
            var node = mir.OpNode.makeVoid(mir.Op.host(op, owned_args));
            node.source = src;
            try ops.append(self.allocator, node);
        }

        fn collectUnknownFields(self: *Self, block: *const sb3.Sb3Block) Allocator.Error![]mir.StrPair {
            var out: std.ArrayList(mir.StrPair) = .empty;
            errdefer out.deinit(self.allocator);
            const keys = try sortedKeys(self.allocator, block.fields);
            defer self.allocator.free(keys);
            for (keys) |k| {
                var v_opt = try fieldStr(self.allocator, block, k, 0);
                if (v_opt == null) v_opt = fieldId(block, k);
                const v = v_opt orelse "";
                try out.append(self.allocator, .{
                    .first = try self.module.internString(self.allocator, k),
                    .second = try self.module.internString(self.allocator, v),
                });
            }
            return out.toOwnedSlice(self.allocator);
        }

        fn emitJsonLiteral(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, v: JsonValue) Allocator.Error!ValueId {
            return switch (v) {
                .number => self.emitConstF64(ops, next_id, v.number),
                .bool => |b| self.emitConstBool(ops, next_id, b),
                .string => |s| blk: {
                    if (s.len == 0) break :blk self.emitConstStr(ops, next_id, s);
                    const n = parseEsNumber(s);
                    if (std.math.isNan(n)) {
                        break :blk self.emitConstStr(ops, next_id, s);
                    }
                    break :blk self.emitConstF64(ops, next_id, n);
                },
                else => self.emitConstF64(ops, next_id, 0.0),
            };
        }

        // field resolution --------------------------------------------------

        fn varByField(self: *Self, block: *const sb3.Sb3Block, key: []const u8) Allocator.Error!?u32 {
            if (fieldId(block, key)) |sid| {
                if (self.ctx.varMap.get(sid)) |id| return id;
            }
            if (try fieldStr(self.allocator, block, key, 0)) |nm| {
                if (self.ctx.varMap.get(nm)) |id| return id;
                if (self.ctx.varNameMap.get(nm)) |id| return id;
            }
            return null;
        }

        fn listByField(self: *Self, block: *const sb3.Sb3Block, key: []const u8) Allocator.Error!?u32 {
            if (fieldId(block, key)) |sid| {
                if (self.ctx.listMap.get(sid)) |id| return id;
            }
            if (try fieldStr(self.allocator, block, key, 0)) |nm| {
                if (self.ctx.listMap.get(nm)) |id| return id;
                if (self.ctx.listNameMap.get(nm)) |id| return id;
            }
            return null;
        }

        // value resolution --------------------------------------------------

        fn resolveValue(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, key: []const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, depth: usize) Allocator.Error!?ValueId {
            const arr = inputArray(block, key) orelse return null;
            // candidates: primary [1], then shadow [2]
            var ci: usize = 1;
            while (ci < arr.len and ci <= 2) : (ci += 1) {
                const cand = arr[ci];
                switch (cand) {
                    .null => continue,
                    .string => |s| {
                        if (s.len == 0) continue;
                        if (self.blocks.get(s) != null) {
                            if (try self.lowerReporterBlock(ops, s, next_id, proc_ctx, depth + 1)) |v| return v;
                            continue;
                        }
                        return try self.emitJsonLiteral(ops, next_id, cand);
                    },
                    .array => |inner| {
                        if (inner.len == 0) continue;
                        var code: u64 = 0;
                        switch (inner[0]) {
                            .number => |d| {
                                // C++ casts when d <= 1.8446744073709552e19;
                                // that bound is 2^64 as f64, where the C++
                                // cast is UB -- guard with `< 2^64` here.
                                if (d >= 0.0 and @trunc(d) == d and d < 18446744073709551616.0) {
                                    code = @intFromFloat(d);
                                }
                            },
                            else => {},
                        }
                        if (code == 12) {
                            var sid: ?[]const u8 = null;
                            if (inner.len >= 3) {
                                switch (inner[2]) {
                                    .string => |s2| sid = s2,
                                    else => {},
                                }
                            }
                            var name: []const u8 = "";
                            if (inner.len >= 2) {
                                switch (inner[1]) {
                                    .string => |s| name = s,
                                    else => {},
                                }
                            }
                            const maps = [_]*const std.StringHashMap(u32){ &self.ctx.varMap, &self.ctx.varNameMap };
                            for (maps) |m| {
                                const probe = sid orelse name;
                                if (m.get(probe)) |vid| {
                                    return try self.pushSingle(ops, next_id, mir.Op.varGet(vid), .any, TypeMask.ANY);
                                }
                                if (sid != null) {
                                    if (m.get(name)) |vid| {
                                        return try self.pushSingle(ops, next_id, mir.Op.varGet(vid), .any, TypeMask.ANY);
                                    }
                                }
                            }
                            return try self.emitConstStr(ops, next_id, name);
                        }
                        if (code == 13 or code == 11) {
                            var name: []const u8 = "";
                            if (inner.len >= 2) {
                                switch (inner[1]) {
                                    .string => |s| name = s,
                                    else => {},
                                }
                            }
                            return try self.emitConstStr(ops, next_id, name);
                        }
                        if (inner.len >= 2) return try self.emitJsonLiteral(ops, next_id, inner[1]);
                        continue;
                    },
                    .number, .bool => return try self.emitJsonLiteral(ops, next_id, cand),
                    .object => continue,
                }
            }
            return null;
        }

        fn resolveOrFalse(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, key: []const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx) Allocator.Error!ValueId {
            if (try self.resolveValue(ops, block, key, next_id, proc_ctx, 0)) |v| {
                return try self.emitCastBool(ops, next_id, v);
            }
            return try self.emitConstBool(ops, next_id, false);
        }

        fn resolveOrDefaultF64(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, key: []const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, def: f64) Allocator.Error!ValueId {
            if (try self.resolveValue(ops, block, key, next_id, proc_ctx, 0)) |v| return v;
            return try self.emitConstF64(ops, next_id, def);
        }

        fn resolveFieldConst(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, block: *const sb3.Sb3Block, field: []const u8, def: []const u8) Allocator.Error!ValueId {
            const v = (try fieldStr(self.allocator, block, field, 0)) orelse def;
            return try self.emitConstStr(ops, next_id, v);
        }

        fn resolveInputOrFieldStr(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, input_key: []const u8, field_key: []const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, def: []const u8) Allocator.Error!ValueId {
            if (try self.resolveValue(ops, block, input_key, next_id, proc_ctx, 0)) |v| return v;
            return try self.resolveFieldConst(ops, next_id, block, field_key, def);
        }

        fn resolveOrDefaultBroadcast(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, key: []const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx) Allocator.Error!ValueId {
            if (try self.resolveValue(ops, block, key, next_id, proc_ctx, 0)) |v| return v;
            return try self.emitConstStr(ops, next_id, "message1");
        }

        fn resolveVariableNameConst(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, block: *const sb3.Sb3Block, field_key: []const u8) Allocator.Error!ValueId {
            var v_opt = try fieldStr(self.allocator, block, field_key, 0);
            if (v_opt == null) v_opt = fieldId(block, field_key);
            return try self.emitConstStr(ops, next_id, v_opt orelse "variable");
        }

        // binary reporter helper --------------------------------------------

        fn emitBinary(self: *Self, ops: *std.ArrayList(mir.OpNode), next_id: *ValueId, block: *const sb3.Sb3Block, k1: []const u8, k2: []const u8, proc_ctx: ?*ProcEmitCtx, depth: usize, kind: mir.OpKind, ty: ValType, mask: TypeMask) Allocator.Error!?ValueId {
            const a = (try self.resolveValue(ops, block, k1, next_id, proc_ctx, depth)) orelse return null;
            const b = (try self.resolveValue(ops, block, k2, next_id, proc_ctx, depth)) orelse return null;
            return try self.pushSingle(ops, next_id, mir.Op.binary(kind, a, b), ty, mask);
        }

        // reporter lowering -------------------------------------------------

        fn lowerReporterBlock(self: *Self, ops: *std.ArrayList(mir.OpNode), block_id: []const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, depth: usize) Allocator.Error!?ValueId {
            if (depth > 128) return null;
            var blk = self.getBlock(block_id) orelse return null;
            return self.lowerReporterForBlock(ops, &blk, next_id, proc_ctx, depth);
        }

        fn lowerReporterForBlock(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, depth: usize) Allocator.Error!?ValueId {
            const alloc = self.allocator;
            if (isMenuOpcode(block.opcode)) {
                const v = (try menuValue(alloc, block)) orelse "";
                return try self.emitConstStr(ops, next_id, v);
            }
            if (self.extSpec(block.opcode)) |spec| {
                return try self.lowerExtReporter(ops, block, next_id, proc_ctx, depth, spec);
            }
            const op = block.opcode;

            if (eql(op, "operator_add")) return self.emitBinary(ops, next_id, block, "NUM1", "NUM2", proc_ctx, depth, .sc_add, .any, TypeMask.ANY);
            if (eql(op, "operator_subtract")) return self.emitBinary(ops, next_id, block, "NUM1", "NUM2", proc_ctx, depth, .sc_sub, .any, TypeMask.ANY);
            if (eql(op, "operator_multiply")) return self.emitBinary(ops, next_id, block, "NUM1", "NUM2", proc_ctx, depth, .sc_mul, .any, TypeMask.ANY);
            if (eql(op, "operator_divide")) return self.emitBinary(ops, next_id, block, "NUM1", "NUM2", proc_ctx, depth, .sc_div, .any, TypeMask.ANY);
            if (eql(op, "operator_mod")) return self.emitBinary(ops, next_id, block, "NUM1", "NUM2", proc_ctx, depth, .sc_mod, .any, TypeMask.ANY);
            if (eql(op, "operator_equals")) return self.emitBinary(ops, next_id, block, "OPERAND1", "OPERAND2", proc_ctx, depth, .sc_eq, .bool, TypeMask.BOOLEAN);
            if (eql(op, "operator_lt")) return self.emitBinary(ops, next_id, block, "OPERAND1", "OPERAND2", proc_ctx, depth, .sc_lt, .bool, TypeMask.BOOLEAN);
            if (eql(op, "operator_gt")) return self.emitBinary(ops, next_id, block, "OPERAND1", "OPERAND2", proc_ctx, depth, .sc_gt, .bool, TypeMask.BOOLEAN);
            if (eql(op, "operator_join")) return self.emitBinary(ops, next_id, block, "STRING1", "STRING2", proc_ctx, depth, .sc_join, .any, TypeMask.ANY);
            if (eql(op, "operator_random")) return self.emitBinary(ops, next_id, block, "FROM", "TO", proc_ctx, depth, .sc_random, .f64, TypeMask.NUMBER_OR_NAN);
            if (eql(op, "operator_letter_of")) return self.emitBinary(ops, next_id, block, "LETTER", "STRING", proc_ctx, depth, .sc_letter_of, .any, TypeMask.ANY);
            if (eql(op, "operator_contains")) return self.emitBinary(ops, next_id, block, "STRING1", "STRING2", proc_ctx, depth, .sc_str_contains, .bool, TypeMask.BOOLEAN);

            if (eql(op, "operator_round")) {
                const a = (try self.resolveValue(ops, block, "NUM", next_id, proc_ctx, depth)) orelse return null;
                const f = try self.emitCastNum(ops, next_id, a);
                return try self.pushSingle(ops, next_id, mir.Op.f64Round(f), .f64, TypeMask.NUMBER_OR_NAN);
            }
            if (eql(op, "operator_mathop")) {
                const op_name = (try fieldStr(alloc, block, "OPERATOR", 0)) orelse "abs";
                const a = (try self.resolveValue(ops, block, "NUM", next_id, proc_ctx, depth)) orelse return null;
                const f = try self.emitCastNum(ops, next_id, a);
                if (eqIgnoreCase(op_name, "abs")) return try self.pushSingle(ops, next_id, mir.Op.f64Abs(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "floor")) return try self.pushSingle(ops, next_id, mir.Op.f64Floor(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "ceiling") or eqIgnoreCase(op_name, "ceil")) return try self.pushSingle(ops, next_id, mir.Op.f64Ceil(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "sqrt")) return try self.pushSingle(ops, next_id, mir.Op.f64Sqrt(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "sin")) return try self.pushSingle(ops, next_id, mir.Op.f64Sin(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "cos")) return try self.pushSingle(ops, next_id, mir.Op.f64Cos(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "tan")) return try self.pushSingle(ops, next_id, mir.Op.f64Tan(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "asin")) return try self.pushSingle(ops, next_id, mir.Op.f64Asin(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "acos")) return try self.pushSingle(ops, next_id, mir.Op.f64Acos(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "atan")) return try self.pushSingle(ops, next_id, mir.Op.f64Atan(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "ln")) return try self.pushSingle(ops, next_id, mir.Op.f64Ln(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "log")) return try self.pushSingle(ops, next_id, mir.Op.f64Log10(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "e ^")) return try self.pushSingle(ops, next_id, mir.Op.f64Exp(f), .f64, TypeMask.NUMBER_OR_NAN);
                if (eqIgnoreCase(op_name, "10 ^")) return try self.pushSingle(ops, next_id, mir.Op.f64Pow10(f), .f64, TypeMask.NUMBER_OR_NAN);
                // Unknown mathop operator: preserve as ExtCall with ALL effects.
                const name_str = try std.fmt.allocPrint(alloc, "operator_mathop:{s}", .{op_name});
                const name_sid = try self.module.internString(alloc, name_str);
                const op_sid = try self.emitConstStr(ops, next_id, op_name);
                const id = next_id.*;
                next_id.* += 1;
                var node = try mir.OpNode.single(alloc, mir.Op.extCallFields(name_sid, try alloc.dupe(ValueId, &.{ op_sid, a }), &.{}), id, .any, TypeMask.ANY);
                node.effects = EffectMask.ALL;
                try ops.append(alloc, node);
                return id;
            }
            if (eql(op, "operator_and") or eql(op, "operator_or")) {
                const a = (try self.resolveValue(ops, block, "OPERAND1", next_id, proc_ctx, depth)) orelse return null;
                const b = (try self.resolveValue(ops, block, "OPERAND2", next_id, proc_ctx, depth)) orelse return null;
                const ab = try self.emitCastBool(ops, next_id, a);
                const bb = try self.emitCastBool(ops, next_id, b);
                return try self.pushSingle(ops, next_id, if (eql(op, "operator_and")) mir.Op.boolAnd(ab, bb) else mir.Op.boolOr(ab, bb), .bool, TypeMask.BOOLEAN);
            }
            if (eql(op, "operator_not")) {
                const a = (try self.resolveValue(ops, block, "OPERAND", next_id, proc_ctx, depth)) orelse return null;
                const ab = try self.emitCastBool(ops, next_id, a);
                return try self.pushSingle(ops, next_id, mir.Op.boolNot(ab), .bool, TypeMask.BOOLEAN);
            }
            if (eql(op, "operator_length")) {
                const a = (try self.resolveValue(ops, block, "STRING", next_id, proc_ctx, depth)) orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.scStrLen(a), .f64, TypeMask.NUMBER_OR_NAN);
            }

            if (eql(op, "data_itemoflist")) {
                const list = (try self.listByField(block, "LIST")) orelse return null;
                const idx = (try self.resolveValue(ops, block, "INDEX", next_id, proc_ctx, depth)) orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.listGet(list, idx), .any, TypeMask.ANY);
            }
            if (eql(op, "data_lengthoflist")) {
                const list = (try self.listByField(block, "LIST")) orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.listLen(list), .i64, TypeMask.NUMBER_INT);
            }
            if (eql(op, "data_variable")) {
                const v = (try self.varByField(block, "VARIABLE")) orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.varGet(v), .any, TypeMask.ANY);
            }
            if (eql(op, "data_itemnumoflist")) {
                const list = (try self.listByField(block, "LIST")) orelse return null;
                const item = (try self.resolveValue(ops, block, "ITEM", next_id, proc_ctx, depth)) orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.listIndexOf(list, item), .f64, TypeMask.NUMBER_OR_NAN);
            }
            if (eql(op, "data_listcontainsitem")) {
                const list = (try self.listByField(block, "LIST")) orelse return null;
                var item_opt = try self.resolveValue(ops, block, "ITEM", next_id, proc_ctx, depth);
                if (item_opt == null) {
                    const keys = try sortedKeys(alloc, block.inputs);
                    defer alloc.free(keys);
                    for (keys) |k| {
                        if (eql(k, "LIST") or eql(k, "SUBSTACK") or eql(k, "SUBSTACK2")) continue;
                        if (try self.resolveValue(ops, block, k, next_id, proc_ctx, depth)) |v| {
                            item_opt = v;
                            break;
                        }
                    }
                }
                const item = item_opt orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.listContains(list, item), .bool, TypeMask.BOOLEAN);
            }
            if (eql(op, "data_listcontents")) {
                const list = (try self.listByField(block, "LIST")) orelse return null;
                return try self.pushSingle(ops, next_id, mir.Op.listContents(list), .str, TypeMask.STRING);
            }

            if (eql(op, "motion_xposition")) return try self.emitHostReporter(ops, next_id, .MotionXPosition, &.{});
            if (eql(op, "motion_yposition")) return try self.emitHostReporter(ops, next_id, .MotionYPosition, &.{});
            if (eql(op, "motion_direction")) return try self.emitHostReporter(ops, next_id, .MotionDirection, &.{});
            if (eql(op, "looks_costumenumbername")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "NUMBER_NAME", "NUMBER_NAME", next_id, proc_ctx, "costume");
                return try self.emitHostReporter(ops, next_id, .LooksCostumeNumberName, &.{a});
            }
            if (eql(op, "looks_backdropnumbername")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "NUMBER_NAME", "NUMBER_NAME", next_id, proc_ctx, "backdrop");
                return try self.emitHostReporter(ops, next_id, .LooksBackdropNumberName, &.{a});
            }
            if (eql(op, "looks_size")) return try self.emitHostReporter(ops, next_id, .LooksSize, &.{});
            if (eql(op, "sound_volume")) return try self.emitHostReporter(ops, next_id, .SoundVolume, &.{});
            if (eql(op, "control_get_counter")) return try self.emitHostReporter(ops, next_id, .ControlGetCounter, &.{});
            if (eql(op, "sensing_touchingobject")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "TOUCHINGOBJECTMENU", "TOUCHINGOBJECTMENU", next_id, proc_ctx, "_mouse_");
                return try self.emitHostReporter(ops, next_id, .SensingTouchingObject, &.{a});
            }
            if (eql(op, "sensing_touchingcolor")) {
                const a = try self.resolveOrDefaultF64(ops, block, "COLOR", next_id, proc_ctx, 0.0);
                return try self.emitHostReporter(ops, next_id, .SensingTouchingColor, &.{a});
            }
            if (eql(op, "sensing_coloristouchingcolor")) {
                const a = try self.resolveOrDefaultF64(ops, block, "COLOR", next_id, proc_ctx, 0.0);
                const b = try self.resolveOrDefaultF64(ops, block, "COLOR2", next_id, proc_ctx, 0.0);
                return try self.emitHostReporter(ops, next_id, .SensingColorIsTouchingColor, &.{ a, b });
            }
            if (eql(op, "sensing_distanceto")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "DISTANCETOMENU", "DISTANCETOMENU", next_id, proc_ctx, "_mouse_");
                return try self.emitHostReporter(ops, next_id, .SensingDistanceTo, &.{a});
            }
            if (eql(op, "sensing_answer")) return try self.emitHostReporter(ops, next_id, .SensingAnswer, &.{});
            if (eql(op, "sensing_keypressed")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "KEY_OPTION", "KEY_OPTION", next_id, proc_ctx, "space");
                return try self.emitHostReporter(ops, next_id, .SensingKeyPressed, &.{a});
            }
            if (eql(op, "sensing_mousedown")) return try self.emitHostReporter(ops, next_id, .SensingMouseDown, &.{});
            if (eql(op, "sensing_mousex")) return try self.emitHostReporter(ops, next_id, .SensingMouseX, &.{});
            if (eql(op, "sensing_mousey")) return try self.emitHostReporter(ops, next_id, .SensingMouseY, &.{});
            if (eql(op, "sensing_loudness")) return try self.emitHostReporter(ops, next_id, .SensingLoudness, &.{});
            if (eql(op, "sensing_loud")) return try self.emitHostReporter(ops, next_id, .SensingLoud, &.{});
            if (eql(op, "sensing_timer")) return try self.emitHostReporter(ops, next_id, .SensingTimer, &.{});
            if (eql(op, "sensing_of")) {
                const prop = try self.resolveFieldConst(ops, next_id, block, "PROPERTY", "backdrop #");
                const obj = try self.resolveValue(ops, block, "OBJECT", next_id, proc_ctx, depth);
                const objv = obj orelse try self.emitConstStr(ops, next_id, "_stage_");
                return try self.emitHostReporter(ops, next_id, .SensingOf, &.{ prop, objv });
            }
            if (eql(op, "sensing_current")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "CURRENTMENU", "CURRENTMENU", next_id, proc_ctx, "YEAR");
                return try self.emitHostReporter(ops, next_id, .SensingCurrent, &.{a});
            }
            if (eql(op, "sensing_dayssince2000")) return try self.emitHostReporter(ops, next_id, .SensingDaysSince2000, &.{});
            if (eql(op, "sensing_username")) return try self.emitHostReporter(ops, next_id, .SensingUsername, &.{});

            if (eql(op, "argument_reporter_string_number") or eql(op, "argument_reporter_boolean")) {
                if (proc_ctx) |pc| {
                    const name = (try fieldStr(alloc, block, "VALUE", 0)) orelse "";
                    if (pc.byArgName.get(name)) |v| return v;
                }
                if (eql(op, "argument_reporter_boolean")) return try self.emitConstBool(ops, next_id, false);
                return try self.emitConstStr(ops, next_id, "");
            }

            // Unknown reporter -> ExtCall preserving inputs & fields with ALL.
            {
                var args: std.ArrayList(ValueId) = .empty;
                errdefer args.deinit(alloc);
                const input_keys = try sortedKeys(alloc, block.inputs);
                defer alloc.free(input_keys);
                for (input_keys) |k| {
                    if (eql(k, "SUBSTACK") or eql(k, "SUBSTACK2") or eql(k, "custom_block")) continue;
                    if (try self.resolveValue(ops, block, k, next_id, proc_ctx, depth + 1)) |v| {
                        try args.append(alloc, v);
                    }
                }
                const args_slice = try args.toOwnedSlice(alloc);
                const fields = try self.collectUnknownFields(block);
                const opcode_sid = try self.module.internString(alloc, block.opcode);
                const id = next_id.*;
                next_id.* += 1;
                var node = try mir.OpNode.single(alloc, mir.Op.extCallFields(opcode_sid, args_slice, fields), id, .any, TypeMask.ANY);
                node.effects = EffectMask.ALL;
                try ops.append(alloc, node);
                return id;
            }
        }

        // extensions --------------------------------------------------------

        fn lowerExtReporter(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, depth: usize, spec: *const ext.ExtBlockSpec) Allocator.Error!ValueId {
            const alloc = self.allocator;
            var args: std.ArrayList(ValueId) = .empty;
            errdefer args.deinit(alloc);
            for (spec.input_names) |name| {
                if (try self.resolveValue(ops, block, name, next_id, proc_ctx, depth + 1)) |v| {
                    try args.append(alloc, v);
                } else {
                    try args.append(alloc, try self.emitConstStr(ops, next_id, ""));
                }
            }
            const args_slice = try args.toOwnedSlice(alloc);
            var fields: std.ArrayList(mir.StrPair) = .empty;
            errdefer fields.deinit(alloc);
            for (spec.field_names) |name| {
                const v = (try fieldStr(alloc, block, name, 0)) orelse "";
                try fields.append(alloc, .{
                    .first = try self.module.internString(alloc, name),
                    .second = try self.module.internString(alloc, v),
                });
            }
            const fields_slice = try fields.toOwnedSlice(alloc);
            const opcode_sid = try self.module.internString(alloc, spec.opcode);
            const id = next_id.*;
            next_id.* += 1;
            const ty: ValType = if (spec.result_type) |r| r.val_type else .any;
            const mask: TypeMask = if (spec.result_type) |r| r.mask else TypeMask.ANY;
            var node = try mir.OpNode.single(alloc, mir.Op.extCallFields(opcode_sid, args_slice, fields_slice), id, ty, mask);
            node.effects = spec.effects;
            try ops.append(alloc, node);
            return id;
        }

        fn lowerExtStmt(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, spec: *const ext.ExtBlockSpec, src: ?mir.SourceRef) Allocator.Error!void {
            const alloc = self.allocator;
            var args: std.ArrayList(ValueId) = .empty;
            errdefer args.deinit(alloc);
            for (spec.input_names) |name| {
                if (try self.resolveValue(ops, block, name, next_id, proc_ctx, 0)) |v| {
                    try args.append(alloc, v);
                } else {
                    try args.append(alloc, try self.emitConstStr(ops, next_id, ""));
                }
            }
            const args_slice = try args.toOwnedSlice(alloc);
            var fields: std.ArrayList(mir.StrPair) = .empty;
            errdefer fields.deinit(alloc);
            for (spec.field_names) |name| {
                const v = (try fieldStr(alloc, block, name, 0)) orelse "";
                try fields.append(alloc, .{
                    .first = try self.module.internString(alloc, name),
                    .second = try self.module.internString(alloc, v),
                });
            }
            const fields_slice = try fields.toOwnedSlice(alloc);
            const opcode_sid = try self.module.internString(alloc, spec.opcode);
            var node = mir.OpNode.makeVoid(mir.Op.extCallFields(opcode_sid, args_slice, fields_slice));
            node.effects = spec.effects;
            node.source = src;
            try ops.append(alloc, node);
        }

        fn emitUnknownExtStmt(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, src: ?mir.SourceRef) Allocator.Error!void {
            const alloc = self.allocator;
            var args: std.ArrayList(ValueId) = .empty;
            errdefer args.deinit(alloc);
            const keys = try sortedKeys(alloc, block.inputs);
            defer alloc.free(keys);
            for (keys) |k| {
                if (eql(k, "SUBSTACK") or eql(k, "SUBSTACK2") or eql(k, "custom_block")) continue;
                if (try self.resolveValue(ops, block, k, next_id, proc_ctx, 0)) |v| {
                    try args.append(alloc, v);
                }
            }
            const args_slice = try args.toOwnedSlice(alloc);
            const fields = try self.collectUnknownFields(block);
            const opcode_sid = try self.module.internString(alloc, block.opcode);
            var node = mir.OpNode.makeVoid(mir.Op.extCallFields(opcode_sid, args_slice, fields));
            node.effects = EffectMask.ALL;
            node.source = src;
            try ops.append(alloc, node);
        }

        fn emitHostFallback(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx) Allocator.Error!void {
            try self.emitUnknownExtStmt(ops, block, next_id, proc_ctx, self.sourceRef(block));
        }

        // pen ---------------------------------------------------------------

        fn tryEmitPenStmt(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx, src: ?mir.SourceRef) Allocator.Error!bool {
            var op_opt: ?HostOp = null;
            if (eqIgnoreCase(block.opcode, "pen_clear")) {
                op_opt = .PenClear;
            } else if (eqIgnoreCase(block.opcode, "pen_stamp")) {
                op_opt = .PenStamp;
            } else if (eqIgnoreCase(block.opcode, "pen_pendown")) {
                op_opt = .PenDown;
            } else if (eqIgnoreCase(block.opcode, "pen_penup")) {
                op_opt = .PenUp;
            } else if (eqIgnoreCase(block.opcode, "pen_setpencolortocolor")) {
                op_opt = .PenSetColorToColor;
            } else if (eqIgnoreCase(block.opcode, "pen_changepencolorparamby")) {
                op_opt = .PenChangeColorParamBy;
            } else if (eqIgnoreCase(block.opcode, "pen_setpencolorparamto")) {
                op_opt = .PenSetColorParamTo;
            } else if (eqIgnoreCase(block.opcode, "pen_changepensizeby")) {
                op_opt = .PenChangeSizeBy;
            } else if (eqIgnoreCase(block.opcode, "pen_setpensizeto")) {
                op_opt = .PenSetSizeTo;
            } else if (eqIgnoreCase(block.opcode, "pen_setpenhuetonumber")) {
                op_opt = .PenSetHueLegacy;
            } else if (eqIgnoreCase(block.opcode, "pen_changepenhueby")) {
                op_opt = .PenChangeHueLegacy;
            } else if (eqIgnoreCase(block.opcode, "pen_setpenshadetonumber")) {
                op_opt = .PenSetShadeLegacy;
            } else if (eqIgnoreCase(block.opcode, "pen_changepenshadeby")) {
                op_opt = .PenChangeShadeLegacy;
            } else return false;

            const op = op_opt.?;
            if (op == .PenClear or op == .PenStamp or op == .PenDown or op == .PenUp) {
                try self.emitHostStmt(ops, op, &.{}, src);
            } else if (op == .PenSetColorToColor) {
                const a = try self.resolveOrDefaultF64(ops, block, "COLOR", next_id, proc_ctx, 0.0);
                try self.emitHostStmt(ops, op, &.{a}, src);
            } else if (op == .PenChangeColorParamBy or op == .PenSetColorParamTo) {
                var p = try self.resolveInputOrFieldStr(ops, block, "COLOR_PARAM", "COLOR_PARAM", next_id, proc_ctx, "color");
                const v_key: []const u8 = if (block.inputs.get("VALUE") != null) "VALUE" else if (block.inputs.get("value") != null) "value" else "VALUE";
                const v = try self.resolveOrDefaultF64(ops, block, v_key, next_id, proc_ctx, 10.0);
                if (block.inputs.get("COLOR_PARAM") == null and block.fields.get("COLOR_PARAM") == null) {
                    p = try self.resolveInputOrFieldStr(ops, block, "colorParam", "colorParam", next_id, proc_ctx, "color");
                }
                try self.emitHostStmt(ops, op, &.{ p, v }, src);
            } else if (op == .PenChangeSizeBy or op == .PenSetSizeTo) {
                const s_key: []const u8 = if (block.inputs.get("SIZE") != null) "SIZE" else if (block.inputs.get("size") != null) "size" else "SIZE";
                const a = try self.resolveOrDefaultF64(ops, block, s_key, next_id, proc_ctx, 1.0);
                try self.emitHostStmt(ops, op, &.{a}, src);
            } else {
                var v_key: []const u8 = "VALUE";
                if (block.inputs.get("VALUE") != null) {
                    v_key = "VALUE";
                } else if (block.inputs.get("HUE") != null) {
                    v_key = "HUE";
                } else if (block.inputs.get("SHADE") != null) {
                    v_key = "SHADE";
                }
                const a = try self.resolveOrDefaultF64(ops, block, v_key, next_id, proc_ctx, 10.0);
                try self.emitHostStmt(ops, op, &.{a}, src);
            }
            return true;
        }

        // statement chains --------------------------------------------------

        fn emitChain(self: *Self, ops: *std.ArrayList(mir.OpNode), start: ?[]const u8, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx) Allocator.Error!void {
            var cur = start;
            var visited = std.StringHashMap(void).init(self.allocator);
            defer visited.deinit();
            while (cur) |cur_id| {
                if (visited.get(cur_id) != null) break;
                try visited.put(cur_id, {});
                var blk = self.getBlock(cur_id) orelse break;
                const next = blk.next;
                try self.emitSingle(ops, &blk, next_id, proc_ctx);
                cur = next;
            }
        }

        fn makeRegion(self: *Self, ops_list: *std.ArrayList(mir.OpNode)) Allocator.Error!*mir.Region {
            const r = try self.allocator.create(mir.Region);
            r.* = .{ .ops = try ops_list.toOwnedSlice(self.allocator) };
            return r;
        }

        fn pushVoid(self: *Self, ops: *std.ArrayList(mir.OpNode), op: mir.Op, src: ?mir.SourceRef) Allocator.Error!void {
            var node = mir.OpNode.makeVoid(op);
            node.source = src;
            try ops.append(self.allocator, node);
        }

        // single statement --------------------------------------------------

        fn emitSingle(self: *Self, ops: *std.ArrayList(mir.OpNode), block: *const sb3.Sb3Block, next_id: *ValueId, proc_ctx: ?*ProcEmitCtx) Allocator.Error!void {
            const alloc = self.allocator;
            const src: mir.SourceRef = self.sourceRef(block);
            const op = block.opcode;

            if (self.extSpec(op)) |spec| {
                try self.lowerExtStmt(ops, block, next_id, proc_ctx, spec, src);
                for ([_][]const u8{ "SUBSTACK", "SUBSTACK2" }) |key| {
                    if (substackId(block, key)) |sub| try self.emitChain(ops, sub, next_id, proc_ctx);
                }
                return;
            }
            if (startsWithIgnoreCase(op, "pen_")) {
                if (try self.tryEmitPenStmt(ops, block, next_id, proc_ctx, src)) return;
            }

            if (eql(op, "data_setvariableto")) {
                const v = (try self.varByField(block, "VARIABLE")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                const val = (try self.resolveValue(ops, block, "VALUE", next_id, proc_ctx, 0)) orelse return;
                try self.pushVoid(ops, mir.Op.varSet(v, val), src);
                return;
            }
            if (eql(op, "data_changevariableby")) {
                const v = (try self.varByField(block, "VARIABLE")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                const delta_opt = try self.resolveValue(ops, block, "VALUE", next_id, proc_ctx, 0);
                const delta = delta_opt orelse try self.emitConstF64(ops, next_id, 0.0);
                const cur_id = next_id.*;
                next_id.* += 1;
                {
                    var node = try mir.OpNode.single(alloc, mir.Op.varGet(v), cur_id, .any, TypeMask.ANY);
                    node.source = src;
                    try ops.append(alloc, node);
                }
                const sum = next_id.*;
                next_id.* += 1;
                try ops.append(alloc, try mir.OpNode.single(alloc, mir.Op.scAdd(cur_id, delta), sum, .any, TypeMask.ANY));
                try self.pushVoid(ops, mir.Op.varSet(v, sum), src);
                return;
            }
            if (eql(op, "data_replaceitemoflist")) {
                const list = (try self.listByField(block, "LIST")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                const idx_opt = try self.resolveValue(ops, block, "INDEX", next_id, proc_ctx, 0);
                const index = idx_opt orelse try self.emitConstF64(ops, next_id, 1.0);
                const val_opt = try self.resolveValue(ops, block, "ITEM", next_id, proc_ctx, 0);
                const value = val_opt orelse try self.emitConstF64(ops, next_id, 0.0);
                try self.pushVoid(ops, mir.Op.listReplace(list, index, value), src);
                return;
            }
            if (eql(op, "data_addtolist")) {
                const list = (try self.listByField(block, "LIST")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                const val_opt = try self.resolveValue(ops, block, "ITEM", next_id, proc_ctx, 0);
                const value = val_opt orelse try self.emitConstF64(ops, next_id, 0.0);
                try self.pushVoid(ops, mir.Op.listPush(list, value), src);
                return;
            }
            if (eql(op, "data_deleteoflist")) {
                const list = (try self.listByField(block, "LIST")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                // Static "all" -> ListDeleteAll.
                var is_all = false;
                if (inputArray(block, "INDEX")) |arr| {
                    if (arr.len >= 2) {
                        switch (arr[1]) {
                            .string => |s| {
                                if (self.blocks.get(s) == null and eqIgnoreCase(s, "all")) is_all = true;
                            },
                            .array => |inner| {
                                if (inner.len >= 2) {
                                    switch (inner[1]) {
                                        .string => |s| {
                                            if (eqIgnoreCase(s, "all")) is_all = true;
                                        },
                                        else => {},
                                    }
                                }
                            },
                            else => {},
                        }
                    }
                }
                if (is_all) {
                    try self.pushVoid(ops, mir.Op.listDeleteAll(list), src);
                    return;
                }
                const idx_opt = try self.resolveValue(ops, block, "INDEX", next_id, proc_ctx, 0);
                const index = idx_opt orelse try self.emitConstF64(ops, next_id, 1.0);
                try self.pushVoid(ops, mir.Op.listDelete(list, index), src);
                return;
            }
            if (eql(op, "data_deletealloflist")) {
                const list = (try self.listByField(block, "LIST")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                try self.pushVoid(ops, mir.Op.listDeleteAll(list), src);
                return;
            }
            if (eql(op, "data_insertatlist")) {
                const list = (try self.listByField(block, "LIST")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                const idx_opt = try self.resolveValue(ops, block, "INDEX", next_id, proc_ctx, 0);
                const index = idx_opt orelse try self.emitConstF64(ops, next_id, 1.0);
                const val_opt = try self.resolveValue(ops, block, "ITEM", next_id, proc_ctx, 0);
                const value = val_opt orelse try self.emitConstStr(ops, next_id, "");
                try self.pushVoid(ops, mir.Op.listInsert(list, index, value), src);
                return;
            }
            if (eql(op, "data_showvariable")) {
                try self.emitHostStmt(ops, .DataShowVariable, &.{try self.resolveVariableNameConst(ops, next_id, block, "VARIABLE")}, src);
                return;
            }
            if (eql(op, "data_hidevariable")) {
                try self.emitHostStmt(ops, .DataHideVariable, &.{try self.resolveVariableNameConst(ops, next_id, block, "VARIABLE")}, src);
                return;
            }
            if (eql(op, "data_showlist")) {
                try self.emitHostStmt(ops, .DataShowList, &.{try self.resolveVariableNameConst(ops, next_id, block, "LIST")}, src);
                return;
            }
            if (eql(op, "data_hidelist")) {
                try self.emitHostStmt(ops, .DataHideList, &.{try self.resolveVariableNameConst(ops, next_id, block, "LIST")}, src);
                return;
            }

            if (eql(op, "control_if")) {
                const cond = try self.resolveOrFalse(ops, block, "CONDITION", next_id, proc_ctx);
                var then_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer then_ops.deinit(alloc);
                try self.emitChain(&then_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                const then_region = try self.makeRegion(&then_ops);
                try self.pushVoid(ops, mir.Op.ctrlIf(cond, then_region), src);
                return;
            }
            if (eql(op, "control_if_else")) {
                const cond = try self.resolveOrFalse(ops, block, "CONDITION", next_id, proc_ctx);
                var then_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer then_ops.deinit(alloc);
                try self.emitChain(&then_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                const then_region = try self.makeRegion(&then_ops);
                var else_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer else_ops.deinit(alloc);
                try self.emitChain(&else_ops, substackId(block, "SUBSTACK2"), next_id, proc_ctx);
                const else_region = try self.makeRegion(&else_ops);
                try self.pushVoid(ops, mir.Op.ctrlIfElse(cond, then_region, else_region), src);
                return;
            }
            if (eql(op, "control_repeat")) {
                const cnt_opt = try self.resolveValue(ops, block, "TIMES", next_id, proc_ctx, 0);
                const count = cnt_opt orelse try self.emitConstF64(ops, next_id, 0.0);
                var body_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer body_ops.deinit(alloc);
                try self.emitChain(&body_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                const body = try self.makeRegion(&body_ops);
                try self.pushVoid(ops, mir.Op.ctrlRepeat(count, &.{}, body), src);
                return;
            }
            if (eql(op, "control_for_each") or eql(op, "control_for")) {
                const v = (try self.varByField(block, "VARIABLE")) orelse {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                    return;
                };
                const cnt_opt = try self.resolveValue(ops, block, "VALUE", next_id, proc_ctx, 0);
                const count = cnt_opt orelse try self.emitConstF64(ops, next_id, 0.0);
                var body_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer body_ops.deinit(alloc);
                try self.emitChain(&body_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                const body = try self.makeRegion(&body_ops);
                try self.pushVoid(ops, mir.Op.ctrlForEach(v, count, &.{}, body), src);
                return;
            }
            if (eql(op, "control_repeat_until")) {
                var cond_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer cond_ops.deinit(alloc);
                const c = try self.resolveOrFalse(&cond_ops, block, "CONDITION", next_id, proc_ctx);
                const n = next_id.*;
                next_id.* += 1;
                try cond_ops.append(alloc, try mir.OpNode.single(alloc, mir.Op.boolNot(c), n, .bool, TypeMask.BOOLEAN));
                try cond_ops.append(alloc, mir.OpNode.makeVoid(mir.Op.ctrlYieldValues(try alloc.dupe(ValueId, &.{n}))));
                const cond_region = try self.makeRegion(&cond_ops);
                var body_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer body_ops.deinit(alloc);
                try self.emitChain(&body_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                const body = try self.makeRegion(&body_ops);
                try self.pushVoid(ops, mir.Op.ctrlWhile(&.{}, cond_region, body), src);
                return;
            }
            if (eql(op, "control_while")) {
                var cond_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer cond_ops.deinit(alloc);
                const c = try self.resolveOrFalse(&cond_ops, block, "CONDITION", next_id, proc_ctx);
                try cond_ops.append(alloc, mir.OpNode.makeVoid(mir.Op.ctrlYieldValues(try alloc.dupe(ValueId, &.{c}))));
                const cond_region = try self.makeRegion(&cond_ops);
                var body_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer body_ops.deinit(alloc);
                try self.emitChain(&body_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                const body = try self.makeRegion(&body_ops);
                try self.pushVoid(ops, mir.Op.ctrlWhile(&.{}, cond_region, body), src);
                return;
            }
            if (eql(op, "control_forever")) {
                var body_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer body_ops.deinit(alloc);
                try self.emitChain(&body_ops, substackId(block, "SUBSTACK"), next_id, proc_ctx);
                try body_ops.append(alloc, mir.OpNode.makeVoid(mir.Op.makeYield(mir.YieldKind.loop())));
                const body = try self.makeRegion(&body_ops);
                try self.pushVoid(ops, mir.Op.ctrlForever(&.{}, body), src);
                return;
            }
            if (eql(op, "control_wait")) {
                _ = try self.resolveValue(ops, block, "DURATION", next_id, proc_ctx, 0);
                try self.pushVoid(ops, mir.Op.makeYield(mir.YieldKind.wait_poll(.wait_secs)), src);
                return;
            }
            if (eql(op, "control_stop")) {
                const opt_str = (try fieldStr(alloc, block, "STOP_OPTION", 0)) orelse "this script";
                var kind: mir.StopKind = .this_script;
                if (containsIgnoreCase(opt_str, "other")) {
                    kind = .other_scripts_in_sprite;
                } else if (containsIgnoreCase(opt_str, "all")) {
                    kind = .all;
                }
                try self.pushVoid(ops, mir.Op.ctrlStop(kind), src);
                return;
            }
            if (eql(op, "control_wait_until")) {
                var cond_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer cond_ops.deinit(alloc);
                const c = try self.resolveOrFalse(&cond_ops, block, "CONDITION", next_id, proc_ctx);
                const n = next_id.*;
                next_id.* += 1;
                try cond_ops.append(alloc, try mir.OpNode.single(alloc, mir.Op.boolNot(c), n, .bool, TypeMask.BOOLEAN));
                try cond_ops.append(alloc, mir.OpNode.makeVoid(mir.Op.ctrlYieldValues(try alloc.dupe(ValueId, &.{n}))));
                const cond_region = try self.makeRegion(&cond_ops);
                var body_ops: std.ArrayList(mir.OpNode) = .empty;
                errdefer body_ops.deinit(alloc);
                try body_ops.append(alloc, mir.OpNode.makeVoid(mir.Op.makeYield(mir.YieldKind.loop())));
                const body = try self.makeRegion(&body_ops);
                try self.pushVoid(ops, mir.Op.ctrlWhile(&.{}, cond_region, body), src);
                return;
            }
            if (eql(op, "control_create_clone_of")) {
                const a = try self.resolveInputOrFieldStr(ops, block, "CLONE_OPTION", "CLONE_OPTION", next_id, proc_ctx, "_myself_");
                try self.emitHostStmt(ops, .ControlCreateCloneOf, &.{a}, src);
                return;
            }
            if (eql(op, "control_delete_this_clone")) {
                try self.pushVoid(ops, mir.Op.ctrlStop(.delete_clone), src);
                return;
            }
            if (eql(op, "control_incr_counter")) {
                try self.emitHostStmt(ops, .ControlIncrCounter, &.{}, src);
                return;
            }
            if (eql(op, "control_clear_counter")) {
                try self.emitHostStmt(ops, .ControlClearCounter, &.{}, src);
                return;
            }
            if (eql(op, "event_broadcast")) {
                const a = try self.resolveOrDefaultBroadcast(ops, block, "BROADCAST_INPUT", next_id, proc_ctx);
                try self.emitHostStmt(ops, .EventBroadcast, &.{a}, src);
                return;
            }
            if (eql(op, "event_broadcastandwait")) {
                const a = try self.resolveOrDefaultBroadcast(ops, block, "BROADCAST_INPUT", next_id, proc_ctx);
                try self.emitHostStmt(ops, .EventBroadcastAndWait, &.{a}, src);
                return;
            }

            // Motion
            if (eql(op, "motion_movesteps")) {
                try self.emitHostStmt(ops, .MotionMoveSteps, &.{try self.resolveOrDefaultF64(ops, block, "STEPS", next_id, proc_ctx, 10.0)}, src);
                return;
            }
            if (eql(op, "motion_turnright")) {
                try self.emitHostStmt(ops, .MotionTurnRight, &.{try self.resolveOrDefaultF64(ops, block, "DEGREES", next_id, proc_ctx, 15.0)}, src);
                return;
            }
            if (eql(op, "motion_turnleft")) {
                try self.emitHostStmt(ops, .MotionTurnLeft, &.{try self.resolveOrDefaultF64(ops, block, "DEGREES", next_id, proc_ctx, 15.0)}, src);
                return;
            }
            if (eql(op, "motion_goto")) {
                try self.emitHostStmt(ops, .MotionGoto, &.{try self.resolveInputOrFieldStr(ops, block, "TO", "TO", next_id, proc_ctx, "_mouse_")}, src);
                return;
            }
            if (eql(op, "motion_gotoxy")) {
                const x = try self.resolveOrDefaultF64(ops, block, "X", next_id, proc_ctx, 0.0);
                const y = try self.resolveOrDefaultF64(ops, block, "Y", next_id, proc_ctx, 0.0);
                try self.emitHostStmt(ops, .MotionGotoXY, &.{ x, y }, src);
                return;
            }
            if (eql(op, "motion_glideto")) {
                const s = try self.resolveOrDefaultF64(ops, block, "SECS", next_id, proc_ctx, 1.0);
                const to = try self.resolveInputOrFieldStr(ops, block, "TO", "TO", next_id, proc_ctx, "_mouse_");
                try self.emitHostStmt(ops, .MotionGlideTo, &.{ s, to }, src);
                return;
            }
            if (eql(op, "motion_glidesecstoxy")) {
                const s = try self.resolveOrDefaultF64(ops, block, "SECS", next_id, proc_ctx, 1.0);
                const x = try self.resolveOrDefaultF64(ops, block, "X", next_id, proc_ctx, 0.0);
                const y = try self.resolveOrDefaultF64(ops, block, "Y", next_id, proc_ctx, 0.0);
                try self.emitHostStmt(ops, .MotionGlideSecsToXY, &.{ s, x, y }, src);
                return;
            }
            if (eql(op, "motion_pointindirection")) {
                try self.emitHostStmt(ops, .MotionPointInDirection, &.{try self.resolveOrDefaultF64(ops, block, "DIRECTION", next_id, proc_ctx, 90.0)}, src);
                return;
            }
            if (eql(op, "motion_pointtowards")) {
                try self.emitHostStmt(ops, .MotionPointTowards, &.{try self.resolveInputOrFieldStr(ops, block, "TOWARDS", "TOWARDS", next_id, proc_ctx, "_mouse_")}, src);
                return;
            }
            if (eql(op, "motion_changexby")) {
                try self.emitHostStmt(ops, .MotionChangeXBy, &.{try self.resolveOrDefaultF64(ops, block, "DX", next_id, proc_ctx, 10.0)}, src);
                return;
            }
            if (eql(op, "motion_setx")) {
                try self.emitHostStmt(ops, .MotionSetX, &.{try self.resolveOrDefaultF64(ops, block, "X", next_id, proc_ctx, 0.0)}, src);
                return;
            }
            if (eql(op, "motion_changeyby")) {
                try self.emitHostStmt(ops, .MotionChangeYBy, &.{try self.resolveOrDefaultF64(ops, block, "DY", next_id, proc_ctx, 10.0)}, src);
                return;
            }
            if (eql(op, "motion_sety")) {
                try self.emitHostStmt(ops, .MotionSetY, &.{try self.resolveOrDefaultF64(ops, block, "Y", next_id, proc_ctx, 0.0)}, src);
                return;
            }
            if (eql(op, "motion_ifonedgebounce")) {
                try self.emitHostStmt(ops, .MotionIfOnEdgeBounce, &.{}, src);
                return;
            }
            if (eql(op, "motion_setrotationstyle")) {
                try self.emitHostStmt(ops, .MotionSetRotationStyle, &.{try self.resolveInputOrFieldStr(ops, block, "STYLE", "STYLE", next_id, proc_ctx, "left-right")}, src);
                return;
            }

            // Looks
            if (eql(op, "looks_sayforsecs")) {
                const m_opt = try self.resolveValue(ops, block, "MESSAGE", next_id, proc_ctx, 0);
                const m = m_opt orelse try self.emitConstStr(ops, next_id, "");
                const s = try self.resolveOrDefaultF64(ops, block, "SECS", next_id, proc_ctx, 2.0);
                try self.emitHostStmt(ops, .LooksSayForSecs, &.{ m, s }, src);
                return;
            }
            if (eql(op, "looks_say")) {
                const m_opt = try self.resolveValue(ops, block, "MESSAGE", next_id, proc_ctx, 0);
                const m = m_opt orelse try self.emitConstStr(ops, next_id, "");
                try self.emitHostStmt(ops, .LooksSay, &.{m}, src);
                return;
            }
            if (eql(op, "looks_thinkforsecs")) {
                const m_opt = try self.resolveValue(ops, block, "MESSAGE", next_id, proc_ctx, 0);
                const m = m_opt orelse try self.emitConstStr(ops, next_id, "");
                const s = try self.resolveOrDefaultF64(ops, block, "SECS", next_id, proc_ctx, 2.0);
                try self.emitHostStmt(ops, .LooksThinkForSecs, &.{ m, s }, src);
                return;
            }
            if (eql(op, "looks_think")) {
                const m_opt = try self.resolveValue(ops, block, "MESSAGE", next_id, proc_ctx, 0);
                const m = m_opt orelse try self.emitConstStr(ops, next_id, "");
                try self.emitHostStmt(ops, .LooksThink, &.{m}, src);
                return;
            }
            if (eql(op, "looks_switchcostumeto")) {
                try self.emitHostStmt(ops, .LooksSwitchCostumeTo, &.{try self.resolveInputOrFieldStr(ops, block, "COSTUME", "COSTUME", next_id, proc_ctx, "costume1")}, src);
                return;
            }
            if (eql(op, "looks_nextcostume")) {
                try self.emitHostStmt(ops, .LooksNextCostume, &.{}, src);
                return;
            }
            if (eql(op, "looks_switchbackdropto")) {
                try self.emitHostStmt(ops, .LooksSwitchBackdropTo, &.{try self.resolveInputOrFieldStr(ops, block, "BACKDROP", "BACKDROP", next_id, proc_ctx, "backdrop1")}, src);
                return;
            }
            if (eql(op, "looks_nextbackdrop")) {
                try self.emitHostStmt(ops, .LooksNextBackdrop, &.{}, src);
                return;
            }
            if (eql(op, "looks_switchbackdroptoandwait")) {
                try self.emitHostStmt(ops, .LooksSwitchBackdropToAndWait, &.{try self.resolveInputOrFieldStr(ops, block, "BACKDROP", "BACKDROP", next_id, proc_ctx, "backdrop1")}, src);
                return;
            }
            if (eql(op, "looks_changesizeby")) {
                try self.emitHostStmt(ops, .LooksChangeSizeBy, &.{try self.resolveOrDefaultF64(ops, block, "CHANGE", next_id, proc_ctx, 10.0)}, src);
                return;
            }
            if (eql(op, "looks_setsizeto")) {
                try self.emitHostStmt(ops, .LooksSetSizeTo, &.{try self.resolveOrDefaultF64(ops, block, "SIZE", next_id, proc_ctx, 100.0)}, src);
                return;
            }
            if (eql(op, "looks_changeeffectby")) {
                const ef = try self.resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", next_id, proc_ctx, "color");
                const c = try self.resolveOrDefaultF64(ops, block, "CHANGE", next_id, proc_ctx, 25.0);
                try self.emitHostStmt(ops, .LooksChangeEffectBy, &.{ ef, c }, src);
                return;
            }
            if (eql(op, "looks_seteffectto")) {
                const ef = try self.resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", next_id, proc_ctx, "color");
                const v = try self.resolveOrDefaultF64(ops, block, "VALUE", next_id, proc_ctx, 0.0);
                try self.emitHostStmt(ops, .LooksSetEffectTo, &.{ ef, v }, src);
                return;
            }
            if (eql(op, "looks_cleargraphiceffects")) {
                try self.emitHostStmt(ops, .LooksClearGraphicEffects, &.{}, src);
                return;
            }
            if (eql(op, "looks_show")) {
                try self.emitHostStmt(ops, .LooksShow, &.{}, src);
                return;
            }
            if (eql(op, "looks_hide")) {
                try self.emitHostStmt(ops, .LooksHide, &.{}, src);
                return;
            }
            if (eql(op, "looks_gotofrontback")) {
                try self.emitHostStmt(ops, .LooksGotoFrontBack, &.{try self.resolveInputOrFieldStr(ops, block, "FRONT_BACK", "FRONT_BACK", next_id, proc_ctx, "front")}, src);
                return;
            }
            if (eql(op, "looks_goforwardbackwardlayers")) {
                const fb = try self.resolveInputOrFieldStr(ops, block, "FORWARD_BACKWARD", "FORWARD_BACKWARD", next_id, proc_ctx, "forward");
                const n = try self.resolveOrDefaultF64(ops, block, "NUM", next_id, proc_ctx, 1.0);
                try self.emitHostStmt(ops, .LooksGoForwardBackwardLayers, &.{ fb, n }, src);
                return;
            }

            // Sound
            if (eql(op, "sound_play")) {
                try self.emitHostStmt(ops, .SoundPlay, &.{try self.resolveInputOrFieldStr(ops, block, "SOUND_MENU", "SOUND_MENU", next_id, proc_ctx, "")}, src);
                return;
            }
            if (eql(op, "sound_playuntildone")) {
                try self.emitHostStmt(ops, .SoundPlayUntilDone, &.{try self.resolveInputOrFieldStr(ops, block, "SOUND_MENU", "SOUND_MENU", next_id, proc_ctx, "")}, src);
                return;
            }
            if (eql(op, "sound_stopallsounds")) {
                try self.emitHostStmt(ops, .SoundStopAllSounds, &.{}, src);
                return;
            }
            if (eql(op, "sound_changeeffectby")) {
                const ef = try self.resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", next_id, proc_ctx, "pitch");
                const v = try self.resolveOrDefaultF64(ops, block, "VALUE", next_id, proc_ctx, 10.0);
                try self.emitHostStmt(ops, .SoundChangeEffectBy, &.{ ef, v }, src);
                return;
            }
            if (eql(op, "sound_seteffectto")) {
                const ef = try self.resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", next_id, proc_ctx, "pitch");
                const v = try self.resolveOrDefaultF64(ops, block, "VALUE", next_id, proc_ctx, 100.0);
                try self.emitHostStmt(ops, .SoundSetEffectTo, &.{ ef, v }, src);
                return;
            }
            if (eql(op, "sound_cleareffects")) {
                try self.emitHostStmt(ops, .SoundClearEffects, &.{}, src);
                return;
            }
            if (eql(op, "sound_changevolumeby")) {
                try self.emitHostStmt(ops, .SoundChangeVolumeBy, &.{try self.resolveOrDefaultF64(ops, block, "VOLUME", next_id, proc_ctx, -10.0)}, src);
                return;
            }
            if (eql(op, "sound_setvolumeto")) {
                try self.emitHostStmt(ops, .SoundSetVolumeTo, &.{try self.resolveOrDefaultF64(ops, block, "VOLUME", next_id, proc_ctx, 100.0)}, src);
                return;
            }

            // Sensing statements
            if (eql(op, "sensing_askandwait")) {
                const q_opt = try self.resolveValue(ops, block, "QUESTION", next_id, proc_ctx, 0);
                const q = q_opt orelse try self.emitConstStr(ops, next_id, "");
                try self.emitHostStmt(ops, .SensingAskAndWait, &.{q}, src);
                return;
            }
            if (eql(op, "sensing_resettimer")) {
                try self.emitHostStmt(ops, .SensingResetTimer, &.{}, src);
                return;
            }
            if (eql(op, "sensing_setdragmode")) {
                try self.emitHostStmt(ops, .SensingSetDragMode, &.{try self.resolveInputOrFieldStr(ops, block, "DRAG_MODE", "DRAG_MODE", next_id, proc_ctx, "draggable")}, src);
                return;
            }

            if (eql(op, "procedures_call")) {
                var proccode: []const u8 = "";
                if (block.mutation) |m| proccode = m.proccode;
                if (self.ctx.procByCode.get(proccode)) |pid| {
                    var arg_ids: []const []const u8 = &.{};
                    for (self.ctx.procs.items) |p| {
                        if (p.procId == pid) {
                            arg_ids = p.argIds;
                            break;
                        }
                    }
                    var args: std.ArrayList(ValueId) = .empty;
                    errdefer args.deinit(alloc);
                    for (arg_ids) |aid| {
                        if (try self.resolveValue(ops, block, aid, next_id, proc_ctx, 0)) |v| {
                            try args.append(alloc, v);
                        } else {
                            try args.append(alloc, try self.emitConstStr(ops, next_id, ""));
                        }
                    }
                    const args_slice = try args.toOwnedSlice(alloc);
                    try self.pushVoid(ops, mir.Op.ctrlCall(pid, args_slice), src);
                } else {
                    try self.emitHostFallback(ops, block, next_id, proc_ctx);
                }
                return;
            }
            if (eql(op, "procedures_definition") or eql(op, "procedures_prototype")) return;

            // Reporter used as a statement: evaluate and drop; drain substacks.
            if (try self.lowerReporterForBlock(ops, block, next_id, proc_ctx, 0)) |_| {
                if (ops.items.len > 0 and ops.items[ops.items.len - 1].source == null) {
                    ops.items[ops.items.len - 1].source = src;
                }
                for ([_][]const u8{ "SUBSTACK", "SUBSTACK2" }) |key| {
                    if (substackId(block, key)) |sub| try self.emitChain(ops, sub, next_id, proc_ctx);
                }
            } else {
                try self.emitHostFallback(ops, block, next_id, proc_ctx);
            }
        }
    };
}

// ---------------------------------------------------------------------------
// entry points
// ---------------------------------------------------------------------------

/// Lower an SB3 project with an empty extension registry.
/// (C++ `lowerProject`; its `err` out-param was unused there.)
pub fn lowerProject(allocator: Allocator, project: *const sb3.Sb3Project) Allocator.Error!mir.Module {
    return lowerProjectImpl(allocator, project, null);
}

/// Lower an SB3 project with a custom extension registry.
pub fn lowerProjectWithExtensions(allocator: Allocator, project: *const sb3.Sb3Project, registry: *const ext.ExtensionRegistry) Allocator.Error!mir.Module {
    return lowerProjectImpl(allocator, project, registry);
}

fn lowerProjectImpl(allocator: Allocator, project: *const sb3.Sb3Project, registry: ?*const ext.ExtensionRegistry) Allocator.Error!mir.Module {
    var module = mir.Module.empty(project.name);

    // ---- broadcasts (global) ----
    var broadcast_pairs: std.ArrayList(StrPairKV) = .empty;
    defer broadcast_pairs.deinit(allocator);
    for (project.targets) |t| {
        const keys = try sortedKeys(allocator, t.broadcasts);
        defer allocator.free(keys);
        for (keys) |k| {
            var exists = false;
            for (broadcast_pairs.items) |p| {
                if (eql(p.key, k)) {
                    exists = true;
                    break;
                }
            }
            if (!exists) try broadcast_pairs.append(allocator, .{ .key = k, .name = t.broadcasts.get(k).? });
        }
    }

    // ---- stage globals for cloning ----
    var stage_target: ?*const sb3.Sb3Target = null;
    for (project.targets) |*t| {
        if (t.is_stage) {
            stage_target = t;
            break;
        }
    }
    const stage_vars: []const sb3.Sb3Variable = if (stage_target) |st| st.variables else &.{};
    const stage_lists: []const sb3.Sb3List = if (stage_target) |st| st.lists else &.{};

    var extra_broadcasts: std.ArrayList(StrPairKV) = .empty;
    defer extra_broadcasts.deinit(allocator);
    var targets_out: std.ArrayList(mir.Target) = .empty;
    errdefer targets_out.deinit(allocator);

    for (project.targets, 0..) |*starget, ti| {
        const kind: mir.TargetKind = if (starget.is_stage) .stage else .sprite;

        // ---- variables: own + cloned stage globals ----
        var var_decls: std.ArrayList(mir.VarDecl) = .empty;
        errdefer var_decls.deinit(allocator);
        var var_map = std.StringHashMap(u32).init(allocator);
        errdefer var_map.deinit();
        var var_name_map = std.StringHashMap(u32).init(allocator);
        errdefer var_name_map.deinit();
        const addVar = struct {
            fn run(alloc_: Allocator, decls: *std.ArrayList(mir.VarDecl), by_id: *std.StringHashMap(u32), by_name: *std.StringHashMap(u32), v: sb3.Sb3Variable, scope: mir.VariableScope) Allocator.Error!void {
                const id: u32 = @intCast(decls.items.len);
                try by_id.put(v.id, id);
                if (by_name.get(v.name) == null) try by_name.put(v.name, id);
                try decls.append(alloc_, .{
                    .id = id,
                    .scratch_id = v.id,
                    .name = v.name,
                    .scope = scope,
                    .initial_number = jsonToF64(v.value),
                    .facts = .{ .type_mask = TypeMask.fromF64(jsonToF64(v.value)), .is_cloud = v.is_cloud },
                });
            }
        };
        for (starget.variables) |v| {
            try addVar.run(allocator, &var_decls, &var_map, &var_name_map, v, if (starget.is_stage) .global else .sprite);
        }
        if (!starget.is_stage) {
            for (stage_vars) |sv| {
                if (var_map.get(sv.id) != null) continue;
                try addVar.run(allocator, &var_decls, &var_map, &var_name_map, sv, .global);
            }
        }

        var list_decls: std.ArrayList(mir.ListDecl) = .empty;
        errdefer list_decls.deinit(allocator);
        var list_map = std.StringHashMap(u32).init(allocator);
        errdefer list_map.deinit();
        var list_name_map = std.StringHashMap(u32).init(allocator);
        errdefer list_name_map.deinit();
        const addList = struct {
            fn run(alloc_: Allocator, decls: *std.ArrayList(mir.ListDecl), by_id: *std.StringHashMap(u32), by_name: *std.StringHashMap(u32), l: sb3.Sb3List, scope: mir.VariableScope) Allocator.Error!void {
                const id: u32 = @intCast(decls.items.len);
                try by_id.put(l.id, id);
                if (by_name.get(l.name) == null) try by_name.put(l.name, id);
                var numbers: std.ArrayList(f64) = .empty;
                errdefer numbers.deinit(alloc_);
                for (l.values) |val| try numbers.append(alloc_, jsonToF64(val));
                try decls.append(alloc_, .{
                    .id = id,
                    .scratch_id = l.id,
                    .name = l.name,
                    .scope = scope,
                    .initial_numbers = try numbers.toOwnedSlice(alloc_),
                    .facts = .{ .elem_mask = TypeMask.ANY },
                });
            }
        };
        for (starget.lists) |l| {
            try addList.run(allocator, &list_decls, &list_map, &list_name_map, l, if (starget.is_stage) .global else .sprite);
        }
        if (!starget.is_stage) {
            for (stage_lists) |sl| {
                if (list_map.get(sl.id) != null) continue;
                try addList.run(allocator, &list_decls, &list_map, &list_name_map, sl, .global);
            }
        }

        // ---- procedures: collect definitions ----
        var procs: std.ArrayList(ProcInfo) = .empty;
        errdefer procs.deinit(allocator);
        var proc_by_code = std.StringHashMap(u32).init(allocator);
        errdefer proc_by_code.deinit();
        const block_keys = try sortedKeys(allocator, starget.blocks);
        defer allocator.free(block_keys);
        for (block_keys) |bid| {
            const b = starget.blocks.get(bid).?;
            if (!eql(b.opcode, "procedures_definition")) continue;
            var proto_id = substackId(&b, "custom_block");
            if (proto_id == null) {
                if (inputArray(&b, "custom_block")) |arr| {
                    if (arr.len >= 2) {
                        switch (arr[1]) {
                            .string => |s| proto_id = s,
                            else => {},
                        }
                    }
                }
            }
            const proto_key = proto_id orelse continue;
            const proto = starget.blocks.get(proto_key) orelse continue;
            const proccode: []const u8 = if (proto.mutation) |m| m.proccode else try std.fmt.allocPrint(allocator, "proc_{s}", .{bid});
            const warp = if (proto.mutation) |m| m.warp else false;
            var arg_ids: []const []const u8 = &.{};
            var arg_names: []const []const u8 = &.{};
            if (proto.mutation) |m| {
                arg_ids = m.argument_ids;
                arg_names = m.argument_names;
            }
            const proc_id: u32 = @intCast(procs.items.len);
            if (proc_by_code.get(proccode) != null) continue;
            const proccode_sid = try module.internString(allocator, proccode);
            try proc_by_code.put(proccode, proc_id);
            try procs.append(allocator, .{
                .procId = proc_id,
                .proccode = proccode,
                .proccodeSid = proccode_sid,
                .warp = warp,
                .argIds = arg_ids,
                .argNames = arg_names,
                .defBlockId = bid,
                .bodyStart = b.next,
            });
        }

        const ctx = TargetCtx{
            .name = starget.name,
            .varMap = var_map,
            .listMap = list_map,
            .varNameMap = var_name_map,
            .listNameMap = list_name_map,
            .procs = procs,
            .procByCode = proc_by_code,
        };

        const LowererT = Lowerer(@TypeOf(starget.blocks));
        var lowerer = LowererT{
            .allocator = allocator,
            .module = &module,
            .ctx = &ctx,
            .blocks = &starget.blocks,
            .registry = registry,
        };

        // ---- lower procedures ----
        var procedures_out: std.ArrayList(mir.Procedure) = .empty;
        errdefer procedures_out.deinit(allocator);
        for (ctx.procs.items) |p| {
            var next_id: ValueId = 0;
            var params: std.ArrayList(mir.BlockParam) = .empty;
            errdefer params.deinit(allocator);
            var proc_ctx = ProcEmitCtx{
                .params = .empty,
                .byArgId = std.StringHashMap(ValueId).init(allocator),
                .byArgName = std.StringHashMap(ValueId).init(allocator),
            };
            errdefer proc_ctx.params.deinit(allocator);
            errdefer proc_ctx.byArgId.deinit();
            errdefer proc_ctx.byArgName.deinit();
            for (p.argIds, 0..) |aid, i| {
                const vid = next_id;
                next_id += 1;
                try params.append(allocator, .{ .id = vid, .ty = .any, .mask = TypeMask.ANY });
                try proc_ctx.params.append(allocator, vid);
                try proc_ctx.byArgId.put(aid, vid);
                if (i < p.argNames.len) try proc_ctx.byArgName.put(p.argNames[i], vid);
            }
            var body_ops: std.ArrayList(mir.OpNode) = .empty;
            errdefer body_ops.deinit(allocator);
            try lowerer.emitChain(&body_ops, p.bodyStart, &next_id, &proc_ctx);
            const body: mir.Region = .{ .ops = try body_ops.toOwnedSlice(allocator) };
            try procedures_out.append(allocator, .{
                .id = p.procId,
                .proccode = p.proccodeSid,
                .warp = p.warp,
                .may_yield = regionHasYield(&body),
                .is_recursive = regionCallsProc(&body, p.procId),
                .params = try params.toOwnedSlice(allocator),
                .return_type = null,
                .effects = mir.regionEffects(&body),
                .body = body,
            });
        }

        // ---- lower scripts ----
        var scripts_out: std.ArrayList(mir.Script) = .empty;
        errdefer scripts_out.deinit(allocator);
        var def_ids = std.StringHashMap(void).init(allocator);
        errdefer def_ids.deinit();
        for (ctx.procs.items) |p| try def_ids.put(p.defBlockId, {});
        var proto_ids = std.StringHashMap(void).init(allocator);
        errdefer proto_ids.deinit();
        for (block_keys) |bid| {
            const b = starget.blocks.get(bid).?;
            if (eql(b.opcode, "procedures_definition")) {
                if (inputArray(&b, "custom_block")) |arr| {
                    if (arr.len >= 2) {
                        switch (arr[1]) {
                            .string => |s| try proto_ids.put(s, {}),
                            else => {},
                        }
                    }
                }
            }
        }

        // top-level ids in sorted order (C++ sorts topIds explicitly)
        var top_ids: std.ArrayList([]const u8) = .empty;
        errdefer top_ids.deinit(allocator);
        for (block_keys) |bid| {
            const b = starget.blocks.get(bid).?;
            if (b.top_level or b.parent == null) try top_ids.append(allocator, bid);
        }

        for (top_ids.items) |tid| {
            const blk = starget.blocks.get(tid) orelse continue;
            if (eql(blk.opcode, "procedures_definition") or eql(blk.opcode, "procedures_prototype")) continue;
            if (def_ids.get(tid) != null or proto_ids.get(tid) != null) continue;

            const is_hat = isHatOpcode(blk.opcode);
            const is_reporter = isMenuOpcode(blk.opcode) or isKnownReporterOpcode(blk.opcode) or
                (lowerer.extSpec(blk.opcode) != null);
            const is_stmt_start = !is_hat and !is_reporter;
            const is_call = eql(blk.opcode, "procedures_call");
            if (!is_hat and !is_stmt_start and !is_call) continue;

            const hat = if (is_hat) try hatKind(allocator, &blk, &extra_broadcasts) else mir.HatKind.unknown(blk.opcode);
            for (extra_broadcasts.items) |bp| {
                var exists = false;
                for (broadcast_pairs.items) |q| {
                    if (eql(q.key, bp.key)) {
                        exists = true;
                        break;
                    }
                }
                if (!exists) try broadcast_pairs.append(allocator, bp);
            }
            extra_broadcasts.clearRetainingCapacity();

            var next_id: ValueId = 0;
            var body_ops: std.ArrayList(mir.OpNode) = .empty;
            errdefer body_ops.deinit(allocator);
            if (is_hat) {
                try lowerer.emitChain(&body_ops, blk.next, &next_id, null);
            } else {
                try lowerer.emitChain(&body_ops, tid, &next_id, null);
            }
            const body: mir.Region = .{ .ops = try body_ops.toOwnedSlice(allocator) };
            try scripts_out.append(allocator, .{
                .id = @intCast(scripts_out.items.len),
                .hat = hat,
                .restart_existing = true,
                .edge_activated = hat.kind == .when_greater_than,
                .single_spawn = false,
                .warp = false,
                .may_yield = regionHasYield(&body),
                .body = body,
                .source = mir.SourceRef{ .target = starget.name, .block_id = blk.id, .opcode = blk.opcode },
            });
        }

        try targets_out.append(allocator, .{
            .id = @intCast(ti),
            .kind = kind,
            .name = starget.name,
            .variables = try var_decls.toOwnedSlice(allocator),
            .lists = try list_decls.toOwnedSlice(allocator),
            .procedures = try procedures_out.toOwnedSlice(allocator),
            .scripts = try scripts_out.toOwnedSlice(allocator),
        });
    }

    // ---- broadcast decls ----
    var broadcasts_out: std.ArrayList(mir.BroadcastDecl) = .empty;
    errdefer broadcasts_out.deinit(allocator);
    for (broadcast_pairs.items, 0..) |pair, i| {
        try broadcasts_out.append(allocator, .{
            .id = @intCast(i),
            .name = try module.internString(allocator, pair.name),
        });
    }
    module.broadcasts = try broadcasts_out.toOwnedSlice(allocator);
    module.targets = try targets_out.toOwnedSlice(allocator);

    module.scratch_meta = .{
        .monitors = try allocator.dupe(JsonValue, project.monitors),
        .extensions = project.extensions,
        .meta = project.meta,
    };

    return module;
}

// ---------------------------------------------------------------------------
// tests
// ---------------------------------------------------------------------------

test "helpers: parseEsNumber, jsonToF64, opcode classification" {
    try std.testing.expectEqual(@as(f64, 16.0), parseEsNumber(" 0x10 "));
    try std.testing.expectEqual(@as(f64, 0.0), parseEsNumber(""));
    try std.testing.expect(std.math.isNan(parseEsNumber("abc")));
    try std.testing.expectEqual(@as(f64, 1000.0), parseEsNumber("1e3"));
    try std.testing.expectEqual(std.math.inf(f64), parseEsNumber("-Infinity") * -1.0);
    try std.testing.expectEqual(@as(f64, 1.0), jsonToF64(.{ .bool = true }));
    try std.testing.expectEqual(@as(f64, 42.0), jsonToF64(.{ .number = 42.0 }));
    try std.testing.expectEqual(@as(f64, 0.0), jsonToF64(.null));
    try std.testing.expect(isHatOpcode("event_whenflagclicked"));
    try std.testing.expect(!isHatOpcode("control_repeat"));
    try std.testing.expect(isMenuOpcode("motion_goto_menu"));
    try std.testing.expect(isMenuOpcode("looks_costume"));
    try std.testing.expect(!isMenuOpcode("motion_movesteps"));
    try std.testing.expect(eqIgnoreCase("All", "all"));
    try std.testing.expect(isKnownReporterOpcode("operator_add"));
    try std.testing.expect(!isKnownReporterOpcode("motion_movesteps"));
}

fn testBlock(alloc: Allocator, id: []const u8, opcode: []const u8) sb3.Sb3Block {
    _ = alloc;
    return .{ .id = id, .opcode = opcode };
}

fn putInput(alloc: Allocator, blk: *sb3.Sb3Block, key: []const u8, val: JsonValue) Allocator.Error!void {
    try blk.inputs.put(alloc, key, val);
}

fn putField(alloc: Allocator, blk: *sb3.Sb3Block, key: []const u8, val: JsonValue) Allocator.Error!void {
    try blk.fields.put(alloc, key, val);
}

fn arr2(alloc: Allocator, a: JsonValue, b: JsonValue) Allocator.Error!JsonValue {
    return sb3.makeJsonArray(alloc, &.{ a, b });
}

test "lowerProject: green-flag repeat/change-variable plus a procedure call" {
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var blocks: std.array_hash_map.String(sb3.Sb3Block) = .empty;

    var hat1 = testBlock(alloc, "hat1", "event_whenflagclicked");
    hat1.next = "rep1";
    hat1.top_level = true;
    try blocks.put(alloc, "hat1", hat1);

    var rep1 = testBlock(alloc, "rep1", "control_repeat");
    rep1.parent = "hat1";
    try putInput(alloc, &rep1, "TIMES", try arr2(alloc, sb3.jsonNumber(1), sb3.jsonString("3")));
    try putInput(alloc, &rep1, "SUBSTACK", try arr2(alloc, sb3.jsonNumber(1), sb3.jsonString("chg1")));
    try blocks.put(alloc, "rep1", rep1);

    var chg1 = testBlock(alloc, "chg1", "data_changevariableby");
    chg1.parent = "rep1";
    try putField(alloc, &chg1, "VARIABLE", try arr2(alloc, sb3.jsonString("x"), sb3.jsonString("v1")));
    try putInput(alloc, &chg1, "VALUE", try arr2(alloc, sb3.jsonNumber(1), sb3.jsonString("1")));
    try blocks.put(alloc, "chg1", chg1);

    // Top-level reporter block: not a script (C++ skips it).
    var var1 = testBlock(alloc, "var1", "data_variable");
    try putField(alloc, &var1, "VARIABLE", try arr2(alloc, sb3.jsonString("x"), sb3.jsonString("v1")));
    try blocks.put(alloc, "var1", var1);

    // Procedure definition + prototype + body using an argument reporter.
    var proto1 = testBlock(alloc, "proto1", "procedures_prototype");
    proto1.parent = "def1";
    proto1.mutation = .{
        .proccode = "myproc %s",
        .argument_ids = &.{"arg1"},
        .argument_names = &.{"a"},
    };
    try blocks.put(alloc, "proto1", proto1);

    var def1 = testBlock(alloc, "def1", "procedures_definition");
    def1.next = "set1";
    def1.top_level = true;
    try putInput(alloc, &def1, "custom_block", try arr2(alloc, sb3.jsonNumber(1), sb3.jsonString("proto1")));
    try blocks.put(alloc, "def1", def1);

    var set1 = testBlock(alloc, "set1", "data_setvariableto");
    set1.parent = "def1";
    try putField(alloc, &set1, "VARIABLE", try arr2(alloc, sb3.jsonString("x"), sb3.jsonString("v1")));
    try putInput(alloc, &set1, "VALUE", try arr2(alloc, sb3.jsonNumber(1), sb3.jsonString("argrep")));
    try blocks.put(alloc, "set1", set1);

    var argrep = testBlock(alloc, "argrep", "argument_reporter_string_number");
    argrep.parent = "set1";
    try putField(alloc, &argrep, "VALUE", try arr2(alloc, sb3.jsonString("a"), sb3.jsonString("a")));
    try blocks.put(alloc, "argrep", argrep);

    var call1 = testBlock(alloc, "call1", "procedures_call");
    call1.top_level = true;
    call1.mutation = .{ .proccode = "myproc %s" };
    try putInput(alloc, &call1, "arg1", try arr2(alloc, sb3.jsonNumber(1), sb3.jsonString("7")));
    try blocks.put(alloc, "call1", call1);

    const target: sb3.Sb3Target = .{
        .is_stage = true,
        .name = "Stage",
        .variables = &.{.{ .id = "v1", .name = "x", .value = sb3.jsonNumber(0) }},
        .blocks = blocks,
    };
    const project: sb3.Sb3Project = .{ .name = "test", .targets = &.{target} };

    var module = try lowerProject(alloc, &project);
    try std.testing.expectEqualStrings("test", module.name);
    try std.testing.expectEqual(@as(usize, 1), module.targets.len);
    const tgt = module.targets[0];
    try std.testing.expectEqual(mir.TargetKind.stage, tgt.kind);
    try std.testing.expectEqual(@as(usize, 1), tgt.variables.len);
    try std.testing.expectEqualStrings("x", tgt.variables[0].name);
    try std.testing.expectEqual(TypeMask.NUMBER_ZERO, tgt.variables[0].facts.type_mask);

    // One procedure; body is a single varSet from the argument (id 0).
    try std.testing.expectEqual(@as(usize, 1), tgt.procedures.len);
    const proc = tgt.procedures[0];
    try std.testing.expectEqualStrings("myproc %s", module.stringAt(proc.proccode));
    try std.testing.expect(!proc.warp and !proc.is_recursive);
    try std.testing.expectEqual(@as(usize, 1), proc.params.len);
    try std.testing.expectEqual(@as(ValueId, 0), proc.params[0].id);
    try std.testing.expectEqual(@as(usize, 1), proc.body.ops.len);
    try std.testing.expectEqual(mir.OpKind.var_set, proc.body.ops[0].op.kind);
    try std.testing.expectEqual(@as(u32, 0), proc.body.ops[0].op.var_id);
    try std.testing.expectEqual(@as(ValueId, 0), proc.body.ops[0].op.value);

    // Two scripts: the call and the green-flag hat (reporter block skipped).
    try std.testing.expectEqual(@as(usize, 2), tgt.scripts.len);
    var call_script: ?mir.Script = null;
    var hat_script: ?mir.Script = null;
    for (tgt.scripts) |s| {
        if (s.hat.kind == .green_flag) {
            hat_script = s;
        } else {
            call_script = s;
        }
    }
    const cs = call_script.?;
    // ops: constF64("7" literal) then ctrlCall.
    try std.testing.expectEqual(@as(usize, 2), cs.body.ops.len);
    try std.testing.expectEqual(mir.OpKind.const_f64, cs.body.ops[0].op.kind);
    try std.testing.expectEqual(@as(f64, 7.0), cs.body.ops[0].op.f64_value);
    try std.testing.expectEqual(mir.OpKind.ctrl_call, cs.body.ops[1].op.kind);
    try std.testing.expectEqual(@as(u32, 0), cs.body.ops[1].op.proc_id);
    try std.testing.expectEqual(@as(usize, 1), cs.body.ops[1].op.args.len);

    const hs = hat_script.?;
    try std.testing.expect(hs.restart_existing);
    // ops: constF64(TIMES literal) then ctrlRepeat.
    try std.testing.expectEqual(@as(usize, 2), hs.body.ops.len);
    try std.testing.expectEqual(mir.OpKind.const_f64, hs.body.ops[0].op.kind);
    try std.testing.expectEqual(@as(f64, 3.0), hs.body.ops[0].op.f64_value);
    const repeat_op = hs.body.ops[1].op;
    try std.testing.expectEqual(mir.OpKind.ctrl_repeat, repeat_op.kind);
    // body ops: constF64(delta literal), varGet, scAdd, varSet.
    try std.testing.expectEqual(@as(usize, 4), repeat_op.body.ops.len);
    try std.testing.expectEqual(mir.OpKind.const_f64, repeat_op.body.ops[0].op.kind);
    try std.testing.expectEqual(mir.OpKind.var_get, repeat_op.body.ops[1].op.kind);
    try std.testing.expectEqual(mir.OpKind.sc_add, repeat_op.body.ops[2].op.kind);
    try std.testing.expectEqual(mir.OpKind.var_set, repeat_op.body.ops[3].op.kind);

    try std.testing.expect(module.scratch_meta != null);
    try std.testing.expectEqual(@as(usize, 0), module.scratch_meta.?.monitors.len);
}
