//! xyo-mir CLI: port of `packages/xyo-mir/tools/xyo-mir/main.cpp`.
//! Subcommands: lower / opt / print / verify / deps.
//! Exit codes: 0 success (incl. --help), 1 runtime error, 2 usage error.

const std = @import("std");
const xyo_mir = @import("xyo_mir");

const usage_text =
    \\xyo-mir - Pure Scratch Structured SSA IR toolkit (parser / lower / opt / printer)
    \\
    \\Usage: xyo-mir <COMMAND>
    \\
    \\Commands:
    \\  lower   Parse .sb3 / project.json and lower to IR (JSON or human-readable text).
    \\  opt     Run optimization layers on a MIR JSON (or .sb3 / project.json).
    \\  print   Pretty-print a MIR JSON (or .sb3 / project.json) in human-readable form.
    \\  verify  Verify a MIR JSON (or .sb3 / project.json).
    \\  deps    Analyze script memory dependencies & parallel execution groups (JSON or Graphviz DOT).
    \\  help    Print this message or the help of the given subcommand(s)
    \\
    \\Usage:
    \\  xyo-mir lower <INPUT> [-o|--output <PATH>] [--format json|text] [--opt]
    \\  xyo-mir opt <INPUT> [-o|--output <PATH>] [--format json|text]
    \\  xyo-mir print <INPUT> [--opt]
    \\  xyo-mir verify <INPUT>
    \\  xyo-mir deps <INPUT> [--dot]
    \\
    \\Options:
    \\  -h, --help  Print help
    \\
;

const SubArgs = struct {
    input: []const u8 = "",
    has_input: bool = false,
    output: ?[]const u8 = null,
    format: xyo_mir.Format = .text,
    opt: bool = false,
    dot: bool = false,
};

const SubSpec = struct {
    allow_output: bool = false,
    allow_format: bool = false,
    allow_opt: bool = false,
    allow_dot: bool = false,
    default_format: xyo_mir.Format = .text,
};

const ParseResult = enum { ok, help, usage_error };

const Ctx = struct {
    arena: std.mem.Allocator,
    io: std.Io,
    stdout: *std.Io.Writer,
    stderr: *std.Io.Writer,
};

fn isSubcommand(s: []const u8) bool {
    return std.mem.eql(u8, s, "lower") or
        std.mem.eql(u8, s, "opt") or
        std.mem.eql(u8, s, "print") or
        std.mem.eql(u8, s, "verify") or
        std.mem.eql(u8, s, "deps");
}

fn printUsage(writer: *std.Io.Writer) void {
    writer.writeAll(usage_text) catch {};
}

fn usageError(ctx: *const Ctx) u8 {
    printUsage(ctx.stderr);
    return 2;
}

fn runtimeError(ctx: *const Ctx, msg: []const u8) u8 {
    ctx.stderr.print("{s}\n", .{msg}) catch {};
    return 1;
}

fn rootError(ctx: *const Ctx, err: xyo_mir.Error) u8 {
    return runtimeError(ctx, xyo_mir.errorMessage(err));
}

/// Mirrors C++ `nextValueMissing`: no next token, or next token looks like a flag.
fn nextValueMissing(args: []const [:0]const u8, i: usize) bool {
    if (i + 1 >= args.len) return true;
    const nxt = args[i + 1];
    return nxt.len > 1 and nxt[0] == '-';
}

fn parseSubArgs(args: []const [:0]const u8, spec: SubSpec, out: *SubArgs) ParseResult {
    out.format = spec.default_format;
    var end_opts = false;
    var i: usize = 2;
    while (i < args.len) : (i += 1) {
        const tok: []const u8 = args[i];
        if (!end_opts and std.mem.eql(u8, tok, "--")) {
            end_opts = true;
            continue;
        }
        if (!end_opts and tok.len >= 2 and tok[0] == '-' and tok[1] == '-') {
            const body = tok[2..];
            var name: []const u8 = body;
            var eq_val: ?[]const u8 = null;
            if (std.mem.indexOfScalar(u8, body, '=')) |eq| {
                name = body[0..eq];
                eq_val = body[eq + 1 ..];
            }
            if (std.mem.eql(u8, name, "help") and eq_val == null) return .help;
            if (std.mem.eql(u8, name, "output") and spec.allow_output) {
                if (eq_val) |v| {
                    out.output = v;
                } else {
                    if (nextValueMissing(args, i)) return .usage_error;
                    i += 1;
                    out.output = args[i];
                }
                continue;
            }
            if (std.mem.eql(u8, name, "format") and spec.allow_format) {
                const val: []const u8 = if (eq_val) |v| v else blk: {
                    if (nextValueMissing(args, i)) return .usage_error;
                    i += 1;
                    break :blk args[i];
                };
                if (std.mem.eql(u8, val, "json")) {
                    out.format = .json;
                } else if (std.mem.eql(u8, val, "text")) {
                    out.format = .text;
                } else {
                    return .usage_error;
                }
                continue;
            }
            if (std.mem.eql(u8, name, "opt") and spec.allow_opt and eq_val == null) {
                out.opt = true;
                continue;
            }
            if (std.mem.eql(u8, name, "dot") and spec.allow_dot and eq_val == null) {
                out.dot = true;
                continue;
            }
            return .usage_error;
        }
        if (!end_opts and tok.len > 1 and tok[0] == '-') {
            if (std.mem.eql(u8, tok, "-h")) return .help;
            if (tok.len >= 2 and tok[1] == 'o' and spec.allow_output) {
                if (tok.len > 2) {
                    out.output = tok[2..];
                } else {
                    if (nextValueMissing(args, i)) return .usage_error;
                    i += 1;
                    out.output = args[i];
                }
                continue;
            }
            return .usage_error;
        }
        if (out.has_input) return .usage_error;
        out.input = tok;
        out.has_input = true;
    }
    if (!out.has_input) return .usage_error;
    return .ok;
}

fn readInputFile(ctx: *const Ctx, path: []const u8) ?[]u8 {
    return std.Io.Dir.cwd().readFileAlloc(ctx.io, path, ctx.arena, .unlimited) catch null;
}

/// Mirror of C++ `writeRendered`: stdout gets a trailing newline, files do not.
fn writeRendered(ctx: *const Ctx, rendered: []const u8, output: ?[]const u8) u8 {
    if (output) |path| {
        std.Io.Dir.cwd().writeFile(ctx.io, .{
            .sub_path = path,
            .data = rendered,
        }) catch {
            ctx.stderr.print("failed to write {s}\n", .{path}) catch {};
            return 1;
        };
        return 0;
    }
    ctx.stdout.print("{s}\n", .{rendered}) catch {
        return runtimeError(ctx, "failed to write stdout");
    };
    return 0;
}

fn readOrReport(ctx: *const Ctx, path: []const u8) ?[]u8 {
    const bytes = readInputFile(ctx, path) orelse {
        ctx.stderr.print("failed to read {s}\n", .{path}) catch {};
        return null;
    };
    return bytes;
}

fn runLower(ctx: *const Ctx, args: SubArgs) u8 {
    const bytes = readOrReport(ctx, args.input) orelse return 1;
    const rendered = xyo_mir.lowerSb3(ctx.arena, bytes, args.format, args.opt) catch |err| {
        return rootError(ctx, err);
    };
    return writeRendered(ctx, rendered, args.output);
}

fn runOpt(ctx: *const Ctx, args: SubArgs) u8 {
    const bytes = readOrReport(ctx, args.input) orelse return 1;
    const rendered = xyo_mir.optimizeInput(ctx.arena, bytes, args.format) catch |err| {
        return rootError(ctx, err);
    };
    return writeRendered(ctx, rendered, args.output);
}

fn runPrint(ctx: *const Ctx, args: SubArgs) u8 {
    const bytes = readOrReport(ctx, args.input) orelse return 1;
    const rendered = xyo_mir.printInput(ctx.arena, bytes, args.opt) catch |err| {
        return rootError(ctx, err);
    };
    ctx.stdout.print("{s}\n", .{rendered}) catch {
        return runtimeError(ctx, "failed to write stdout");
    };
    return 0;
}

fn runVerify(ctx: *const Ctx, args: SubArgs) u8 {
    const bytes = readOrReport(ctx, args.input) orelse return 1;
    const info = xyo_mir.verifyInput(ctx.arena, bytes) catch |err| {
        return rootError(ctx, err);
    };
    ctx.stdout.print("ok: {s} ({d} targets)\n", .{ info.name, info.target_count }) catch {
        return runtimeError(ctx, "failed to write stdout");
    };
    return 0;
}

fn runDeps(ctx: *const Ctx, args: SubArgs) u8 {
    const bytes = readOrReport(ctx, args.input) orelse return 1;
    const rendered = xyo_mir.analyzeDeps(ctx.arena, bytes, args.dot) catch |err| {
        return rootError(ctx, err);
    };
    ctx.stdout.print("{s}\n", .{rendered}) catch {
        return runtimeError(ctx, "failed to write stdout");
    };
    return 0;
}

fn run(ctx: *const Ctx, args: []const [:0]const u8) u8 {
    if (args.len < 2) return usageError(ctx);

    const cmd: []const u8 = args[1];
    if (std.mem.eql(u8, cmd, "--help") or std.mem.eql(u8, cmd, "-h")) {
        printUsage(ctx.stdout);
        return 0;
    }
    if (std.mem.eql(u8, cmd, "help")) {
        if (args.len == 2) {
            printUsage(ctx.stdout);
            return 0;
        }
        if (args.len == 3 and isSubcommand(args[2])) {
            printUsage(ctx.stdout);
            return 0;
        }
        return usageError(ctx);
    }
    if (!isSubcommand(cmd)) return usageError(ctx);

    var spec = SubSpec{};
    if (std.mem.eql(u8, cmd, "lower")) {
        spec = .{ .allow_output = true, .allow_format = true, .allow_opt = true, .default_format = .text };
    } else if (std.mem.eql(u8, cmd, "opt")) {
        spec = .{ .allow_output = true, .allow_format = true, .default_format = .json };
    } else if (std.mem.eql(u8, cmd, "print")) {
        spec = .{ .allow_opt = true };
    } else if (std.mem.eql(u8, cmd, "deps")) {
        spec = .{ .allow_dot = true };
    }

    var sub = SubArgs{};
    switch (parseSubArgs(args, spec, &sub)) {
        .help => {
            printUsage(ctx.stdout);
            return 0;
        },
        .usage_error => return usageError(ctx),
        .ok => {},
    }

    if (std.mem.eql(u8, cmd, "lower")) return runLower(ctx, sub);
    if (std.mem.eql(u8, cmd, "opt")) return runOpt(ctx, sub);
    if (std.mem.eql(u8, cmd, "print")) return runPrint(ctx, sub);
    if (std.mem.eql(u8, cmd, "verify")) return runVerify(ctx, sub);
    return runDeps(ctx, sub);
}

pub fn main(init: std.process.Init) !void {
    const arena: std.mem.Allocator = init.arena.allocator();
    const args = try init.minimal.args.toSlice(arena);

    var stdout_buffer: [8192]u8 = undefined;
    var stdout_file_writer: std.Io.File.Writer = .init(.stdout(), init.io, &stdout_buffer);
    var stderr_buffer: [8192]u8 = undefined;
    var stderr_file_writer: std.Io.File.Writer = .init(.stderr(), init.io, &stderr_buffer);

    const ctx = Ctx{
        .arena = arena,
        .io = init.io,
        .stdout = &stdout_file_writer.interface,
        .stderr = &stderr_file_writer.interface,
    };

    const code = run(&ctx, args);
    ctx.stdout.flush() catch {};
    ctx.stderr.flush() catch {};
    if (code != 0) std.process.exit(@intCast(code));
}
