//! scratch2wasm CLI: compile a Scratch project (`.sb3` / `project.json`)
//! to a WebAssembly module plus a metadata JSON document.
//!
//! Usage: scratch2wasm <INPUT.sb3> [-o|--output <PATH>] [--meta <PATH>]
//!        [--no-meta] [--no-optimize]
//! Exit codes: 0 success (incl. --help), 1 runtime error, 2 usage error.

const std = @import("std");
const scratch2wasm = @import("scratch2wasm");

const usage_text =
    \\scratch2wasm - Compile Scratch 3.0 projects (.sb3) to WebAssembly
    \\
    \\Usage: scratch2wasm <INPUT.sb3> [-o|--output <PATH>] [--meta <PATH>] [--no-meta] [--no-optimize]
    \\
    \\Options:
    \\  -o, --output <PATH>  Output .wasm path (default: <input-stem>.wasm)
    \\  --meta <PATH>        Metadata JSON path (default: <output-stem>.meta.json)
    \\  --no-meta            Do not write the metadata JSON
    \\  --no-optimize        Skip the xyo-mir optimization passes
    \\  -h, --help           Print help
    \\
;

const Args = struct {
    input: []const u8 = "",
    has_input: bool = false,
    output: ?[]const u8 = null,
    meta: ?[]const u8 = null,
    meta_explicit: bool = false,
    no_meta: bool = false,
    optimize: bool = true,
};

const ParseResult = enum { ok, help, usage_error };

const Ctx = struct {
    arena: std.mem.Allocator,
    io: std.Io,
    stdout: *std.Io.Writer,
    stderr: *std.Io.Writer,
};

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

/// Mirrors the xyo-mir CLI's `nextValueMissing`: no next token, or the next
/// token looks like a flag.
fn nextValueMissing(args: []const [:0]const u8, i: usize) bool {
    if (i + 1 >= args.len) return true;
    const nxt = args[i + 1];
    return nxt.len > 1 and nxt[0] == '-';
}

fn parseArgs(args: []const [:0]const u8, out: *Args) ParseResult {
    var end_opts = false;
    var i: usize = 1;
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
            if (std.mem.eql(u8, name, "output")) {
                if (eq_val) |v| {
                    out.output = v;
                } else {
                    if (nextValueMissing(args, i)) return .usage_error;
                    i += 1;
                    out.output = args[i];
                }
                continue;
            }
            if (std.mem.eql(u8, name, "meta")) {
                if (eq_val) |v| {
                    out.meta = v;
                } else {
                    if (nextValueMissing(args, i)) return .usage_error;
                    i += 1;
                    out.meta = args[i];
                }
                out.meta_explicit = true;
                continue;
            }
            if (std.mem.eql(u8, name, "no-meta") and eq_val == null) {
                out.no_meta = true;
                continue;
            }
            if (std.mem.eql(u8, name, "no-optimize") and eq_val == null) {
                out.optimize = false;
                continue;
            }
            return .usage_error;
        }
        if (!end_opts and tok.len > 1 and tok[0] == '-') {
            if (std.mem.eql(u8, tok, "-h")) return .help;
            if (tok.len >= 2 and tok[1] == 'o') {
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
    if (out.no_meta and out.meta_explicit) return .usage_error;
    return .ok;
}

/// `<path>` with its extension replaced by `ext` (e.g. `.wasm`); appends the
/// extension when the basename has none.
fn withExtension(allocator: std.mem.Allocator, path: []const u8, ext: []const u8) ![]const u8 {
    const slash = std.mem.lastIndexOfAny(u8, path, "/\\");
    const base_start: usize = if (slash) |s| s + 1 else 0;
    const base = path[base_start..];
    if (std.mem.lastIndexOfScalar(u8, base, '.')) |dot| {
        if (dot > 0) {
            return std.mem.concat(allocator, u8, &.{ path[0 .. base_start + dot], ext });
        }
    }
    return std.mem.concat(allocator, u8, &.{ path, ext });
}

fn writeOutput(ctx: *const Ctx, path: []const u8, data: []const u8) bool {
    std.Io.Dir.cwd().writeFile(ctx.io, .{
        .sub_path = path,
        .data = data,
    }) catch {
        ctx.stderr.print("failed to write {s}\n", .{path}) catch {};
        return false;
    };
    return true;
}

fn run(ctx: *const Ctx, args: []const [:0]const u8) u8 {
    if (args.len < 2) return usageError(ctx);

    const first: []const u8 = args[1];
    if (std.mem.eql(u8, first, "--help") or std.mem.eql(u8, first, "-h")) {
        printUsage(ctx.stdout);
        return 0;
    }

    var parsed = Args{};
    switch (parseArgs(args, &parsed)) {
        .help => {
            printUsage(ctx.stdout);
            return 0;
        },
        .usage_error => return usageError(ctx),
        .ok => {},
    }

    const bytes = std.Io.Dir.cwd().readFileAlloc(ctx.io, parsed.input, ctx.arena, .unlimited) catch {
        ctx.stderr.print("failed to read {s}\n", .{parsed.input}) catch {};
        return 1;
    };

    const result = scratch2wasm.compileSb3(ctx.arena, bytes, .{ .optimize = parsed.optimize }) catch |err| {
        return runtimeError(ctx, scratch2wasm.errorMessage(err));
    };

    const wasm_path = parsed.output orelse withExtension(ctx.arena, parsed.input, ".wasm") catch {
        return runtimeError(ctx, "out of memory");
    };
    if (!writeOutput(ctx, wasm_path, result.wasm)) return 1;

    if (!parsed.no_meta) {
        const meta_path = parsed.meta orelse withExtension(ctx.arena, wasm_path, ".meta.json") catch {
            return runtimeError(ctx, "out of memory");
        };
        if (!writeOutput(ctx, meta_path, result.metadata_json)) return 1;
    }

    ctx.stdout.print("ok: {s} -> {s} ({d} bytes wasm)\n", .{ parsed.input, wasm_path, result.wasm.len }) catch {
        return runtimeError(ctx, "failed to write stdout");
    };
    return 0;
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
