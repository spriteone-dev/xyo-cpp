//! Pure-WASM Scratch string / comparison / math operations.
//!
//! Port of `packages/wasm/src/wasm/runtime-ops.ts`. This module emits eight
//! self-contained WASM functions into a `WasmModuleBuilder` (`encoder.zig`):
//! `$strFlatten`, `$strConcat`, `$strLength`, `$strLetterOf`, `$strContains`,
//! `$valCompare`, `$scratchMod`, `$scratchRound`. The emitted code only uses
//! WASM linear memory, locals, and four core helper functions supplied by the
//! host module (indices in {@link RuntimeCoreRefs}):
//!
//! - `$alloc(sizeBytes: i32) -> i32` — bump-allocates `sizeBytes` and returns
//!   the byte pointer.
//! - `$valToNumber(v: i64) -> f64` — Scratch `toNumber` semantics.
//! - `$parseStrToNum(ptr: i32) -> f64` — parses the `WStr` at `ptr` with JS
//!   `Number()` semantics, except empty / whitespace-only strings yield `0`
//!   with `numState == WSTR_NUM_WHITESPACE_ZERO` (3). Updates `numCache` and
//!   `numState` in the 16-byte `WStr` header. Numeric iff
//!   `numState == WSTR_NUM_NUMBER` (1); `WSTR_NUM_NAN` (2) and
//!   `WSTR_NUM_WHITESPACE_ZERO` (3) go to lexical comparison, matching
//!   Scratch `compare`.
//! - `$valToString(v: i64) -> i64` — converts any value to its string form,
//!   returning `VAL_EMPTY_STR` for `""`.
//!
//! Value representation (i64, see `value_abi.zig`):
//! - Plain numbers are raw f64 bits reinterpreted as i64.
//! - `VAL_NAN`, `VAL_FALSE`, `VAL_TRUE`, `VAL_EMPTY_STR`, `VAL_UNDEFINED`
//!   are tag-space singletons with top16 `0x7FF8`.
//! - Heap strings are `TAG_STR | ptr` (`(v >> 48) == 0x7FF9`).
//!
//! `WStr` heap layout (byte pointer from `$alloc`):
//! - `+0`: u32 code-unit length
//! - `+4`: u32 flags (`bit 0 = WSTR_FLAG_LATIN1`; 1 = Latin-1, 0 = UTF-16LE;
//!   `bit 1 = WSTR_FLAG_NUM_CACHED`; bits 2..3 = numState)
//! - `+8`: f64 numCache (initialized to 0.0 when allocating new `WStr`)
//! - `+16`: payload (`u8[len]` if Latin-1, `u16[len]` if UTF-16LE)
//!
//! `runtime_core.zig` / `runtime_lists.zig` are intentionally not imported:
//! the TS source depends only on `encoder` + `value-abi`, and the core
//! helpers arrive here as plain function indices ({@link RuntimeCoreRefs}).
//!
//! The local `e*` shim below is the only place that touches `encoder.zig`:
//! its instruction emitters are fragment-style
//! (`enc.i32Const(allocator, value) ![]u8`, caller frees the fragment), its
//! `ValType` is a struct of `u8` constants (`i32`/`i64`/`f64`/`void_`), and
//! `WasmModuleBuilder.addFunction(self, name, params, results, locals, body,
//! export_name)` takes `[]const u8` type slices / body bytes and returns the
//! new function index (`export_name == null` exports under `name`).

const std = @import("std");
const enc = @import("encoder.zig");
const va = @import("value_abi.zig");

const Allocator = std.mem.Allocator;
const Body = std.ArrayList(u8);

pub const RuntimeCoreRefs = struct {
    alloc: u32,
    val_to_number: u32,
    parse_str_to_num: u32,
    val_to_string: u32,
};

pub const RuntimeOpsOptions = struct {
    /// Byte address of a pre-populated table of 128 consecutive little-endian
    /// i64 boxed single-char string values (one per ASCII code). When set,
    /// `$strLetterOf` loads codes < 128 from the table instead of allocating.
    asciiTableBase: ?u32 = null,
};

pub const RuntimeOpsRefs = struct {
    strFlatten: u32,
    strConcat: u32,
    strLength: u32,
    strLetterOf: u32,
    strContains: u32,
    valCompare: u32,
    scratchMod: u32,
    scratchRound: u32,
};

// ---------------------------------------------------------------------------
// Constants resolved from value_abi.zig (TS imports of the same names).
// ---------------------------------------------------------------------------

const I32 = enc.ValType.i32;
const I64 = enc.ValType.i64;
const F64 = enc.ValType.f64;
const VOID = enc.ValType.void_;

/// Top-16 tag-space prefix derived from TAG_BASE (0x7FF8).
const TOP_TAG_SPACE: i32 = @as(i32, @intCast((va.TAG_BASE >> 48) & 0xFFFF));

const TAG_STR_I64: i64 = @bitCast(va.TAG_STR);
const VAL_NAN_I64: i64 = @bitCast(va.VAL_NAN);
const VAL_FALSE_I64: i64 = @bitCast(va.VAL_FALSE);
const VAL_TRUE_I64: i64 = @bitCast(va.VAL_TRUE);
const VAL_EMPTY_STR_I64: i64 = @bitCast(va.VAL_EMPTY_STR);
const VAL_UNDEFINED_I64: i64 = @bitCast(va.VAL_UNDEFINED);

const WSTR_HEADER_SIZE: i32 = @intCast(va.WSTR_HEADER_BYTES);
const FLAG_LATIN1: i32 = @intCast(va.WSTR_FLAG_LATIN1);
const FLAG_NUM_CACHED: i32 = @intCast(va.WSTR_FLAG_NUM_CACHED);
const FLAG_CONS: i32 = @intCast(va.WSTR_FLAG_CONS);
const NUM_STATE_MASK: i32 = @intCast(va.WSTR_NUM_STATE_MASK);
const NUM_STATE_SHIFT: i32 = @intCast(va.WSTR_NUM_STATE_SHIFT);
const NUM_STATE_NUMBER: i32 = @intCast(va.WSTR_NUM_NUMBER);

// ---------------------------------------------------------------------------
// Encoder shim: the only section that calls encoder.zig instruction emitters.
// Mirrors the `E.*` helpers of encoder.ts, appending into `b`.
// ---------------------------------------------------------------------------

fn putFrag(alloc: Allocator, b: *Body, frag: []u8) !void {
    defer alloc.free(frag);
    try b.appendSlice(alloc, frag);
}

fn eI32Const(alloc: Allocator, b: *Body, v: i32) !void {
    return putFrag(alloc, b, try enc.i32Const(alloc, v));
}
fn eI64Const(alloc: Allocator, b: *Body, v: i64) !void {
    return putFrag(alloc, b, try enc.i64Const(alloc, v));
}
fn eF64Const(alloc: Allocator, b: *Body, v: f64) !void {
    return putFrag(alloc, b, try enc.f64Const(alloc, v));
}
fn eLocalGet(alloc: Allocator, b: *Body, idx: u32) !void {
    return putFrag(alloc, b, try enc.localGet(alloc, idx));
}
fn eLocalSet(alloc: Allocator, b: *Body, idx: u32) !void {
    return putFrag(alloc, b, try enc.localSet(alloc, idx));
}
fn eLocalTee(alloc: Allocator, b: *Body, idx: u32) !void {
    return putFrag(alloc, b, try enc.localTee(alloc, idx));
}
fn eCall(alloc: Allocator, b: *Body, idx: u32) !void {
    return putFrag(alloc, b, try enc.call(alloc, idx));
}
fn eBr(alloc: Allocator, b: *Body, depth: u32) !void {
    return putFrag(alloc, b, try enc.br(alloc, depth));
}
fn eBrIf(alloc: Allocator, b: *Body, depth: u32) !void {
    return putFrag(alloc, b, try enc.br_if(alloc, depth));
}
fn eBlock(alloc: Allocator, b: *Body, block_type: u8) !void {
    return putFrag(alloc, b, try enc.block(alloc, @as(i32, block_type)));
}
fn eLoop(alloc: Allocator, b: *Body, block_type: u8) !void {
    return putFrag(alloc, b, try enc.loop(alloc, @as(i32, block_type)));
}
fn eIf(alloc: Allocator, b: *Body, block_type: u8) !void {
    return putFrag(alloc, b, try enc.if_(alloc, @as(i32, block_type)));
}
fn eElse(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.else_(alloc));
}
fn eEnd(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.end(alloc));
}
fn eReturn(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.return_(alloc));
}
fn eSelect(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.select(alloc));
}
fn eI32Load(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i32Load(alloc, offset));
}
fn eI64Load(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i64Load(alloc, offset));
}
fn eF64Load(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.f64Load(alloc, offset));
}
fn eI32Load8U(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i32Load8U(alloc, offset));
}
fn eI32Load16U(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i32Load16U(alloc, offset));
}
fn eI32Store(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i32Store(alloc, offset));
}
fn eF64Store(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.f64Store(alloc, offset));
}
fn eI32Store8(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i32Store8(alloc, offset));
}
fn eI32Store16(alloc: Allocator, b: *Body, offset: u32) !void {
    return putFrag(alloc, b, try enc.i32Store16(alloc, offset));
}
fn eI32Eqz(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Eqz(alloc));
}
fn eI32Eq(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Eq(alloc));
}
fn eI32Ne(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Ne(alloc));
}
fn eI32LtU(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32LtU(alloc));
}
fn eI32GtU(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32GtU(alloc));
}
fn eI32LeU(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32LeU(alloc));
}
fn eI32GeU(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32GeU(alloc));
}
fn eI32Add(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Add(alloc));
}
fn eI32Sub(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Sub(alloc));
}
fn eI32Mul(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Mul(alloc));
}
fn eI32And(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32And(alloc));
}
fn eI32Or(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Or(alloc));
}
fn eI32Shl(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32Shl(alloc));
}
fn eI32ShrU(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32ShrU(alloc));
}
fn eI64Eq(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i64Eq(alloc));
}
fn eI64Or(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i64Or(alloc));
}
fn eI64ShrU(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i64ShrU(alloc));
}
fn eI64ExtendI32U(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i64ExtendI32U(alloc));
}
fn eI32WrapI64(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32WrapI64(alloc));
}
fn eF64Eq(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Eq(alloc));
}
fn eF64Ne(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Ne(alloc));
}
fn eF64Lt(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Lt(alloc));
}
fn eF64Gt(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Gt(alloc));
}
fn eF64Le(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Le(alloc));
}
fn eF64Ge(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Ge(alloc));
}
fn eF64Add(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Add(alloc));
}
fn eF64Sub(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Sub(alloc));
}
fn eF64Mul(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Mul(alloc));
}
fn eF64Div(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Div(alloc));
}
fn eF64Abs(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Abs(alloc));
}
fn eF64Trunc(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Trunc(alloc));
}
fn eF64Floor(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64Floor(alloc));
}
fn eF64ConvertI32U(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64ConvertI32U(alloc));
}
fn eF64ReinterpretI64(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.f64ReinterpretI64(alloc));
}
fn eI32TruncF64S(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.i32TruncF64S(alloc));
}
fn eMemoryCopy(alloc: Allocator, b: *Body) !void {
    return putFrag(alloc, b, try enc.memoryCopy(alloc));
}

// ---------------------------------------------------------------------------
// Shared emission fragments.
// ---------------------------------------------------------------------------

/// i64 string box of the i32 pointer held in `ptrLocal`.
fn emitBoxStr(alloc: Allocator, b: *Body, ptr_local: u32) !void {
    try eI64Const(alloc, b, TAG_STR_I64);
    try eLocalGet(alloc, b, ptr_local);
    try eI64ExtendI32U(alloc, b);
    try eI64Or(alloc, b);
}

/// Loads one code unit as i32. Stack-neutral fragment using locals:
/// `base_local` = WStr ptr, `enc_local` = flags word, `idx_local` = unit index.
/// Tests `flags & WSTR_FLAG_LATIN1` (1 = Latin-1, 0 = UTF-16LE).
fn emitLoadUnit(alloc: Allocator, b: *Body, base_local: u32, enc_local: u32, idx_local: u32) !void {
    try eLocalGet(alloc, b, enc_local);
    try eI32Const(alloc, b, FLAG_LATIN1);
    try eI32And(alloc, b);
    try eIf(alloc, b, I32);
    // Latin-1: u8 at base + idx + 16.
    try eLocalGet(alloc, b, base_local);
    try eLocalGet(alloc, b, idx_local);
    try eI32Add(alloc, b);
    try eI32Const(alloc, b, WSTR_HEADER_SIZE);
    try eI32Add(alloc, b);
    try eI32Load8U(alloc, b, 0);
    try eElse(alloc, b);
    // UTF-16LE: u16 at base + idx * 2 + 16.
    try eLocalGet(alloc, b, base_local);
    try eLocalGet(alloc, b, idx_local);
    try eI32Const(alloc, b, 1);
    try eI32Shl(alloc, b);
    try eI32Add(alloc, b);
    try eI32Const(alloc, b, WSTR_HEADER_SIZE);
    try eI32Add(alloc, b);
    try eI32Load16U(alloc, b, 0);
    try eEnd(alloc, b);
}

/// Loads one code unit like {@link emitLoadUnit} and folds ASCII `A-Z` to
/// `a-z`, storing the result in `out_local`. Stack-neutral.
fn emitLoadFolded(alloc: Allocator, b: *Body, out_local: u32, base_local: u32, enc_local: u32, idx_local: u32) !void {
    try emitLoadUnit(alloc, b, base_local, enc_local, idx_local);
    try eLocalTee(alloc, b, out_local);
    try eI32Const(alloc, b, 0x41);
    try eI32GeU(alloc, b);
    try eLocalGet(alloc, b, out_local);
    try eI32Const(alloc, b, 0x5B);
    try eI32LtU(alloc, b);
    try eI32And(alloc, b);
    try eIf(alloc, b, I32);
    try eLocalGet(alloc, b, out_local);
    try eI32Const(alloc, b, 32);
    try eI32Add(alloc, b);
    try eElse(alloc, b);
    try eLocalGet(alloc, b, out_local);
    try eEnd(alloc, b);
    try eLocalSet(alloc, b, out_local);
}

/// Copies `len_local` units from `base_local`/`enc_local` into `dst_local`/
/// `out_enc_local` starting at output unit index `di_local`, using `i_local` as
/// the source cursor and `c_local` as scratch. `enc_local`/`out_enc_local` hold
/// flags words; Latin-1 is selected by `WSTR_FLAG_LATIN1`. When both the
/// source and the destination are Latin-1 the payload is 1 byte/unit on both
/// sides, so a single `memory.copy` replaces the per-unit loop (and advances
/// `di_local` by `len_local`); otherwise the per-unit loop below converts
/// between Latin-1 and UTF-16LE as needed.
fn emitCopyRun(alloc: Allocator, b: *Body, base_local: u32, len_local: u32, enc_local: u32, out_enc_local: u32, dst_local: u32, di_local: u32, i_local: u32, c_local: u32) !void {
    // if ((enc & LATIN1) & (outEnc & LATIN1)) { memory.copy(...); di += len }
    // else { per-unit loop }
    try eLocalGet(alloc, b, enc_local);
    try eI32Const(alloc, b, FLAG_LATIN1);
    try eI32And(alloc, b);
    try eLocalGet(alloc, b, out_enc_local);
    try eI32Const(alloc, b, FLAG_LATIN1);
    try eI32And(alloc, b);
    try eI32And(alloc, b);
    try eIf(alloc, b, VOID);
    // memory.copy(dst + di + 16, base + 16, len)
    try eLocalGet(alloc, b, dst_local);
    try eLocalGet(alloc, b, di_local);
    try eI32Add(alloc, b);
    try eI32Const(alloc, b, WSTR_HEADER_SIZE);
    try eI32Add(alloc, b);
    try eLocalGet(alloc, b, base_local);
    try eI32Const(alloc, b, WSTR_HEADER_SIZE);
    try eI32Add(alloc, b);
    try eLocalGet(alloc, b, len_local);
    try eMemoryCopy(alloc, b);
    try eLocalGet(alloc, b, di_local);
    try eLocalGet(alloc, b, len_local);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, di_local);
    try eElse(alloc, b);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, i_local);
    try eBlock(alloc, b, VOID);
    try eLoop(alloc, b, VOID);
    try eLocalGet(alloc, b, i_local);
    try eLocalGet(alloc, b, len_local);
    try eI32GeU(alloc, b);
    try eBrIf(alloc, b, 1);
    try emitLoadUnit(alloc, b, base_local, enc_local, i_local);
    try eLocalSet(alloc, b, c_local);
    try eLocalGet(alloc, b, out_enc_local);
    try eI32Const(alloc, b, FLAG_LATIN1);
    try eI32And(alloc, b);
    try eIf(alloc, b, VOID);
    // Latin-1 output: u8 at dst + di + 16.
    try eLocalGet(alloc, b, dst_local);
    try eLocalGet(alloc, b, di_local);
    try eI32Add(alloc, b);
    try eI32Const(alloc, b, WSTR_HEADER_SIZE);
    try eI32Add(alloc, b);
    try eLocalGet(alloc, b, c_local);
    try eI32Store8(alloc, b, 0);
    try eElse(alloc, b);
    // UTF-16LE output: u16 at dst + di * 2 + 16.
    try eLocalGet(alloc, b, dst_local);
    try eLocalGet(alloc, b, di_local);
    try eI32Const(alloc, b, 1);
    try eI32Shl(alloc, b);
    try eI32Add(alloc, b);
    try eI32Const(alloc, b, WSTR_HEADER_SIZE);
    try eI32Add(alloc, b);
    try eLocalGet(alloc, b, c_local);
    try eI32Store16(alloc, b, 0);
    try eEnd(alloc, b);
    try eLocalGet(alloc, b, di_local);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, di_local);
    try eLocalGet(alloc, b, i_local);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, i_local);
    try eBr(alloc, b, 0);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
}

/// Grow-stack fragment for `$strFlatten` (doubles cap, copies entries).
/// Uses fixed locals: 7=stackBase, 9=cap, 18=newBase, 19=newCap, 20=k.
fn emitStrFlattenGrow(alloc: Allocator, b: *Body, alloc_idx: u32) !void {
    try eLocalGet(alloc, b, 9);
    try eI32Const(alloc, b, 1);
    try eI32Shl(alloc, b);
    try eLocalSet(alloc, b, 19);
    try eLocalGet(alloc, b, 19);
    try eI32Const(alloc, b, 2);
    try eI32Shl(alloc, b);
    try eCall(alloc, b, alloc_idx);
    try eLocalSet(alloc, b, 18);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, 20);
    try eBlock(alloc, b, VOID);
    try eLoop(alloc, b, VOID);
    try eLocalGet(alloc, b, 20);
    try eLocalGet(alloc, b, 9);
    try eI32GeU(alloc, b);
    try eBrIf(alloc, b, 1);
    try eLocalGet(alloc, b, 18);
    try eLocalGet(alloc, b, 20);
    try eI32Const(alloc, b, 2);
    try eI32Shl(alloc, b);
    try eI32Add(alloc, b);
    try eLocalGet(alloc, b, 7);
    try eLocalGet(alloc, b, 20);
    try eI32Const(alloc, b, 2);
    try eI32Shl(alloc, b);
    try eI32Add(alloc, b);
    try eI32Load(alloc, b, 0);
    try eI32Store(alloc, b, 0);
    try eLocalGet(alloc, b, 20);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, 20);
    try eBr(alloc, b, 0);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eLocalGet(alloc, b, 18);
    try eLocalSet(alloc, b, 7);
    try eLocalGet(alloc, b, 19);
    try eLocalSet(alloc, b, 9);
}

/// `$strFlatten(ptr: i32) -> i32`. params: ptr=0. locals: 1=len, 2=flags,
/// 3=isLatin, 4=flatTmp, 5=dst, 6=destPos, 7=stackBase, 8=sp, 9=cap, 10=cur,
/// 11=curFlags, 12=left, 13=right, 14=leafLen, 15=leafFlags, 16=i, 17=c,
/// 18=newBase, 19=newCap, 20=k. (21 locals declared, as in the TS, though
/// index 21 is unused.)
fn emitStrFlatten(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    try eLocalGet(alloc, &body, 0);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 1);
    try eLocalGet(alloc, &body, 0);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 2);
    // if ((flags & CONS) == 0) return ptr
    try eLocalGet(alloc, &body, 2);
    try eI32Const(alloc, &body, FLAG_CONS);
    try eI32And(alloc, &body);
    try eI32Eqz(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // if (flatPtr != 0) return flatPtr
    try eLocalGet(alloc, &body, 0);
    try eI32Load(alloc, &body, 24);
    try eLocalTee(alloc, &body, 4);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 4);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);

    try eLocalGet(alloc, &body, 2);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eLocalSet(alloc, &body, 3);
    // dst = alloc(16 + (isLatin ? len : len*2))
    try eLocalGet(alloc, &body, 3);
    try eIf(alloc, &body, I32);
    try eLocalGet(alloc, &body, 1);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI32Const(alloc, &body, 1);
    try eI32Shl(alloc, &body);
    try eEnd(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eCall(alloc, &body, core.alloc);
    try eLocalSet(alloc, &body, 5);

    try eLocalGet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 1);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 3);
    try eI32Store(alloc, &body, 4);
    try eLocalGet(alloc, &body, 5);
    try eF64Const(alloc, &body, 0);
    try eF64Store(alloc, &body, 8);
    // stack: cap=64, base=alloc(256), sp=0, push root
    try eI32Const(alloc, &body, 64);
    try eLocalSet(alloc, &body, 9);
    try eLocalGet(alloc, &body, 9);
    try eI32Const(alloc, &body, 2);
    try eI32Shl(alloc, &body);
    try eCall(alloc, &body, core.alloc);
    try eLocalSet(alloc, &body, 7);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 0);
    try eI32Store(alloc, &body, 0);
    try eI32Const(alloc, &body, 1);
    try eLocalSet(alloc, &body, 8);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 6);
    // outer DFS loop (single stack, iterative — never recurses)
    try eBlock(alloc, &body, VOID);
    try eLoop(alloc, &body, VOID);
    // if sp==0 -> done
    try eLocalGet(alloc, &body, 8);
    try eI32Eqz(alloc, &body);
    try eBrIf(alloc, &body, 1);
    // pop cur
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 1);
    try eI32Sub(alloc, &body);
    try eLocalTee(alloc, &body, 8);
    try eI32Const(alloc, &body, 2);
    try eI32Shl(alloc, &body);
    try eLocalGet(alloc, &body, 7);
    try eI32Add(alloc, &body);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 10);

    try eLocalGet(alloc, &body, 10);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 11);
    // if leaf -> copy, else cons handling
    try eLocalGet(alloc, &body, 11);
    try eI32Const(alloc, &body, FLAG_CONS);
    try eI32And(alloc, &body);
    try eI32Eqz(alloc, &body);
    try eIf(alloc, &body, VOID);
    // ---- leaf: copy leafLen units into dst ----
    try eLocalGet(alloc, &body, 10);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 14);
    try eLocalGet(alloc, &body, 11);
    try eLocalSet(alloc, &body, 15);
    // Latin-1 leaf into Latin-1 dst: one `memory.copy`, else per-unit loop.
    // (Local 3 holds (rootFlags & LATIN1); local 15 holds the leaf flags.)
    try eLocalGet(alloc, &body, 15);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eLocalGet(alloc, &body, 3);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    // memory.copy(dst + destPos + 16, cur + 16, leafLen)
    try eLocalGet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 6);
    try eI32Add(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 10);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 14);
    try eMemoryCopy(alloc, &body);
    // destPos += leafLen
    try eLocalGet(alloc, &body, 6);
    try eLocalGet(alloc, &body, 14);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 6);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 16);
    try eBlock(alloc, &body, VOID);
    try eLoop(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 16);
    try eLocalGet(alloc, &body, 14);
    try eI32GeU(alloc, &body);
    try eBrIf(alloc, &body, 1);
    // c = load unit from leaf
    try eLocalGet(alloc, &body, 15);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, I32);
    try eLocalGet(alloc, &body, 10);
    try eLocalGet(alloc, &body, 16);
    try eI32Add(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eI32Load8U(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 10);
    try eLocalGet(alloc, &body, 16);
    try eI32Const(alloc, &body, 1);
    try eI32Shl(alloc, &body);
    try eI32Add(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eI32Load16U(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eLocalSet(alloc, &body, 17);
    // store to dst
    try eLocalGet(alloc, &body, 3);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 6);
    try eI32Add(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 17);
    try eI32Store8(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, 1);
    try eI32Shl(alloc, &body);
    try eI32Add(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 17);
    try eI32Store16(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 16);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 16);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 6);
    try eBr(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eElse(alloc, &body);
    // ---- cons: flatPtr? ----
    try eLocalGet(alloc, &body, 10);
    try eI32Load(alloc, &body, 24);
    try eLocalSet(alloc, &body, 4);
    try eLocalGet(alloc, &body, 4);
    try eIf(alloc, &body, VOID);
    // push flatPtr (needs 1 slot)
    try eLocalGet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 9);
    try eI32Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try emitStrFlattenGrow(alloc, &body, core.alloc);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 2);
    try eI32Shl(alloc, &body);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 4);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 8);
    try eElse(alloc, &body);
    // no flat: push right + left (needs 2 slots)
    try eLocalGet(alloc, &body, 10);
    try eI32Load(alloc, &body, 16);
    try eLocalSet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 10);
    try eI32Load(alloc, &body, 20);
    try eLocalSet(alloc, &body, 13);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 2);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 9);
    try eI32GtU(alloc, &body);
    try eIf(alloc, &body, VOID);
    try emitStrFlattenGrow(alloc, &body, core.alloc);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 2);
    try eI32Shl(alloc, &body);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 2);
    try eI32Shl(alloc, &body);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 12);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 8);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eBr(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    // publish flatPtr + return dst
    try eLocalGet(alloc, &body, 0);
    try eLocalGet(alloc, &body, 5);
    try eI32Store(alloc, &body, 24);
    try eLocalGet(alloc, &body, 5);

    const locals = [_]u8{I32} ** 21;
    return builder.addFunction("$strFlatten", &.{I32}, &.{I32}, &locals, body.items, null);
}

/// `$strConcat(a: i64, b: i64) -> i64`. params: a=0, b=1. locals: sa=2, sb=3,
/// pa=4, pb=5, lena=6, lenb=7, flagsa=8, flagsb=9, outLatin=10, outLen=11,
/// dst=12, di=13, i=14, c=15.
fn emitStrConcat(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs, flatten_idx: u32) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    try eLocalGet(alloc, &body, 0);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalSet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 1);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalSet(alloc, &body, 3);
    try eLocalGet(alloc, &body, 2);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 3);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 3);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 2);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);

    try eLocalGet(alloc, &body, 2);
    try eI32WrapI64(alloc, &body);
    try eLocalTee(alloc, &body, 4);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 6);
    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 3);
    try eI32WrapI64(alloc, &body);
    try eLocalTee(alloc, &body, 5);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 5);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 9);
    // outLatin = (flagsa & LATIN1) & (flagsb & LATIN1): Latin-1 only if both are.
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eLocalGet(alloc, &body, 9);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eI32And(alloc, &body);
    try eLocalSet(alloc, &body, 10);
    try eLocalGet(alloc, &body, 6);
    try eLocalGet(alloc, &body, 7);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 11);
    // Cons fast path: lenA + lenB >= 16 -> O(1) rope node.
    try eLocalGet(alloc, &body, 11);
    try eI32Const(alloc, &body, 16);
    try eI32GeU(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 32);
    try eCall(alloc, &body, core.alloc);
    try eLocalTee(alloc, &body, 12);
    try eLocalGet(alloc, &body, 11);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 10);
    try eI32Const(alloc, &body, FLAG_CONS);
    try eI32Or(alloc, &body);
    try eI32Store(alloc, &body, 4);
    try eLocalGet(alloc, &body, 12);
    try eF64Const(alloc, &body, 0);
    try eF64Store(alloc, &body, 8);
    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 4);
    try eI32Store(alloc, &body, 16);
    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 5);
    try eI32Store(alloc, &body, 20);
    try eLocalGet(alloc, &body, 12);
    try eI32Const(alloc, &body, 0);
    try eI32Store(alloc, &body, 24);
    try eLocalGet(alloc, &body, 12);
    try eI32Const(alloc, &body, 0);
    try eI32Store(alloc, &body, 28);
    try emitBoxStr(alloc, &body, 12);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // Small-string flat path (< 16): flatten operands if they are Cons.
    try eLocalGet(alloc, &body, 4);
    try eCall(alloc, &body, flatten_idx);
    try eLocalSet(alloc, &body, 4);
    try eLocalGet(alloc, &body, 5);
    try eCall(alloc, &body, flatten_idx);
    try eLocalSet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 5);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 9);
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eLocalGet(alloc, &body, 9);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eI32And(alloc, &body);
    try eLocalSet(alloc, &body, 10);
    try eLocalGet(alloc, &body, 11);
    try eLocalGet(alloc, &body, 10);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, 1);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 2);
    try eEnd(alloc, &body);
    try eI32Mul(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eCall(alloc, &body, core.alloc);
    try eLocalSet(alloc, &body, 12);

    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 11);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 10);
    try eI32Store(alloc, &body, 4);
    try eLocalGet(alloc, &body, 12);
    try eF64Const(alloc, &body, 0);
    try eF64Store(alloc, &body, 8);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 13);
    try emitCopyRun(alloc, &body, 4, 6, 8, 10, 12, 13, 14, 15);
    try emitCopyRun(alloc, &body, 5, 7, 9, 10, 12, 13, 14, 15);
    try emitBoxStr(alloc, &body, 12);

    const locals = [_]u8{ I64, I64, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32 };
    return builder.addFunction("$strConcat", &.{ I64, I64 }, &.{I64}, &locals, body.items, null);
}

/// `$strLength(v: i64) -> f64`. param: v=0. local: s=1.
fn emitStrLength(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    try eLocalGet(alloc, &body, 0);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalTee(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, F64);
    try eF64Const(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI32WrapI64(alloc, &body);
    try eI32Load(alloc, &body, 0);
    try eF64ConvertI32U(alloc, &body);
    try eEnd(alloc, &body);

    return builder.addFunction("$strLength", &.{I64}, &.{F64}, &.{I64}, body.items, null);
}

/// `$strLetterOf(idx: i64, str: i64) -> i64`. params: idx=0, str=1.
/// locals: n=2 (f64), s=3 (i64), ptr=4, len=5, flags=6, code=7.
fn emitStrLetterOf(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs, opts: RuntimeOpsOptions, flatten_idx: u32) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    try eLocalGet(alloc, &body, 0);
    try eCall(alloc, &body, core.val_to_number);
    try eLocalSet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 1);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalTee(alloc, &body, 3);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);

    try eLocalGet(alloc, &body, 3);
    try eI32WrapI64(alloc, &body);
    try eLocalSet(alloc, &body, 4);
    // Fast path: skip $strFlatten when already flat ((flags & CONS) == 0).
    // Cons ropes with a cached flatPtr also skip the call (general-purpose).
    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 6);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, FLAG_CONS);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 24);
    try eLocalTee(alloc, &body, 7);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 7);
    try eLocalSet(alloc, &body, 4);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 4);
    try eCall(alloc, &body, flatten_idx);
    try eLocalSet(alloc, &body, 4);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);

    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 6);
    // NaN index -> empty.
    try eLocalGet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 2);
    try eF64Ne(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // Truncate toward zero (1-based index).
    try eLocalGet(alloc, &body, 2);
    try eF64Trunc(alloc, &body);
    try eLocalSet(alloc, &body, 2);
    // Out of range -> empty (also covers -Infinity via the lower bound).
    try eLocalGet(alloc, &body, 2);
    try eF64Const(alloc, &body, 1);
    try eF64Lt(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 5);
    try eF64ConvertI32U(alloc, &body);
    try eF64Gt(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // Guard the f64 -> i32 conversion against a trap.
    try eLocalGet(alloc, &body, 2);
    try eF64Const(alloc, &body, 2147483647);
    try eF64Gt(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // code = unit[idx - 1]; idx0 = t - 1 is in [0, len - 1] here.
    try eLocalGet(alloc, &body, 2);
    try eF64Const(alloc, &body, 1);
    try eF64Sub(alloc, &body);
    try eI32TruncF64S(alloc, &body);
    try eLocalSet(alloc, &body, 7);
    try emitLoadUnit(alloc, &body, 4, 6, 7);
    try eLocalSet(alloc, &body, 7);

    if (opts.asciiTableBase) |base| {
        try eLocalGet(alloc, &body, 7);
        try eI32Const(alloc, &body, 128);
        try eI32LtU(alloc, &body);
        try eIf(alloc, &body, VOID);
        try eI32Const(alloc, &body, @as(i32, @bitCast(base)));
        try eLocalGet(alloc, &body, 7);
        try eI32Const(alloc, &body, 3);
        try eI32Shl(alloc, &body);
        try eI32Add(alloc, &body);
        try eI64Load(alloc, &body, 0);
        try eReturn(alloc, &body);
        try eEnd(alloc, &body);
    }
    // Allocate a 1-char WStr preserving the source encoding (Latin-1 bit only,
    // uncached, numCache 0.0).
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE + 1);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE + 2);
    try eEnd(alloc, &body);
    try eCall(alloc, &body, core.alloc);
    try eLocalSet(alloc, &body, 4);

    try eLocalGet(alloc, &body, 4);
    try eI32Const(alloc, &body, 1);
    try eI32Store(alloc, &body, 0);
    try eLocalGet(alloc, &body, 4);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eI32Store(alloc, &body, 4);
    try eLocalGet(alloc, &body, 4);
    try eF64Const(alloc, &body, 0);
    try eF64Store(alloc, &body, 8);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 4);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 7);
    try eI32Store8(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 4);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalGet(alloc, &body, 7);
    try eI32Store16(alloc, &body, 0);
    try eEnd(alloc, &body);
    try emitBoxStr(alloc, &body, 4);

    const locals = [_]u8{ F64, I64, I32, I32, I32, I32 };
    return builder.addFunction("$strLetterOf", &.{ I64, I64 }, &.{I64}, &locals, body.items, null);
}

/// Fold helper for `$strContains`' Latin-1 fast path: expects the raw byte on
/// the stack, folds ASCII A-Z via `localTee(c_local)` + range test, leaves the
/// folded value on the stack and also stored in `c_local`.
fn emitContainsFoldByte(alloc: Allocator, b: *Body, c_local: u32) !void {
    try eLocalTee(alloc, b, c_local);
    try eI32Const(alloc, b, 0x41);
    try eI32GeU(alloc, b);
    try eLocalGet(alloc, b, c_local);
    try eI32Const(alloc, b, 0x5B);
    try eI32LtU(alloc, b);
    try eI32And(alloc, b);
    try eIf(alloc, b, I32);
    try eLocalGet(alloc, b, c_local);
    try eI32Const(alloc, b, 32);
    try eI32Add(alloc, b);
    try eElse(alloc, b);
    try eLocalGet(alloc, b, c_local);
    try eEnd(alloc, b);
}

/// Tight `needleLen == 1` scan for `$strContains`. Fixed locals: 6=hl, 10=i,
/// 16=hayData, 18=first. `use_or` selects the `(c | 0x20) == first` variant
/// (valid when `first` is `a-z`) vs exact equality.
fn emitContainsNeedleLen1(alloc: Allocator, b: *Body, use_or: bool) !void {
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, 10);
    try eBlock(alloc, b, VOID);
    try eLoop(alloc, b, VOID);
    try eLocalGet(alloc, b, 10);
    try eLocalGet(alloc, b, 6);
    try eI32GeU(alloc, b);
    try eBrIf(alloc, b, 1);
    try eLocalGet(alloc, b, 16);
    try eLocalGet(alloc, b, 10);
    try eI32Add(alloc, b);
    try eI32Load8U(alloc, b, 0);
    if (use_or) {
        try eI32Const(alloc, b, 0x20);
        try eI32Or(alloc, b);
    }
    try eLocalGet(alloc, b, 18);
    try eI32Eq(alloc, b);
    try eIf(alloc, b, VOID);
    try eI32Const(alloc, b, 1);
    try eReturn(alloc, b);
    try eEnd(alloc, b);
    try eLocalGet(alloc, b, 10);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, 10);
    try eBr(alloc, b, 0);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
}

/// Outer scan for `needleLen > 1` in `$strContains`. Fixed locals: 6=hl,
/// 7=nl, 10=i, 11=j, 12=ch, 13=cn, 15=base, 16=hayData, 17=needleData,
/// 18=first, 19=limit. `use_or` selects the pre-filter.
fn emitContainsOuter(alloc: Allocator, b: *Body, use_or: bool) !void {
    try eLocalGet(alloc, b, 6);
    try eLocalGet(alloc, b, 7);
    try eI32Sub(alloc, b);
    try eLocalSet(alloc, b, 19);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, 10);
    try eBlock(alloc, b, VOID);
    try eLoop(alloc, b, VOID);
    try eLocalGet(alloc, b, 10);
    try eLocalGet(alloc, b, 19);
    try eI32GtU(alloc, b);
    try eBrIf(alloc, b, 1);
    // Prefilter on the first byte before the folded inner loop.
    try eLocalGet(alloc, b, 16);
    try eLocalGet(alloc, b, 10);
    try eI32Add(alloc, b);
    try eI32Load8U(alloc, b, 0);
    if (use_or) {
        try eI32Const(alloc, b, 0x20);
        try eI32Or(alloc, b);
    }
    try eLocalGet(alloc, b, 18);
    try eI32Ne(alloc, b);
    try eIf(alloc, b, VOID);
    try eLocalGet(alloc, b, 10);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, 10);
    try eBr(alloc, b, 1);
    try eEnd(alloc, b);
    // Hoisted base = hayData + i; inner compares j = 1..nl-1 folded.
    try eLocalGet(alloc, b, 16);
    try eLocalGet(alloc, b, 10);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, 15);
    try eI32Const(alloc, b, 1);
    try eLocalSet(alloc, b, 11);
    try eBlock(alloc, b, VOID);
    try eLoop(alloc, b, VOID);
    try eLocalGet(alloc, b, 11);
    try eLocalGet(alloc, b, 7);
    try eI32GeU(alloc, b);
    try eBrIf(alloc, b, 1);
    try eLocalGet(alloc, b, 15);
    try eLocalGet(alloc, b, 11);
    try eI32Add(alloc, b);
    try eI32Load8U(alloc, b, 0);
    try emitContainsFoldByte(alloc, b, 12);
    try eLocalSet(alloc, b, 12);
    try eLocalGet(alloc, b, 17);
    try eLocalGet(alloc, b, 11);
    try eI32Add(alloc, b);
    try eI32Load8U(alloc, b, 0);
    try emitContainsFoldByte(alloc, b, 13);
    try eLocalSet(alloc, b, 13);
    try eLocalGet(alloc, b, 12);
    try eLocalGet(alloc, b, 13);
    try eI32Ne(alloc, b);
    try eIf(alloc, b, VOID);
    try eBr(alloc, b, 2);
    try eEnd(alloc, b);
    try eLocalGet(alloc, b, 11);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, 11);
    try eBr(alloc, b, 0);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eLocalGet(alloc, b, 11);
    try eLocalGet(alloc, b, 7);
    try eI32GeU(alloc, b);
    try eIf(alloc, b, VOID);
    try eI32Const(alloc, b, 1);
    try eReturn(alloc, b);
    try eEnd(alloc, b);
    try eLocalGet(alloc, b, 10);
    try eI32Const(alloc, b, 1);
    try eI32Add(alloc, b);
    try eLocalSet(alloc, b, 10);
    try eBr(alloc, b, 0);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
}

/// `firstIsLower = FIRST in 'a'..'z'` for `$strContains` (local 18 = first).
fn emitContainsFirstIsLower(alloc: Allocator, b: *Body) !void {
    try eLocalGet(alloc, b, 18);
    try eI32Const(alloc, b, 97);
    try eI32GeU(alloc, b);
    try eLocalGet(alloc, b, 18);
    try eI32Const(alloc, b, 122);
    try eI32LeU(alloc, b);
    try eI32And(alloc, b);
}

/// `$strContains(hay: i64, needle: i64) -> i32`. params: hay=0, needle=1.
/// locals: sh=2, sn=3, ph=4, pn=5, hl=6, nl=7, he=8, ne=9, i=10, j=11,
/// ch=12, cn=13, match=14, k=15, hayData=16, needleData=17, first=18, limit=19.
fn emitStrContains(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs, flatten_idx: u32) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    // Fast paths before $valToString to avoid $formatF64 host calls on floats:
    // empty needle ("" or undefined, which stringifies to "") is always
    // contained -> 1 without formatting either side.
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_UNDEFINED_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // Empty haystack with definitely-non-empty needle -> 0 without formatting
    // the needle float. Heap-empty needle (len 0) still counts as empty -> 1.
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_UNDEFINED_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    // needle == TRUE/FALSE -> non-empty -> 0
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_TRUE_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_FALSE_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // needle == NAN -> "NaN" non-empty -> 0
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_NAN_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // number (non-tag-space) -> stringifies non-empty -> 0
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, 48);
    try eI64ShrU(alloc, &body);
    try eI32WrapI64(alloc, &body);
    try eI32Const(alloc, &body, 0xFFF8);
    try eI32And(alloc, &body);
    try eI32Const(alloc, &body, TOP_TAG_SPACE);
    try eI32Ne(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // heap string: len 0 -> empty needle -> 1, else -> 0
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, 48);
    try eI64ShrU(alloc, &body);
    try eI32WrapI64(alloc, &body);
    try eI32Const(alloc, &body, 0x7FF9);
    try eI32Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 1);
    try eI32WrapI64(alloc, &body);
    try eI32Load(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);

    try eLocalGet(alloc, &body, 0);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalSet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 1);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalSet(alloc, &body, 3);
    // Empty needle -> 1. (Empty haystack with non-empty needle -> 0.)
    try eLocalGet(alloc, &body, 3);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 2);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);

    try eLocalGet(alloc, &body, 2);
    try eI32WrapI64(alloc, &body);
    try eLocalSet(alloc, &body, 4);
    try eLocalGet(alloc, &body, 4);
    try eCall(alloc, &body, flatten_idx);
    try eLocalTee(alloc, &body, 4);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 6);
    try eLocalGet(alloc, &body, 4);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 3);
    try eI32WrapI64(alloc, &body);
    try eLocalSet(alloc, &body, 5);
    try eLocalGet(alloc, &body, 5);
    try eCall(alloc, &body, flatten_idx);
    try eLocalTee(alloc, &body, 5);
    try eI32Load(alloc, &body, 0);
    try eLocalSet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 5);
    try eI32Load(alloc, &body, 4);
    try eLocalSet(alloc, &body, 9);
    // Needle longer than haystack -> 0.
    try eLocalGet(alloc, &body, 7);
    try eLocalGet(alloc, &body, 6);
    try eI32GtU(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    // Latin-1 fast path (general-purpose, not benchmark-specific): when both
    // flattened strings are Latin-1, scan bytes directly with a first-character
    // pre-filter, folding ASCII A-Z. Mirrors the approach in
    // `../xyo-cpp/src/core/string_util.cpp` (`findCaseInsensitive`).
    // Optimized: `hayData`/`needleData` are hoisted; `needleLen == 1` uses a
    // dedicated tight scan; for longer needles the outer scan compares the raw
    // byte (`| 0x20` when `firstChar` is `a-z`) before the folded inner loop,
    // and the inner loop reuses a hoisted `hayData + i` base.
    try eLocalGet(alloc, &body, 8);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eLocalGet(alloc, &body, 9);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    // hayData = ph + 16; needleData = pn + 16 (hoisted).
    try eLocalGet(alloc, &body, 4);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 16);
    try eLocalGet(alloc, &body, 5);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 17);
    // firstChar = fold(needleData[0]).
    try eLocalGet(alloc, &body, 17);
    try eI32Load8U(alloc, &body, 0);
    try emitContainsFoldByte(alloc, &body, 18);
    try eLocalSet(alloc, &body, 18);
    // Dedicated needleLen == 1 tight scan.
    try eLocalGet(alloc, &body, 7);
    try eI32Const(alloc, &body, 1);
    try eI32Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try emitContainsFirstIsLower(alloc, &body);
    try eIf(alloc, &body, VOID);
    try emitContainsNeedleLen1(alloc, &body, true);
    try eElse(alloc, &body);
    try emitContainsNeedleLen1(alloc, &body, false);
    try eEnd(alloc, &body);
    try eElse(alloc, &body);
    try emitContainsFirstIsLower(alloc, &body);
    try eIf(alloc, &body, VOID);
    try emitContainsOuter(alloc, &body, true);
    try eElse(alloc, &body);
    try emitContainsOuter(alloc, &body, false);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);

    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 10);
    try eBlock(alloc, &body, VOID);
    try eLoop(alloc, &body, VOID);
    // i > hl - nl -> done (hl >= nl here, so no wraparound).
    try eLocalGet(alloc, &body, 10);
    try eLocalGet(alloc, &body, 6);
    try eLocalGet(alloc, &body, 7);
    try eI32Sub(alloc, &body);
    try eI32GtU(alloc, &body);
    try eBrIf(alloc, &body, 1);
    try eI32Const(alloc, &body, 1);
    try eLocalSet(alloc, &body, 14);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 11);
    try eBlock(alloc, &body, VOID);
    try eLoop(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 11);
    try eLocalGet(alloc, &body, 7);
    try eI32GeU(alloc, &body);
    try eBrIf(alloc, &body, 1);
    try eLocalGet(alloc, &body, 10);
    try eLocalGet(alloc, &body, 11);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 15);
    try emitLoadFolded(alloc, &body, 12, 4, 8, 15);
    try emitLoadFolded(alloc, &body, 13, 5, 9, 11);
    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 13);
    try eI32Ne(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 14);
    // NOTE: the enclosing `if` is itself a branch label, so exiting the
    // inner loop from here is depth 2, not 1.
    try eBr(alloc, &body, 2);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 11);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 11);
    try eBr(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 14);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 10);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 10);
    try eBr(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eI32Const(alloc, &body, 0);

    const locals = [_]u8{ I64, I64, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32 };
    return builder.addFunction("$strContains", &.{ I64, I64 }, &.{I32}, &locals, body.items, null);
}

/// `$valCompare` helpers. Stack result: i32 predicate fragments.
fn emitIsHeapString(alloc: Allocator, b: *Body, param: u32) !void {
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, 48);
    try eI64ShrU(alloc, b);
    try eI32WrapI64(alloc, b);
    try eI32Const(alloc, b, 0x7FF9);
    try eI32Eq(alloc, b);
}

fn emitIsNumberValue(alloc: Allocator, b: *Body, param: u32) !void {
    // ((v >> 48) & 0xFFF8) != 0x7FF8
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, 48);
    try eI64ShrU(alloc, b);
    try eI32WrapI64(alloc, b);
    try eI32Const(alloc, b, 0xFFF8);
    try eI32And(alloc, b);
    try eI32Const(alloc, b, TOP_TAG_SPACE);
    try eI32Ne(alloc, b);
    // || v == VAL_NAN
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, VAL_NAN_I64);
    try eI64Eq(alloc, b);
    try eI32Or(alloc, b);
}

fn emitLoadNumCache(alloc: Allocator, b: *Body, p_local: u32, f_local: u32, flags_local: u32, parse_idx: u32) !void {
    // if ((flags & NUM_CACHED) == 0) f = parse(ptr) else f = f64.load(ptr+8)
    try eLocalGet(alloc, b, flags_local);
    try eI32Const(alloc, b, FLAG_NUM_CACHED);
    try eI32And(alloc, b);
    try eI32Eqz(alloc, b);
    try eIf(alloc, b, VOID);
    try eLocalGet(alloc, b, p_local);
    try eCall(alloc, b, parse_idx);
    try eLocalSet(alloc, b, f_local);
    try eElse(alloc, b);
    try eLocalGet(alloc, b, p_local);
    try eF64Load(alloc, b, 8);
    try eLocalSet(alloc, b, f_local);
    try eEnd(alloc, b);
    // reload flags (parse updates them) and test numState == NUM (1)
    try eLocalGet(alloc, b, p_local);
    try eI32Load(alloc, b, 4);
    try eLocalSet(alloc, b, flags_local);
    try eLocalGet(alloc, b, flags_local);
    try eI32Const(alloc, b, NUM_STATE_MASK);
    try eI32And(alloc, b);
    try eI32Const(alloc, b, NUM_STATE_SHIFT);
    try eI32ShrU(alloc, b);
    try eI32Const(alloc, b, NUM_STATE_NUMBER);
    try eI32Eq(alloc, b);
}

fn emitClassify(alloc: Allocator, b: *Body, param: u32, f_local: u32, num_local: u32, p_local: u32, len_local: u32, flags_local: u32, flatten_idx: u32, parse_idx: u32) !void {
    // VAL_FALSE -> 0
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, VAL_FALSE_I64);
    try eI64Eq(alloc, b);
    try eIf(alloc, b, VOID);
    try eF64Const(alloc, b, 0);
    try eLocalSet(alloc, b, f_local);
    try eI32Const(alloc, b, 1);
    try eLocalSet(alloc, b, num_local);
    try eElse(alloc, b);
    // VAL_TRUE -> 1
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, VAL_TRUE_I64);
    try eI64Eq(alloc, b);
    try eIf(alloc, b, VOID);
    try eF64Const(alloc, b, 1);
    try eLocalSet(alloc, b, f_local);
    try eI32Const(alloc, b, 1);
    try eLocalSet(alloc, b, num_local);
    try eElse(alloc, b);
    // VAL_EMPTY_STR -> non-numeric
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, b);
    try eIf(alloc, b, VOID);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, num_local);
    try eElse(alloc, b);
    // VAL_UNDEFINED -> non-numeric
    try eLocalGet(alloc, b, param);
    try eI64Const(alloc, b, VAL_UNDEFINED_I64);
    try eI64Eq(alloc, b);
    try eIf(alloc, b, VOID);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, num_local);
    try eElse(alloc, b);
    // heap string?
    try emitIsHeapString(alloc, b, param);
    try eIf(alloc, b, VOID);
    try eLocalGet(alloc, b, param);
    try eI32WrapI64(alloc, b);
    try eCall(alloc, b, flatten_idx);
    try eLocalTee(alloc, b, p_local);
    try eI32Load(alloc, b, 0);
    try eLocalSet(alloc, b, len_local);
    try eLocalGet(alloc, b, p_local);
    try eI32Load(alloc, b, 4);
    try eLocalSet(alloc, b, flags_local);
    try emitLoadNumCache(alloc, b, p_local, f_local, flags_local, parse_idx);
    try eLocalSet(alloc, b, num_local);
    try eElse(alloc, b);
    // number?
    try emitIsNumberValue(alloc, b, param);
    try eIf(alloc, b, VOID);
    try eLocalGet(alloc, b, param);
    try eF64ReinterpretI64(alloc, b);
    try eLocalTee(alloc, b, f_local);
    try eLocalGet(alloc, b, f_local);
    try eF64Ne(alloc, b);
    try eI32Eqz(alloc, b);
    try eLocalSet(alloc, b, num_local);
    try eElse(alloc, b);
    // color / unknown tags -> non-numeric (lexical)
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, num_local);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
    try eEnd(alloc, b);
}

fn emitLoadHeader(alloc: Allocator, b: *Body, s_local: u32, p_local: u32, len_local: u32, flags_local: u32, flatten_idx: u32) !void {
    try eLocalGet(alloc, b, s_local);
    try eI64Const(alloc, b, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, b);
    try eIf(alloc, b, VOID);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, len_local);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, flags_local);
    try eI32Const(alloc, b, 0);
    try eLocalSet(alloc, b, p_local);
    try eElse(alloc, b);
    try eLocalGet(alloc, b, s_local);
    try eI32WrapI64(alloc, b);
    try eCall(alloc, b, flatten_idx);
    try eLocalTee(alloc, b, p_local);
    try eI32Load(alloc, b, 0);
    try eLocalSet(alloc, b, len_local);
    try eLocalGet(alloc, b, p_local);
    try eI32Load(alloc, b, 4);
    try eLocalSet(alloc, b, flags_local);
    try eEnd(alloc, b);
}

/// `$valCompare(a: i64, b: i64) -> i32`. params: a=0, b=1.
/// locals: sa=2, sb=3 (i64); fa=4, fb=5 (f64); pa=6, pb=7, la=8, lb=9,
/// flaga=10, flagb=11, i=12, ca=13, cb=14, min=15, aNum=16, bNum=17 (i32).
fn emitValCompare(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs, flatten_idx: u32) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    try emitClassify(alloc, &body, 0, 4, 16, 6, 8, 10, flatten_idx, core.parse_str_to_num);
    try emitClassify(alloc, &body, 1, 5, 17, 7, 9, 11, flatten_idx, core.parse_str_to_num);
    try eLocalGet(alloc, &body, 16);
    try eLocalGet(alloc, &body, 17);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, I32);
    // Both numeric: equal (covers -0 == +0 and equal infinities) -> 0.
    try eLocalGet(alloc, &body, 4);
    try eLocalGet(alloc, &body, 5);
    try eF64Eq(alloc, &body);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 4);
    try eLocalGet(alloc, &body, 5);
    try eF64Lt(alloc, &body);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, -1);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 1);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eElse(alloc, &body);
    // Fast path: empty-string (or undefined, which stringifies to "") vs
    // definitely-non-empty stringified value. Avoids $valToString (and the
    // $formatF64 host call for floats) when the result is determined by
    // emptiness alone: "" < any non-empty string, and "" == "".
    // if (a == EMPTY || a == UNDEF) {
    //   if (b == EMPTY || b == UNDEF) return 0;
    //   if (bNum) return -1;
    //   if (b == NAN) return -1;
    //   if (isHeapString(b)) return len(b) ? -1 : 0;
    // }
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_UNDEFINED_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_UNDEFINED_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 17);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, -1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_NAN_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, -1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try emitIsHeapString(alloc, &body, 1);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 1);
    try eI32WrapI64(alloc, &body);
    try eI32Load(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, -1);
    try eReturn(alloc, &body);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    // Symmetric: if (b == EMPTY || b == UNDEF) {
    //   if (aNum) return 1;
    //   if (a == NAN) return 1;
    //   if (isHeapString(a)) return len(a) ? 1 : 0;
    //   (both-empty already returned above)
    // }
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_EMPTY_STR_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_UNDEFINED_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 16);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_NAN_I64);
    try eI64Eq(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try emitIsHeapString(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 0);
    try eI32WrapI64(alloc, &body);
    try eI32Load(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 0);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    // Fast path: finite f64 number vs heap/bool/NAN string starting with an
    // ASCII letter. Finite floats stringify to '-' or a digit (both < 'a'),
    // so they are always smaller than a letter-leading string. Avoids
    // $valToString / $formatF64 host calls for cases like `distest < "infinity"`.
    // a finite float vs b letter-string -> -1.
    try emitIsNumberValue(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 4);
    try eF64Abs(alloc, &body);
    try eF64Const(alloc, &body, std.math.inf(f64));
    try eF64Lt(alloc, &body);
    try eIf(alloc, &body, VOID);
    // b == TRUE/FALSE/NAN -> "true"/"false"/"NaN" start with a letter -> -1.
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_TRUE_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_FALSE_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eI64Const(alloc, &body, VAL_NAN_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, -1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try emitIsHeapString(alloc, &body, 1);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 7);
    try eI32Load(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    // len > 0: load first unit of b, fold A-Z, test a-z.
    try eLocalGet(alloc, &body, 11);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, I32);
    try eLocalGet(alloc, &body, 7);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eI32Load8U(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 7);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eI32Load16U(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eLocalSet(alloc, &body, 13);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 0x41);
    try eI32GeU(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 0x5B);
    try eI32LtU(alloc, &body);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 32);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 13);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 97);
    try eI32GeU(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 122);
    try eI32LeU(alloc, &body);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, -1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eElse(alloc, &body);
    // b heap-empty -> a non-empty > b empty -> 1.
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    // Symmetric: b finite float vs a letter-string -> 1.
    try emitIsNumberValue(alloc, &body, 1);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 5);
    try eF64Abs(alloc, &body);
    try eF64Const(alloc, &body, std.math.inf(f64));
    try eF64Lt(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_TRUE_I64);
    try eI64Eq(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_FALSE_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eI64Const(alloc, &body, VAL_NAN_I64);
    try eI64Eq(alloc, &body);
    try eI32Or(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try emitIsHeapString(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 6);
    try eI32Load(alloc, &body, 0);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 10);
    try eI32Const(alloc, &body, FLAG_LATIN1);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, I32);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eI32Load8U(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 6);
    try eI32Const(alloc, &body, WSTR_HEADER_SIZE);
    try eI32Add(alloc, &body);
    try eI32Load16U(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eLocalSet(alloc, &body, 13);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 0x41);
    try eI32GeU(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 0x5B);
    try eI32LtU(alloc, &body);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 32);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 13);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 97);
    try eI32GeU(alloc, &body);
    try eLocalGet(alloc, &body, 13);
    try eI32Const(alloc, &body, 122);
    try eI32LeU(alloc, &body);
    try eI32And(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eI32Const(alloc, &body, 1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eElse(alloc, &body);
    // a heap-empty -> a empty < b non-empty -> -1.
    try eI32Const(alloc, &body, -1);
    try eReturn(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    // String path: case-insensitive lexicographic comparison.
    try eLocalGet(alloc, &body, 0);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalSet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 1);
    try eCall(alloc, &body, core.val_to_string);
    try eLocalSet(alloc, &body, 3);
    try emitLoadHeader(alloc, &body, 2, 6, 8, 10, flatten_idx);
    try emitLoadHeader(alloc, &body, 3, 7, 9, 11, flatten_idx);
    // min = la < lb ? la : lb.
    try eLocalGet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 9);
    try eLocalGet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 9);
    try eI32LtU(alloc, &body);
    try eSelect(alloc, &body);
    try eLocalSet(alloc, &body, 15);
    try eI32Const(alloc, &body, 0);
    try eLocalSet(alloc, &body, 12);
    try eBlock(alloc, &body, I32);
    try eBlock(alloc, &body, VOID);
    try eLoop(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 12);
    try eLocalGet(alloc, &body, 15);
    try eI32GeU(alloc, &body);
    try eBrIf(alloc, &body, 1);
    try emitLoadFolded(alloc, &body, 13, 6, 10, 12);
    try emitLoadFolded(alloc, &body, 14, 7, 11, 12);
    try eLocalGet(alloc, &body, 13);
    try eLocalGet(alloc, &body, 14);
    try eI32Ne(alloc, &body);
    try eIf(alloc, &body, VOID);
    try eLocalGet(alloc, &body, 13);
    try eLocalGet(alloc, &body, 14);
    try eI32LtU(alloc, &body);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, -1);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 1);
    try eEnd(alloc, &body);
    // NOTE: the enclosing `if` is itself a branch label, so reaching the
    // result block from here is depth 3, not 2.
    try eBr(alloc, &body, 3);
    try eEnd(alloc, &body);
    try eLocalGet(alloc, &body, 12);
    try eI32Const(alloc, &body, 1);
    try eI32Add(alloc, &body);
    try eLocalSet(alloc, &body, 12);
    try eBr(alloc, &body, 0);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    // All shared units equal: shorter string is smaller.
    try eLocalGet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 9);
    try eI32Eq(alloc, &body);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 8);
    try eLocalGet(alloc, &body, 9);
    try eI32LtU(alloc, &body);
    try eIf(alloc, &body, I32);
    try eI32Const(alloc, &body, -1);
    try eElse(alloc, &body);
    try eI32Const(alloc, &body, 1);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);

    const locals = [_]u8{ I64, I64, F64, F64, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32, I32 };
    return builder.addFunction("$valCompare", &.{ I64, I64 }, &.{I32}, &locals, body.items, null);
}

/// `$scratchMod(a: f64, b: f64) -> f64`: `a - floor(a / b) * b`, NaN when
/// `b == 0` or either operand is NaN. params: a=0, b=1 (f64).
fn emitScratchMod(alloc: Allocator, builder: *enc.WasmModuleBuilder) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    // NaN guard: `if (cond) { NaN } else { inner } end` (result f64).
    try eLocalGet(alloc, &body, 1);
    try eF64Const(alloc, &body, 0);
    try eF64Eq(alloc, &body);
    try eIf(alloc, &body, F64);
    try eF64Const(alloc, &body, std.math.nan(f64));
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eLocalGet(alloc, &body, 0);
    try eF64Ne(alloc, &body);
    try eIf(alloc, &body, F64);
    try eF64Const(alloc, &body, std.math.nan(f64));
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eLocalGet(alloc, &body, 1);
    try eF64Ne(alloc, &body);
    try eIf(alloc, &body, F64);
    try eF64Const(alloc, &body, std.math.nan(f64));
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eLocalGet(alloc, &body, 0);
    try eLocalGet(alloc, &body, 1);
    try eF64Div(alloc, &body);
    try eF64Floor(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eF64Mul(alloc, &body);
    try eF64Sub(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);

    return builder.addFunction("$scratchMod", &.{ F64, F64 }, &.{F64}, &.{}, body.items, null);
}

/// `$scratchRound(x: f64) -> f64`: JS `Math.round` semantics — half rounds
/// up, `Math.round(-0.5)` is `-0`, `|x| >= 2^52` passes through.
/// param: x=0 (f64). locals: t=1, frac=2 (f64).
fn emitScratchRound(alloc: Allocator, builder: *enc.WasmModuleBuilder) !u32 {
    var body: Body = .empty;
    defer body.deinit(alloc);

    // NaN -> NaN.
    try eLocalGet(alloc, &body, 0);
    try eLocalGet(alloc, &body, 0);
    try eF64Ne(alloc, &body);
    try eIf(alloc, &body, F64);
    try eLocalGet(alloc, &body, 0);
    try eElse(alloc, &body);
    // |x| >= 2^52 -> x (also covers infinities).
    try eLocalGet(alloc, &body, 0);
    try eF64Const(alloc, &body, 4503599627370496);
    try eF64Ge(alloc, &body);
    try eIf(alloc, &body, F64);
    try eLocalGet(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eF64Const(alloc, &body, -4503599627370496);
    try eF64Le(alloc, &body);
    try eIf(alloc, &body, F64);
    try eLocalGet(alloc, &body, 0);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 0);
    try eF64Trunc(alloc, &body);
    try eLocalSet(alloc, &body, 1);
    try eLocalGet(alloc, &body, 0);
    try eLocalGet(alloc, &body, 1);
    try eF64Sub(alloc, &body);
    try eLocalSet(alloc, &body, 2);
    try eLocalGet(alloc, &body, 0);
    try eF64Const(alloc, &body, 0);
    try eF64Gt(alloc, &body);
    try eIf(alloc, &body, F64);
    try eLocalGet(alloc, &body, 2);
    try eF64Const(alloc, &body, 0.5);
    try eF64Ge(alloc, &body);
    try eIf(alloc, &body, F64);
    try eLocalGet(alloc, &body, 1);
    try eF64Const(alloc, &body, 1);
    try eF64Add(alloc, &body);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eEnd(alloc, &body);
    try eElse(alloc, &body);
    // x <= 0 (includes -0, which falls through to trunc == -0).
    try eLocalGet(alloc, &body, 2);
    try eF64Const(alloc, &body, -0.5);
    try eF64Lt(alloc, &body);
    try eIf(alloc, &body, F64);
    try eLocalGet(alloc, &body, 1);
    try eF64Const(alloc, &body, 1);
    try eF64Sub(alloc, &body);
    try eElse(alloc, &body);
    try eLocalGet(alloc, &body, 1);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);
    try eEnd(alloc, &body);

    return builder.addFunction("$scratchRound", &.{F64}, &.{F64}, &.{ F64, F64 }, body.items, null);
}

/// Emits all eight runtime operations into `builder`, wiring them to the core
/// helpers in `core`. Returns the function index of each emitted function.
/// Every emitted function is exported under its `$`-prefixed name.
pub fn emitRuntimeOps(alloc: Allocator, builder: *enc.WasmModuleBuilder, core: RuntimeCoreRefs, opts: RuntimeOpsOptions) !RuntimeOpsRefs {
    const flatten_idx = try emitStrFlatten(alloc, builder, core);
    const str_concat = try emitStrConcat(alloc, builder, core, flatten_idx);
    const str_length = try emitStrLength(alloc, builder, core);
    const str_letter_of = try emitStrLetterOf(alloc, builder, core, opts, flatten_idx);
    const str_contains = try emitStrContains(alloc, builder, core, flatten_idx);
    const val_compare = try emitValCompare(alloc, builder, core, flatten_idx);
    const scratch_mod = try emitScratchMod(alloc, builder);
    const scratch_round = try emitScratchRound(alloc, builder);
    return .{
        .strFlatten = flatten_idx,
        .strConcat = str_concat,
        .strLength = str_length,
        .strLetterOf = str_letter_of,
        .strContains = str_contains,
        .valCompare = val_compare,
        .scratchMod = scratch_mod,
        .scratchRound = scratch_round,
    };
}
