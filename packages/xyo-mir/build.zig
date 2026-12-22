const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    // Library module, exposed to consumers as `xyo_mir` (mirrors the C++
    // `xyo::mir` CMake target in packages/xyo-mir).
    const mod = b.addModule("xyo_mir", .{
        .root_source_file = b.path("zig/src/root.zig"),
        .target = target,
        .optimize = optimize,
    });

    const lib = b.addLibrary(.{
        .name = "xyo_mir",
        .root_module = mod,
    });
    b.installArtifact(lib);

    // Standalone CLI (tools/xyo-mir/main.zig), mirroring the CMake
    // `xyo-mir` executable.
    const exe = b.addExecutable(.{
        .name = "xyo-mir",
        .root_module = b.createModule(.{
            .root_source_file = b.path("zig/tools/xyo-mir/main.zig"),
            .target = target,
            .optimize = optimize,
            .imports = &.{
                .{ .name = "xyo_mir", .module = mod },
            },
        }),
    });
    b.installArtifact(exe);

    const run_step = b.step("run", "Run the xyo-mir CLI");
    const run_cmd = b.addRunArtifact(exe);
    run_step.dependOn(&run_cmd.step);
    run_cmd.step.dependOn(b.getInstallStep());
    if (b.args) |args| {
        run_cmd.addArgs(args);
    }

    // WASM bridge (tools/xyo-mir-wasm/bridge.zig): a freestanding wasm32
    // module named xyo_mir_wasm.wasm. With the entry point disabled and
    // rdynamic set, the bridge's `export fn`s land in the module export
    // section (plus memory for JS hosts). The library root gets its own
    // module instance wired to the wasm target.
    const wasm_target = b.resolveTargetQuery(.{
        .cpu_arch = .wasm32,
        .os_tag = .freestanding,
    });
    const wasm_lib_mod = b.createModule(.{
        .root_source_file = b.path("zig/src/root.zig"),
        .target = wasm_target,
        .optimize = optimize,
    });
    const wasm_mod = b.addExecutable(.{
        .name = "xyo_mir_wasm",
        .root_module = b.createModule(.{
            .root_source_file = b.path("zig/tools/xyo-mir-wasm/bridge.zig"),
            .target = wasm_target,
            .optimize = optimize,
            .imports = &.{
                .{ .name = "xyo_mir", .module = wasm_lib_mod },
            },
        }),
    });
    wasm_mod.entry = .disabled;
    wasm_mod.rdynamic = true;
    wasm_mod.export_memory = true;

    const wasm_step = b.step("wasm", "Build the xyo_mir_wasm WebAssembly module");
    wasm_step.dependOn(&wasm_mod.step);
    const install_wasm = b.addInstallArtifact(wasm_mod, .{});
    wasm_step.dependOn(&install_wasm.step);
    const install_wasm_js = b.addInstallBinFile(
        b.path("tools/xyo-mir-wasm/xyo_mir_wasm.mjs"),
        "xyo_mir_wasm.mjs",
    );
    wasm_step.dependOn(&install_wasm_js.step);

    // Tests: unit tests in the library root module plus the integration
    // suite in tests/test_xyo_mir.zig (mirrors CMake `xyo-mir-tests`).
    const test_step = b.step("test", "Run unit tests");

    const mod_tests = b.addTest(.{
        .root_module = mod,
    });
    const run_mod_tests = b.addRunArtifact(mod_tests);
    test_step.dependOn(&run_mod_tests.step);

    const tests_mod = b.createModule(.{
        .root_source_file = b.path("zig/tests/test_xyo_mir.zig"),
        .target = target,
        .optimize = optimize,
        .imports = &.{
            .{ .name = "xyo_mir", .module = mod },
        },
    });
    const file_tests = b.addTest(.{
        .root_module = tests_mod,
    });
    const run_file_tests = b.addRunArtifact(file_tests);
    test_step.dependOn(&run_file_tests.step);
}
