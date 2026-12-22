//! WASM C-ABI bridge: Zig counterpart of
//! `packages/xyo-mir/tools/xyo-mir-wasm/bridge.cpp` (Emscripten build there;
//! here a freestanding `wasm32` module built by the `wasm` build step).
//!
//! Exported symbols (all of them, mirroring the Emscripten
//! `EXPORTED_FUNCTIONS` list plus staging helpers for JS callers):
//!   xyo_mir_alloc(len)                       -> ?[*]u8   (bump allocator)
//!   xyo_mir_free(ptr)                        -> void     (no-op, see below)
//!   xyo_mir_optimize_sb3_json(data, len)     -> ?[*:0]const u8
//!   xyo_mir_optimize_sb3_text(data, len)     -> ?[*:0]const u8
//!   xyo_mir_last_error()                     -> [*:0]const u8
//!
//! `xyo_mir_optimize_sb3_*` return a module-static buffer (valid until the
//! next optimize call), `xyo_mir_last_error` a module-static error buffer
//! (empty string on success) — same lifetime contract as the C++ `g_output` /
//! `g_error` globals. On failure the optimize functions return null and
//! `xyo_mir_last_error` describes the failure.
//!
//! JS callers stage input by `xyo_mir_alloc(len)`, writing `len` bytes into
//! exported memory, calling an optimize function, then `xyo_mir_free(ptr)`.
//! The allocator is a bump arena over a static pool, so `free` is a no-op and
//! the pool is only reclaimed when the module instance is dropped; long-lived
//! hosts should recreate the instance (or copy out and reuse buffers).

const std = @import("std");
const xyo_mir = @import("xyo_mir");

const output_size: usize = 1 << 20;
const error_size: usize = 1024;
const alloc_pool_size: usize = 4 << 20;
const work_size: usize = 4 << 20;

var output_buffer: [output_size]u8 = [_]u8{0} ** output_size;
var error_buffer: [error_size]u8 = [_]u8{0} ** error_size;
var alloc_buffer: [alloc_pool_size]u8 = undefined;
var alloc_offset: usize = 0;
var work_buffer: [work_size]u8 = undefined;

fn setError(msg: []const u8) void {
    const n = @min(msg.len, error_buffer.len - 1);
    @memcpy(error_buffer[0..n], msg[0..n]);
    error_buffer[n] = 0;
}

fn errorPtr() [*:0]const u8 {
    const p: [*:0]const u8 = @ptrCast(&error_buffer);
    return p;
}

fn outputPtr() [*:0]const u8 {
    const p: [*:0]const u8 = @ptrCast(&output_buffer);
    return p;
}

export fn xyo_mir_alloc(len: usize) ?[*]u8 {
    if (len == 0) return null;
    const aligned = std.mem.alignForward(usize, alloc_offset, 8);
    if (aligned > alloc_buffer.len or len > alloc_buffer.len - aligned) {
        setError("out of memory");
        return null;
    }
    alloc_offset = aligned + len;
    return alloc_buffer[aligned..alloc_offset].ptr;
}

export fn xyo_mir_free(ptr: ?[*]u8) void {
    if (ptr == null) return;
    // Reset bump pool when freeing the single active staging buffer.
    if (ptr == @as([*]u8, @ptrCast(&alloc_buffer))) {
        alloc_offset = 0;
    }
}

export fn malloc(len: usize) ?[*]u8 {
    return xyo_mir_alloc(len);
}

export fn free(ptr: ?[*]u8) void {
    xyo_mir_free(ptr);
}

fn optimizeCommon(data: ?[*]const u8, len: usize, format: xyo_mir.Format) ?[*:0]const u8 {
    error_buffer[0] = 0;

    const input_ptr = data orelse {
        setError("empty input");
        return null;
    };
    if (len == 0) {
        setError("empty input");
        return null;
    }
    const input = input_ptr[0..len];

    var fba = std.heap.FixedBufferAllocator.init(&work_buffer);
    const allocator = fba.allocator();

    const result = (switch (format) {
        .json => xyo_mir.optimizeSb3Json(allocator, input),
        .text => xyo_mir.optimizeSb3Text(allocator, input),
    }) catch |err| {
        setError(xyo_mir.errorMessage(err));
        return null;
    };

    if (result.len >= output_buffer.len) {
        setError("output too large");
        return null;
    }
    @memcpy(output_buffer[0..result.len], result);
    output_buffer[result.len] = 0;
    return outputPtr();
}

export fn xyo_mir_optimize_sb3_json(data: ?[*]const u8, len: usize) ?[*:0]const u8 {
    return optimizeCommon(data, len, .json);
}

export fn xyo_mir_optimize_sb3_text(data: ?[*]const u8, len: usize) ?[*:0]const u8 {
    return optimizeCommon(data, len, .text);
}

export fn xyo_mir_last_error() [*:0]const u8 {
    return errorPtr();
}
