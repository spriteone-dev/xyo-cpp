//! xyo-mir: MIR verifier (port of C++ `src/verifier.cpp`, which ports Rust
//! `src/ir/verifier.rs`).
//!
//! Verifies a whole module, accumulating every error into `VerifyResult` in
//! the same order the C++ implementation reports them (so the first error
//! matches the Rust verifier's). Pure data checks only: no I/O, WASM-safe.

const std = @import("std");
const Allocator = std.mem.Allocator;
const mir = @import("mir.zig");

pub const VerifyErrorKind = enum {
    unsupported_version,
    duplicate_value,
    undefined_value,
    type_mismatch,
    invalid_var,
    invalid_list,
    invalid_string,
    arity_mismatch,
    unexpected_yield,
};

pub const VerifyError = struct {
    kind: VerifyErrorKind = .unsupported_version,
    message: []const u8 = "",

    pub fn eql(self: VerifyError, other: VerifyError) bool {
        return self.kind == other.kind and std.mem.eql(u8, self.message, other.message);
    }
};

pub const VerifyResult = struct {
    errors: []VerifyError = &.{},

    pub fn ok(self: VerifyResult) bool {
        return self.errors.len == 0;
    }

    pub fn deinit(self: *VerifyResult, allocator: Allocator) void {
        for (self.errors) |e| allocator.free(e.message);
        allocator.free(self.errors);
        self.errors = &.{};
    }
};

/// C++ `verifyModule` (`xyo::mir::verifyModule`).
pub fn verifyModule(allocator: Allocator, module: *const mir.Module) !VerifyResult {
    var errors: std.ArrayList(VerifyError) = .empty;
    errdefer {
        for (errors.items) |e| allocator.free(e.message);
        errors.deinit(allocator);
    }

    if (module.schema_version != 2) {
        try appendError(allocator, &errors, .unsupported_version, "unsupported schema_version {d} (expected 2)", .{module.schema_version});
        return .{ .errors = try errors.toOwnedSlice(allocator) };
    }

    for (module.targets) |*target| {
        for (target.procedures) |*proc| {
            if (proc.proccode >= module.strings.len) {
                try appendError(allocator, &errors, .invalid_string, "invalid string id #{d}", .{proc.proccode});
            }
            var ctx = ScopeCtx.init(allocator, module, target.variables.len, target.lists.len, proc.may_yield, &errors);
            defer ctx.deinit();
            for (proc.params) |p| try ctx.define(p.id, p.ty);
            try verifyRegion(&ctx, &proc.body, null);
        }
        for (target.scripts) |*script| {
            var ctx = ScopeCtx.init(allocator, module, target.variables.len, target.lists.len, script.may_yield, &errors);
            defer ctx.deinit();
            try verifyRegion(&ctx, &script.body, null);
        }
    }

    return .{ .errors = try errors.toOwnedSlice(allocator) };
}

/// Test-file / C++-style snake_case alias.
pub const verify_module = verifyModule;

fn appendError(
    allocator: Allocator,
    errors: *std.ArrayList(VerifyError),
    kind: VerifyErrorKind,
    comptime fmt: []const u8,
    args: anytype,
) !void {
    const message = try std.fmt.allocPrint(allocator, fmt, args);
    errdefer allocator.free(message);
    try errors.append(allocator, .{ .kind = kind, .message = message });
}

const ScopeCtx = struct {
    allocator: Allocator,
    module: *const mir.Module,
    varCount: usize,
    listCount: usize,
    allowYield: bool,
    /// Currently in-scope definitions (saved/restored across regions).
    defined: std.AutoHashMap(mir.ValueId, mir.ValType),
    /// Every definition ever made in this proc/script (never restored, so a
    /// value defined in two sibling regions is still a duplicate).
    allDefs: std.AutoHashMap(mir.ValueId, void),
    errors: *std.ArrayList(VerifyError),

    fn init(
        allocator: Allocator,
        module: *const mir.Module,
        varCount: usize,
        listCount: usize,
        allowYield: bool,
        errors: *std.ArrayList(VerifyError),
    ) ScopeCtx {
        return .{
            .allocator = allocator,
            .module = module,
            .varCount = varCount,
            .listCount = listCount,
            .allowYield = allowYield,
            .defined = std.AutoHashMap(mir.ValueId, mir.ValType).init(allocator),
            .allDefs = std.AutoHashMap(mir.ValueId, void).init(allocator),
            .errors = errors,
        };
    }

    fn deinit(self: *ScopeCtx) void {
        self.defined.deinit();
        self.allDefs.deinit();
    }

    fn addError(self: *ScopeCtx, kind: VerifyErrorKind, comptime fmt: []const u8, args: anytype) Allocator.Error!void {
        try appendError(self.allocator, self.errors, kind, fmt, args);
    }

    fn define(self: *ScopeCtx, id: mir.ValueId, ty: mir.ValType) Allocator.Error!void {
        const gop = try self.allDefs.getOrPut(id);
        if (gop.found_existing) {
            try self.addError(.duplicate_value, "duplicate SSA value definition %{d}", .{id});
        }
        try self.defined.put(id, ty);
    }

    fn require(self: *ScopeCtx, id: mir.ValueId) Allocator.Error!?mir.ValType {
        if (self.defined.get(id)) |ty| return ty;
        try self.addError(.undefined_value, "use of undefined SSA value %{d}", .{id});
        return null;
    }

    fn requireType(self: *ScopeCtx, id: mir.ValueId, expected: mir.ValType) Allocator.Error!void {
        const actual = try self.require(id);
        if (actual) |a| {
            if (a != expected) {
                try self.addError(.type_mismatch, "type mismatch for %{d}: expected {s}, got {s}", .{ id, expected.name(), a.name() });
            }
        }
    }

    fn checkVar(self: *ScopeCtx, variable: u32) Allocator.Error!void {
        if (@as(usize, variable) >= self.varCount) {
            try self.addError(.invalid_var, "invalid var id @{d}", .{variable});
        }
    }

    fn checkList(self: *ScopeCtx, list: u32) Allocator.Error!void {
        if (@as(usize, list) >= self.listCount) {
            try self.addError(.invalid_list, "invalid list id @{d}", .{list});
        }
    }

    fn checkStr(self: *ScopeCtx, s: u32) Allocator.Error!void {
        if (@as(usize, s) >= self.module.strings.len) {
            try self.addError(.invalid_string, "invalid string id #{d}", .{s});
        }
    }

    fn checkSingleResult(self: *ScopeCtx, node: *const mir.OpNode, expected: mir.ValType) Allocator.Error!void {
        if (node.results.len != 1) {
            try self.addError(.arity_mismatch, "expected 1 result ({s}), got {d}", .{ expected.name(), node.results.len });
            return;
        }
        const r = node.results[0];
        if (r.ty != expected) {
            try self.addError(.type_mismatch, "type mismatch for %{d}: expected {s}, got {s}", .{ r.id, expected.name(), r.ty.name() });
        }
    }
};

fn verifyInitArgs(ctx: *ScopeCtx, initArgs: []const mir.ValueId, params: []const mir.BlockParam) Allocator.Error!void {
    if (initArgs.len != params.len) {
        try ctx.addError(.arity_mismatch, "loop init_args ({d}) != region params ({d})", .{ initArgs.len, params.len });
        return;
    }
    for (initArgs, params) |arg, p| try ctx.requireType(arg, p.ty);
}

fn verifyLoopRegion(
    ctx: *ScopeCtx,
    initArgs: []const mir.ValueId,
    body: *const mir.Region,
    results: []const mir.OpResult,
) Allocator.Error!void {
    try verifyInitArgs(ctx, initArgs, body.params);
    if (results.len != body.params.len) {
        try ctx.addError(.arity_mismatch, "loop results ({d}) != iter_args ({d})", .{ results.len, body.params.len });
    } else {
        for (results, body.params) |res, p| {
            if (res.ty != p.ty) {
                try ctx.addError(.type_mismatch, "type mismatch for %{d}: expected {s}, got {s}", .{ res.id, p.ty.name(), res.ty.name() });
            }
        }
    }
    const paramTypes = try ctx.allocator.alloc(mir.ValType, body.params.len);
    defer ctx.allocator.free(paramTypes);
    for (body.params, paramTypes) |p, *t| t.* = p.ty;
    try verifyRegion(ctx, body, paramTypes);
}

fn verifyRegion(ctx: *ScopeCtx, region: *const mir.Region, expectedTerminatorTypes: ?[]const mir.ValType) Allocator.Error!void {
    const savedDefined = try ctx.defined.clone();
    defer {
        ctx.defined.deinit();
        ctx.defined = savedDefined;
    }
    for (region.params) |p| try ctx.define(p.id, p.ty);

    for (region.ops) |*node| try verifyOp(ctx, node);

    if (expectedTerminatorTypes) |expected| {
        if (region.ops.len != 0) {
            const lastOp = &region.ops[region.ops.len - 1].op;
            if (lastOp.kind == .ctrl_yield_values or lastOp.kind == .ctrl_continue) {
                const vals = lastOp.values;
                if (vals.len != expected.len) {
                    try ctx.addError(.arity_mismatch, "terminator yielded {d} values, expected {d}", .{ vals.len, expected.len });
                }
                const n = @min(vals.len, expected.len);
                for (vals[0..n], expected[0..n]) |v, t| try ctx.requireType(v, t);
            } else if (expected.len != 0) {
                try ctx.addError(.arity_mismatch, "region missing terminator for {d} expected values", .{expected.len});
            }
        } else if (expected.len != 0) {
            try ctx.addError(.arity_mismatch, "empty region cannot produce {d} values", .{expected.len});
        }
    }
}

fn verifyOp(ctx: *ScopeCtx, node: *const mir.OpNode) Allocator.Error!void {
    const op = &node.op;

    switch (op.kind) {
        .const_f64 => try ctx.checkSingleResult(node, .f64),
        .const_i64 => try ctx.checkSingleResult(node, .i64),
        .const_bool => try ctx.checkSingleResult(node, .bool),
        .const_str => {
            try ctx.checkStr(op.str_value);
            try ctx.checkSingleResult(node, .str);
        },

        .cast_to_num, .cast_to_num_or_nan => {
            _ = try ctx.require(op.a);
            try ctx.checkSingleResult(node, .f64);
        },
        .cast_to_bool => {
            _ = try ctx.require(op.a);
            try ctx.checkSingleResult(node, .bool);
        },
        .cast_to_str => {
            _ = try ctx.require(op.a);
            try ctx.checkSingleResult(node, .str);
        },
        .cast_box => {
            _ = try ctx.require(op.a);
            try ctx.checkSingleResult(node, .any);
        },

        .sc_add, .sc_sub, .sc_mul, .sc_div, .sc_mod, .sc_join, .sc_letter_of => {
            _ = try ctx.require(op.a);
            _ = try ctx.require(op.b);
            try ctx.checkSingleResult(node, .any);
        },
        .sc_str_len => {
            _ = try ctx.require(op.a);
            try ctx.checkSingleResult(node, .f64);
        },
        .sc_random => {
            _ = try ctx.require(op.a);
            _ = try ctx.require(op.b);
            try ctx.checkSingleResult(node, .f64);
        },
        .sc_eq, .sc_lt, .sc_gt, .sc_str_contains => {
            _ = try ctx.require(op.a);
            _ = try ctx.require(op.b);
            try ctx.checkSingleResult(node, .bool);
        },

        .f64_add, .f64_sub, .f64_mul, .f64_div, .f64_mod => {
            try ctx.requireType(op.a, .f64);
            try ctx.requireType(op.b, .f64);
            try ctx.checkSingleResult(node, .f64);
        },
        .f64_neg, .f64_abs, .f64_floor, .f64_ceil, .f64_round, .f64_sqrt, .f64_sin, .f64_cos, .f64_tan, .f64_asin, .f64_acos, .f64_atan, .f64_ln, .f64_log10, .f64_exp, .f64_pow10 => {
            try ctx.requireType(op.a, .f64);
            try ctx.checkSingleResult(node, .f64);
        },
        .f64_eq, .f64_lt, .f64_gt => {
            try ctx.requireType(op.a, .f64);
            try ctx.requireType(op.b, .f64);
            try ctx.checkSingleResult(node, .bool);
        },

        .i64_add, .i64_sub, .i64_mul => {
            try ctx.requireType(op.a, .i64);
            try ctx.requireType(op.b, .i64);
            try ctx.checkSingleResult(node, .i64);
        },
        .i64_eq, .i64_lt, .i64_gt => {
            try ctx.requireType(op.a, .i64);
            try ctx.requireType(op.b, .i64);
            try ctx.checkSingleResult(node, .bool);
        },
        .i64_to_f64 => {
            try ctx.requireType(op.a, .i64);
            try ctx.checkSingleResult(node, .f64);
        },
        .f64_to_i64 => {
            try ctx.requireType(op.a, .f64);
            try ctx.checkSingleResult(node, .i64);
        },

        .bool_not => {
            try ctx.requireType(op.a, .bool);
            try ctx.checkSingleResult(node, .bool);
        },
        .bool_and, .bool_or => {
            try ctx.requireType(op.a, .bool);
            try ctx.requireType(op.b, .bool);
            try ctx.checkSingleResult(node, .bool);
        },

        .var_get => {
            try ctx.checkVar(op.var_id);
            try ctx.checkSingleResult(node, .any);
        },
        .var_set => {
            try ctx.checkVar(op.var_id);
            _ = try ctx.require(op.value);
        },
        .var_get_f64 => {
            try ctx.checkVar(op.var_id);
            try ctx.checkSingleResult(node, .f64);
        },
        .var_set_f64 => {
            try ctx.checkVar(op.var_id);
            try ctx.requireType(op.value, .f64);
        },

        .list_get => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.index);
            try ctx.checkSingleResult(node, .any);
        },
        .list_get_f64 => {
            try ctx.checkList(op.list);
            try ctx.requireType(op.index, .i64);
            try ctx.checkSingleResult(node, .f64);
        },
        .list_replace => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.index);
            _ = try ctx.require(op.value);
        },
        .list_replace_f64 => {
            try ctx.checkList(op.list);
            try ctx.requireType(op.index, .i64);
            try ctx.requireType(op.value, .f64);
        },
        .list_push => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.value);
        },
        .list_insert => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.index);
            _ = try ctx.require(op.value);
        },
        .list_delete => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.index);
        },
        .list_delete_all => {
            try ctx.checkList(op.list);
        },
        .list_len => {
            try ctx.checkList(op.list);
            try ctx.checkSingleResult(node, .i64);
        },
        .list_index_of => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.item);
            try ctx.checkSingleResult(node, .f64);
        },
        .list_contains => {
            try ctx.checkList(op.list);
            _ = try ctx.require(op.item);
            try ctx.checkSingleResult(node, .bool);
        },
        .list_contents => {
            try ctx.checkList(op.list);
            try ctx.checkSingleResult(node, .str);
        },
        .list_zip => {
            try ctx.checkList(op.dst);
            try ctx.checkList(op.lhs);
            try ctx.checkList(op.rhs);
            try ctx.requireType(op.len, .i64);
        },
        .list_map_scalar => {
            try ctx.checkList(op.dst);
            try ctx.checkList(op.src);
            try ctx.requireType(op.scalar, .f64);
            try ctx.requireType(op.len, .i64);
        },

        .ctrl_if => {
            try ctx.requireType(op.cond, .bool);
            const resTypes = try ctx.allocator.alloc(mir.ValType, node.results.len);
            defer ctx.allocator.free(resTypes);
            for (node.results, resTypes) |r, *t| t.* = r.ty;
            try verifyRegion(ctx, op.then_region, resTypes);
            if (op.else_region) |elseRegion| {
                try verifyRegion(ctx, elseRegion, resTypes);
            } else if (resTypes.len != 0) {
                try ctx.addError(.arity_mismatch, "ctrl.if with results requires else_region", .{});
            }
        },
        .ctrl_repeat => {
            _ = try ctx.require(op.count);
            try verifyLoopRegion(ctx, op.init_args, op.body, node.results);
        },
        .ctrl_for_each => {
            try ctx.checkVar(op.var_id);
            _ = try ctx.require(op.count);
            try verifyLoopRegion(ctx, op.init_args, op.body, node.results);
        },
        .ctrl_while => {
            try verifyInitArgs(ctx, op.init_args, op.cond_region.params);
            const condTypes = [_]mir.ValType{.bool};
            try verifyRegion(ctx, op.cond_region, &condTypes);
            try verifyLoopRegion(ctx, op.init_args, op.body_region, node.results);
        },
        .ctrl_forever => {
            try verifyInitArgs(ctx, op.init_args, op.body.params);
            const paramTypes = try ctx.allocator.alloc(mir.ValType, op.body.params.len);
            defer ctx.allocator.free(paramTypes);
            for (op.body.params, paramTypes) |p, *t| t.* = p.ty;
            try verifyRegion(ctx, op.body, paramTypes);
        },
        .ctrl_yield_values, .ctrl_continue => {
            for (op.values) |v| _ = try ctx.require(v);
        },
        .ctrl_call => {
            for (op.args) |a| _ = try ctx.require(a);
        },
        .ctrl_return => {
            if (op.return_value) |v| _ = try ctx.require(v);
        },
        .ctrl_stop => {},

        .yield => {
            if (!ctx.allowYield) {
                try ctx.addError(.unexpected_yield, "yield op found inside non-yielding script/procedure", .{});
            }
        },

        .host => {
            if (mir.hostOpMayYield(op.host_op) and !ctx.allowYield) {
                try ctx.addError(.unexpected_yield, "yield op found inside non-yielding script/procedure", .{});
            }
            for (op.args) |a| _ = try ctx.require(a);
            if (mir.hostOpResultType(op.host_op)) |expected| {
                try ctx.checkSingleResult(node, expected.ty);
            }
        },
        .ext_call => {
            try ctx.checkStr(op.opcode);
            for (op.args) |a| _ = try ctx.require(a);
            for (op.fields) |field| {
                try ctx.checkStr(field.first);
                try ctx.checkStr(field.second);
            }
        },
        .host_call => {
            try ctx.checkStr(op.name_id);
            for (op.args) |a| _ = try ctx.require(a);
        },
    }

    for (node.results) |res| try ctx.define(res.id, res.ty);
}
