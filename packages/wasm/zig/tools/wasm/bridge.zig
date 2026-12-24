//! WASM C-ABI bridge: the freestanding `wasm32` entry point for the
//! scratch2wasm compiler (built by the `wasm` build step as
//! `scratch2wasm_compiler.wasm`). Mirrors the `xyo-mir` bridge contract
//! (`packages/xyo-mir/tools/xyo-mir-wasm/bridge.zig`): JS callers stage
//! input via `s2w_alloc`, call `s2w_compile_sb3`, copy the results out with
//! the `s2w_result_*` accessors, and read `s2w_last_error` on failure.
//!
//! Exported symbols:
//!   s2w_alloc(len)                -> ?[*]u8   (bump pool, wasm_allocator fallback)
//!   s2w_free(ptr)                 -> void     (pool reset / releases fallback)
//!   s2w_compile_sb3(data, len)    -> i32      (0 = ok, 1 = failure)
//!   s2w_result_wasm_ptr()         -> ?[*]u8
//!   s2w_result_wasm_len()         -> usize
//!   s2w_result_meta_ptr()         -> ?[*]u8
//!   s2w_result_meta_len()         -> usize
//!   s2w_last_error()              -> [*:0]const u8
//!   malloc(len) / free(ptr)       -> Emscripten-compatible aliases
//!
//! Compilation runs on an arena over `std.heap.wasm_allocator` (retained
//! between calls, reset at the start of the next one), so memory grows on
//! demand instead of failing at a fixed cap. The result slices are owned by
//! that arena and are valid until the next compile call;
//! `s2w_last_error` is a module-static buffer (empty string on success).

const std = @import("std");
const scratch2wasm = @import("scratch2wasm");

const error_size: usize = 1024;
const alloc_pool_size: usize = 4 << 20;
const max_large_allocs: usize = 8;

var wasm_buf: []u8 = &.{};
var meta_buf: []u8 = &.{};
var error_buffer: [error_size]u8 = [_]u8{0} ** error_size;
var alloc_buffer: [alloc_pool_size]u8 = undefined;
var alloc_offset: usize = 0;
var large_allocs: [max_large_allocs][]align(8) u8 = .{&.{}} ** max_large_allocs;
var compile_arena: std.heap.ArenaAllocator = std.heap.ArenaAllocator.init(std.heap.wasm_allocator);

fn setError(msg: []const u8) void {
    const n = @min(msg.len, error_buffer.len - 1);
    @memcpy(error_buffer[0..n], msg[0..n]);
    error_buffer[n] = 0;
}

fn errorPtr() [*:0]const u8 {
    const p: [*:0]const u8 = @ptrCast(&error_buffer);
    return p;
}

export fn s2w_alloc(len: usize) ?[*]u8 {
    if (len == 0) return null;
    const aligned = std.mem.alignForward(usize, alloc_offset, 8);
    if (aligned <= alloc_buffer.len and len <= alloc_buffer.len - aligned) {
        alloc_offset = aligned + len;
        return alloc_buffer[aligned..alloc_offset].ptr;
    }
    // Pool too small (e.g. a large `.sb3`): fall back to the growing
    // wasm heap so big inputs are not rejected at the pool size.
    for (&large_allocs) |*slot| {
        if (slot.len == 0) {
            slot.* = std.heap.wasm_allocator.alignedAlloc(u8, .of(u64), len) catch {
                setError("out of memory");
                return null;
            };
            return slot.ptr;
        }
    }
    setError("out of memory");
    return null;
}

export fn s2w_free(ptr: ?[*]u8) void {
    const p = ptr orelse return;
    // Reset the bump pool when freeing the single active staging buffer.
    if (p == @as([*]u8, @ptrCast(&alloc_buffer))) {
        alloc_offset = 0;
        return;
    }
    for (&large_allocs) |*slot| {
        if (slot.len != 0 and p == slot.ptr) {
            std.heap.wasm_allocator.free(slot.*);
            slot.* = &.{};
            return;
        }
    }
}

export fn malloc(len: usize) ?[*]u8 {
    return s2w_alloc(len);
}

export fn free(ptr: ?[*]u8) void {
    s2w_free(ptr);
}

export fn s2w_compile_sb3(data: ?[*]const u8, len: usize) i32 {
    error_buffer[0] = 0;
    wasm_buf = &.{};
    meta_buf = &.{};

    const input_ptr = data orelse {
        setError("empty input");
        return 1;
    };
    if (len == 0) {
        setError("empty input");
        return 1;
    }
    const input = input_ptr[0..len];

    // Per-call arena over the growing wasm heap: reset releases the
    // previous call's allocations (invalidating its result slices, per
    // the lifetime contract above) and the arena then grows on demand —
    // no fixed work/output caps, so real projects no longer fail with
    // `out of memory` / `output too large`.
    compile_arena.deinit();
    compile_arena = std.heap.ArenaAllocator.init(std.heap.wasm_allocator);

    const result = scratch2wasm.compileSb3(compile_arena.allocator(), input, .{}) catch |err| {
        setError(scratch2wasm.errorMessage(err));
        compile_arena.deinit();
        compile_arena = std.heap.ArenaAllocator.init(std.heap.wasm_allocator);
        return 1;
    };

    wasm_buf = result.wasm;
    meta_buf = result.metadata_json;
    return 0;
}

export fn s2w_result_wasm_ptr() ?[*]u8 {
    if (wasm_buf.len == 0) return null;
    return wasm_buf.ptr;
}

export fn s2w_result_wasm_len() usize {
    return wasm_buf.len;
}

/// Pure-Zig `ldexp` for `wasm32-freestanding` (no libm).
export fn ldexp(x_in: f64, exp_in: i32) f64 {
    if (x_in == 0.0 or !std.math.isFinite(x_in) or exp_in == 0) return x_in;
    var x = x_in;
    var n = exp_in;
    if (n > 1023) {
        x *= 0x1p1023;
        n -= 1023;
        if (n > 1023) {
            x *= 0x1p1023;
            n -= 1023;
            if (n > 1023) n = 1023;
        }
    } else if (n < -1022) {
        x *= 0x1p-1022 * 0x1p53;
        n += 1022 - 53;
        if (n < -1022) {
            x *= 0x1p-1022 * 0x1p53;
            n += 1022 - 53;
            if (n < -1022) n = -1022;
        }
    }
    const scale_bits: u64 = @as(u64, @intCast(n + 1023)) << 52;
    return x * @as(f64, @bitCast(scale_bits));
}

export fn s2w_result_meta_ptr() ?[*]u8 {
    if (meta_buf.len == 0) return null;
    return meta_buf.ptr;
}

export fn s2w_result_meta_len() usize {
    return meta_buf.len;
}

export fn s2w_last_error() [*:0]const u8 {
    return errorPtr();
}
