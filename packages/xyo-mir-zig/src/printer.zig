//! xyo-mir: human-readable MIR printer (port of C++ `src/printer.cpp`,
//! which ports Rust `src/printer/mod.rs`).
//!
//! One-way rendering of a module to the Rust printer's text format, byte for
//! byte: Rust-Debug-style string literals, `std::to_chars`-general-style f64
//! formatting (shortest of fixed/scientific, exponent sign/zero normalized),
//! two-space indentation. Pure Zig, WASM-safe (writer-based, no hash maps).

const std = @import("std");
const Allocator = std.mem.Allocator;
const mir = @import("mir.zig");

const Writer = std.Io.Writer;

/// Errors from the allocating writer (`WriteFailed` surfaces allocation
/// failure from `std.Io.Writer.Allocating`).
const PrintError = error{ OutOfMemory, WriteFailed };

/// C++ `printModule` (`xyo::mir::printModule`). The returned slice is owned
/// by the caller.
pub fn printModule(allocator: Allocator, module: *const mir.Module) ![]const u8 {
    var aw = std.Io.Writer.Allocating.init(allocator);
    defer aw.deinit();
    var p = Printer{ .module = module, .w = &aw.writer };
    try p.printModule();
    return aw.toOwnedSlice();
}

/// Test-file / C++-style snake_case alias.
pub const print_module = printModule;

const Printer = struct {
    module: *const mir.Module,
    w: *Writer,
    indent: usize = 0,

    fn beginLine(self: *Printer) PrintError!void {
        for (0..self.indent) |_| try self.w.writeAll("  ");
    }

    fn endLine(self: *Printer) PrintError!void {
        try self.w.writeByte('\n');
    }

    fn line(self: *Printer, s: []const u8) PrintError!void {
        try self.beginLine();
        try self.w.writeAll(s);
        try self.endLine();
    }

    fn printModule(self: *Printer) PrintError!void {
        const module = self.module;
        try self.beginLine();
        try self.w.writeAll("module ");
        try writeDebugString(self.w, module.name);
        try self.w.print(" v{d} {{", .{module.schema_version});
        try self.endLine();
        self.indent += 1;

        if (module.features.len != 0) {
            try self.beginLine();
            try self.w.writeAll("features: ");
            for (module.features, 0..) |f, i| {
                if (i != 0) try self.w.writeAll(", ");
                try self.w.writeAll(f);
            }
            try self.endLine();
        }
        if (module.strings.len != 0) {
            try self.line("strings {");
            self.indent += 1;
            for (module.strings, 0..) |s, i| {
                try self.beginLine();
                try self.w.print("${d} = ", .{i});
                try writeDebugString(self.w, s);
                try self.endLine();
            }
            self.indent -= 1;
            try self.line("}");
        }
        if (module.broadcasts.len != 0) {
            try self.line("broadcasts {");
            self.indent += 1;
            for (module.broadcasts) |*b| {
                try self.beginLine();
                try self.w.print("${d} = ", .{b.id});
                try writeDebugString(self.w, module.stringAt(b.name));
                try self.endLine();
            }
            self.indent -= 1;
            try self.line("}");
        }
        for (module.targets) |*target| try self.printTarget(target);

        self.indent -= 1;
        try self.line("}");
    }

    fn printTarget(self: *Printer, target: *const mir.Target) PrintError!void {
        try self.beginLine();
        try self.w.print("target {d} {s} ", .{ target.id, mir.targetKindName(target.kind) });
        try writeDebugString(self.w, target.name);
        try self.w.writeAll(" {");
        try self.endLine();
        self.indent += 1;

        for (target.variables) |*v| {
            try self.beginLine();
            try self.w.writeAll("var ");
            try writeVarName(self.w, target, v.id);
            try self.w.writeAll(": any init=");
            try writeFmtF64(self.w, v.initial_number);
            try self.w.print(" ({s})", .{mir.variableScopeName(v.scope)});
            try self.endLine();
        }
        for (target.lists) |*l| {
            try self.beginLine();
            try self.w.writeAll("list ");
            try writeListName(self.w, target, l.id);
            try self.w.writeAll(" = [");
            for (l.initial_numbers, 0..) |n, i| {
                if (i != 0) try self.w.writeAll(", ");
                try writeFmtF64(self.w, n);
            }
            try self.w.writeAll("]");
            try self.endLine();
        }
        for (target.procedures) |*proc| try self.printProcedure(proc, target);
        for (target.scripts) |*script| try self.printScript(script, target);

        self.indent -= 1;
        try self.line("}");
    }

    fn printProcedure(self: *Printer, proc: *const mir.Procedure, target: *const mir.Target) PrintError!void {
        try self.beginLine();
        try self.w.writeAll("proc ");
        try writeProcName(self.w, self.module, target, proc.id);
        try self.w.writeByte('(');
        try writeDebugString(self.w, self.module.stringAt(proc.proccode));
        if (proc.params.len != 0) {
            try self.w.writeAll("; ");
            try writeParams(self.w, proc.params);
        }
        try self.w.writeByte(')');
        if (proc.warp) try self.w.writeAll(" warp");
        try self.w.writeAll(" {");
        try self.endLine();
        self.indent += 1;
        try self.printRegionBody(&proc.body, target);
        self.indent -= 1;
        try self.line("}");
    }

    fn printScript(self: *Printer, script: *const mir.Script, target: *const mir.Target) PrintError!void {
        try self.beginLine();
        try self.w.print("script {d} on ", .{script.id});
        try writeHat(self.w, script.hat);
        if (script.warp) try self.w.writeAll(" warp");
        if (script.may_yield) try self.w.writeAll(" may_yield");
        if (script.restart_existing) try self.w.writeAll(" restart");
        if (script.single_spawn) try self.w.writeAll(" single_spawn");
        if (script.edge_activated) try self.w.writeAll(" edge");
        try self.w.writeAll(" {");
        try self.endLine();
        self.indent += 1;
        try self.printRegionBody(&script.body, target);
        self.indent -= 1;
        try self.line("}");
    }

    fn printRegionBody(self: *Printer, region: *const mir.Region, target: *const mir.Target) PrintError!void {
        if (region.params.len != 0) {
            try self.beginLine();
            try self.w.writeAll("^entry(");
            try writeParams(self.w, region.params);
            try self.w.writeAll("):");
            try self.endLine();
        }
        for (region.ops) |*node| try self.printNode(node, target);
    }

    fn printRegionBlock(self: *Printer, region: *const mir.Region, target: *const mir.Target) PrintError!void {
        if (region.params.len != 0) {
            try self.beginLine();
            try self.w.writeAll("^entry(");
            try writeParams(self.w, region.params);
            try self.w.writeAll("):");
            try self.endLine();
        }
        self.indent += 1;
        for (region.ops) |*node| try self.printNode(node, target);
        self.indent -= 1;
    }

    fn printNode(self: *Printer, node: *const mir.OpNode, target: *const mir.Target) PrintError!void {
        const op = &node.op;
        switch (op.kind) {
            .ctrl_if => {
                try self.beginLine();
                try writeResultsPrefix(self.w, node.results);
                try self.w.writeAll("ctrl.if ");
                try writeValueName(self.w, op.cond);
                try self.w.writeAll(" {");
                try self.endLine();
                try self.printRegionBlock(op.then_region, target);
                if (op.else_region) |elseRegion| {
                    try self.line("} else {");
                    try self.printRegionBlock(elseRegion, target);
                    try self.line("}");
                } else {
                    try self.line("}");
                }
            },
            .ctrl_repeat => {
                try self.beginLine();
                try writeResultsPrefix(self.w, node.results);
                try self.w.writeAll("ctrl.repeat ");
                try writeValueName(self.w, op.count);
                try self.w.writeAll(" init(");
                try writeJoinValues(self.w, op.init_args);
                try self.w.writeAll(") {");
                try self.endLine();
                try self.printRegionBlock(op.body, target);
                try self.line("}");
            },
            .ctrl_for_each => {
                try self.beginLine();
                try writeResultsPrefix(self.w, node.results);
                try self.w.writeAll("ctrl.foreach ");
                try writeVarName(self.w, target, op.var_id);
                try self.w.writeAll(" x ");
                try writeValueName(self.w, op.count);
                try self.w.writeAll(" init(");
                try writeJoinValues(self.w, op.init_args);
                try self.w.writeAll(") {");
                try self.endLine();
                try self.printRegionBlock(op.body, target);
                try self.line("}");
            },
            .ctrl_while => {
                try self.beginLine();
                try writeResultsPrefix(self.w, node.results);
                try self.w.writeAll("ctrl.while init(");
                try writeJoinValues(self.w, op.init_args);
                try self.w.writeAll(") cond {");
                try self.endLine();
                try self.printRegionBlock(op.cond_region, target);
                try self.line("} do {");
                try self.printRegionBlock(op.body_region, target);
                try self.line("}");
            },
            .ctrl_forever => {
                // NOTE: the C++ printer emits no results prefix here.
                try self.beginLine();
                try self.w.writeAll("ctrl.forever init(");
                try writeJoinValues(self.w, op.init_args);
                try self.w.writeAll(") {");
                try self.endLine();
                try self.printRegionBlock(op.body, target);
                try self.line("}");
            },
            else => {
                try self.beginLine();
                try writeResultsPrefix(self.w, node.results);
                try self.printSimpleOp(op, target);
                try self.endLine();
            },
        }
    }

    fn printSimpleOp(self: *Printer, op: *const mir.Op, target: *const mir.Target) PrintError!void {
        const w = self.w;
        const module = self.module;
        switch (op.kind) {
            .const_f64 => {
                try w.writeAll("const.f64 ");
                try writeFmtF64(w, op.f64_value);
            },
            .const_i64 => try w.print("const.i64 {d}", .{op.i64_value}),
            .const_bool => try w.writeAll(if (op.bool_value) "const.bool true" else "const.bool false"),
            .const_str => {
                try w.writeAll("const.str ");
                try writeDebugString(w, module.stringAt(op.str_value));
            },

            .cast_to_num => try w.print("cast.num %{d}", .{op.a}),
            .cast_to_num_or_nan => try w.print("cast.num_or_nan %{d}", .{op.a}),
            .cast_to_bool => try w.print("cast.bool %{d}", .{op.a}),
            .cast_to_str => try w.print("cast.str %{d}", .{op.a}),
            .cast_box => try w.print("cast.box %{d}", .{op.a}),

            .sc_add => try w.print("sc.add %{d}, %{d}", .{ op.a, op.b }),
            .sc_sub => try w.print("sc.sub %{d}, %{d}", .{ op.a, op.b }),
            .sc_mul => try w.print("sc.mul %{d}, %{d}", .{ op.a, op.b }),
            .sc_div => try w.print("sc.div %{d}, %{d}", .{ op.a, op.b }),
            .sc_mod => try w.print("sc.mod %{d}, %{d}", .{ op.a, op.b }),
            .sc_eq => try w.print("sc.eq %{d}, %{d}", .{ op.a, op.b }),
            .sc_lt => try w.print("sc.lt %{d}, %{d}", .{ op.a, op.b }),
            .sc_gt => try w.print("sc.gt %{d}, %{d}", .{ op.a, op.b }),
            .sc_join => try w.print("sc.join %{d}, %{d}", .{ op.a, op.b }),
            .sc_letter_of => try w.print("sc.letter_of %{d}, %{d}", .{ op.a, op.b }),
            .sc_str_len => try w.print("sc.str_len %{d}", .{op.a}),
            .sc_str_contains => try w.print("sc.str_contains %{d}, %{d}", .{ op.a, op.b }),
            .sc_random => try w.print("sc.random %{d}, %{d}", .{ op.a, op.b }),

            .f64_add => try w.print("f64.add %{d}, %{d}", .{ op.a, op.b }),
            .f64_sub => try w.print("f64.sub %{d}, %{d}", .{ op.a, op.b }),
            .f64_mul => try w.print("f64.mul %{d}, %{d}", .{ op.a, op.b }),
            .f64_div => try w.print("f64.div %{d}, %{d}", .{ op.a, op.b }),
            .f64_mod => try w.print("f64.mod %{d}, %{d}", .{ op.a, op.b }),
            .f64_neg => try w.print("f64.neg %{d}", .{op.a}),
            .f64_abs => try w.print("f64.abs %{d}", .{op.a}),
            .f64_floor => try w.print("f64.floor %{d}", .{op.a}),
            .f64_ceil => try w.print("f64.ceil %{d}", .{op.a}),
            .f64_round => try w.print("f64.round %{d}", .{op.a}),
            .f64_sqrt => try w.print("f64.sqrt %{d}", .{op.a}),
            .f64_sin => try w.print("f64.sin %{d}", .{op.a}),
            .f64_cos => try w.print("f64.cos %{d}", .{op.a}),
            .f64_tan => try w.print("f64.tan %{d}", .{op.a}),
            .f64_asin => try w.print("f64.asin %{d}", .{op.a}),
            .f64_acos => try w.print("f64.acos %{d}", .{op.a}),
            .f64_atan => try w.print("f64.atan %{d}", .{op.a}),
            .f64_ln => try w.print("f64.ln %{d}", .{op.a}),
            .f64_log10 => try w.print("f64.log10 %{d}", .{op.a}),
            .f64_exp => try w.print("f64.exp %{d}", .{op.a}),
            .f64_pow10 => try w.print("f64.pow10 %{d}", .{op.a}),
            .f64_eq => try w.print("f64.eq %{d}, %{d}", .{ op.a, op.b }),
            .f64_lt => try w.print("f64.lt %{d}, %{d}", .{ op.a, op.b }),
            .f64_gt => try w.print("f64.gt %{d}, %{d}", .{ op.a, op.b }),

            .i64_add => try w.print("i64.add %{d}, %{d}", .{ op.a, op.b }),
            .i64_sub => try w.print("i64.sub %{d}, %{d}", .{ op.a, op.b }),
            .i64_mul => try w.print("i64.mul %{d}, %{d}", .{ op.a, op.b }),
            .i64_eq => try w.print("i64.eq %{d}, %{d}", .{ op.a, op.b }),
            .i64_lt => try w.print("i64.lt %{d}, %{d}", .{ op.a, op.b }),
            .i64_gt => try w.print("i64.gt %{d}, %{d}", .{ op.a, op.b }),
            .i64_to_f64 => try w.print("i64.to_f64 %{d}", .{op.a}),
            .f64_to_i64 => try w.print("f64.to_i64 %{d}", .{op.a}),

            .bool_not => try w.print("bool.not %{d}", .{op.a}),
            .bool_and => try w.print("bool.and %{d}, %{d}", .{ op.a, op.b }),
            .bool_or => try w.print("bool.or %{d}, %{d}", .{ op.a, op.b }),

            .var_get => {
                try w.writeAll("var.get ");
                try writeVarName(w, target, op.var_id);
            },
            .var_set => {
                try w.writeAll("var.set ");
                try writeVarName(w, target, op.var_id);
                try w.print(", %{d}", .{op.value});
            },
            .var_get_f64 => {
                try w.writeAll("var.get.f64 ");
                try writeVarName(w, target, op.var_id);
            },
            .var_set_f64 => {
                try w.writeAll("var.set.f64 ");
                try writeVarName(w, target, op.var_id);
                try w.print(", %{d}", .{op.value});
            },

            .list_get => {
                try w.writeAll("list.get ");
                try writeListName(w, target, op.list);
                try w.print("[%{d}]", .{op.index});
            },
            .list_get_f64 => {
                try w.writeAll("list.get.f64 ");
                try writeListName(w, target, op.list);
                try w.print("[%{d}]", .{op.index});
            },
            .list_replace => {
                try w.writeAll("list.set ");
                try writeListName(w, target, op.list);
                try w.print("[%{d}], %{d}", .{ op.index, op.value });
            },
            .list_replace_f64 => {
                try w.writeAll("list.set.f64 ");
                try writeListName(w, target, op.list);
                try w.print("[%{d}], %{d}", .{ op.index, op.value });
            },
            .list_push => {
                try w.writeAll("list.push ");
                try writeListName(w, target, op.list);
                try w.print(", %{d}", .{op.value});
            },
            .list_insert => {
                try w.writeAll("list.insert ");
                try writeListName(w, target, op.list);
                try w.print("[%{d}], %{d}", .{ op.index, op.value });
            },
            .list_delete => {
                try w.writeAll("list.delete ");
                try writeListName(w, target, op.list);
                try w.print("[%{d}]", .{op.index});
            },
            .list_delete_all => {
                try w.writeAll("list.clear ");
                try writeListName(w, target, op.list);
            },
            .list_len => {
                try w.writeAll("list.len ");
                try writeListName(w, target, op.list);
            },
            .list_index_of => {
                try w.writeAll("list.index_of ");
                try writeListName(w, target, op.list);
                try w.print(", %{d}", .{op.item});
            },
            .list_contains => {
                try w.writeAll("list.contains ");
                try writeListName(w, target, op.list);
                try w.print(", %{d}", .{op.item});
            },
            .list_contents => {
                try w.writeAll("list.contents ");
                try writeListName(w, target, op.list);
            },

            .list_zip => {
                try w.writeAll("list.zip ");
                try writeListName(w, target, op.dst);
                try w.writeAll(" = ");
                try writeListName(w, target, op.lhs);
                try w.writeByte(' ');
                try w.writeByte(binopSym(op.list_bin_op));
                try w.writeByte(' ');
                try writeListName(w, target, op.rhs);
                try w.print(" (len=%{d})", .{op.len});
            },
            .list_map_scalar => {
                try w.writeAll("list.map.scalar ");
                try writeListName(w, target, op.dst);
                try w.writeAll(" = ");
                try writeListName(w, target, op.src);
                try w.writeByte(' ');
                try w.writeByte(binopSym(op.list_bin_op));
                try w.print(" %{d} (len=%{d})", .{ op.scalar, op.len });
            },

            .ctrl_yield_values => {
                try w.writeAll("ctrl.yield");
                if (op.values.len != 0) {
                    try w.writeByte(' ');
                    try writeJoinValues(w, op.values);
                }
            },
            .ctrl_continue => {
                try w.writeAll("ctrl.continue");
                if (op.values.len != 0) {
                    try w.writeByte(' ');
                    try writeJoinValues(w, op.values);
                }
            },
            .ctrl_call => {
                try w.writeAll("ctrl.call ");
                try writeProcName(w, module, target, op.proc_id);
                try w.writeByte('(');
                try writeJoinValues(w, op.args);
                try w.writeByte(')');
            },
            .ctrl_return => {
                try w.writeAll("ctrl.return");
                if (op.return_value) |v| try w.print(" %{d}", .{v});
            },
            .ctrl_stop => try w.print("ctrl.stop {s}", .{mir.stopKindName(op.stop_kind)}),

            .yield => {
                try w.writeAll("yield ");
                try writeYieldKind(w, op.yield_kind);
            },

            .host => {
                try w.writeAll(mir.hostOpName(op.host_op));
                try w.writeByte('(');
                try writeJoinValues(w, op.args);
                try w.writeByte(')');
            },

            .ext_call => {
                try w.writeAll("ext.call ");
                try writeDebugString(w, module.stringAt(op.opcode));
                try w.writeByte('(');
                try writeJoinValues(w, op.args);
                try w.writeByte(')');
                if (op.fields.len != 0) {
                    try w.writeAll(" [");
                    for (op.fields, 0..) |f, i| {
                        if (i != 0) try w.writeAll(", ");
                        try w.writeAll(module.stringAt(f.first));
                        try w.writeByte('=');
                        try writeDebugString(w, module.stringAt(f.second));
                    }
                    try w.writeByte(']');
                }
            },

            .host_call => {
                try w.writeAll("host.call ");
                try writeDebugString(w, module.stringAt(op.name_id));
                try w.writeByte('(');
                try writeJoinValues(w, op.args);
                try w.writeByte(')');
            },

            // Structured control ops are handled by printNode; compact
            // fallback (matches the C++ printSimpleOp fallbacks).
            .ctrl_if => try w.print("ctrl.if %{d} {{ ... }}", .{op.cond}),
            .ctrl_repeat => {
                try w.print("ctrl.repeat %{d} init(", .{op.count});
                try writeJoinValues(w, op.init_args);
                try w.writeAll(") { ... }");
            },
            .ctrl_for_each => {
                try w.writeAll("ctrl.foreach ");
                try writeVarName(w, target, op.var_id);
                try w.print(" x %{d} init(", .{op.count});
                try writeJoinValues(w, op.init_args);
                try w.writeAll(") { ... }");
            },
            .ctrl_while => {
                try w.writeAll("ctrl.while init(");
                try writeJoinValues(w, op.init_args);
                try w.writeAll(") { ... }");
            },
            .ctrl_forever => {
                try w.writeAll("ctrl.forever init(");
                try writeJoinValues(w, op.init_args);
                try w.writeAll(") { ... }");
            },
        }
    }
};

fn binopSym(op: mir.ListBinOp) u8 {
    return switch (op) {
        .add => '+',
        .sub => '-',
        .mul => '*',
        .div => '/',
    };
}

fn writeHat(w: *Writer, hat: mir.HatKind) PrintError!void {
    switch (hat.kind) {
        .green_flag => try w.writeAll("green_flag"),
        .key_pressed => {
            try w.writeAll("key_pressed(");
            try writeDebugString(w, hat.value);
            try w.writeByte(')');
        },
        .sprite_clicked => try w.writeAll("sprite_clicked"),
        .stage_clicked => try w.writeAll("stage_clicked"),
        .backdrop_switch => {
            try w.writeAll("backdrop_switch(");
            try writeDebugString(w, hat.value);
            try w.writeByte(')');
        },
        .broadcast => {
            try w.writeAll("broadcast(");
            try writeDebugString(w, hat.value);
            try w.writeByte(')');
        },
        .when_greater_than => {
            try w.writeAll("when_greater_than(");
            try writeDebugString(w, hat.value);
            try w.writeByte(')');
        },
        .clone_start => try w.writeAll("clone_start"),
        .unknown => {
            try w.writeAll("unknown(");
            try writeDebugString(w, hat.value);
            try w.writeByte(')');
        },
    }
}

fn writeYieldKind(w: *Writer, kind: mir.YieldKind) PrintError!void {
    switch (kind.kind) {
        .loop => try w.writeAll("loop"),
        .warp_check => try w.writeAll("warp_check"),
        .tick => try w.writeAll("tick"),
        .recursive_call => try w.writeAll("recursive_call"),
        .wait_poll => try w.print("wait_poll({s})", .{mir.pollOpName(kind.poll)}),
    }
}

fn writeValueName(w: *Writer, id: mir.ValueId) PrintError!void {
    try w.print("%{d}", .{id});
}

fn writeJoinValues(w: *Writer, ids: []const mir.ValueId) PrintError!void {
    for (ids, 0..) |id, i| {
        if (i != 0) try w.writeAll(", ");
        try writeValueName(w, id);
    }
}

fn writeParams(w: *Writer, params: []const mir.BlockParam) PrintError!void {
    for (params, 0..) |p, i| {
        if (i != 0) try w.writeAll(", ");
        try w.print("%{d}: {s}", .{ p.id, p.ty.name() });
    }
}

fn writeResultsPrefix(w: *Writer, results: []const mir.OpResult) PrintError!void {
    if (results.len == 0) return;
    for (results, 0..) |r, i| {
        if (i != 0) try w.writeAll(", ");
        try w.print("%{d}: {s}", .{ r.id, r.ty.name() });
    }
    try w.writeAll(" = ");
}

/// Rust `{:?}`-equivalent string literal: double-quoted, control characters
/// escaped (`\u{...}` for the rest), multibyte UTF-8 passed through raw.
fn writeDebugString(w: *Writer, s: []const u8) PrintError!void {
    const hex = "0123456789abcdef";
    try w.writeByte('"');
    for (s) |ch| {
        switch (ch) {
            '"' => try w.writeAll("\\\""),
            '\\' => try w.writeAll("\\\\"),
            '\n' => try w.writeAll("\\n"),
            '\r' => try w.writeAll("\\r"),
            '\t' => try w.writeAll("\\t"),
            else => {
                if (ch < 0x20 or ch == 0x7f) {
                    try w.writeAll("\\u{");
                    if (ch >= 0x10) try w.writeByte(hex[(ch >> 4) & 0xf]);
                    try w.writeByte(hex[ch & 0xf]);
                    try w.writeByte('}');
                } else {
                    try w.writeByte(ch);
                }
            },
        }
    }
    try w.writeByte('"');
}

fn isBareName(name: []const u8) bool {
    if (name.len == 0) return false;
    const first = name[0];
    if (first >= '0' and first <= '9') return false;
    for (name) |c| {
        const alnum = (c >= 'a' and c <= 'z') or (c >= 'A' and c <= 'Z') or
            (c >= '0' and c <= '9') or c >= 0x80;
        if (!alnum and c != '_' and c != '-') return false;
    }
    return true;
}

/// Bare name when it can appear unquoted after `@`, else the debug string.
fn writeSanitizedBare(w: *Writer, name: []const u8) PrintError!void {
    if (isBareName(name)) {
        try w.writeAll(name);
    } else {
        try writeDebugString(w, name);
    }
}

// Name lookups scan the target's declarations back-to-front so a repeated
// id resolves to the last declaration, matching the C++ unordered_map fills.

fn writeVarName(w: *Writer, target: *const mir.Target, id: u32) PrintError!void {
    var i = target.variables.len;
    while (i > 0) {
        i -= 1;
        const v = &target.variables[i];
        if (v.id == id) {
            try w.writeByte('@');
            try writeSanitizedBare(w, v.name);
            return;
        }
    }
    try w.print("@var{d}", .{id});
}

fn writeListName(w: *Writer, target: *const mir.Target, id: u32) PrintError!void {
    var i = target.lists.len;
    while (i > 0) {
        i -= 1;
        const l = &target.lists[i];
        if (l.id == id) {
            try w.writeByte('@');
            try writeSanitizedBare(w, l.name);
            return;
        }
    }
    try w.print("@list{d}", .{id});
}

fn writeProcName(w: *Writer, module: *const mir.Module, target: *const mir.Target, id: u32) PrintError!void {
    var i = target.procedures.len;
    while (i > 0) {
        i -= 1;
        const p = &target.procedures[i];
        if (p.id == id) {
            try w.writeByte('@');
            try writeSanitizedBare(w, module.stringAt(p.proccode));
            return;
        }
    }
    try w.print("@proc{d}", .{id});
}

fn mulLimbs(limbs: []u32, n: *usize, mult: u32) void {
    var carry: u64 = 0;
    for (limbs[0..n.*]) |*l| {
        const cur: u64 = @as(u64, l.*) * mult + carry;
        l.* = @truncate(cur % 1_000_000_000);
        carry = cur / 1_000_000_000;
    }
    while (carry > 0) {
        limbs[n.*] = @intCast(carry % 1_000_000_000);
        carry /= 1_000_000_000;
        n.* += 1;
    }
}

/// Writes the exact decimal expansion of a non-negative integral f64
/// (no sign, no decimal point). Caller guarantees the value is integral.
fn writeExactInteger(w: *Writer, value: f64) PrintError!void {
    const bits: u64 = @bitCast(value);
    const expField: u64 = (bits >> 52) & 0x7ff;
    const frac: u64 = bits & ((@as(u64, 1) << 52) - 1);
    var mantissa: u64 = undefined;
    var be: i32 = undefined; // value == mantissa * 2^be
    if (expField == 0) {
        mantissa = frac;
        be = -1074;
    } else {
        mantissa = frac | (@as(u64, 1) << 52);
        be = @as(i32, @intCast(expField)) - 1023 - 52;
    }
    if (mantissa == 0) {
        try w.writeByte('0');
        return;
    }
    if (be < 0) {
        const shift: u6 = @intCast(@min(-be, @as(i32, 63)));
        try w.print("{d}", .{mantissa >> shift});
        return;
    }
    var limbs: [40]u32 = undefined;
    var nlimb: usize = 0;
    var m = mantissa;
    while (m > 0) : (m /= 1_000_000_000) {
        limbs[nlimb] = @intCast(m % 1_000_000_000);
        nlimb += 1;
    }
    var e = be;
    while (e >= 30) : (e -= 30) mulLimbs(limbs[0..], &nlimb, @as(u32, 1) << 30);
    if (e > 0) mulLimbs(limbs[0..], &nlimb, @as(u32, 1) << @intCast(e));
    try w.print("{d}", .{limbs[nlimb - 1]});
    var i = nlimb - 1;
    while (i > 0) {
        i -= 1;
        var tmp: [16]u8 = undefined;
        const s = std.fmt.bufPrint(&tmp, "{d}", .{limbs[i]}) catch unreachable;
        for (0..(9 - s.len)) |_| try w.writeByte('0');
        try w.writeAll(s);
    }
}

fn decimalDigits(n: u32) usize {
    var count: usize = 1;
    var v = n;
    while (v >= 10) : (v /= 10) count += 1;
    return count;
}

/// C++ `fmtF64`: `std::to_chars` general format (shortest round-trip digits,
/// fixed vs scientific chosen by whichever is shorter, ties to fixed), then
/// Rust-style normalization (exponent without `+`/zero padding, `.0` appended
/// to plain integers). Digits come from Zig's Ryu scientific renderer.
fn writeFmtF64(w: *Writer, value: f64) PrintError!void {
    if (std.math.isNan(value)) return w.writeAll("nan");
    if (std.math.isInf(value)) return w.writeAll(if (std.math.signbit(value)) "-inf" else "inf");

    var buf: [64]u8 = undefined;
    const sci = std.fmt.float.render(&buf, value, .{}) catch return w.writeAll("0.0");

    var start: usize = 0;
    const negative = sci[0] == '-';
    if (negative) start = 1;
    const epos = std.mem.indexOfScalar(u8, sci, 'e') orelse return w.writeAll("0.0");
    const exp10: i32 = std.fmt.parseInt(i32, sci[epos + 1 ..], 10) catch 0;

    var digits_buf: [24]u8 = undefined;
    var nd: usize = 0;
    for (sci[start..epos]) |c| {
        if (c != '.') {
            digits_buf[nd] = c;
            nd += 1;
        }
    }
    const digits = digits_buf[0..nd];

    const absExp: u32 = @intCast(@abs(exp10));
    const sciLen = nd + @as(usize, @intFromBool(nd > 1)) + 1 + 1 + @max(@as(usize, 2), decimalDigits(absExp));
    const fixedLen: usize = blk: {
        if (exp10 >= 0) {
            const intLen: usize = @intCast(exp10);
            const intDigits = intLen + 1;
            break :blk if (nd <= intDigits) intDigits else nd + 1;
        }
        break :blk nd + @as(usize, @intCast(@abs(exp10))) + 1;
    };

    if (negative) try w.writeByte('-');

    if (sciLen < fixedLen) {
        try w.writeByte(digits[0]);
        if (nd > 1) {
            try w.writeByte('.');
            try w.writeAll(digits[1..]);
        }
        try w.writeByte('e');
        if (exp10 < 0) try w.writeByte('-');
        try w.print("{d}", .{absExp});
        return;
    }

    // Fixed notation.
    if (exp10 >= 0) {
        const intDigits: usize = @as(usize, @intCast(exp10)) + 1;
        if (nd <= intDigits) {
            // Integral value: libstdc++ prints the exact integer decimal
            // (e.g. ...768), not the shortest digits zero-padded (...800).
            try writeExactInteger(w, @abs(value));
            try w.writeAll(".0");
        } else {
            try w.writeAll(digits[0..intDigits]);
            try w.writeByte('.');
            try w.writeAll(digits[intDigits..]);
        }
    } else {
        try w.writeAll("0.");
        for (0..@as(usize, @intCast(@abs(exp10) - 1))) |_| try w.writeByte('0');
        try w.writeAll(digits);
    }
}
