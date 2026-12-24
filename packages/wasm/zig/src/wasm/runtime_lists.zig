//! Pure-WASM dynamic list runtime (`WList`) for Scratch lists storing
//! 64-bit NaN-boxed `i64` values in WASM linear memory.
//!
//! Port of `packages/wasm/src/wasm/runtime-lists.ts`.
//!
//! ```text
//! WList header in WASM linear memory (16 bytes, 8-byte aligned):
//!   +0  i32  dataPtr (pointer to `i64[cap]` array in WASM heap, 0 if cap == 0)
//!   +4  i32  len     (current length, `0 <= len <= cap`)
//!   +8  i32  cap     (allocated capacity in elements)
//!   +12 i32  reserved (0)
//! ```
//!
//! Emitted code only uses WASM linear memory, locals, and two core helper
//! functions supplied by the host module:
//! - `$alloc(sizeBytes: i32) -> i32` — bump-allocates `sizeBytes` and returns
//!   the byte pointer.
//! - `$valToNumber(v: i64) -> f64` — accepted for signature uniformity with
//!   `emitRuntimeOps`; the current list functions take `f64` indices
//!   directly and do not call it.
//!
//! Sibling-module contract (matches `encoder.zig`):
//! - `encoder.ValType` is a struct of `u8` constants (`ValType.i32` etc.), and
//!   `WasmModuleBuilder.addFunction(name, params, results, locals, body,
//!   export_name) !u32` copies `locals`/`body` and exports under `name` when
//!   `export_name` is null (mirroring the TS builder). `emit_runtime_lists`
//!   reads `builder.allocator`; `emit_runtime_lists_with_allocator` takes an
//!   explicit allocator instead.
//! - `value_abi` provides `VAL_NAN`, `VAL_EMPTY_STR`, `VAL_UNDEFINED`,
//!   `WSTR_FLAG_CONS`, `WSTR_FLAG_NUM_CACHED`, `WSTR_NUM_NUMBER`,
//!   `WSTR_NUM_NAN` and `WSTR_NUM_WHITESPACE_ZERO`.
//! Instruction bytes are emitted directly here (opcodes/LEB128), so no other
//! encoder helpers are required. `runtime_core.zig` is not imported: the
//! indices in `RuntimeListsCoreRefs` are plain func-index values, as in TS.

const std = @import("std");
const encoder = @import("encoder.zig");
const value_abi = @import("value_abi.zig");

const Allocator = std.mem.Allocator;
const ValType = encoder.ValType;

/// Function body under construction / emitted WASM instruction bytes.
pub const Body = std.ArrayList(u8);

pub const WLIST_HEADER_BYTES: u32 = 16;
pub const WLIST_OFF_DATA: u32 = 0;
pub const WLIST_OFF_LEN: u32 = 4;
pub const WLIST_OFF_CAP: u32 = 8;
pub const WLIST_OFF_RESERVED: u32 = 12;

/// Indices of host-module helpers the emitted list code may call.
pub const RuntimeListsCoreRefs = struct {
    /// `$alloc(sizeBytes: i32) -> i32`.
    alloc: u32,
    /// `$valToNumber(v: i64) -> f64` (unused by current bodies; uniformity).
    val_to_number: u32,
    /// Optional `$valCompare(a: i64, b: i64) -> i32` for Scratch equality.
    val_compare: ?u32 = null,
    /// Optional `$parseStrToNum(ptr: i32) -> f64` to pre-cache the needle.
    parse_str_to_num: ?u32 = null,
};

/// Func indices of the nine emitted list runtime functions.
pub const RuntimeListsRefs = struct {
    list_clear: u32,
    list_length: u32,
    list_add: u32,
    list_item_num: u32,
    list_replace_num: u32,
    list_delete_num: u32,
    list_insert_num: u32,
    list_index_of: u32,
    list_contains: u32,
};

/// One emitted function definition. `body` is owned by the caller and must
/// be freed with the same allocator passed to the `emit_*` function.
pub const FuncDef = struct {
    params: []const u8,
    results: []const u8,
    locals: []const u8,
    body: []u8,

    pub fn deinit(self: *const FuncDef, allocator: Allocator) void {
        allocator.free(self.body);
    }
};

// ---------------------------------------------------------------------------
// Emitter: appends WASM instruction bytes (opcodes from encoder.ts `Op`).
// ---------------------------------------------------------------------------

const Emitter = struct {
    alloc: Allocator,
    body: Body = .empty,

    fn deinit(self: *Emitter) void {
        self.body.deinit(self.alloc);
    }

    fn finish(self: *Emitter) Allocator.Error![]u8 {
        return self.body.toOwnedSlice(self.alloc);
    }

    fn byte(self: *Emitter, b: u8) Allocator.Error!void {
        try self.body.append(self.alloc, b);
    }

    fn append_u32(self: *Emitter, value: u32) Allocator.Error!void {
        var remaining = value;
        while (true) {
            var b: u8 = @intCast(remaining & 0x7f);
            remaining >>= 7;
            if (remaining != 0) b |= 0x80;
            try self.byte(b);
            if (remaining == 0) break;
        }
    }

    fn append_s32(self: *Emitter, value: i32) Allocator.Error!void {
        var remaining: i64 = value;
        while (true) {
            const b: u8 = @intCast(remaining & 0x7f);
            remaining >>= 7;
            const sign_bit_set = (b & 0x40) != 0;
            if ((remaining == 0 and !sign_bit_set) or (remaining == -1 and sign_bit_set)) {
                try self.byte(b);
                break;
            }
            try self.byte(b | 0x80);
        }
    }

    fn append_s64_bits(self: *Emitter, value: u64) Allocator.Error!void {
        var remaining: i64 = @bitCast(value);
        while (true) {
            const b: u8 = @intCast(remaining & 0x7f);
            remaining >>= 7;
            const sign_bit_set = (b & 0x40) != 0;
            if ((remaining == 0 and !sign_bit_set) or (remaining == -1 and sign_bit_set)) {
                try self.byte(b);
                break;
            }
            try self.byte(b | 0x80);
        }
    }

    fn op_u32(self: *Emitter, opcode: u8, operand: u32) Allocator.Error!void {
        try self.byte(opcode);
        try self.append_u32(operand);
    }

    fn op_mem(self: *Emitter, opcode: u8, align_pow2: u32, offset: u32) Allocator.Error!void {
        try self.byte(opcode);
        try self.append_u32(align_pow2);
        try self.append_u32(offset);
    }

    // Structured control. `block`/`loop`/`if_` are void-typed (0x40);
    // `if_i32` is the only result-typed block used here (emit_new_cap).

    fn block(self: *Emitter) Allocator.Error!void {
        try self.byte(0x02);
        try self.byte(0x40);
    }

    fn loop(self: *Emitter) Allocator.Error!void {
        try self.byte(0x03);
        try self.byte(0x40);
    }

    fn if_(self: *Emitter) Allocator.Error!void {
        try self.byte(0x04);
        try self.byte(0x40);
    }

    fn if_i32(self: *Emitter) Allocator.Error!void {
        try self.byte(0x04);
        try self.byte(0x7f); // i32
    }

    fn else_(self: *Emitter) Allocator.Error!void {
        try self.byte(0x05);
    }

    fn end(self: *Emitter) Allocator.Error!void {
        try self.byte(0x0b);
    }

    fn br(self: *Emitter, depth: u32) Allocator.Error!void {
        try self.op_u32(0x0c, depth);
    }

    fn br_if(self: *Emitter, depth: u32) Allocator.Error!void {
        try self.op_u32(0x0d, depth);
    }

    fn @"return"(self: *Emitter) Allocator.Error!void {
        try self.byte(0x0f);
    }

    fn call(self: *Emitter, func_idx: u32) Allocator.Error!void {
        try self.op_u32(0x10, func_idx);
    }

    fn local_get(self: *Emitter, idx: u32) Allocator.Error!void {
        try self.op_u32(0x20, idx);
    }

    fn local_set(self: *Emitter, idx: u32) Allocator.Error!void {
        try self.op_u32(0x21, idx);
    }

    fn local_tee(self: *Emitter, idx: u32) Allocator.Error!void {
        try self.op_u32(0x22, idx);
    }

    /// `memory.copy` (0xFC 0x0A, dst_mem=0, src_mem=0): pops dest, src, len.
    /// Overlapping regions are copied as if via a temporary (`memmove`).
    fn memory_copy(self: *Emitter) Allocator.Error!void {
        try self.byte(0xfc);
        try self.byte(0x0a);
        try self.byte(0x00);
        try self.byte(0x00);
    }

    fn i32_load(self: *Emitter, offset: u32) Allocator.Error!void {
        try self.op_mem(0x28, 2, offset);
    }

    fn i64_load(self: *Emitter, offset: u32) Allocator.Error!void {
        try self.op_mem(0x29, 3, offset);
    }

    fn f64_load(self: *Emitter, offset: u32) Allocator.Error!void {
        try self.op_mem(0x2b, 3, offset);
    }

    fn i32_store(self: *Emitter, offset: u32) Allocator.Error!void {
        try self.op_mem(0x36, 2, offset);
    }

    fn i64_store(self: *Emitter, offset: u32) Allocator.Error!void {
        try self.op_mem(0x37, 3, offset);
    }

    fn i32_const(self: *Emitter, value: i32) Allocator.Error!void {
        try self.byte(0x41);
        try self.append_s32(value);
    }

    fn i64_const(self: *Emitter, value: u64) Allocator.Error!void {
        try self.byte(0x42);
        try self.append_s64_bits(value);
    }

    fn f64_const(self: *Emitter, value: f64) Allocator.Error!void {
        try self.byte(0x44);
        try self.body.appendSlice(self.alloc, &std.mem.toBytes(@as(u64, @bitCast(value))));
    }

    fn i32_eqz(self: *Emitter) Allocator.Error!void {
        try self.byte(0x45);
    }

    fn i32_eq(self: *Emitter) Allocator.Error!void {
        try self.byte(0x46);
    }

    fn i32_ne(self: *Emitter) Allocator.Error!void {
        try self.byte(0x47);
    }

    fn i32_lt_s(self: *Emitter) Allocator.Error!void {
        try self.byte(0x48);
    }

    fn i32_lt_u(self: *Emitter) Allocator.Error!void {
        try self.byte(0x49);
    }

    fn i32_gt_s(self: *Emitter) Allocator.Error!void {
        try self.byte(0x4a);
    }

    fn i32_le_u(self: *Emitter) Allocator.Error!void {
        try self.byte(0x4d);
    }

    fn i32_ge_u(self: *Emitter) Allocator.Error!void {
        try self.byte(0x4f);
    }

    fn i64_eq(self: *Emitter) Allocator.Error!void {
        try self.byte(0x51);
    }

    fn i64_shr_u(self: *Emitter) Allocator.Error!void {
        try self.byte(0x88);
    }

    fn f64_eq(self: *Emitter) Allocator.Error!void {
        try self.byte(0x61);
    }

    fn f64_ne(self: *Emitter) Allocator.Error!void {
        try self.byte(0x62);
    }

    fn f64_lt(self: *Emitter) Allocator.Error!void {
        try self.byte(0x63);
    }

    fn f64_gt(self: *Emitter) Allocator.Error!void {
        try self.byte(0x64);
    }

    fn i32_add(self: *Emitter) Allocator.Error!void {
        try self.byte(0x6a);
    }

    fn i32_sub(self: *Emitter) Allocator.Error!void {
        try self.byte(0x6b);
    }

    fn i32_and(self: *Emitter) Allocator.Error!void {
        try self.byte(0x71);
    }

    fn i32_or(self: *Emitter) Allocator.Error!void {
        try self.byte(0x72);
    }

    fn i32_shl(self: *Emitter) Allocator.Error!void {
        try self.byte(0x74);
    }

    fn i32_shr_u(self: *Emitter) Allocator.Error!void {
        try self.byte(0x76);
    }

    fn f64_floor(self: *Emitter) Allocator.Error!void {
        try self.byte(0x9c);
    }

    fn i32_wrap_i64(self: *Emitter) Allocator.Error!void {
        try self.byte(0xa7);
    }

    fn i32_trunc_f64_s(self: *Emitter) Allocator.Error!void {
        try self.byte(0xaa);
    }

    fn f64_convert_i32_u(self: *Emitter) Allocator.Error!void {
        try self.byte(0xb8);
    }

    fn f64_reinterpret_i64(self: *Emitter) Allocator.Error!void {
        try self.byte(0xbf);
    }
};

fn new_emitter(allocator: Allocator) Emitter {
    return .{ .alloc = allocator };
}

/// `i64.const VAL_EMPTY_STR; return` — the out-of-bounds result for `$listItemNum`.
fn emit_empty_return(e: *Emitter) Allocator.Error!void {
    try e.i64_const(@as(u64, value_abi.VAL_EMPTY_STR));
    try e.@"return"();
}

/// Guard exit: bare `return`, or empty-string return for `$listItemNum`.
fn emit_guard_exit(e: *Emitter, empty_result: bool) Allocator.Error!void {
    if (empty_result) {
        try emit_empty_return(e);
    } else {
        try e.@"return"();
    }
}

/// `newCapLocal = capLocal == 0 ? 16 : capLocal * 2`. Stack-neutral.
fn emit_new_cap(e: *Emitter, cap_local: u32, new_cap_local: u32) Allocator.Error!void {
    try e.local_get(cap_local);
    try e.i32_eqz();
    try e.if_i32();
    try e.i32_const(16);
    try e.else_();
    try e.local_get(cap_local);
    try e.i32_const(1);
    try e.i32_shl();
    try e.end();
    try e.local_set(new_cap_local);
}

/// Copy `len_local` `i64` elements from `data_local` to `new_ptr_local` via
/// `memory.copy(newPtr, data, len << 3)`. Stack-neutral. With `len == 0`
/// (first allocation, `data == 0`) this is a zero-length copy at valid
/// addresses, which does not trap.
fn emit_copy_i64(e: *Emitter, data_local: u32, new_ptr_local: u32, len_local: u32) Allocator.Error!void {
    try e.local_get(new_ptr_local);
    try e.local_get(data_local);
    try e.local_get(len_local);
    try e.i32_const(3);
    try e.i32_shl();
    try e.memory_copy();
}

/// Shared 1-based index validation for item/replace/delete/insert:
/// `f = floor(idx)` (param 1); bail when NaN, `f < 1`, or `f > len + delta`;
/// then `i = trunc(f)` with the same bounds re-checked in i32.
/// Leaves `f_local`/`i_local` set on the fall-through path.
fn emit_floor_bound_guard(
    e: *Emitter,
    len_local: u32,
    f_local: u32,
    i_local: u32,
    bound_delta: i32,
    empty_result: bool,
) Allocator.Error!void {
    // NaN -> bail
    try e.local_get(1);
    try e.local_get(1);
    try e.f64_ne();
    try e.if_();
    try emit_guard_exit(e, empty_result);
    try e.end();

    try e.local_get(1);
    try e.f64_floor();
    try e.local_set(f_local);

    // f < 1 -> bail
    try e.local_get(f_local);
    try e.f64_const(1);
    try e.f64_lt();
    try e.if_();
    try emit_guard_exit(e, empty_result);
    try e.end();

    // f > len + delta -> bail (f64 compare avoids any i32 conversion trap)
    try e.local_get(f_local);
    try e.local_get(len_local);
    if (bound_delta != 0) {
        try e.i32_const(bound_delta);
        try e.i32_add();
    }
    try e.f64_convert_i32_u();
    try e.f64_gt();
    try e.if_();
    try emit_guard_exit(e, empty_result);
    try e.end();

    try e.local_get(f_local);
    try e.i32_trunc_f64_s();
    try e.local_set(i_local);

    // Redundant i32 bounds checks for safety.
    try e.local_get(i_local);
    try e.i32_const(1);
    try e.i32_lt_s();
    try e.if_();
    try emit_guard_exit(e, empty_result);
    try e.end();

    try e.local_get(i_local);
    try e.local_get(len_local);
    if (bound_delta != 0) {
        try e.i32_const(bound_delta);
        try e.i32_add();
    }
    try e.i32_gt_s();
    try e.if_();
    try emit_guard_exit(e, empty_result);
    try e.end();
}

/// `isNumber` check leaving an i32 on the stack:
/// `(((v >> 48) & 0xfff8) != 0x7ff8) || v == VAL_NAN` (value-abi `isNumberValue`).
fn emit_is_number(e: *Emitter, val_local: u32) Allocator.Error!void {
    try e.local_get(val_local);
    try e.i64_const(48);
    try e.i64_shr_u();
    try e.i32_wrap_i64();
    try e.i32_const(0xfff8);
    try e.i32_and();
    try e.i32_const(0x7ff8);
    try e.i32_ne();
    try e.local_get(val_local);
    try e.i64_const(@as(u64, value_abi.VAL_NAN));
    try e.i64_eq();
    try e.i32_or();
}

/// `$listClear(hdr: i32) -> void`: `len = 0` (dataPtr/cap kept for reuse).
pub fn emit_list_clear(allocator: Allocator) Allocator.Error!FuncDef {
    var e = new_emitter(allocator);
    errdefer e.deinit();
    try e.local_get(0);
    try e.i32_const(0);
    try e.i32_store(WLIST_OFF_LEN);
    return .{
        .params = &.{ValType.i32},
        .results = &.{},
        .locals = &.{},
        .body = try e.finish(),
    };
}

/// `$listLength(hdr: i32) -> f64`.
pub fn emit_list_length(allocator: Allocator) Allocator.Error!FuncDef {
    var e = new_emitter(allocator);
    errdefer e.deinit();
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.f64_convert_i32_u();
    return .{
        .params = &.{ValType.i32},
        .results = &.{ValType.f64},
        .locals = &.{},
        .body = try e.finish(),
    };
}

/// `$listAdd(hdr: i32, val: i64) -> void`
/// locals: len=2, cap=3, data=4, newCap=5, newPtr=6 (all i32).
pub fn emit_list_add(allocator: Allocator, core: RuntimeListsCoreRefs) Allocator.Error!FuncDef {
    const LEN = 2;
    const CAP = 3;
    const DATA = 4;
    const NEWCAP = 5;
    const NEWPTR = 6;
    var e = new_emitter(allocator);
    errdefer e.deinit();

    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.local_set(LEN);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_CAP);
    try e.local_set(CAP);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_DATA);
    try e.local_set(DATA);

    // Grow when len == cap: newCap = cap==0 ? 16 : cap*2, alloc, copy, swap in.
    try e.local_get(LEN);
    try e.local_get(CAP);
    try e.i32_eq();
    try e.if_();
    try emit_new_cap(&e, CAP, NEWCAP);
    try e.local_get(NEWCAP);
    try e.i32_const(3);
    try e.i32_shl();
    try e.call(core.alloc);
    try e.local_set(NEWPTR);
    try emit_copy_i64(&e, DATA, NEWPTR, LEN);
    try e.local_get(0);
    try e.local_get(NEWPTR);
    try e.i32_store(WLIST_OFF_DATA);
    try e.local_get(0);
    try e.local_get(NEWCAP);
    try e.i32_store(WLIST_OFF_CAP);
    try e.local_get(NEWPTR);
    try e.local_set(DATA);
    try e.end();

    // data[len] = val
    try e.local_get(DATA);
    try e.local_get(LEN);
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_get(1);
    try e.i64_store(0);

    // len += 1
    try e.local_get(0);
    try e.local_get(LEN);
    try e.i32_const(1);
    try e.i32_add();
    try e.i32_store(WLIST_OFF_LEN);

    return .{
        .params = &.{ ValType.i32, ValType.i64 },
        .results = &.{},
        .locals = &.{ ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32 },
        .body = try e.finish(),
    };
}

/// `$listItemNum(hdr: i32, idx: f64) -> i64` (1-based; out-of-bounds -> `""`).
/// locals: len=2(i32), data=3(i32), f=4(f64), i=5(i32).
pub fn emit_list_item_num(allocator: Allocator) Allocator.Error!FuncDef {
    const LEN = 2;
    const DATA = 3;
    const F = 4;
    const I = 5;
    var e = new_emitter(allocator);
    errdefer e.deinit();

    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.local_set(LEN);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_DATA);
    try e.local_set(DATA);

    try emit_floor_bound_guard(&e, LEN, F, I, 0, true);

    // data[(i - 1)]
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_sub();
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.i64_load(0);

    return .{
        .params = &.{ ValType.i32, ValType.f64 },
        .results = &.{ValType.i64},
        .locals = &.{ ValType.i32, ValType.i32, ValType.f64, ValType.i32 },
        .body = try e.finish(),
    };
}

/// `$listReplaceNum(hdr: i32, idx: f64, val: i64) -> void`.
/// locals: len=3, data=4, f=5(f64), i=6.
pub fn emit_list_replace_num(allocator: Allocator) Allocator.Error!FuncDef {
    const LEN = 3;
    const DATA = 4;
    const F = 5;
    const I = 6;
    var e = new_emitter(allocator);
    errdefer e.deinit();

    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.local_set(LEN);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_DATA);
    try e.local_set(DATA);

    try emit_floor_bound_guard(&e, LEN, F, I, 0, false);

    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_sub();
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_get(2);
    try e.i64_store(0);

    return .{
        .params = &.{ ValType.i32, ValType.f64, ValType.i64 },
        .results = &.{},
        .locals = &.{ ValType.i32, ValType.i32, ValType.f64, ValType.i32 },
        .body = try e.finish(),
    };
}

/// `$listDeleteNum(hdr: i32, idx: f64) -> void`.
/// locals: len=2, data=3, f=4(f64), i=5, dst=6, src=7, end=8.
pub fn emit_list_delete_num(allocator: Allocator) Allocator.Error!FuncDef {
    const LEN = 2;
    const DATA = 3;
    const F = 4;
    const I = 5;
    const DST = 6;
    const SRC = 7;
    const END = 8;
    var e = new_emitter(allocator);
    errdefer e.deinit();

    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.local_set(LEN);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_DATA);
    try e.local_set(DATA);

    try emit_floor_bound_guard(&e, LEN, F, I, 0, false);

    // Shift [i .. len-1] (0-based) left by 1 using direct pointers.
    // Only when I < LEN; when deleting the last element there is nothing to move.
    try e.local_get(I);
    try e.local_get(LEN);
    try e.i32_lt_u();
    try e.if_();
    // dst = data + ((i - 1) << 3)
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_sub();
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_set(DST);
    // src = data + (i << 3)
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_set(SRC);
    // end = data + (len << 3)
    try e.local_get(DATA);
    try e.local_get(LEN);
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_set(END);
    // memory.copy(dst, src, end - src): overlapping (dst == src - 8) is
    // safe, `memory.copy` copies as if via a temporary.
    try e.local_get(DST);
    try e.local_get(SRC);
    try e.local_get(END);
    try e.local_get(SRC);
    try e.i32_sub();
    try e.memory_copy();
    try e.end();

    // len -= 1
    try e.local_get(0);
    try e.local_get(LEN);
    try e.i32_const(1);
    try e.i32_sub();
    try e.i32_store(WLIST_OFF_LEN);

    return .{
        .params = &.{ ValType.i32, ValType.f64 },
        .results = &.{},
        .locals = &.{ ValType.i32, ValType.i32, ValType.f64, ValType.i32, ValType.i32, ValType.i32, ValType.i32 },
        .body = try e.finish(),
    };
}

/// `$listInsertNum(hdr: i32, idx: f64, val: i64) -> void`.
/// Valid indices are 1..len+1 (insert at len+1 appends).
/// locals: len=3, cap=4, data=5, newCap=6, newPtr=7, dst=8, src=9, nBytes=10,
/// f=11(f64), i=12.
pub fn emit_list_insert_num(allocator: Allocator, core: RuntimeListsCoreRefs) Allocator.Error!FuncDef {
    const LEN = 3;
    const CAP = 4;
    const DATA = 5;
    const NEWCAP = 6;
    const NEWPTR = 7;
    const DST = 8;
    const SRC = 9;
    const NBYTES = 10;
    const F = 11;
    const I = 12;
    var e = new_emitter(allocator);
    errdefer e.deinit();

    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.local_set(LEN);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_CAP);
    try e.local_set(CAP);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_DATA);
    try e.local_set(DATA);

    try emit_floor_bound_guard(&e, LEN, F, I, 1, false);

    // Ensure capacity for len + 1.
    try e.local_get(LEN);
    try e.local_get(CAP);
    try e.i32_eq();
    try e.if_();
    try emit_new_cap(&e, CAP, NEWCAP);
    try e.local_get(NEWCAP);
    try e.i32_const(3);
    try e.i32_shl();
    try e.call(core.alloc);
    try e.local_set(NEWPTR);
    try emit_copy_i64(&e, DATA, NEWPTR, LEN);
    try e.local_get(0);
    try e.local_get(NEWPTR);
    try e.i32_store(WLIST_OFF_DATA);
    try e.local_get(0);
    try e.local_get(NEWCAP);
    try e.i32_store(WLIST_OFF_CAP);
    try e.local_get(NEWPTR);
    try e.local_set(DATA);
    try e.end();

    // Shift [i-1 .. len-1] (0-based) right by 1 via one `memory.copy`.
    // Skipped when inserting at the end (I > LEN). Overlapping
    // (dst == src + 8) is safe: `memory.copy` copies as if via a temporary.
    try e.local_get(I);
    try e.local_get(LEN);
    try e.i32_le_u();
    try e.if_();
    // dst = data + (i << 3)  (one past the insertion slot)
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_set(DST);
    // src = data + ((i - 1) << 3)
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_sub();
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_set(SRC);
    // nBytes = (len - i + 1) << 3  (>= 8 here, since I <= LEN)
    try e.local_get(LEN);
    try e.local_get(I);
    try e.i32_sub();
    try e.i32_const(1);
    try e.i32_add();
    try e.i32_const(3);
    try e.i32_shl();
    try e.local_set(NBYTES);
    try e.local_get(DST);
    try e.local_get(SRC);
    try e.local_get(NBYTES);
    try e.memory_copy();
    try e.end();

    // data[i - 1] = val
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_sub();
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.local_get(2);
    try e.i64_store(0);

    // len += 1
    try e.local_get(0);
    try e.local_get(LEN);
    try e.i32_const(1);
    try e.i32_add();
    try e.i32_store(WLIST_OFF_LEN);

    return .{
        .params = &.{ ValType.i32, ValType.f64, ValType.i64 },
        .results = &.{},
        .locals = &.{ ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.f64, ValType.i32 },
        .body = try e.finish(),
    };
}

/// `$listIndexOf(hdr: i32, needle: i64) -> i32` (1-based index or 0).
/// locals: len=2, data=3, i=4, elem=5(i64), needleIsNum=6, needleF=7(f64),
/// needleFinite=8, needleNonNum=9, elemF=10(f64), elemIsNum=11, tmp=12,
/// needlePtr=13, needleLen=14, needleFlags=15.
///
/// Dense-numeric fast paths (general-purpose, not benchmark-specific):
/// - `needleFinite` = needle is a number (or numeric string) and not NaN. A
///   finite/Inf number element that failed the `f64.eq` fast path can never
///   Scratch-equal the needle (numeric comparison is decisive), so
///   `valCompare` is skipped unless the element is a tagged non-number
///   (e.g. heap string "42").
/// - `needleNonNum` = needle is a definitely-non-numeric string (empty,
///   undefined, zero-length heap string, or heap WStr with cached numState
///   NAN / WHITESPACE_ZERO). When `parse_str_to_num` is available the needle
///   is pre-cached once before the loop so this is always accurate for heap
///   strings. A non-NaN number element can never equal it, and a heap string
///   element with a different length can never equal it (case-insensitive
///   equality requires equal lengths), so `valCompare` is skipped.
/// - Numeric heap strings (`numState == NUM`) set `needleIsNum` +
///   `needleF=numCache` so the fast numeric `f64.eq` path applies to number
///   elements.
pub fn emit_list_index_of(
    allocator: Allocator,
    val_compare: ?u32,
    parse_str_to_num: ?u32,
) Allocator.Error!FuncDef {
    const LEN = 2;
    const DATA = 3;
    const I = 4;
    const ELEM = 5;
    const N_IS_NUM = 6;
    const N_F = 7;
    const N_FINITE = 8;
    const N_NONNUM = 9;
    const E_F = 10;
    const E_IS_NUM = 11;
    const TMP = 12;
    const N_PTR = 13;
    const N_LEN = 14;
    const N_FLAGS = 15;
    var e = new_emitter(allocator);
    errdefer e.deinit();

    try e.local_get(0);
    try e.i32_load(WLIST_OFF_LEN);
    try e.local_set(LEN);
    try e.local_get(0);
    try e.i32_load(WLIST_OFF_DATA);
    try e.local_set(DATA);

    // needleIsNum = (((needle >> 48) & 0xfff8) != 0x7ff8) || needle == VAL_NAN
    try emit_is_number(&e, 1);
    try e.local_set(N_IS_NUM);
    try e.local_get(1);
    try e.f64_reinterpret_i64();
    try e.local_set(N_F);

    // needleFinite = needleIsNum && (needleF == needleF).
    try e.local_get(N_IS_NUM);
    try e.local_get(N_F);
    try e.local_get(N_F);
    try e.f64_eq();
    try e.i32_and();
    try e.local_set(N_FINITE);

    // needleNonNum / needleLen / numeric-string fast path.
    // Empty/undefined singletons are non-numeric with length 0. Heap strings
    // set N_PTR/N_LEN/N_FLAGS; when `parse_str_to_num` is available an
    // uncached needle is parsed ONCE here (it also flattens Cons ropes
    // internally), so `needleNonNum` is always accurate and numeric strings
    // promote to the fast numeric `f64.eq` path. Without `parse_str_to_num`
    // we fall back to the cached-only classification (uncached stays unknown).
    try e.i32_const(0);
    try e.local_set(N_NONNUM);
    try e.i32_const(0);
    try e.local_set(N_LEN);
    try e.local_get(1);
    try e.i64_const(@as(u64, value_abi.VAL_EMPTY_STR));
    try e.i64_eq();
    try e.local_get(1);
    try e.i64_const(@as(u64, value_abi.VAL_UNDEFINED));
    try e.i64_eq();
    try e.i32_or();
    try e.if_();
    try e.i32_const(1);
    try e.local_set(N_NONNUM);
    try e.else_();
    // Heap string? ((needle >> 48) & 0xffff) == 0x7ff9
    try e.local_get(1);
    try e.i64_const(48);
    try e.i64_shr_u();
    try e.i32_wrap_i64();
    try e.i32_const(0x7ff9);
    try e.i32_eq();
    try e.if_();
    try e.local_get(1);
    try e.i32_wrap_i64();
    try e.local_set(N_PTR);
    try e.local_get(N_PTR);
    try e.i32_load(4);
    try e.local_set(N_FLAGS);
    // Pre-parse Cons fixup: use the materialized flat node when present.
    try e.local_get(N_FLAGS);
    try e.i32_const(@intCast(value_abi.WSTR_FLAG_CONS));
    try e.i32_and();
    try e.if_();
    try e.local_get(N_PTR);
    try e.i32_load(24); // WSTR_OFF_FLAT
    try e.local_tee(TMP);
    try e.if_();
    try e.local_get(TMP);
    try e.local_set(N_PTR);
    try e.local_get(N_PTR);
    try e.i32_load(4);
    try e.local_set(N_FLAGS);
    try e.end();
    try e.end();

    if (parse_str_to_num) |parse_idx| {
        // If uncached, parse ONCE to populate numCache/numState.
        try e.local_get(N_FLAGS);
        try e.i32_const(@intCast(value_abi.WSTR_FLAG_NUM_CACHED));
        try e.i32_and();
        try e.i32_eqz();
        try e.if_();
        try e.local_get(N_PTR);
        try e.call(parse_idx);
        try e.local_set(N_F);
        // Post-parse Cons fixup: `parse_str_to_num` flattens ropes, so the
        // original Cons node now has a flatPtr; follow it.
        try e.local_get(N_PTR);
        try e.i32_load(4);
        try e.i32_const(@intCast(value_abi.WSTR_FLAG_CONS));
        try e.i32_and();
        try e.if_();
        try e.local_get(N_PTR);
        try e.i32_load(24); // WSTR_OFF_FLAT
        try e.local_tee(TMP);
        try e.if_();
        try e.local_get(TMP);
        try e.local_set(N_PTR);
        try e.end();
        try e.end();
        try e.local_get(N_PTR);
        try e.i32_load(4);
        try e.local_set(N_FLAGS);
        try e.end();
    }

    // N_LEN = load(N_PTR).
    try e.local_get(N_PTR);
    try e.i32_load(0);
    try e.local_set(N_LEN);
    try e.local_get(N_LEN);
    try e.i32_eqz();
    try e.if_();
    try e.i32_const(1);
    try e.local_set(N_NONNUM);
    try e.else_();
    try e.local_get(N_FLAGS);
    try e.i32_const(@intCast(value_abi.WSTR_FLAG_NUM_CACHED));
    try e.i32_and();
    try e.if_();
    try e.local_get(N_FLAGS);
    try e.i32_const(0xc); // WSTR_NUM_STATE_MASK
    try e.i32_and();
    try e.i32_const(2); // WSTR_NUM_STATE_SHIFT
    try e.i32_shr_u();
    try e.local_tee(TMP);
    try e.i32_const(@intCast(value_abi.WSTR_NUM_NUMBER));
    try e.i32_eq();
    try e.if_();
    // Numeric string: promote to the numeric fast path.
    try e.i32_const(1);
    try e.local_set(N_IS_NUM);
    try e.local_get(N_PTR);
    try e.f64_load(8); // numCache
    try e.local_set(N_F);
    try e.local_get(N_F);
    try e.local_get(N_F);
    try e.f64_eq();
    try e.local_set(N_FINITE);
    try e.else_();
    try e.local_get(TMP);
    try e.i32_const(@intCast(value_abi.WSTR_NUM_NAN));
    try e.i32_eq();
    try e.local_get(TMP);
    try e.i32_const(@intCast(value_abi.WSTR_NUM_WHITESPACE_ZERO));
    try e.i32_eq();
    try e.i32_or();
    try e.if_();
    try e.i32_const(1);
    try e.local_set(N_NONNUM);
    try e.end();
    try e.end();
    try e.end();
    try e.end();
    try e.end();
    try e.end();

    try e.i32_const(0);
    try e.local_set(I);
    try e.block();
    try e.loop();
    try e.local_get(I);
    try e.local_get(LEN);
    try e.i32_ge_u();
    try e.br_if(1);

    // elem = i64.load(data + (i << 3))
    try e.local_get(DATA);
    try e.local_get(I);
    try e.i32_const(3);
    try e.i32_shl();
    try e.i32_add();
    try e.i64_load(0);
    try e.local_set(ELEM);

    // exact bit equality
    try e.local_get(ELEM);
    try e.local_get(1);
    try e.i64_eq();
    try e.if_();
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_add();
    try e.@"return"();
    try e.end();

    // elemF / elemIsNum for the guarded fallback below.
    try e.local_get(ELEM);
    try e.f64_reinterpret_i64();
    try e.local_set(E_F);
    try emit_is_number(&e, ELEM);
    try e.local_set(E_IS_NUM);

    // numeric fast path: needle is a number and elem is a number and f64.eq
    try e.local_get(N_IS_NUM);
    try e.local_get(E_IS_NUM);
    try e.i32_and();
    try e.if_();
    try e.local_get(E_F);
    try e.local_get(N_F);
    try e.f64_eq();
    try e.if_();
    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_add();
    try e.@"return"();
    try e.end();
    try e.end();

    if (val_compare) |vc_idx| {
        // Skip `valCompare` when the outcome is already decided:
        // - finite-number (or numeric-string) needle vs number element
        //   (f64.eq above failed), or
        // - non-numeric-string needle vs non-NaN number element, or
        // - non-numeric-string needle vs heap string with different length.
        // Branch depths count enclosing constructs outward: the current
        // `if` is 0, then the loop is 1 (br_if/br at loop head/tail use
        // the enclosing block+loop pair, see the loop-exit br_if(1) above).
        try e.local_get(N_FINITE);
        try e.local_get(E_IS_NUM);
        try e.i32_and();
        try e.if_();
        try e.local_get(I);
        try e.i32_const(1);
        try e.i32_add();
        try e.local_set(I);
        try e.br(1);
        try e.end();
        try e.local_get(N_NONNUM);
        try e.if_();
        try e.local_get(E_IS_NUM);
        try e.local_get(E_F);
        try e.local_get(E_F);
        try e.f64_eq();
        try e.i32_and();
        try e.if_();
        try e.local_get(I);
        try e.i32_const(1);
        try e.i32_add();
        try e.local_set(I);
        try e.br(2);
        try e.end();
        // Length mismatch: heap string elements with len != needleLen can
        // never equal a non-numeric needle (equality requires equal lengths).
        try e.local_get(ELEM);
        try e.i64_const(48);
        try e.i64_shr_u();
        try e.i32_wrap_i64();
        try e.i32_const(0x7ff9);
        try e.i32_eq();
        try e.if_();
        try e.local_get(ELEM);
        try e.i32_wrap_i64();
        try e.i32_load(0);
        try e.local_get(N_LEN);
        try e.i32_ne();
        try e.if_();
        try e.local_get(I);
        try e.i32_const(1);
        try e.i32_add();
        try e.local_set(I);
        try e.br(3);
        try e.end();
        try e.end();
        try e.end();
        // Scratch equality fallback (handles case-insensitive strings,
        // numeric strings, etc.): valCompare(elem, needle) == 0.
        try e.local_get(ELEM);
        try e.local_get(1);
        try e.call(vc_idx);
        try e.i32_eqz();
        try e.if_();
        try e.local_get(I);
        try e.i32_const(1);
        try e.i32_add();
        try e.@"return"();
        try e.end();
    }

    try e.local_get(I);
    try e.i32_const(1);
    try e.i32_add();
    try e.local_set(I);
    try e.br(0);
    try e.end();
    try e.end();

    try e.i32_const(0);
    return .{
        .params = &.{ ValType.i32, ValType.i64 },
        .results = &.{ValType.i32},
        .locals = &.{ ValType.i32, ValType.i32, ValType.i32, ValType.i64, ValType.i32, ValType.f64, ValType.i32, ValType.i32, ValType.f64, ValType.i32, ValType.i32, ValType.i32, ValType.i32, ValType.i32 },
        .body = try e.finish(),
    };
}

/// `$listContains(hdr: i32, needle: i64) -> i32` (1 if found else 0),
/// delegating to `$listIndexOf` (given by func index).
pub fn emit_list_contains(allocator: Allocator, index_of_idx: u32) Allocator.Error!FuncDef {
    var e = new_emitter(allocator);
    errdefer e.deinit();
    try e.local_get(0);
    try e.local_get(1);
    try e.call(index_of_idx);
    try e.i32_const(0);
    try e.i32_ne();
    return .{
        .params = &.{ ValType.i32, ValType.i64 },
        .results = &.{ValType.i32},
        .locals = &.{},
        .body = try e.finish(),
    };
}

/// Emits all nine list runtime functions into `builder`, wiring growth
/// allocations to `refs.alloc`. Returns the function index of each emitted
/// function. Every emitted function is exported under its `$`-prefixed name.
///
/// When `refs.val_compare` is provided (signature `(i64, i64) -> i32`),
/// `$listIndexOf` falls back to it for non-bitwise Scratch equality;
/// otherwise only exact `i64.eq` / numeric `f64.eq` apply.
pub fn emit_runtime_lists_with_allocator(
    builder: *encoder.WasmModuleBuilder,
    allocator: Allocator,
    refs: RuntimeListsCoreRefs,
) !RuntimeListsRefs {
    // `val_to_number` is accepted for signature uniformity (see header).
    _ = refs.val_to_number;

    const clear_def = try emit_list_clear(allocator);
    defer clear_def.deinit(allocator);
    const list_clear = try builder.addFunction("$listClear", clear_def.params, clear_def.results, clear_def.locals, clear_def.body, null);

    const length_def = try emit_list_length(allocator);
    defer length_def.deinit(allocator);
    const list_length = try builder.addFunction("$listLength", length_def.params, length_def.results, length_def.locals, length_def.body, null);

    const add_def = try emit_list_add(allocator, refs);
    defer add_def.deinit(allocator);
    const list_add = try builder.addFunction("$listAdd", add_def.params, add_def.results, add_def.locals, add_def.body, null);

    const item_def = try emit_list_item_num(allocator);
    defer item_def.deinit(allocator);
    const list_item_num = try builder.addFunction("$listItemNum", item_def.params, item_def.results, item_def.locals, item_def.body, null);

    const replace_def = try emit_list_replace_num(allocator);
    defer replace_def.deinit(allocator);
    const list_replace_num = try builder.addFunction("$listReplaceNum", replace_def.params, replace_def.results, replace_def.locals, replace_def.body, null);

    const delete_def = try emit_list_delete_num(allocator);
    defer delete_def.deinit(allocator);
    const list_delete_num = try builder.addFunction("$listDeleteNum", delete_def.params, delete_def.results, delete_def.locals, delete_def.body, null);

    const insert_def = try emit_list_insert_num(allocator, refs);
    defer insert_def.deinit(allocator);
    const list_insert_num = try builder.addFunction("$listInsertNum", insert_def.params, insert_def.results, insert_def.locals, insert_def.body, null);

    const index_of_def = try emit_list_index_of(allocator, refs.val_compare, refs.parse_str_to_num);
    defer index_of_def.deinit(allocator);
    const list_index_of = try builder.addFunction("$listIndexOf", index_of_def.params, index_of_def.results, index_of_def.locals, index_of_def.body, null);

    const contains_def = try emit_list_contains(allocator, list_index_of);
    defer contains_def.deinit(allocator);
    const list_contains = try builder.addFunction("$listContains", contains_def.params, contains_def.results, contains_def.locals, contains_def.body, null);

    return .{
        .list_clear = list_clear,
        .list_length = list_length,
        .list_add = list_add,
        .list_item_num = list_item_num,
        .list_replace_num = list_replace_num,
        .list_delete_num = list_delete_num,
        .list_insert_num = list_insert_num,
        .list_index_of = list_index_of,
        .list_contains = list_contains,
    };
}

/// Same as `emit_runtime_lists_with_allocator`, taking the allocator from
/// `builder.allocator`.
pub fn emit_runtime_lists(
    builder: *encoder.WasmModuleBuilder,
    refs: RuntimeListsCoreRefs,
) !RuntimeListsRefs {
    return emit_runtime_lists_with_allocator(builder, builder.allocator, refs);
}

test "listClear body is len=0 store" {
    const def = try emit_list_clear(std.testing.allocator);
    defer def.deinit(std.testing.allocator);
    // local.get 0; i32.const 0; i32.store align=2 offset=4
    try std.testing.expectEqualSlices(u8, &.{ 0x20, 0x00, 0x41, 0x00, 0x36, 0x02, 0x04 }, def.body);
    try std.testing.expectEqual(@as(usize, 1), def.params.len);
    try std.testing.expectEqual(@as(usize, 0), def.results.len);
}

test "listLength body is u32 load converted to f64" {
    const def = try emit_list_length(std.testing.allocator);
    defer def.deinit(std.testing.allocator);
    // local.get 0; i32.load align=2 offset=4; f64.convert_i32_u
    try std.testing.expectEqualSlices(u8, &.{ 0x20, 0x00, 0x28, 0x02, 0x04, 0xb8 }, def.body);
    try std.testing.expectEqual(@as(usize, 1), def.results.len);
}

test "listContains delegates to indexOf" {
    const def = try emit_list_contains(std.testing.allocator, 7);
    defer def.deinit(std.testing.allocator);
    // local.get 0; local.get 1; call 7; i32.const 0; i32.ne
    try std.testing.expectEqualSlices(u8, &.{ 0x20, 0x00, 0x20, 0x01, 0x10, 0x07, 0x41, 0x00, 0x47 }, def.body);
}

test "listItemNum starts with NaN guard returning empty string" {
    const def = try emit_list_item_num(std.testing.allocator);
    defer def.deinit(std.testing.allocator);
    // local.get 0; i32.load off=4; local.set 2   (len)
    // local.get 0; i32.load off=0; local.set 3   (data)
    // local.get 1; local.get 1; f64.ne; if void; i64.const VAL_EMPTY_STR; return; end
    const prefix = [_]u8{ 0x20, 0x00, 0x28, 0x02, 0x04, 0x21, 0x02, 0x20, 0x00, 0x28, 0x02, 0x00, 0x21, 0x03, 0x20, 0x01, 0x20, 0x01, 0x62, 0x04, 0x40, 0x42 };
    try std.testing.expectEqualSlices(u8, &prefix, def.body[0..prefix.len]);
    try std.testing.expectEqual(@as(usize, 4), def.locals.len);
}

test "listAdd grows via alloc when len == cap" {
    const refs = RuntimeListsCoreRefs{ .alloc = 5, .val_to_number = 6 };
    const def = try emit_list_add(std.testing.allocator, refs);
    defer def.deinit(std.testing.allocator);
    try std.testing.expectEqual(@as(usize, 5), def.locals.len);
    // Contains `call 5` (alloc) preceded by newCap << 3.
    var found = false;
    var i: usize = 0;
    while (i + 1 < def.body.len) : (i += 1) {
        if (def.body[i] == 0x10 and def.body[i + 1] == 5) found = true;
    }
    try std.testing.expect(found);
}

test "list grow and shift use memory.copy" {
    const alloc = std.testing.allocator;
    const refs = RuntimeListsCoreRefs{ .alloc = 5, .val_to_number = 6 };
    const seq = [_]u8{ 0xfc, 0x0a, 0x00, 0x00 };

    const add_def = try emit_list_add(alloc, refs);
    defer add_def.deinit(alloc);
    try std.testing.expect(std.mem.indexOf(u8, add_def.body, &seq) != null);

    const delete_def = try emit_list_delete_num(alloc);
    defer delete_def.deinit(alloc);
    try std.testing.expect(std.mem.indexOf(u8, delete_def.body, &seq) != null);

    // Insert copies twice: once on grow, once for the right shift.
    const insert_def = try emit_list_insert_num(alloc, refs);
    defer insert_def.deinit(alloc);
    var copies: usize = 0;
    var pos: usize = 0;
    while (std.mem.indexOf(u8, insert_def.body[pos..], &seq)) |hit| {
        copies += 1;
        pos += hit + seq.len;
    }
    try std.testing.expectEqual(@as(usize, 2), copies);
}
