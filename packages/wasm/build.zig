const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    // `xyo_mir` dependency, wired from the sibling package in both the
    // native and the wasm32-freestanding module graphs below.
    const xyo_mir_mod = b.createModule(.{
        .root_source_file = b.path("../xyo-mir/src/root.zig"),
        .target = target,
        .optimize = optimize,
    });

    // Library module, exposed to consumers as `scratch2wasm` (the Zig
    // counterpart of the TypeScript `compileSb3` entry point).
    const mod = b.addModule("scratch2wasm", .{
        .root_source_file = b.path("zig/src/root.zig"),
        .target = target,
        .optimize = optimize,
        .imports = &.{
            .{ .name = "xyo_mir", .module = xyo_mir_mod },
        },
    });

    const lib = b.addLibrary(.{
        .name = "scratch2wasm",
        .root_module = mod,
    });
    b.installArtifact(lib);

    // Standalone CLI (zig/tools/cli/main.zig): compiles `.sb3` -> `.wasm`
    // plus a metadata JSON document.
    const exe = b.addExecutable(.{
        .name = "scratch2wasm",
        .root_module = b.createModule(.{
            .root_source_file = b.path("zig/tools/cli/main.zig"),
            .target = target,
            .optimize = optimize,
            .imports = &.{
                .{ .name = "scratch2wasm", .module = mod },
                .{ .name = "xyo_mir", .module = xyo_mir_mod },
            },
        }),
    });
    b.installArtifact(exe);

    const run_step = b.step("run", "Run the scratch2wasm CLI");
    const run_cmd = b.addRunArtifact(exe);
    run_step.dependOn(&run_cmd.step);
    run_cmd.step.dependOn(b.getInstallStep());
    if (b.args) |args| {
        run_cmd.addArgs(args);
    }

    // WASM compiler bridge (zig/tools/wasm/bridge.zig): a freestanding
    // wasm32 module named scratch2wasm_compiler.wasm. With the entry point
    // disabled and rdynamic set, the bridge's `export fn`s land in the
    // module export section (plus memory for JS hosts). The library root
    // and `xyo_mir` each get their own module instance wired to the wasm
    // target, mirroring packages/xyo-mir's `wasm` step.
    const wasm_target = b.resolveTargetQuery(.{
        .cpu_arch = .wasm32,
        .os_tag = .freestanding,
    });
    const wasm_xyo_mir_mod = b.createModule(.{
        .root_source_file = b.path("../xyo-mir/src/root.zig"),
        .target = wasm_target,
        .optimize = optimize,
    });
    const wasm_lib_mod = b.createModule(.{
        .root_source_file = b.path("zig/src/root.zig"),
        .target = wasm_target,
        .optimize = optimize,
        .imports = &.{
            .{ .name = "xyo_mir", .module = wasm_xyo_mir_mod },
        },
    });
    const wasm_mod = b.addExecutable(.{
        .name = "scratch2wasm_compiler",
        .root_module = b.createModule(.{
            .root_source_file = b.path("zig/tools/wasm/bridge.zig"),
            .target = wasm_target,
            .optimize = optimize,
            .imports = &.{
                .{ .name = "scratch2wasm", .module = wasm_lib_mod },
                .{ .name = "xyo_mir", .module = wasm_xyo_mir_mod },
            },
        }),
    });
    wasm_mod.entry = .disabled;
    wasm_mod.rdynamic = true;
    wasm_mod.export_memory = true;

    const wasm_step = b.step("wasm", "Build the scratch2wasm_compiler WebAssembly module");
    wasm_step.dependOn(&wasm_mod.step);
    const install_wasm = b.addInstallArtifact(wasm_mod, .{});
    wasm_step.dependOn(&install_wasm.step);
    const install_wasm_js = b.addInstallBinFile(
        b.path("zig/tools/wasm/scratch2wasm_compiler.mjs"),
        "scratch2wasm_compiler.mjs",
    );
    wasm_step.dependOn(&install_wasm_js.step);

    // Tests: unit tests in the library root module (zig/src/root.zig) plus
    // the integration suite in zig/tests/test_compiler.zig.
    const test_step = b.step("test", "Run unit tests");

    const mod_tests = b.addTest(.{
        .root_module = mod,
    });
    const run_mod_tests = b.addRunArtifact(mod_tests);
    test_step.dependOn(&run_mod_tests.step);

    const tests_mod = b.createModule(.{
        .root_source_file = b.path("zig/tests/test_compiler.zig"),
        .target = target,
        .optimize = optimize,
        .imports = &.{
            .{ .name = "scratch2wasm", .module = mod },
            .{ .name = "xyo_mir", .module = xyo_mir_mod },
        },
    });
    const file_tests = b.addTest(.{
        .root_module = tests_mod,
    });
    const run_file_tests = b.addRunArtifact(file_tests);
    test_step.dependOn(&run_file_tests.step);
}
