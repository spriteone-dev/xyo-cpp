//! SB3 -> WebAssembly AOT compiler (Zig 0.16 port of
//! `packages/wasm/src/compiler/codegen.ts`).
//!
//! `compileSb3` turns a Scratch 3 project (`.sb3` zip bytes or raw
//! `project.json` bytes) into a self-contained WASM module plus the metadata
//! the host runtime needs (`CompiledProject`: script exports, procedure
//! table, constant table, unified NaN-boxed memory layout).
//!
//! Architecture (mirrors the TypeScript original):
//!  * every script is first flattened into a list of continuation nodes
//!    (`Node`); `emitFunction` lowers those nodes to a PC-dispatch state
//!    machine (`br_table` over nested blocks) with frame slots in linear
//!    memory. `wait`/`glide`/`broadcast_and_wait`/`ask_and_wait`/
//!    `play_until_done` become poll nodes that save the PC and return a
//!    status code (1 = blocking yield, 3 = cooperative script yield,
//!    4 = cooperative procedure yield, 5 = broadcast-and-wait, 2 = stop,
//!    0 = done). Non-warp loops yield cooperatively at every tail edge.
//!  * warp procedures (and other direct-eligible procedures, see
//!    `analyzeDirectEligibility`) are additionally emitted as frameless
//!    native functions (`emitDirectFunction`/`emitDirectChain`): structured
//!    WASM `block`/`loop`/`br_if`, f64 register promotion for provably
//!    numeric variables, a `warpTick` watchdog on the outermost loop (and
//!    on any unbounded loop; statically bounded inner loops skip it), and
//!    zero-cost inlining of small non-recursive callees. Call sites pick
//!    direct vs. frame form exactly like the TS `emitCall`. There is no
//!    static trip-count cliff: eligibility never depends on a nested
//!    repeat-product estimate.
//!  * eligible warp procedures are first offered to the xyo-mir pipeline:
//!    `xyo_mir` optimizes the SB3 bytes and `mir_lower.tryLowerMirDirectProcedure`
//!    lowers the resulting MIR SSA to native WASM (`tryLowerMirDirectProcedure`
//!    adapter below). Eligible top-level scripts take the same path via
//!    `mir_lower.tryLowerScript` (frameless wrapper returning done).
//!    Any mismatch/failure falls back cleanly to the direct emitter for
//!    procedures and the frame emitter for scripts. Pure-compute
//!    scripts/procedures that are not MIR-lowered still run through
//!    the direct emitter, which is the same zero-frame lowering.
//!  * Lists/vars proven numeric project-wide (`isProjectNumericOnlyList`,
//!    greatest fixed point over initial values and every write, through
//!    numeric vars and numeric lists) emit direct `f64.load` item reads
//!    and store numeric bits on every write -- no tag checks, no string
//!    handles in numeric storage.
//!
//! Host ABI: the module imports the `env.*` host functions listed in
//! `HOST_IMPORTS` (handle-based Scratch semantics), exports `memory` and one
//! `script_<i>` function per script/procedure, and contains the unified
//! runtime core/ops/lists (25 functions, emitted by the sibling
//! `runtime_core.zig`/`runtime_ops.zig`/`runtime_lists.zig` modules when
//! present, otherwise by the compact internal fallbacks at the bottom of
//! this file - the fallbacks keep the exact same signatures/layout but stub
//! the string parsing helpers, so prefer the sibling modules).
//!
//! Sibling module expectations (all optional - this file compiles and runs
//! without any of them via the fallbacks; the adapters accept both the
//! current sibling shapes and the TS-mirrored 2-argument shapes):
//!  * `../wasm/encoder.zig` - `WasmModuleBuilder` with TS-mirrored methods
//!    `addImportFunc(module,name,params,results)`, `addMemory(min,?max,?export)`,
//!    `addGlobal(type,mutable,init,?export)`, `addDataSegment(offset,bytes)`,
//!    `addFunction(?name,params,results,locals,body,?export)`, `build()`.
//!  * `../wasm/runtime_core.zig` -
//!    `emitRuntimeCore(allocator, builder, opts) -> RuntimeCore` (snake_case
//!    index fields `alloc`, `str_flatten`, `num_canonical`, ...).
//!  * `../wasm/runtime_ops.zig` -
//!    `emitRuntimeOps(alloc, builder, coreRefs, opts)` with camelCase
//!    `strFlatten`/`strConcat`/`strLength`/`strLetterOf`/`strContains`/
//!    `valCompare`/`scratchMod`/`scratchRound`.
//!  * `../wasm/runtime_lists.zig` - `emit_runtime_lists(builder, refs)`
//!    (snake_case) with `list_clear`/`list_length`/`list_add`/... indices.
//!  * `mir_lower.zig` (this directory) -
//!    `tryLowerMirDirectProcedure(allocator, *const mir.Module, *const MirLowerContext)`
//!    returning `!?{locals, body}`; the adapter supplies stage-var/list
//!    bindings plus ctx-pointer resolvers, and falls back to direct mode
//!    on any mismatch. The older TS-shaped `(module, ctx)` form (with a
//!    JSON-schema `MirModule`) is also accepted.
//!  * the `xyo_mir` build module - `optimizeSb3Json(alloc, bytes)` for the
//!    JSON path, plus `sb3_parser.parseSb3Bytes` + `lower_sb3.lowerProject`
//!    + `opt.optimizeModule` for the direct `mir.Module` path.
//!
//! Pure Zig + `std` only; no OS calls, usable from `wasm32-freestanding`.

const std = @import("std");
const mir_lower = @import("mir_lower.zig");
const xyo_mir = @import("xyo_mir");
const encoder_mod = @import("../wasm/encoder.zig");
const runtime_core_mod = @import("../wasm/runtime_core.zig");
const runtime_ops_mod = @import("../wasm/runtime_ops.zig");
const runtime_lists_mod = @import("../wasm/runtime_lists.zig");

const Allocator = std.mem.Allocator;
const ArrayList = std.ArrayList;
const StringHashMap = std.StringHashMap;
const JsonValue = std.json.Value;

// ---------------------------------------------------------------------------
// WASM value types (byte values, mirroring encoder.ts `ValType`).
// ---------------------------------------------------------------------------

pub const ValType = u8;
pub const vt_void: ValType = 0x40;
pub const vt_i32: ValType = 0x7f;
pub const vt_i64: ValType = 0x7e;
pub const vt_f32: ValType = 0x7d;
pub const vt_f64: ValType = 0x7c;

// ---------------------------------------------------------------------------
// NaN-boxed Value ABI (mirrors ../wasm/value-abi.ts).
// ---------------------------------------------------------------------------

pub const TAG_STR: i64 = @bitCast(@as(u64, 0x7ff9_0000_0000_0000));
pub const TAG_COLOR: i64 = @bitCast(@as(u64, 0x7ffa_0000_0000_0000));
pub const VAL_NAN: i64 = @bitCast(@as(u64, 0x7ff8_0000_0000_0000));
pub const VAL_FALSE: i64 = @bitCast(@as(u64, 0x7ff8_0000_0000_0001));
pub const VAL_TRUE: i64 = @bitCast(@as(u64, 0x7ff8_0000_0000_0002));
pub const VAL_EMPTY_STR: i64 = @bitCast(@as(u64, 0x7ff8_0000_0000_0003));
pub const VAL_UNDEFINED: i64 = @bitCast(@as(u64, 0x7ff8_0000_0000_0004));
pub const PTR_MASK: u64 = 0xffff_ffff;
pub const COLOR_MASK: u64 = 0xff_ffff;

pub const WSTR_HEADER_BYTES: usize = 16;
pub const WSTR_ALIGN: usize = 8;
pub const WSTR_FLAG_LATIN1: u32 = 0x1;
pub const WSTR_FLAG_NUM_CACHED: u32 = 0x2;
pub const WSTR_NUM_STATE_SHIFT: u5 = 2;
pub const WSTR_FLAG_CONS: u32 = 1 << 4;
pub const WSTR_CONS_BYTES: usize = 32;
pub const WSTR_OFF_LEFT: usize = 16;
pub const WSTR_OFF_RIGHT: usize = 20;
pub const WSTR_OFF_FLAT: usize = 24;
pub const WSTR_NUM_UNCACHED: u32 = 0;
pub const WSTR_NUM_NUMBER: u32 = 1;
pub const WSTR_NUM_NAN: u32 = 2;
pub const WSTR_NUM_WHITESPACE_ZERO: u32 = 3;
pub const SMALL_INT_MIN: i32 = -128;
pub const SMALL_INT_MAX: i32 = 1023;
pub const SMALL_INT_COUNT: usize = @intCast(SMALL_INT_MAX - SMALL_INT_MIN + 1);
pub const SMALL_INT_WSTR_FLAGS: u32 = WSTR_FLAG_LATIN1 | WSTR_FLAG_NUM_CACHED | (WSTR_NUM_NUMBER << WSTR_NUM_STATE_SHIFT);

pub fn alignUp8(value: usize) usize {
    return (value + 7) & ~@as(usize, 7);
}

pub fn encodeNumberValue(value: f64) i64 {
    if (std.math.isNan(value)) return VAL_NAN;
    return @bitCast(@as(u64, @bitCast(value)));
}

pub fn encodeBoolValue(value: bool) i64 {
    return if (value) VAL_TRUE else VAL_FALSE;
}

pub fn encodeStrPtrValue(ptr: u32) i64 {
    return @bitCast(TAG_STR_BITS | (@as(u64, ptr) & PTR_MASK));
}
const TAG_STR_BITS: u64 = 0x7ff9_0000_0000_0000;

pub fn encodeColorValue(r: u32, g: u32, b: u32) i64 {
    return @bitCast(@as(u64, 0x7ffa_0000_0000_0000) | ((@as(u64, r) & 0xff) << 16) | ((@as(u64, g) & 0xff) << 8) | (@as(u64, b) & 0xff));
}

pub fn isNumberValue(bits: i64) bool {
    const b: u64 = @bitCast(bits);
    if (b == @as(u64, @bitCast(VAL_NAN))) return true;
    return ((b >> 48) & 0xfff8) != 0x7ff8;
}

pub fn isStringValue(bits: i64) bool {
    const b: u64 = @bitCast(bits);
    return (b >> 48) == 0x7ff9 or bits == VAL_EMPTY_STR;
}

pub fn isBoolValue(bits: i64) bool {
    return bits == VAL_FALSE or bits == VAL_TRUE;
}

pub fn isColorValue(bits: i64) bool {
    const b: u64 = @bitCast(bits);
    return (b >> 48) == 0x7ffa;
}

pub fn decodeNumberValue(bits: i64) f64 {
    return @bitCast(@as(u64, @bitCast(bits)));
}

pub fn decodeStrPtr(bits: i64) u32 {
    const b: u64 = @bitCast(bits);
    return @intCast(b & PTR_MASK);
}

// ---------------------------------------------------------------------------
// Host imports (mirrors HOST_IMPORTS in codegen.ts - order is ABI).
// ---------------------------------------------------------------------------

pub const HostImportDef = struct {
    name: []const u8,
    params: []const ValType,
    results: []const ValType,
};

const I = vt_i32;
const F = vt_f64;
const L = vt_i64;

pub const HOST_IMPORTS = [_]HostImportDef{
    .{ .name = "constValue", .params = &.{I}, .results = &.{I} },
    .{ .name = "numValue", .params = &.{F}, .results = &.{I} },
    .{ .name = "boolValue", .params = &.{I}, .results = &.{I} },
    .{ .name = "valNumber", .params = &.{I}, .results = &.{F} },
    .{ .name = "valBool", .params = &.{I}, .results = &.{I} },
    .{ .name = "toStringHandle", .params = &.{I}, .results = &.{I} },
    .{ .name = "arithOp", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "cmpOp", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "boolOp", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "boolNot", .params = &.{I}, .results = &.{I} },
    .{ .name = "cmpOpI", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "boolOpI", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "boolNotI", .params = &.{I}, .results = &.{I} },
    .{ .name = "randomRange", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "modOp", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "roundOp", .params = &.{I}, .results = &.{I} },
    .{ .name = "mathOp1", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "mathOp2", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "modF", .params = &.{ F, F }, .results = &.{F} },
    .{ .name = "roundF", .params = &.{F}, .results = &.{F} },
    .{ .name = "mathOp1F", .params = &.{ I, F }, .results = &.{F} },
    .{ .name = "mathOp2F", .params = &.{ I, F, F }, .results = &.{F} },
    .{ .name = "randomRangeF", .params = &.{ F, F }, .results = &.{F} },
    .{ .name = "concat", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "letterOf", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "lengthOf", .params = &.{I}, .results = &.{I} },
    .{ .name = "stringContains", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "frameNew", .params = &.{I}, .results = &.{I} },
    .{ .name = "slotGet", .params = &.{ I, I }, .results = &.{F} },
    .{ .name = "slotSet", .params = &.{ I, I, F }, .results = &.{} },
    .{ .name = "nowMs", .params = &.{}, .results = &.{F} },
    .{ .name = "warpTick", .params = &.{I}, .results = &.{} },
    .{ .name = "threadCount", .params = &.{}, .results = &.{I} },
    .{ .name = "xPos", .params = &.{}, .results = &.{F} },
    .{ .name = "yPos", .params = &.{}, .results = &.{F} },
    .{ .name = "getDirection", .params = &.{}, .results = &.{F} },
    .{ .name = "getSizeF", .params = &.{}, .results = &.{F} },
    .{ .name = "setXPosH", .params = &.{I}, .results = &.{} },
    .{ .name = "setYPosH", .params = &.{I}, .results = &.{} },
    .{ .name = "changeXByH", .params = &.{I}, .results = &.{} },
    .{ .name = "changeYByH", .params = &.{I}, .results = &.{} },
    .{ .name = "changeXByF", .params = &.{F}, .results = &.{} },
    .{ .name = "changeYByF", .params = &.{F}, .results = &.{} },
    .{ .name = "moveStepsH", .params = &.{I}, .results = &.{} },
    .{ .name = "turnRightH", .params = &.{I}, .results = &.{} },
    .{ .name = "turnLeftH", .params = &.{I}, .results = &.{} },
    .{ .name = "gotoXYH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "gotoMenuH", .params = &.{I}, .results = &.{} },
    .{ .name = "pointTowardsH", .params = &.{I}, .results = &.{} },
    .{ .name = "pointInDirectionH", .params = &.{I}, .results = &.{} },
    .{ .name = "setDirectionH", .params = &.{I}, .results = &.{} },
    .{ .name = "bounceEdge", .params = &.{}, .results = &.{} },
    .{ .name = "setRotationStyleH", .params = &.{I}, .results = &.{} },
    .{ .name = "setSizeH", .params = &.{I}, .results = &.{} },
    .{ .name = "changeSizeByH", .params = &.{I}, .results = &.{} },
    .{ .name = "costumeNumberName", .params = &.{I}, .results = &.{I} },
    .{ .name = "backdropNumberName", .params = &.{I}, .results = &.{I} },
    .{ .name = "setCostumeH", .params = &.{I}, .results = &.{} },
    .{ .name = "nextCostume", .params = &.{}, .results = &.{} },
    .{ .name = "setBackdropH", .params = &.{I}, .results = &.{} },
    .{ .name = "nextBackdrop", .params = &.{}, .results = &.{} },
    .{ .name = "getEffectF", .params = &.{I}, .results = &.{F} },
    .{ .name = "setEffectH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "changeEffectH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "clearEffects", .params = &.{}, .results = &.{} },
    .{ .name = "setVisibleI", .params = &.{I}, .results = &.{} },
    .{ .name = "goLayersH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "goToFrontBackH", .params = &.{I}, .results = &.{} },
    .{ .name = "sayH", .params = &.{I}, .results = &.{} },
    .{ .name = "sayForH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "thinkH", .params = &.{I}, .results = &.{} },
    .{ .name = "thinkForH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "penUpDownI", .params = &.{I}, .results = &.{} },
    .{ .name = "penClear", .params = &.{}, .results = &.{} },
    .{ .name = "stamp", .params = &.{}, .results = &.{} },
    .{ .name = "setPenColorH", .params = &.{I}, .results = &.{} },
    .{ .name = "setPenColorF", .params = &.{F}, .results = &.{} },
    .{ .name = "changePenColorParamH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "setPenColorParamH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "changePenSizeByH", .params = &.{I}, .results = &.{} },
    .{ .name = "setPenSizeToH", .params = &.{I}, .results = &.{} },
    .{ .name = "soundPlayH", .params = &.{I}, .results = &.{} },
    .{ .name = "soundStopAll", .params = &.{}, .results = &.{} },
    .{ .name = "setSoundEffectH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "changeSoundEffectH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "clearSoundEffects", .params = &.{}, .results = &.{} },
    .{ .name = "changeVolumeByH", .params = &.{I}, .results = &.{} },
    .{ .name = "setVolumeToH", .params = &.{I}, .results = &.{} },
    .{ .name = "soundVolumeF", .params = &.{}, .results = &.{F} },
    .{ .name = "counterH", .params = &.{}, .results = &.{I} },
    .{ .name = "counterIncr", .params = &.{}, .results = &.{} },
    .{ .name = "counterClear", .params = &.{}, .results = &.{} },
    .{ .name = "setDragModeH", .params = &.{I}, .results = &.{} },
    .{ .name = "waitPoll", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "glidePoll", .params = &.{ I, I, I, I, I }, .results = &.{I} },
    .{ .name = "glideToPoll", .params = &.{ I, I, I, I }, .results = &.{I} },
    .{ .name = "broadcastWaitPoll", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "askWaitPoll", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "soundPlayUntilPoll", .params = &.{ I, I, I }, .results = &.{I} },
    .{ .name = "broadcastH", .params = &.{I}, .results = &.{} },
    .{ .name = "createCloneH", .params = &.{I}, .results = &.{} },
    .{ .name = "deleteClone", .params = &.{}, .results = &.{I} },
    .{ .name = "stopAllH", .params = &.{}, .results = &.{} },
    .{ .name = "stopOthers", .params = &.{}, .results = &.{} },
    .{ .name = "mouseXF", .params = &.{}, .results = &.{F} },
    .{ .name = "mouseYF", .params = &.{}, .results = &.{F} },
    .{ .name = "mouseXH", .params = &.{}, .results = &.{I} },
    .{ .name = "mouseYH", .params = &.{}, .results = &.{I} },
    .{ .name = "mouseDownH", .params = &.{}, .results = &.{I} },
    .{ .name = "keyPressedH", .params = &.{I}, .results = &.{I} },
    .{ .name = "touchingObjectH", .params = &.{I}, .results = &.{I} },
    .{ .name = "touchingColorH", .params = &.{I}, .results = &.{I} },
    .{ .name = "colorIsTouchingH", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "touchingEdgeH", .params = &.{}, .results = &.{I} },
    .{ .name = "distanceToF", .params = &.{I}, .results = &.{F} },
    .{ .name = "timerF", .params = &.{}, .results = &.{F} },
    .{ .name = "resetTimer", .params = &.{}, .results = &.{} },
    .{ .name = "currentUnitH", .params = &.{I}, .results = &.{I} },
    .{ .name = "daysSince2000F", .params = &.{}, .results = &.{F} },
    .{ .name = "loudnessF", .params = &.{}, .results = &.{F} },
    .{ .name = "usernameH", .params = &.{}, .results = &.{I} },
    .{ .name = "answerH", .params = &.{}, .results = &.{I} },
    .{ .name = "ofPropertyH", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "varGetH", .params = &.{I}, .results = &.{I} },
    .{ .name = "varSetH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "varChangeByH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "varGetNumH", .params = &.{I}, .results = &.{F} },
    .{ .name = "varChangeByF", .params = &.{ I, F }, .results = &.{} },
    .{ .name = "listAddH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "listDeleteH", .params = &.{ I, I }, .results = &.{} },
    .{ .name = "listClearH", .params = &.{I}, .results = &.{} },
    .{ .name = "listInsertH", .params = &.{ I, I, I }, .results = &.{} },
    .{ .name = "listReplaceH", .params = &.{ I, I, I }, .results = &.{} },
    .{ .name = "listItemH", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "listAddF64", .params = &.{ I, F }, .results = &.{} },
    .{ .name = "listItemNumF64", .params = &.{ I, F }, .results = &.{F} },
    .{ .name = "listReplaceF64", .params = &.{ I, F, F }, .results = &.{} },
    .{ .name = "listGrow", .params = &.{I}, .results = &.{} },
    .{ .name = "listLengthH", .params = &.{I}, .results = &.{I} },
    .{ .name = "listContainsH", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "listIndexOfH", .params = &.{ I, I }, .results = &.{I} },
    .{ .name = "listContentsH", .params = &.{I}, .results = &.{I} },
    .{ .name = "setMonitorVisibleH", .params = &.{ I, I, I }, .results = &.{} },
    .{ .name = "valToHandle", .params = &.{L}, .results = &.{I} },
    .{ .name = "handleToVal", .params = &.{I}, .results = &.{L} },
    .{ .name = "formatF64", .params = &.{F}, .results = &.{L} },
    .{ .name = "execNoop", .params = &.{}, .results = &.{} },
};

pub fn hostImportIndex(name: []const u8) ?u32 {
    for (HOST_IMPORTS, 0..) |def, i| {
        if (std.mem.eql(u8, def.name, name)) return @intCast(i);
    }
    return null;
}

/// TS `HOST_IMPORT_INDEX` equivalent (built lazily is unnecessary: linear
/// lookup over 148 entries at compile time of each call site is fine, but
/// callers in hot emit paths use `impIdx`).
pub fn impIdx(name: []const u8) u32 {
    return hostImportIndex(name) orelse unreachable;
}

// ---------------------------------------------------------------------------
// Public metadata types (mirrors codegen.ts interfaces, snake_case fields).
// ---------------------------------------------------------------------------

pub const CompileError = error{
    InvalidValType,
    InvalidMemoryLimits,
    InvalidSb3,
    MissingProjectJson,
    InvalidZip,
    UnknownOpcode,
    MissingBlock,
    Cycle,
    Unsupported,
    InvalidWasm,
} || Allocator.Error;

pub const ArgDef = struct {
    name: []const u8,
    slot: i32,
    default_value: JsonValue,
};

pub const CompiledScript = struct {
    index: usize,
    export_name: []const u8,
    target_index: usize,
    target_name: []const u8,
    hat_opcode: []const u8,
    block_id: []const u8,
    is_procedure: bool,
    warp: bool,
    empty_warp_spin: bool = false,
    proc_code: ?[]const u8 = null,
    args: []const ArgDef = &.{},
    frame_ref_slots: []const i32 = &.{},
};

pub const MemoryVarLayout = struct {
    key: []const u8,
    name: []const u8,
    target_index: usize,
    is_stage: bool,
    slot: usize,
    initial: JsonValue,
};

pub const MemoryListLayout = struct {
    key: []const u8,
    name: []const u8,
    target_index: usize,
    is_stage: bool,
    slot: usize,
    initial: []const JsonValue,
};

pub const MemoryLayout = struct {
    vars: []const MemoryVarLayout,
    lists: []const MemoryListLayout,
    stage_var_base: usize,
    stage_var_count: usize,
    static_pool_base: usize,
    static_pool_size: usize,
    static_true_ptr: usize,
    static_false_ptr: usize,
    static_nan_ptr: usize,
    static_inf_ptr: usize,
    static_neg_inf_ptr: usize,
    ascii_table_base: usize,
    local_var_base: usize,
    target_local_var_bases: []const usize,
    target_local_var_counts: []const usize,
    list_count: usize,
    list_header_base: usize,
    rng_state_base: usize,
    sprite_xy_base: usize,
    frame_base: usize,
    frame_capacity: usize,
    frame_stride_slots: usize,
    frame_stride_bytes: usize,
    heap_base: usize,
    initial_pages: usize,
};

/// One entry of the host constant table (`CompiledProject.constants`).
/// Handles: `true -> 1`, `false -> 2`, everything else sequential from 3.
pub const ConstantValue = union(enum) {
    boolean: bool,
    number: f64,
    string: []const u8,
    null_value,
    json: JsonValue,
};

pub const CompileOptions = struct {
    /// Pre-obtained xyo-mir module JSON (schema v2 bytes). When set, eligible
    /// warp procedures go through `mir_lower` first (direct-mode fallback).
    mir_module_json: ?[]const u8 = null,
    /// Optimizer callback: SB3 bytes -> MIR JSON bytes. When null and
    /// `use_mir` is true, `xyo_mir.optimizeSb3Json`/`lowerSb3` is tried.
    /// Ignored when `mir_module_json` is set.
    mir_optimizer: ?*const fn (Allocator, []const u8) CompileError![]const u8 = null,
    /// Master switch for the xyo-mir -> mir_lower path (default on).
    use_mir: bool = true,
    /// Pre-parsed MIR module JSON value (alternative to `mir_module_json`).
    mir_module_value: ?JsonValue = null,
};

pub const CompiledProject = struct {
    wasm_bytes: []const u8,
    project: Sb3Project,
    scripts: []const CompiledScript,
    procedures: []const *const CompiledScript,
    constants: []const ConstantValue,
    memory_layout: MemoryLayout,
    mir_lowered_count: usize = 0,
    arena: *std.heap.ArenaAllocator,
    parent_allocator: Allocator,

    pub fn deinit(self: *CompiledProject) void {
        self.arena.deinit();
        self.parent_allocator.destroy(self.arena);
    }
};

// ---------------------------------------------------------------------------
// SB3 project model (mirrors ../sb3/types.ts + parser.ts normalization).
// ---------------------------------------------------------------------------

pub const Sb3Block = struct {
    id: []const u8,
    opcode: []const u8,
    next: ?[]const u8,
    parent: ?[]const u8,
    inputs: StringHashMap([]const JsonValue),
    fields: StringHashMap([]const JsonValue),
    shadow: bool,
    top_level: bool,
    mutation: ?JsonValue = null,
    x: f64 = std.math.nan(f64),
    y: f64 = std.math.nan(f64),
};

pub const Sb3Variable = struct {
    key: []const u8,
    name: []const u8,
    initial: JsonValue,
};

pub const Sb3List = struct {
    key: []const u8,
    name: []const u8,
    initial: []const JsonValue,
};

pub const Sb3Costume = struct {
    name: []const u8 = "",
    asset_id: []const u8 = "",
    md5ext: []const u8 = "",
    data_format: []const u8 = "",
    bitmap_resolution: f64 = 1,
    rotation_center_x: f64 = 0,
    rotation_center_y: f64 = 0,
    width: f64 = 0,
    height: f64 = 0,
    logical_width: f64 = 0,
    logical_height: f64 = 0,
    data: ?[]const u8 = null,
};

pub const Sb3Sound = struct {
    name: []const u8 = "",
    asset_id: []const u8 = "",
    md5ext: []const u8 = "",
    data_format: []const u8 = "",
    rate: f64 = 0,
    sample_count: f64 = 0,
    data: ?[]const u8 = null,
};

pub const Sb3Target = struct {
    name: []const u8,
    is_stage: bool,
    variables: []const Sb3Variable,
    lists: []const Sb3List,
    broadcasts: StringHashMap([]const u8),
    /// Insertion-ordered block list + id map (map values point into `blocks`).
    blocks: []const *const Sb3Block,
    block_map: StringHashMap(*const Sb3Block),
    current_costume: usize = 0,
    costumes: []const Sb3Costume = &.{},
    sounds: []const Sb3Sound = &.{},
    volume: f64 = 100,
    layer_order: f64 = 0,
    visible: bool = true,
    x: f64 = 0,
    y: f64 = 0,
    size: f64 = 100,
    direction: f64 = 90,
    draggable: bool = false,
    rotation_style: []const u8 = "all around",

    pub fn blockById(self: *const Sb3Target, id: []const u8) ?*const Sb3Block {
        return self.block_map.get(id);
    }
    pub fn variableByKey(self: *const Sb3Target, key: []const u8) ?*const Sb3Variable {
        for (self.variables) |*v| {
            if (std.mem.eql(u8, v.key, key)) return v;
        }
        return null;
    }
    pub fn listByKey(self: *const Sb3Target, key: []const u8) ?*const Sb3List {
        for (self.lists) |*l| {
            if (std.mem.eql(u8, l.key, key)) return l;
        }
        return null;
    }
};

pub const Sb3Monitor = struct {
    id: []const u8 = "",
    opcode: []const u8 = "",
    params: JsonValue = .null,
    sprite_name: ?[]const u8 = null,
    visible: bool = false,
};

pub const Sb3Project = struct {
    targets: []const Sb3Target,
    monitors: []const Sb3Monitor = &.{},
    extensions: []const []const u8 = &.{},
    /// Non-`project.json` zip entries (asset name -> bytes), arena-owned.
    assets: StringHashMap([]const u8),
};

// ---------------------------------------------------------------------------
// JSON value helpers (Scratch cast semantics at compile time).
// ---------------------------------------------------------------------------

fn jsonIsObject(v: JsonValue) bool {
    return v == .object;
}

fn jsonGet(v: JsonValue, key: []const u8) ?JsonValue {
    if (v != .object) return null;
    return v.object.get(key);
}

fn jsonAsString(v: JsonValue) []const u8 {
    return switch (v) {
        .string => |s| s,
        else => "",
    };
}

fn jsonAsF64(v: JsonValue) ?f64 {
    return switch (v) {
        .integer => |i| @floatFromInt(i),
        .float => |f| f,
        else => null,
    };
}

/// JS `Number(string)` approximation (trim, empty -> 0).
fn jsStringToNumber(s_in: []const u8) f64 {
    const s = std.mem.trim(u8, s_in, " \t\n\r\x0b\x0c");
    if (s.len == 0) return 0;
    if (std.mem.eql(u8, s, "Infinity") or std.mem.eql(u8, s, "+Infinity")) return std.math.inf(f64);
    if (std.mem.eql(u8, s, "-Infinity")) return -std.math.inf(f64);
    if (std.mem.eql(u8, s, "NaN")) return std.math.nan(f64);
    return std.fmt.parseFloat(f64, s) catch std.math.nan(f64);
}

/// TS `compileTimeToNumber`: NaN -> 0.
pub fn compileTimeToNumber(value: JsonValue) f64 {
    const n = switch (value) {
        .integer => |i| @as(f64, @floatFromInt(i)),
        .float => |f| f,
        .bool => |b| if (b) @as(f64, 1) else @as(f64, 0),
        .string => |s| jsStringToNumber(s),
        .null => @as(f64, 0),
        else => std.math.nan(f64),
    };
    return if (std.math.isNan(n)) 0 else n;
}

/// TS `numericLiteralValue`: null when not a clean numeric literal.
pub fn numericLiteralValue(value: JsonValue) ?f64 {
    return switch (value) {
        .integer => |i| @as(f64, @floatFromInt(i)),
        .float => |f| if (std.math.isNan(f)) @as(?f64, null) else f,
        .string => |s| blk: {
            if (std.mem.trim(u8, s, " \t\n\r\x0b\x0c").len == 0) break :blk null;
            const n = jsStringToNumber(s);
            break :blk if (std.math.isNan(n)) null else n;
        },
        else => null,
    };
}

/// JS `String(value)` approximation used for constant-table keying and
/// field fallbacks. Internal-consistency only (dedupe), exact JS number
/// formatting is the host's job (`formatF64` import).
fn jsonToKeyString(alloc: Allocator, v: JsonValue) ![]u8 {
    return switch (v) {
        .null => try alloc.dupe(u8, "null:"),
        .bool => |b| try alloc.dupe(u8, if (b) "bool:true" else "bool:false"),
        .integer => |i| try std.fmt.allocPrint(alloc, "int:{d}", .{i}),
        .float => |f| try std.fmt.allocPrint(alloc, "num:{d}", .{f}),
        .string => |s| try std.fmt.allocPrint(alloc, "str:{s}", .{s}),
        .number_string => |s| try std.fmt.allocPrint(alloc, "numstr:{s}", .{s}),
        .array, .object => blk: {
            var out = ArrayList(u8).empty;
            try out.appendSlice(alloc, "json:");
            try writeJsonCanonical(alloc, &out, v);
            break :blk try out.toOwnedSlice(alloc);
        },
    };
}

fn writeJsonCanonical(alloc: Allocator, out: *ArrayList(u8), v: JsonValue) !void {
    switch (v) {
        .null => try out.appendSlice(alloc, "null"),
        .bool => |b| try out.appendSlice(alloc, if (b) "true" else "false"),
        .integer => |i| {
            const s = try std.fmt.allocPrint(alloc, "{d}", .{i});
            try out.appendSlice(alloc, s);
        },
        .float => |f| {
            const s = try std.fmt.allocPrint(alloc, "{d}", .{f});
            try out.appendSlice(alloc, s);
        },
        .string => |s| {
            try out.append(alloc, '"');
            try out.appendSlice(alloc, s);
            try out.append(alloc, '"');
        },
        .number_string => |s| try out.appendSlice(alloc, s),
        .array => |arr| {
            try out.append(alloc, '[');
            for (arr.items, 0..) |item, idx| {
                if (idx != 0) try out.append(alloc, ',');
                try writeJsonCanonical(alloc, out, item);
            }
            try out.append(alloc, ']');
        },
        .object => |obj| {
            try out.append(alloc, '{');
            var it = obj.iterator();
            var first = true;
            while (it.next()) |kv| {
                if (!first) try out.append(alloc, ',');
                first = false;
                try out.append(alloc, '"');
                try out.appendSlice(alloc, kv.key_ptr.*);
                try out.appendSlice(alloc, "\":");
                try writeJsonCanonical(alloc, out, kv.value_ptr.*);
            }
            try out.append(alloc, '}');
        },
    }
}

/// TS `compileTimeToBoolean`.
pub fn compileTimeToBoolean(value: JsonValue) bool {
    return switch (value) {
        .bool => |b| b,
        .string => |s| !(s.len == 0 or std.mem.eql(u8, s, "0") or std.ascii.eqlIgnoreCase(s, "false")),
        .integer => |i| i != 0,
        .float => |f| f != 0,
        .null => false,
        else => true,
    };
}

/// String view of a JSON scalar for field fallbacks (`String(v)` approx).
fn jsonScalarToString(alloc: Allocator, v: JsonValue) ![]const u8 {
    return switch (v) {
        .string => |s| s,
        .integer => |i| try std.fmt.allocPrint(alloc, "{d}", .{i}),
        .float => |f| try std.fmt.allocPrint(alloc, "{d}", .{f}),
        .bool => |b| if (b) "true" else "false",
        else => "",
    };
}

/// Mutation array fields (`argumentids` etc.) may be a real JSON array or a
/// JSON-encoded string (`"[\"a\"]"`); SB3 stores them as strings.
fn parseJsonArrayField(alloc: Allocator, v: ?JsonValue) []const JsonValue {
    const val = v orelse return &.{};
    return switch (val) {
        .array => |a| a.items,
        .string => |s| blk: {
            const parsed = std.json.parseFromSliceLeaky(JsonValue, alloc, s, .{}) catch break :blk &.{};
            break :blk if (parsed == .array) parsed.array.items else &.{};
        },
        else => &.{},
    };
}

fn parseWarp(mutation: ?JsonValue) bool {
    const m = mutation orelse return false;
    const w = jsonGet(m, "warp") orelse return false;
    return switch (w) {
        .bool => |b| b,
        .string => |s| std.mem.eql(u8, s, "true"),
        else => false,
    };
}

fn wrapDirection(direction: f64) f64 {
    const min = -179.0;
    const period = 360.0;
    const d = direction - min;
    var r = @mod(d, period);
    if (r < 0) r += period;
    return min + r;
}

fn finiteNumber(v: ?JsonValue, fallback: f64) f64 {
    const val = v orelse return fallback;
    const n = jsonAsF64(val) orelse return fallback;
    return if (std.math.isFinite(n)) n else fallback;
}

// ---------------------------------------------------------------------------
// Static string pool (port of value-abi.ts `WasmStaticStringPool`).
// Strings arrive as UTF-8 (Zig/JSON) instead of JS UTF-16; payloads are
// stored Latin-1 when every code point fits, else UTF-16LE with surrogates.
// ---------------------------------------------------------------------------

pub const PooledString = struct {
    ptr: u32,
    value: i64,
};

fn decodeUtf8(bytes: []const u8, idx: *usize) u21 {
    if (idx.* >= bytes.len) return 0;
    const b0 = bytes[idx.*];
    if (b0 < 0x80) {
        idx.* += 1;
        return b0;
    }
    const rem = bytes.len - idx.*;
    if (b0 >= 0xc0 and b0 < 0xe0 and rem >= 2) {
        const cp: u21 = (@as(u21, b0 & 0x1f) << 6) | @as(u21, bytes[idx.* + 1] & 0x3f);
        idx.* += 2;
        return cp;
    }
    if (b0 >= 0xe0 and b0 < 0xf0 and rem >= 3) {
        const cp: u21 = (@as(u21, b0 & 0x0f) << 12) | (@as(u21, bytes[idx.* + 1] & 0x3f) << 6) | @as(u21, bytes[idx.* + 2] & 0x3f);
        idx.* += 3;
        return cp;
    }
    if (b0 >= 0xf0 and rem >= 4) {
        const cp: u21 = (@as(u21, b0 & 0x07) << 18) | (@as(u21, bytes[idx.* + 1] & 0x3f) << 12) | (@as(u21, bytes[idx.* + 2] & 0x3f) << 6) | @as(u21, bytes[idx.* + 3] & 0x3f);
        idx.* += 4;
        return cp;
    }
    idx.* += 1;
    return 0xfffd;
}

fn utf16UnitCount(utf8: []const u8) usize {
    var i: usize = 0;
    var count: usize = 0;
    while (i < utf8.len) {
        const cp = decodeUtf8(utf8, &i);
        count += if (cp > 0xffff) @as(usize, 2) else @as(usize, 1);
    }
    return count;
}

fn isLatin1Utf8(utf8: []const u8) bool {
    var i: usize = 0;
    while (i < utf8.len) {
        if (decodeUtf8(utf8, &i) > 0xff) return false;
    }
    return true;
}

pub fn wstrByteSize(len_units: usize, latin1: bool) usize {
    return alignUp8(WSTR_HEADER_BYTES + (if (latin1) len_units else len_units * 2));
}

pub const WasmStaticStringPool = struct {
    alloc: Allocator,
    base: usize,
    bytes: ArrayList(u8) = .empty,
    entries: StringHashMap(PooledString),
    small_int_table_base: ?usize = null,

    pub fn init(alloc: Allocator, base_offset: usize, small_ints: bool) !WasmStaticStringPool {
        var pool = WasmStaticStringPool{
            .alloc = alloc,
            .base = alignUp8(base_offset),
            .entries = StringHashMap(PooledString).init(alloc),
        };
        const seeds = [_][]const u8{ "true", "false", "NaN", "Infinity", "-Infinity" };
        for (seeds) |s| _ = try pool.intern(s);
        var code: u8 = 0;
        while (code < 128) : (code += 1) {
            var buf: [1]u8 = .{code};
            _ = try pool.intern(&buf);
        }
        if (small_ints) _ = try pool.internSmallInts();
        return pool;
    }

    pub fn byteLength(self: *const WasmStaticStringPool) usize {
        return self.bytes.items.len;
    }

    pub fn lookup(self: *const WasmStaticStringPool, s: []const u8) ?PooledString {
        return self.entries.get(s);
    }

    pub fn intern(self: *WasmStaticStringPool, utf8: []const u8) !PooledString {
        if (self.entries.get(utf8)) |e| return e;
        if (utf8.len == 0) {
            const e = PooledString{ .ptr = 0, .value = VAL_EMPTY_STR };
            try self.entries.put(try self.alloc.dupe(u8, utf8), e);
            return e;
        }
        const ptr: u32 = @intCast(self.base + self.bytes.items.len);
        const latin1 = isLatin1Utf8(utf8);
        const units = utf16UnitCount(utf8);
        const size = wstrByteSize(units, latin1);
        var hdr: [16]u8 = [_]u8{0} ** 16;
        std.mem.writeInt(u32, hdr[0..4], @intCast(units), .little);
        std.mem.writeInt(u32, hdr[4..8], if (latin1) WSTR_FLAG_LATIN1 else 0, .little);
        try self.bytes.appendSlice(self.alloc, &hdr);
        if (latin1) {
            var i: usize = 0;
            while (i < utf8.len) {
                const cp = decodeUtf8(utf8, &i);
                try self.bytes.append(self.alloc, @intCast(cp & 0xff));
            }
        } else {
            var i: usize = 0;
            while (i < utf8.len) {
                const cp = decodeUtf8(utf8, &i);
                if (cp > 0xffff) {
                    const v = cp - 0x10000;
                    const hi: u16 = @intCast(0xd800 + (v >> 10));
                    const lo: u16 = @intCast(0xdc00 + (v & 0x3ff));
                    var b: [2]u8 = undefined;
                    std.mem.writeInt(u16, &b, hi, .little);
                    try self.bytes.appendSlice(self.alloc, &b);
                    std.mem.writeInt(u16, &b, lo, .little);
                    try self.bytes.appendSlice(self.alloc, &b);
                } else {
                    var b: [2]u8 = undefined;
                    std.mem.writeInt(u16, &b, @intCast(cp), .little);
                    try self.bytes.appendSlice(self.alloc, &b);
                }
            }
        }
        // zero-pad to aligned size
        const target_len = (ptr - @as(u32, @intCast(self.base))) + size;
        while (self.bytes.items.len < target_len) try self.bytes.append(self.alloc, 0);
        const e = PooledString{ .ptr = ptr, .value = encodeStrPtrValue(ptr) };
        try self.entries.put(try self.alloc.dupe(u8, utf8), e);
        return e;
    }

    pub fn internSmallInts(self: *WasmStaticStringPool) !usize {
        if (self.small_int_table_base) |b| return b;
        var ptrs = ArrayList(u32).empty;
        defer ptrs.deinit(self.alloc);
        var n: i32 = SMALL_INT_MIN;
        while (n <= SMALL_INT_MAX) : (n += 1) {
            const text = try std.fmt.allocPrint(self.alloc, "{d}", .{n});
            defer self.alloc.free(text);
            if (self.entries.get(text)) |existing| {
                if (existing.ptr != 0) {
                    const off: usize = existing.ptr - @as(u32, @intCast(self.base));
                    std.mem.writeInt(u32, self.bytes.items[off + 4 ..][0..4], SMALL_INT_WSTR_FLAGS, .little);
                    std.mem.writeInt(u64, self.bytes.items[off + 8 ..][0..8], @bitCast(@as(f64, @floatFromInt(n))), .little);
                    try ptrs.append(self.alloc, existing.ptr);
                    continue;
                }
            }
            const e = try self.intern(text);
            const off: usize = e.ptr - @as(u32, @intCast(self.base));
            std.mem.writeInt(u32, self.bytes.items[off + 4 ..][0..4], SMALL_INT_WSTR_FLAGS, .little);
            std.mem.writeInt(u64, self.bytes.items[off + 8 ..][0..8], @bitCast(@as(f64, @floatFromInt(n))), .little);
            try ptrs.append(self.alloc, e.ptr);
        }
        const table_base = self.base + self.bytes.items.len;
        for (ptrs.items) |p| {
            var b: [4]u8 = undefined;
            std.mem.writeInt(u32, &b, p, .little);
            try self.bytes.appendSlice(self.alloc, &b);
        }
        self.small_int_table_base = table_base;
        return table_base;
    }

    pub fn smallIntPtr(self: *const WasmStaticStringPool, n: i32) ?u32 {
        const base = self.small_int_table_base orelse return null;
        if (n < SMALL_INT_MIN or n > SMALL_INT_MAX) return null;
        const off = (n - SMALL_INT_MIN) * 4;
        const base_off = base - self.base;
        return std.mem.readInt(u32, self.bytes.items[base_off + @as(usize, @intCast(off)) ..][0..4], .little);
    }
};

// ---------------------------------------------------------------------------
// ZIP extraction (local headers; stored + raw deflate). SB3 files produced
// by Scratch/fflate always carry sizes in local headers.
// ---------------------------------------------------------------------------

fn readU16LE(bytes: []const u8, off: usize) u16 {
    return std.mem.readInt(u16, bytes[off..][0..2], .little);
}
fn readU32LE(bytes: []const u8, off: usize) u32 {
    return std.mem.readInt(u32, bytes[off..][0..4], .little);
}

fn inflateRaw(alloc: Allocator, comp: []const u8) ![]u8 {
    var reader = std.Io.Reader.fixed(comp);
    const window = try alloc.alloc(u8, std.compress.flate.max_window_len);
    defer alloc.free(window);
    var dec = std.compress.flate.Decompress.init(&reader, .raw, window);
    return dec.reader.allocRemaining(alloc, .unlimited) catch return error.InvalidZip;
}

const UnzipResult = struct {
    project_json: []const u8,
    assets: StringHashMap([]const u8),
};

fn unzipSb3(alloc: Allocator, bytes: []const u8) CompileError!UnzipResult {
    var assets = StringHashMap([]const u8).init(alloc);
    var project_json: ?[]const u8 = null;
    var off: usize = 0;
    while (off + 30 <= bytes.len) {
        if (readU32LE(bytes, off) != 0x04034b50) break;
        const method = readU16LE(bytes, off + 8);
        const comp_size = readU32LE(bytes, off + 18);
        const name_len = readU16LE(bytes, off + 26);
        const extra_len = readU16LE(bytes, off + 28);
        const name_start = off + 30;
        const data_start = name_start + name_len + extra_len;
        if (data_start + comp_size > bytes.len) return error.InvalidZip;
        const name = bytes[name_start .. name_start + name_len];
        const comp = bytes[data_start .. data_start + comp_size];
        const data: []u8 = switch (method) {
            0 => try alloc.dupe(u8, comp),
            8 => inflateRaw(alloc, comp) catch return error.InvalidZip,
            else => return error.InvalidZip,
        };
        if (std.mem.eql(u8, name, "project.json")) {
            project_json = data;
        } else {
            try assets.put(name, data);
        }
        off = data_start + comp_size;
    }
    return .{ .project_json = project_json orelse return error.MissingProjectJson, .assets = assets };
}

fn isZipBytes(bytes: []const u8) bool {
    return bytes.len >= 4 and bytes[0] == 0x50 and bytes[1] == 0x4b and bytes[2] == 0x03 and bytes[3] == 0x04;
}

// ---------------------------------------------------------------------------
// SB3 parsing / normalization (port of ../sb3/parser.ts).
// `alloc` should be an arena: the parsed JSON value tree lives in it.
// ---------------------------------------------------------------------------

fn arrayRecord(alloc: Allocator, v: ?JsonValue) !StringHashMap([]const JsonValue) {
    var map = StringHashMap([]const JsonValue).init(alloc);
    const val = v orelse return map;
    if (val != .object) return map;
    var it = val.object.iterator();
    while (it.next()) |kv| {
        if (kv.value_ptr.* == .array) {
            try map.put(kv.key_ptr.*, kv.value_ptr.*.array.items);
        }
    }
    return map;
}

fn pngDimensions(data: []const u8) ?struct { w: u32, h: u32 } {
    if (data.len < 24) return null;
    const sig = [_]u8{ 137, 80, 78, 71, 13, 10, 26, 10 };
    if (!std.mem.eql(u8, data[0..8], &sig)) return null;
    return .{
        .w = std.mem.readInt(u32, data[16..20], .big),
        .h = std.mem.readInt(u32, data[20..24], .big),
    };
}

fn lookupAsset(assets: *const StringHashMap([]const u8), md5ext: []const u8, asset_id: []const u8, data_format: []const u8) ?[]const u8 {
    if (md5ext.len != 0) {
        if (assets.get(md5ext)) |d| return d;
    }
    if (asset_id.len != 0) {
        if (assets.get(asset_id)) |d| return d;
        if (data_format.len != 0) {
            // caller-arena owned concatenation is avoided by linear scan
            var it = assets.iterator();
            while (it.next()) |kv| {
                const key = kv.key_ptr.*;
                if (key.len == asset_id.len + 1 + data_format.len and
                    std.mem.startsWith(u8, key, asset_id) and key[asset_id.len] == '.' and
                    std.mem.eql(u8, key[asset_id.len + 1 ..], data_format))
                {
                    return kv.value_ptr.*;
                }
            }
        }
    }
    return null;
}

fn normalizeCostume(alloc: Allocator, raw: JsonValue, is_stage: bool, assets: *const StringHashMap([]const u8)) !Sb3Costume {
    const asset_id = jsonAsString(jsonGet(raw, "assetId") orelse .null);
    const data_format = jsonAsString(jsonGet(raw, "dataFormat") orelse .null);
    var md5ext = jsonAsString(jsonGet(raw, "md5ext") orelse .null);
    if (md5ext.len == 0 and asset_id.len != 0 and data_format.len != 0) {
        md5ext = try std.fmt.allocPrint(alloc, "{s}.{s}", .{ asset_id, data_format });
    }
    const data = lookupAsset(assets, md5ext, asset_id, data_format);
    const br_raw = finiteNumber(jsonGet(raw, "bitmapResolution"), 1);
    const bitmap_resolution = if (br_raw > 0) br_raw else 1;
    const fallback_w: f64 = if (is_stage) 480 else 100;
    const fallback_h: f64 = if (is_stage) 360 else 100;
    var width = fallback_w;
    var height = fallback_h;
    var logical_w = width;
    var logical_h = height;
    if (data) |d| {
        if (pngDimensions(d)) |dim| {
            width = @floatFromInt(dim.w);
            height = @floatFromInt(dim.h);
            logical_w = width / bitmap_resolution;
            logical_h = height / bitmap_resolution;
        } else if (finiteNumber(jsonGet(raw, "width"), std.math.nan(f64)) == finiteNumber(jsonGet(raw, "width"), std.math.nan(f64)) and std.math.isFinite(finiteNumber(jsonGet(raw, "width"), std.math.nan(f64)))) {
            width = finiteNumber(jsonGet(raw, "width"), fallback_w);
            height = finiteNumber(jsonGet(raw, "height"), fallback_h);
            logical_w = width;
            logical_h = height;
        }
    } else {
        const rw = finiteNumber(jsonGet(raw, "width"), std.math.nan(f64));
        const rh = finiteNumber(jsonGet(raw, "height"), std.math.nan(f64));
        if (std.math.isFinite(rw) and std.math.isFinite(rh)) {
            width = rw;
            height = rh;
            logical_w = width;
            logical_h = height;
        }
    }
    return .{
        .name = jsonAsString(jsonGet(raw, "name") orelse .null),
        .asset_id = asset_id,
        .md5ext = md5ext,
        .data_format = data_format,
        .bitmap_resolution = bitmap_resolution,
        .rotation_center_x = finiteNumber(jsonGet(raw, "rotationCenterX"), 0),
        .rotation_center_y = finiteNumber(jsonGet(raw, "rotationCenterY"), 0),
        .width = width,
        .height = height,
        .logical_width = logical_w,
        .logical_height = logical_h,
        .data = data,
    };
}

fn normalizeSound(raw: JsonValue, assets: *const StringHashMap([]const u8)) Sb3Sound {
    const asset_id = jsonAsString(jsonGet(raw, "assetId") orelse .null);
    const data_format = jsonAsString(jsonGet(raw, "dataFormat") orelse .null);
    var md5ext = jsonAsString(jsonGet(raw, "md5ext") orelse .null);
    const data = lookupAsset(assets, md5ext, asset_id, data_format);
    _ = &md5ext;
    return .{
        .name = jsonAsString(jsonGet(raw, "name") orelse .null),
        .asset_id = asset_id,
        .md5ext = md5ext,
        .data_format = data_format,
        .rate = finiteNumber(jsonGet(raw, "rate"), 0),
        .sample_count = finiteNumber(jsonGet(raw, "sampleCount"), 0),
        .data = data,
    };
}

fn syntheticBlock(alloc: Allocator, id: []const u8, entry: []const JsonValue) !?*Sb3Block {
    if (entry.len == 0) return null;
    const kind = jsonAsF64(entry[0]) orelse return null;
    const block = try alloc.create(Sb3Block);
    const name = if (entry.len > 1) jsonAsString(entry[1]) else "";
    const var_id = if (entry.len > 2) jsonAsString(entry[2]) else "";
    var fields = StringHashMap([]const JsonValue).init(alloc);
    if (kind == 12) {
        const fv = try alloc.alloc(JsonValue, 2);
        fv[0] = .{ .string = name };
        fv[1] = .{ .string = var_id };
        try fields.put("VARIABLE", fv);
        block.* = .{
            .id = id,
            .opcode = "data_variable",
            .next = null,
            .parent = null,
            .inputs = StringHashMap([]const JsonValue).init(alloc),
            .fields = fields,
            .shadow = false,
            .top_level = true,
        };
    } else if (kind == 13) {
        const fv = try alloc.alloc(JsonValue, 2);
        fv[0] = .{ .string = name };
        fv[1] = .{ .string = var_id };
        try fields.put("LIST", fv);
        block.* = .{
            .id = id,
            .opcode = "data_listcontents",
            .next = null,
            .parent = null,
            .inputs = StringHashMap([]const JsonValue).init(alloc),
            .fields = fields,
            .shadow = false,
            .top_level = true,
        };
    } else {
        return null;
    }
    if (entry.len > 3) block.x = finiteNumber(entry[3], std.math.nan(f64));
    if (entry.len > 4) block.y = finiteNumber(entry[4], std.math.nan(f64));
    return block;
}

fn objectBlock(alloc: Allocator, id: []const u8, raw: JsonValue) !*Sb3Block {
    const block = try alloc.create(Sb3Block);
    const next_v = jsonGet(raw, "next");
    const parent_v = jsonGet(raw, "parent");
    block.* = .{
        .id = id,
        .opcode = jsonAsString(jsonGet(raw, "opcode") orelse .null),
        .next = if (next_v) |nv| (if (nv == .string) nv.string else null) else null,
        .parent = if (parent_v) |pv| (if (pv == .string) pv.string else null) else null,
        .inputs = try arrayRecord(alloc, jsonGet(raw, "inputs")),
        .fields = try arrayRecord(alloc, jsonGet(raw, "fields")),
        .shadow = compileTimeToBoolean(jsonGet(raw, "shadow") orelse .{ .bool = false }),
        .top_level = compileTimeToBoolean(jsonGet(raw, "topLevel") orelse .{ .bool = false }),
        .mutation = if (jsonGet(raw, "mutation")) |m| (if (m == .object) m else null) else null,
        .x = finiteNumber(jsonGet(raw, "x"), std.math.nan(f64)),
        .y = finiteNumber(jsonGet(raw, "y"), std.math.nan(f64)),
    };
    return block;
}

fn uniqueBlockId(alloc: Allocator, base_in: []const u8, index: usize, blocks: *const StringHashMap(*const Sb3Block)) ![]const u8 {
    const base = if (base_in.len != 0) base_in else try std.fmt.allocPrint(alloc, "compact-{d}", .{index});
    if (!blocks.contains(base)) return base;
    var id = try std.fmt.allocPrint(alloc, "{s}-{d}", .{ base, index });
    if (!blocks.contains(id)) return id;
    var suffix: usize = 2;
    while (blocks.contains(id)) : (suffix += 1) {
        id = try std.fmt.allocPrint(alloc, "{s}-{d}-{d}", .{ base, index, suffix });
    }
    return id;
}

const NormalizedBlocks = struct {
    list: []const *const Sb3Block,
    map: StringHashMap(*const Sb3Block),
};

fn normalizeBlocks(alloc: Allocator, value: ?JsonValue) !NormalizedBlocks {
    var list = ArrayList(*const Sb3Block).empty;
    var map = StringHashMap(*const Sb3Block).init(alloc);
    const val = value orelse return .{ .list = try list.toOwnedSlice(alloc), .map = map };
    switch (val) {
        .array => |arr| {
            for (arr.items, 0..) |entry, index| {
                if (entry == .array) {
                    const base = if (entry.array.items.len > 2) jsonAsString(entry.array.items[2]) else "";
                    const id = try uniqueBlockId(alloc, base, index, &map);
                    if (try syntheticBlock(alloc, id, entry.array.items)) |b| {
                        try list.append(alloc, b);
                        try map.put(id, b);
                    }
                } else if (entry == .object) {
                    const base = jsonAsString(jsonGet(entry, "id") orelse .null);
                    const id = try uniqueBlockId(alloc, base, index, &map);
                    const b = try objectBlock(alloc, id, entry);
                    try list.append(alloc, b);
                    try map.put(id, b);
                }
            }
        },
        .object => |obj| {
            var it = obj.iterator();
            while (it.next()) |kv| {
                const entry = kv.value_ptr.*;
                if (entry == .array) {
                    if (try syntheticBlock(alloc, kv.key_ptr.*, entry.array.items)) |b| {
                        try list.append(alloc, b);
                        try map.put(kv.key_ptr.*, b);
                    }
                } else if (entry == .object) {
                    const b = try objectBlock(alloc, kv.key_ptr.*, entry);
                    try list.append(alloc, b);
                    try map.put(kv.key_ptr.*, b);
                }
            }
        },
        else => {},
    }
    return .{ .list = try list.toOwnedSlice(alloc), .map = map };
}

fn normalizeVariables(alloc: Allocator, v: ?JsonValue) ![]const Sb3Variable {
    var out = ArrayList(Sb3Variable).empty;
    const val = v orelse return try out.toOwnedSlice(alloc);
    if (val != .object) return try out.toOwnedSlice(alloc);
    var it = val.object.iterator();
    while (it.next()) |kv| {
        const entry = kv.value_ptr.*;
        if (entry == .array and entry.array.items.len >= 2) {
            try out.append(alloc, .{
                .key = kv.key_ptr.*,
                .name = jsonAsString(entry.array.items[0]),
                .initial = entry.array.items[1],
            });
        }
    }
    return out.toOwnedSlice(alloc);
}

fn normalizeLists(alloc: Allocator, v: ?JsonValue) ![]const Sb3List {
    var out = ArrayList(Sb3List).empty;
    const val = v orelse return try out.toOwnedSlice(alloc);
    if (val != .object) return try out.toOwnedSlice(alloc);
    var it = val.object.iterator();
    while (it.next()) |kv| {
        const entry = kv.value_ptr.*;
        if (entry == .array and entry.array.items.len >= 2) {
            const items: []const JsonValue = if (entry.array.items[1] == .array) entry.array.items[1].array.items else &.{};
            try out.append(alloc, .{
                .key = kv.key_ptr.*,
                .name = jsonAsString(entry.array.items[0]),
                .initial = items,
            });
        }
    }
    return out.toOwnedSlice(alloc);
}

fn normalizeBroadcasts(alloc: Allocator, v: ?JsonValue) !StringHashMap([]const u8) {
    var map = StringHashMap([]const u8).init(alloc);
    const val = v orelse return map;
    if (val != .object) return map;
    var it = val.object.iterator();
    while (it.next()) |kv| {
        if (kv.value_ptr.* == .string) try map.put(kv.key_ptr.*, kv.value_ptr.*.string);
    }
    return map;
}

/// Parse raw project JSON (`project.json` bytes) into `Sb3Project`.
/// `alloc` should be an arena allocator (the JSON tree lives in it).
pub fn parseSb3ProjectJson(alloc: Allocator, json_bytes: []const u8) CompileError!Sb3Project {
    return parseSb3ProjectInner(alloc, json_bytes, StringHashMap([]const u8).init(alloc));
}

fn parseSb3ProjectInner(alloc: Allocator, json_bytes: []const u8, assets: StringHashMap([]const u8)) CompileError!Sb3Project {
    const raw = std.json.parseFromSliceLeaky(JsonValue, alloc, json_bytes, .{}) catch return error.InvalidSb3;
    if (raw != .object) return error.InvalidSb3;
    const targets_v = jsonGet(raw, "targets") orelse return error.InvalidSb3;
    if (targets_v != .array) return error.InvalidSb3;

    var targets = ArrayList(Sb3Target).empty;
    for (targets_v.array.items, 0..) |raw_target, target_index| {
        if (raw_target != .object) continue;
        const is_stage = compileTimeToBoolean(jsonGet(raw_target, "isStage") orelse .{ .bool = false });
        var costumes = ArrayList(Sb3Costume).empty;
        if (jsonGet(raw_target, "costumes")) |cv| {
            if (cv == .array) {
                for (cv.array.items) |c| {
                    if (c == .object) try costumes.append(alloc, try normalizeCostume(alloc, c, is_stage, &assets));
                }
            }
        }
        var sounds = ArrayList(Sb3Sound).empty;
        if (jsonGet(raw_target, "sounds")) |sv| {
            if (sv == .array) {
                for (sv.array.items) |s| {
                    if (s == .object) try sounds.append(alloc, normalizeSound(s, &assets));
                }
            }
        }
        const costumes_slice = try costumes.toOwnedSlice(alloc);
        const sounds_slice = try sounds.toOwnedSlice(alloc);
        const cc_raw = finiteNumber(jsonGet(raw_target, "currentCostume"), 0);
        const cc_max: f64 = @floatFromInt(if (costumes_slice.len == 0) @as(usize, 0) else costumes_slice.len - 1);
        const cc_clamped = std.math.clamp(@trunc(cc_raw), 0, cc_max);
        const blocks = try normalizeBlocks(alloc, jsonGet(raw_target, "blocks"));
        const visible_v = jsonGet(raw_target, "visible");
        try targets.append(alloc, .{
            .name = blk: {
                const n = jsonAsString(jsonGet(raw_target, "name") orelse .null);
                if (n.len != 0) break :blk n;
                break :blk if (is_stage) "Stage" else "";
            },
            .is_stage = is_stage,
            .variables = try normalizeVariables(alloc, jsonGet(raw_target, "variables")),
            .lists = try normalizeLists(alloc, jsonGet(raw_target, "lists")),
            .broadcasts = try normalizeBroadcasts(alloc, jsonGet(raw_target, "broadcasts")),
            .blocks = blocks.list,
            .block_map = blocks.map,
            .current_costume = @intFromFloat(cc_clamped),
            .costumes = costumes_slice,
            .sounds = sounds_slice,
            .volume = finiteNumber(jsonGet(raw_target, "volume"), 100),
            .layer_order = blk: {
                // `layerOrder` falls back to target index for sprites, like parser.ts
                if (jsonGet(raw_target, "layerOrder")) |lo| {
                    if (lo != .null) break :blk finiteNumber(lo, 0);
                }
                break :blk if (is_stage) @as(f64, 0) else @floatFromInt(target_index);
            },
            .visible = if (visible_v) |vv| compileTimeToBoolean(vv) else true,
            .x = finiteNumber(jsonGet(raw_target, "x"), 0),
            .y = finiteNumber(jsonGet(raw_target, "y"), 0),
            .size = finiteNumber(jsonGet(raw_target, "size"), 100),
            .direction = wrapDirection(finiteNumber(jsonGet(raw_target, "direction"), 90)),
            .draggable = compileTimeToBoolean(jsonGet(raw_target, "draggable") orelse .{ .bool = false }),
            .rotation_style = blk: {
                const rs = jsonAsString(jsonGet(raw_target, "rotationStyle") orelse .null);
                break :blk if (rs.len != 0) rs else "all around";
            },
        });
    }

    var monitors = ArrayList(Sb3Monitor).empty;
    if (jsonGet(raw, "monitors")) |mv| {
        if (mv == .array) {
            for (mv.array.items) |m| {
                if (m != .object) continue;
                const sprite_v = jsonGet(m, "spriteName");
                try monitors.append(alloc, .{
                    .id = jsonAsString(jsonGet(m, "id") orelse .null),
                    .opcode = jsonAsString(jsonGet(m, "opcode") orelse .null),
                    .params = jsonGet(m, "params") orelse .null,
                    .sprite_name = if (sprite_v) |sv| (if (sv == .string) sv.string else null) else null,
                    .visible = compileTimeToBoolean(jsonGet(m, "visible") orelse .{ .bool = false }),
                });
            }
        }
    }
    var extensions = ArrayList([]const u8).empty;
    if (jsonGet(raw, "extensions")) |ev| {
        if (ev == .array) {
            for (ev.array.items) |e| {
                if (e == .string) try extensions.append(alloc, e.string);
            }
        }
    }
    return .{
        .targets = try targets.toOwnedSlice(alloc),
        .monitors = try monitors.toOwnedSlice(alloc),
        .extensions = try extensions.toOwnedSlice(alloc),
        .assets = assets,
    };
}

/// Parse `.sb3` zip bytes or raw `project.json` bytes into `Sb3Project`.
/// `alloc` should be an arena allocator.
pub fn parseSb3Project(alloc: Allocator, input: []const u8) CompileError!Sb3Project {
    if (isZipBytes(input)) {
        const unzipped = try unzipSb3(alloc, input);
        return parseSb3ProjectInner(alloc, unzipped.project_json, unzipped.assets);
    }
    return parseSb3ProjectInner(alloc, input, StringHashMap([]const u8).init(alloc));
}

// ---------------------------------------------------------------------------
// WASM module builder. Uses the sibling `encoder.zig` builder when present
// (`WasmModuleBuilder`), otherwise the internal `ModuleBuilder` below, which
// mirrors encoder.ts exactly (type dedupe, locals run-length encoding,
// section order type/import/function/memory/global/export/code/data).
// ---------------------------------------------------------------------------

pub const ModuleBuilder = struct {
    alloc: Allocator,
    types: ArrayList(FuncType) = .empty,
    type_index_by_key: StringHashMap(u32),
    imports: ArrayList(FuncImport) = .empty,
    defined_funcs: ArrayList(DefinedFunc) = .empty,
    memories: ArrayList(MemoryDef) = .empty,
    globals: ArrayList(GlobalDef) = .empty,
    data_segments: ArrayList(DataSegmentDef) = .empty,
    exports: ArrayList(ExportDef) = .empty,
    next_func_idx: u32 = 0,

    pub const FuncType = struct { params: []const ValType, results: []const ValType };
    pub const FuncImport = struct { module: []const u8, name: []const u8, type_idx: u32 };
    pub const DefinedFunc = struct { type_idx: u32, locals: []const ValType, body: []const u8 };
    pub const MemoryDef = struct { min_pages: u32, max_pages: ?u32 };
    pub const GlobalDef = struct { type: ValType, mutable: bool, init_expr: []const u8 };
    pub const DataSegmentDef = struct { offset: u32, bytes: []const u8 };
    pub const ExportDef = struct { name: []const u8, kind: u8, index: u32 };

    pub fn init(alloc: Allocator) ModuleBuilder {
        return .{ .alloc = alloc, .type_index_by_key = StringHashMap(u32).init(alloc) };
    }

    pub fn addType(self: *ModuleBuilder, params: []const ValType, results: []const ValType) CompileError!u32 {
        var key_buf = ArrayList(u8).empty;
        defer key_buf.deinit(self.alloc);
        for (params) |pt| {
            const s = try std.fmt.allocPrint(self.alloc, "{d},", .{pt});
            defer self.alloc.free(s);
            try key_buf.appendSlice(self.alloc, s);
        }
        try key_buf.append(self.alloc, '|');
        for (results) |rt| {
            const s = try std.fmt.allocPrint(self.alloc, "{d},", .{rt});
            defer self.alloc.free(s);
            try key_buf.appendSlice(self.alloc, s);
        }
        const key = key_buf.items;
        if (self.type_index_by_key.get(key)) |idx| return idx;
        const idx: u32 = @intCast(self.types.items.len);
        try self.types.append(self.alloc, .{
            .params = try self.alloc.dupe(ValType, params),
            .results = try self.alloc.dupe(ValType, results),
        });
        try self.type_index_by_key.put(try self.alloc.dupe(u8, key), idx);
        return idx;
    }

    pub fn addImportFunc(self: *ModuleBuilder, module: []const u8, name: []const u8, params: []const ValType, results: []const ValType) CompileError!u32 {
        const type_idx = try self.addType(params, results);
        const func_idx = self.next_func_idx;
        self.next_func_idx += 1;
        try self.imports.append(self.alloc, .{ .module = try self.alloc.dupe(u8, module), .name = try self.alloc.dupe(u8, name), .type_idx = type_idx });
        return func_idx;
    }

    pub fn addMemory(self: *ModuleBuilder, min_pages: u32, max_pages: ?u32, export_name: ?[]const u8) CompileError!void {
        const index: u32 = @intCast(self.memories.items.len);
        try self.memories.append(self.alloc, .{ .min_pages = min_pages, .max_pages = max_pages });
        if (export_name) |en| {
            try self.exports.append(self.alloc, .{ .name = try self.alloc.dupe(u8, en), .kind = 0x02, .index = index });
        }
    }

    pub fn addGlobal(self: *ModuleBuilder, t: ValType, mutable: bool, init_expr: []const u8, export_name: ?[]const u8) CompileError!u32 {
        const index: u32 = @intCast(self.globals.items.len);
        try self.globals.append(self.alloc, .{ .type = t, .mutable = mutable, .init_expr = try self.alloc.dupe(u8, init_expr) });
        if (export_name) |en| {
            try self.exports.append(self.alloc, .{ .name = try self.alloc.dupe(u8, en), .kind = 0x03, .index = index });
        }
        return index;
    }

    pub fn addDataSegment(self: *ModuleBuilder, offset: u32, bytes: []const u8) CompileError!void {
        try self.data_segments.append(self.alloc, .{ .offset = offset, .bytes = try self.alloc.dupe(u8, bytes) });
    }

    pub fn addFunction(self: *ModuleBuilder, name: ?[]const u8, params: []const ValType, results: []const ValType, locals: []const ValType, body: []const u8, export_name: ?[]const u8) CompileError!u32 {
        const type_idx = try self.addType(params, results);
        const func_idx = self.next_func_idx;
        self.next_func_idx += 1;
        try self.defined_funcs.append(self.alloc, .{
            .type_idx = type_idx,
            .locals = try self.alloc.dupe(ValType, locals),
            .body = try self.alloc.dupe(u8, body),
        });
        const effective_export = export_name orelse name;
        if (effective_export) |en| {
            try self.exports.append(self.alloc, .{ .name = try self.alloc.dupe(u8, en), .kind = 0x00, .index = func_idx });
        }
        return func_idx;
    }

    fn encodeLocals(self: *ModuleBuilder, locals: []const ValType, out: *ArrayList(u8)) CompileError!void {
        var groups = ArrayList(struct { count: u32, type: ValType }).empty;
        defer groups.deinit(self.alloc);
        for (locals) |lt| {
            if (lt == vt_i32 or lt == vt_i64 or lt == vt_f32 or lt == vt_f64 or lt == vt_void) {
                if (groups.items.len > 0) {
                    var last = &groups.items[groups.items.len - 1];
                    if (last.type == lt) {
                        last.count += 1;
                        continue;
                    }
                }
                try groups.append(self.alloc, .{ .count = 1, .type = lt });
            } else {
                return error.InvalidWasm;
            }
        }
        try eU32(out, self.alloc, @intCast(groups.items.len));
        for (groups.items) |g| {
            try eU32(out, self.alloc, g.count);
            try out.append(self.alloc, g.type);
        }
    }

    fn encodeString(self: *ModuleBuilder, out: *ArrayList(u8), s: []const u8) CompileError!void {
        try eU32(out, self.alloc, @intCast(s.len));
        try out.appendSlice(self.alloc, s);
    }

    fn writeSection(self: *ModuleBuilder, out: *ArrayList(u8), id: u8, payload: []const u8) CompileError!void {
        try out.append(self.alloc, id);
        try eU32(out, self.alloc, @intCast(payload.len));
        try out.appendSlice(self.alloc, payload);
    }

    pub fn build(self: *ModuleBuilder) CompileError![]u8 {
        var out = ArrayList(u8).empty;
        defer out.deinit(self.alloc);
        try out.appendSlice(self.alloc, &.{ 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 });

        if (self.types.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.types.items.len));
            for (self.types.items) |t| {
                try payload.append(self.alloc, 0x60);
                try eU32(&payload, self.alloc, @intCast(t.params.len));
                try payload.appendSlice(self.alloc, t.params);
                try eU32(&payload, self.alloc, @intCast(t.results.len));
                try payload.appendSlice(self.alloc, t.results);
            }
            try self.writeSection(&out, 1, payload.items);
        }
        if (self.imports.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.imports.items.len));
            for (self.imports.items) |imp| {
                try self.encodeString(&payload, imp.module);
                try self.encodeString(&payload, imp.name);
                try payload.append(self.alloc, 0x00);
                try eU32(&payload, self.alloc, imp.type_idx);
            }
            try self.writeSection(&out, 2, payload.items);
        }
        if (self.defined_funcs.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.defined_funcs.items.len));
            for (self.defined_funcs.items) |f| try eU32(&payload, self.alloc, f.type_idx);
            try self.writeSection(&out, 3, payload.items);
        }
        if (self.memories.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.memories.items.len));
            for (self.memories.items) |m| {
                try payload.append(self.alloc, if (m.max_pages == null) @as(u8, 0x00) else @as(u8, 0x01));
                try eU32(&payload, self.alloc, m.min_pages);
                if (m.max_pages) |mp| try eU32(&payload, self.alloc, mp);
            }
            try self.writeSection(&out, 5, payload.items);
        }
        if (self.globals.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.globals.items.len));
            for (self.globals.items) |g| {
                try payload.append(self.alloc, g.type);
                try payload.append(self.alloc, if (g.mutable) @as(u8, 0x01) else @as(u8, 0x00));
                try payload.appendSlice(self.alloc, g.init_expr);
                try payload.append(self.alloc, 0x0b);
            }
            try self.writeSection(&out, 6, payload.items);
        }
        if (self.exports.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.exports.items.len));
            for (self.exports.items) |e| {
                try self.encodeString(&payload, e.name);
                try payload.append(self.alloc, e.kind);
                try eU32(&payload, self.alloc, e.index);
            }
            try self.writeSection(&out, 7, payload.items);
        }
        if (self.defined_funcs.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.defined_funcs.items.len));
            for (self.defined_funcs.items) |f| {
                var entry = ArrayList(u8).empty;
                defer entry.deinit(self.alloc);
                try self.encodeLocals(f.locals, &entry);
                const body_len = entry.items.len + f.body.len + 1;
                var sized = ArrayList(u8).empty;
                defer sized.deinit(self.alloc);
                try eU32(&sized, self.alloc, @intCast(body_len));
                try sized.appendSlice(self.alloc, entry.items);
                try sized.appendSlice(self.alloc, f.body);
                try sized.append(self.alloc, 0x0b);
                try payload.appendSlice(self.alloc, sized.items);
            }
            try self.writeSection(&out, 10, payload.items);
        }
        if (self.data_segments.items.len > 0) {
            var payload = ArrayList(u8).empty;
            defer payload.deinit(self.alloc);
            try eU32(&payload, self.alloc, @intCast(self.data_segments.items.len));
            for (self.data_segments.items) |seg| {
                try payload.append(self.alloc, 0x00);
                try eI32Const(&payload, self.alloc, @bitCast(seg.offset));
                try payload.append(self.alloc, 0x0b);
                try eU32(&payload, self.alloc, @intCast(seg.bytes.len));
                try payload.appendSlice(self.alloc, seg.bytes);
            }
            try self.writeSection(&out, 11, payload.items);
        }
        return out.toOwnedSlice(self.alloc);
    }
};

/// Active builder type: sibling encoder builder when available.
pub const Builder = if (@hasDecl(encoder_mod, "WasmModuleBuilder")) encoder_mod.WasmModuleBuilder else ModuleBuilder;

fn derefFnType(comptime T: type) type {
    const info = @typeInfo(T);
    return if (info == .pointer) info.pointer.child else T;
}

fn fnParamType(comptime FnT: type, comptime idx: usize) type {
    const info = @typeInfo(derefFnType(FnT));
    return switch (info) {
        .@"fn" => |f| f.params[idx].type orelse struct {},
        else => struct {},
    };
}

fn fnParamCount(comptime FnT: type) usize {
    const info = @typeInfo(derefFnType(FnT));
    return switch (info) {
        .@"fn" => |f| f.params.len,
        else => 0,
    };
}

fn builderElemType(comptime method: anytype, comptime param_idx: usize) type {
    const ptype = fnParamType(@TypeOf(method), param_idx);
    if (@typeInfo(ptype) == .pointer) {
        const ptr_info = @typeInfo(ptype).pointer;
        if (ptr_info.size == .slice) return ptr_info.child;
    }
    return ptype;
}

fn adaptValTypes(alloc: Allocator, types: []const ValType, comptime Elem: type) ![]const Elem {
    if (Elem == ValType) return types;
    var out = try alloc.alloc(Elem, types.len);
    for (types, 0..) |t, i| {
        out[i] = switch (@typeInfo(Elem)) {
            .@"enum" => @enumFromInt(t),
            .int => @intCast(t),
            else => unreachable,
        };
    }
    return out;
}

fn bAddImportFunc(b: *Builder, alloc: Allocator, module: []const u8, name: []const u8, params: []const ValType, results: []const ValType) CompileError!u32 {
    const PE = builderElemType(&Builder.addImportFunc, 3);
    const RE = builderElemType(&Builder.addImportFunc, 4);
    const r = b.addImportFunc(module, name, try adaptValTypes(alloc, params, PE), try adaptValTypes(alloc, results, RE));
    return r;
}

fn bAddMemory(b: *Builder, min_pages: u32, max_pages: ?u32, export_name: ?[]const u8) CompileError!void {
    const r = b.addMemory(min_pages, max_pages, export_name);
    switch (@typeInfo(@TypeOf(r))) {
        .error_union => try r,
        else => {},
    }
}

fn bAddGlobal(b: *Builder, alloc: Allocator, t: ValType, mutable: bool, init_expr: []const u8, export_name: ?[]const u8) CompileError!u32 {
    _ = alloc;
    const TE = builderElemType(&Builder.addGlobal, 1);
    const tv: TE = switch (@typeInfo(TE)) {
        .@"enum" => @enumFromInt(t),
        else => @as(TE, @intCast(t)),
    };
    const r = b.addGlobal(tv, mutable, init_expr, export_name);
    return r;
}

fn bAddDataSegment(b: *Builder, offset: u32, bytes: []const u8) CompileError!void {
    const r = b.addDataSegment(offset, bytes);
    switch (@typeInfo(@TypeOf(r))) {
        .error_union => try r,
        else => {},
    }
}

fn bAddFunction(b: *Builder, alloc: Allocator, name: ?[]const u8, params: []const ValType, results: []const ValType, locals: []const ValType, body: []const u8, export_name: ?[]const u8) CompileError!u32 {
    const PE = builderElemType(&Builder.addFunction, 2);
    const RE = builderElemType(&Builder.addFunction, 3);
    const LE = builderElemType(&Builder.addFunction, 4);
    const r = b.addFunction(name, try adaptValTypes(alloc, params, PE), try adaptValTypes(alloc, results, RE), try adaptValTypes(alloc, locals, LE), body, export_name);
    return r;
}

fn bBuild(b: *Builder) CompileError![]u8 {
    const r = b.build();
    return r;
}

// ---------------------------------------------------------------------------
// Instruction emitters (append to a byte list; opcodes from encoder.ts).
// ---------------------------------------------------------------------------

const OP = struct {
    const unreachable_op: u8 = 0x00;
    const nop: u8 = 0x01;
    const block: u8 = 0x02;
    const loop: u8 = 0x03;
    const if_op: u8 = 0x04;
    const else_op: u8 = 0x05;
    const end: u8 = 0x0b;
    const br: u8 = 0x0c;
    const br_if: u8 = 0x0d;
    const br_table: u8 = 0x0e;
    const return_op: u8 = 0x0f;
    const call: u8 = 0x10;
    const drop: u8 = 0x1a;
    const select: u8 = 0x1b;
    const local_get: u8 = 0x20;
    const local_set: u8 = 0x21;
    const local_tee: u8 = 0x22;
    const global_get: u8 = 0x23;
    const global_set: u8 = 0x24;
    const i32_load: u8 = 0x28;
    const i64_load: u8 = 0x29;
    const f64_load: u8 = 0x2b;
    const i32_load8_u: u8 = 0x2d;
    const i32_load16_u: u8 = 0x2f;
    const i32_store: u8 = 0x36;
    const i64_store: u8 = 0x37;
    const f64_store: u8 = 0x39;
    const i32_store8: u8 = 0x3a;
    const i32_store16: u8 = 0x3b;
    const memory_size: u8 = 0x3f;
    const memory_grow: u8 = 0x40;
    const i32_const: u8 = 0x41;
    const i64_const: u8 = 0x42;
    const f64_const: u8 = 0x44;
    const i32_eqz: u8 = 0x45;
    const i32_eq: u8 = 0x46;
    const i32_ne: u8 = 0x47;
    const i32_lt_s: u8 = 0x48;
    const i32_lt_u: u8 = 0x49;
    const i32_gt_s: u8 = 0x4a;
    const i32_gt_u: u8 = 0x4b;
    const i32_le_s: u8 = 0x4c;
    const i32_le_u: u8 = 0x4d;
    const i32_ge_s: u8 = 0x4e;
    const i32_ge_u: u8 = 0x4f;
    const i64_eqz: u8 = 0x50;
    const i64_eq: u8 = 0x51;
    const i64_ne: u8 = 0x52;
    const f64_eq: u8 = 0x61;
    const f64_ne: u8 = 0x62;
    const f64_lt: u8 = 0x63;
    const f64_gt: u8 = 0x64;
    const f64_le: u8 = 0x65;
    const f64_ge: u8 = 0x66;
    const i32_add: u8 = 0x6a;
    const i32_max_s: u8 = 0x77;
    const i32_min_s: u8 = 0x78;
    const i32_sub: u8 = 0x6b;
    const i32_mul: u8 = 0x6c;
    const i32_div_s: u8 = 0x6d;
    const i32_div_u: u8 = 0x6e;
    const i32_rem_s: u8 = 0x6f;
    const i32_rem_u: u8 = 0x70;
    const i32_and: u8 = 0x71;
    const i32_or: u8 = 0x72;
    const i32_xor: u8 = 0x73;
    const i32_shl: u8 = 0x74;
    const i32_shr_s: u8 = 0x75;
    const i32_shr_u: u8 = 0x76;
    const i64_add: u8 = 0x7c;
    const i64_sub: u8 = 0x7d;
    const i64_mul: u8 = 0x7e;
    const i64_and: u8 = 0x83;
    const i64_or: u8 = 0x84;
    const i64_xor: u8 = 0x85;
    const i64_shl: u8 = 0x86;
    const i64_shr_s: u8 = 0x87;
    const i64_shr_u: u8 = 0x88;
    const f64_abs: u8 = 0x99;
    const f64_neg: u8 = 0x9a;
    const f64_ceil: u8 = 0x9b;
    const f64_floor: u8 = 0x9c;
    const f64_trunc: u8 = 0x9d;
    const f64_nearest: u8 = 0x9e;
    const f64_sqrt: u8 = 0x9f;
    const f64_add: u8 = 0xa0;
    const f64_sub: u8 = 0xa1;
    const f64_mul: u8 = 0xa2;
    const f64_div: u8 = 0xa3;
    const i32_wrap_i64: u8 = 0xa7;
    const i32_trunc_f64_s: u8 = 0xaa;
    const i64_extend_i32_s: u8 = 0xac;
    const i64_extend_i32_u: u8 = 0xad;
    const f64_convert_i32_s: u8 = 0xb7;
    const f64_convert_i32_u: u8 = 0xb8;
    const f64_convert_i64_u: u8 = 0xba;
    const i64_reinterpret_f64: u8 = 0xbd;
    const f64_reinterpret_i64: u8 = 0xbf;
};

fn eU32(out: *ArrayList(u8), alloc: Allocator, value: u32) CompileError!void {
    var remaining = value;
    while (true) {
        var byte: u8 = @intCast(remaining & 0x7f);
        remaining >>= 7;
        if (remaining != 0) byte |= 0x80;
        try out.append(alloc, byte);
        if (remaining == 0) break;
    }
}

fn eS32(out: *ArrayList(u8), alloc: Allocator, value_in: i32) CompileError!void {
    var value = value_in;
    while (true) {
        var byte: u8 = @intCast(@as(u32, @bitCast(value)) & 0x7f);
        value >>= 7;
        const sign_bit_set = (byte & 0x40) != 0;
        if ((value == 0 and !sign_bit_set) or (value == -1 and sign_bit_set)) {
            try out.append(alloc, byte);
            break;
        }
        byte |= 0x80;
        try out.append(alloc, byte);
    }
}

fn eS64(out: *ArrayList(u8), alloc: Allocator, value_in: i64) CompileError!void {
    var value = value_in;
    while (true) {
        var byte: u8 = @intCast(@as(u64, @bitCast(value)) & 0x7f);
        value >>= 7;
        const sign_bit_set = (byte & 0x40) != 0;
        if ((value == 0 and !sign_bit_set) or (value == -1 and sign_bit_set)) {
            try out.append(alloc, byte);
            break;
        }
        byte |= 0x80;
        try out.append(alloc, byte);
    }
}

fn eF64(out: *ArrayList(u8), alloc: Allocator, value: f64) CompileError!void {
    var buf: [8]u8 = undefined;
    std.mem.writeInt(u64, &buf, @bitCast(value), .little);
    try out.appendSlice(alloc, &buf);
}

fn eOp(out: *ArrayList(u8), alloc: Allocator, opcode: u8) CompileError!void {
    try out.append(alloc, opcode);
}

fn eBlockType(out: *ArrayList(u8), alloc: Allocator, block_type: ValType) CompileError!void {
    try out.append(alloc, block_type);
}

fn eBlock(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.block);
    try eBlockType(out, alloc, vt_void);
}
fn eLoop(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.loop);
    try eBlockType(out, alloc, vt_void);
}
fn eIf(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.if_op);
    try eBlockType(out, alloc, vt_void);
}
fn eIfT(out: *ArrayList(u8), alloc: Allocator, block_type: ValType) CompileError!void {
    try eOp(out, alloc, OP.if_op);
    try eBlockType(out, alloc, block_type);
}
fn eElse(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.else_op);
}
fn eEnd(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.end);
}
fn eBr(out: *ArrayList(u8), alloc: Allocator, depth: u32) CompileError!void {
    try eOp(out, alloc, OP.br);
    try eU32(out, alloc, depth);
}
fn eBrIf(out: *ArrayList(u8), alloc: Allocator, depth: u32) CompileError!void {
    try eOp(out, alloc, OP.br_if);
    try eU32(out, alloc, depth);
}
fn eBrTable(out: *ArrayList(u8), alloc: Allocator, targets: []const u32, default_target: u32) CompileError!void {
    try eOp(out, alloc, OP.br_table);
    try eU32(out, alloc, @intCast(targets.len));
    for (targets) |t| try eU32(out, alloc, t);
    try eU32(out, alloc, default_target);
}
fn eReturn(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.return_op);
}
fn eCall(out: *ArrayList(u8), alloc: Allocator, func_idx: u32) CompileError!void {
    try eOp(out, alloc, OP.call);
    try eU32(out, alloc, func_idx);
}
fn eDrop(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.drop);
}
fn eSelect(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.select);
}
fn eUnreachable(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.unreachable_op);
}
fn eLocalGet(out: *ArrayList(u8), alloc: Allocator, idx: u32) CompileError!void {
    try eOp(out, alloc, OP.local_get);
    try eU32(out, alloc, idx);
}
fn eLocalSet(out: *ArrayList(u8), alloc: Allocator, idx: u32) CompileError!void {
    try eOp(out, alloc, OP.local_set);
    try eU32(out, alloc, idx);
}
fn eLocalTee(out: *ArrayList(u8), alloc: Allocator, idx: u32) CompileError!void {
    try eOp(out, alloc, OP.local_tee);
    try eU32(out, alloc, idx);
}
fn eGlobalGet(out: *ArrayList(u8), alloc: Allocator, idx: u32) CompileError!void {
    try eOp(out, alloc, OP.global_get);
    try eU32(out, alloc, idx);
}
fn eGlobalSet(out: *ArrayList(u8), alloc: Allocator, idx: u32) CompileError!void {
    try eOp(out, alloc, OP.global_set);
    try eU32(out, alloc, idx);
}
fn eI32Const(out: *ArrayList(u8), alloc: Allocator, v: i32) CompileError!void {
    try eOp(out, alloc, OP.i32_const);
    try eS32(out, alloc, v);
}
fn eI64Const(out: *ArrayList(u8), alloc: Allocator, v: i64) CompileError!void {
    try eOp(out, alloc, OP.i64_const);
    try eS64(out, alloc, v);
}
fn eF64Const(out: *ArrayList(u8), alloc: Allocator, v: f64) CompileError!void {
    try eOp(out, alloc, OP.f64_const);
    try eF64(out, alloc, v);
}
fn eMemOp(out: *ArrayList(u8), alloc: Allocator, opcode: u8, offset: u32, align_: u32) CompileError!void {
    try eOp(out, alloc, opcode);
    try eU32(out, alloc, align_);
    try eU32(out, alloc, offset);
}
fn eI32Load(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i32_load, offset, 2);
}
fn eI64Load(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i64_load, offset, 3);
}
fn eF64Load(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.f64_load, offset, 3);
}
fn eI32Load8U(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i32_load8_u, offset, 0);
}
fn eI32Load16U(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i32_load16_u, offset, 1);
}
fn eI32Store(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i32_store, offset, 2);
}
fn eI64Store(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i64_store, offset, 3);
}
fn eF64Store(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.f64_store, offset, 3);
}
fn eI32Store8(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i32_store8, offset, 0);
}
fn eI32Store16(out: *ArrayList(u8), alloc: Allocator, offset: u32) CompileError!void {
    try eMemOp(out, alloc, OP.i32_store16, offset, 1);
}
fn eMemorySize(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.memory_size);
    try out.append(alloc, 0x00);
}
fn eMemoryGrow(out: *ArrayList(u8), alloc: Allocator) CompileError!void {
    try eOp(out, alloc, OP.memory_grow);
    try out.append(alloc, 0x00);
}

// ---------------------------------------------------------------------------
// Compile context + script compiler (port of `ScriptCompiler`).
// Emission functions append WASM bytes to an `ArrayList(u8)` instead of
// returning byte arrays; semantics and instruction sequences mirror the TS.
// ---------------------------------------------------------------------------

const I32_TMP_LOCAL: u32 = 5;
const F64_TMP_LOCAL: u32 = 6;
const F64_TMP2_LOCAL: u32 = 7;
const F64_CMP_A_LOCAL: u32 = 8;
const F64_CMP_B_LOCAL: u32 = 9;
const I64_TMP_LOCAL: u32 = 10;
const I32_TMP2_LOCAL: u32 = 11;

const HelperIndices = struct {
    random_f64: u32,
    list_item_num: u32,
    list_replace_f64: u32,
    list_add_f64: u32,
    list_clear: u32,
    list_length: u32,
    sin_deg: u32,
    cos_deg: u32,
    exp_f64: u32,
    ln_f64: u32,
    fast_pen_down: u32,
    fast_pen_up: u32,
    fast_set_pen_color: u32,
    fast_change_xy: u32,
};

/// Indices of the 25 runtime core/ops/list functions (+ 2 globals).
const RuntimeRefs = struct {
    heap_ptr_global: u32 = 0,
    cur_target_var_base: u32 = 1,
    alloc_fn: i32 = -1,
    str_flatten: i32 = -1,
    num_canonical: i32 = -1,
    parse_str_to_num: i32 = -1,
    val_to_number: i32 = -1,
    val_to_bool: i32 = -1,
    int_to_str: i32 = -1,
    val_to_string: i32 = -1,
    str_concat: i32 = -1,
    str_length: i32 = -1,
    str_letter_of: i32 = -1,
    str_contains: i32 = -1,
    val_compare: i32 = -1,
    scratch_mod: i32 = -1,
    scratch_round: i32 = -1,
    list_clear_fn: i32 = -1,
    list_length_fn: i32 = -1,
    list_add_fn: i32 = -1,
    list_item_num_fn: i32 = -1,
    list_replace_num_fn: i32 = -1,
    list_delete_num_fn: i32 = -1,
    list_insert_num_fn: i32 = -1,
    list_index_of_fn: i32 = -1,
    list_contains_fn: i32 = -1,
};

const CompileCtx = struct {
    alloc: Allocator,
    project: *const Sb3Project,
    stage_index: usize,
    scripts: []CompiledScript,
    memory_layout: *MemoryLayout,
    memory_var_by_key: StringHashMap(*const MemoryVarLayout),
    memory_list_by_key: StringHashMap(*const MemoryListLayout),
    helpers: HelperIndices,
    core: RuntimeRefs = .{},
    direct_proc_func_idx: std.AutoHashMap(usize, u32),
    direct_proc_has_loop: std.AutoHashMap(usize, bool),
    direct_proc_is_recursive: std.AutoHashMap(usize, bool),
    project_non_numeric_vars: StringHashMap(void),
    project_numeric_only_lists: StringHashMap(void),
    /// Vars whose initial value and every write are provably numeric
    /// (greatest fixed point, see `computeProjectNumericOnlyLists`).
    /// Keys are `varLayoutKey` strings. Enables canonical-numeric storage
    /// on `set` and numeric-only list qualification through variables.
    project_numeric_vars: StringHashMap(void),
    static_pool: *WasmStaticStringPool,
    script_func_base: u32,
    constants: *ArrayList(ConstantValue),
    const_map: StringHashMap(u32),
    const_handle_map: StringHashMap(i32),
    next_const_handle: i32 = 3,
    proc_by_target_code: StringHashMap(usize),
    proc_by_code: StringHashMap(usize),

    fn constIndex(self: *CompileCtx, value: JsonValue) CompileError!u32 {
        const key = try jsonToKeyString(self.alloc, value);
        if (self.const_map.get(key)) |idx| return idx;
        const idx: u32 = @intCast(self.constants.items.len);
        try self.constants.append(self.alloc, jsonToConstant(value));
        try self.const_map.put(key, idx);
        return idx;
    }

    fn constHandleIndex(self: *CompileCtx, value: JsonValue) CompileError!i32 {
        const key = try jsonToKeyString(self.alloc, value);
        _ = try self.constIndex(value);
        if (self.const_handle_map.get(key)) |h| return h;
        var handle: i32 = undefined;
        if (value == .bool) {
            handle = if (value.bool) 1 else 2;
        } else {
            handle = self.next_const_handle;
            self.next_const_handle += 1;
        }
        try self.const_handle_map.put(key, handle);
        return handle;
    }

    fn resolveProcedure(self: *const CompileCtx, from_target_index: usize, code: []const u8) ?usize {
        const key = std.fmt.allocPrint(self.alloc, "{d}:{s}", .{ from_target_index, code }) catch return null;
        if (self.proc_by_target_code.get(key)) |idx| return idx;
        return self.proc_by_code.get(code);
    }
};

fn jsonToConstant(v: JsonValue) ConstantValue {
    return switch (v) {
        .bool => |b| .{ .boolean = b },
        .integer => |i| .{ .number = @floatFromInt(i) },
        .float => |f| .{ .number = f },
        .string => |s| .{ .string = s },
        .null => .null_value,
        else => .{ .json = v },
    };
}

const InputSpec = struct {
    block_id: ?[]const u8 = null,
    literal: ?JsonValue = null,
    has_literal: bool = false,
    primitive_type: ?i64 = null,
};

const Node = union(enum) {
    exec: struct { block: *const Sb3Block, next: i32 },
    wait: struct { block: *const Sb3Block, slot: i32, next: i32 },
    wait_until: struct { block: *const Sb3Block, next: i32 },
    glide: struct { block: *const Sb3Block, slot: i32, next: i32 },
    broadcast_wait: struct { block: *const Sb3Block, slot: i32, next: i32 },
    ask_wait: struct { block: *const Sb3Block, slot: i32, next: i32 },
    sound_until: struct { block: *const Sb3Block, slot: i32, next: i32 },
    jump_cond: struct { cond_id: ?[]const u8, cond_spec: ?InputSpec, then_pc: i32, else_pc: i32 },
    jump: struct { target: i32 },
    yield_jump: struct { target: i32 },
    repeat_init: struct { block: *const Sb3Block, counter_slot: i32, limit_slot: i32, next: i32 },
    repeat_head: struct { counter_slot: i32, limit_slot: i32, body_pc: i32, after_pc: i32 },
    repeat_tail: struct { counter_slot: i32, limit_slot: i32, head_pc: i32, after_pc: i32 },
    for_each_init: struct { block: *const Sb3Block, idx_slot: i32, len_slot: i32, next: i32 },
    for_each_head: struct { idx_slot: i32, len_slot: i32, body_pc: i32, after_pc: i32 },
    for_each_set: struct { block: *const Sb3Block, idx_slot: i32, next: i32 },
    for_each_tail: struct { idx_slot: i32, len_slot: i32, head_pc: i32, after_pc: i32 },
    for_init: struct { block: *const Sb3Block, counter_slot: i32, to_slot: i32, by_slot: i32, next: i32 },
    for_head: struct { counter_slot: i32, to_slot: i32, by_slot: i32, body_pc: i32, after_pc: i32 },
    for_tail: struct { counter_slot: i32, to_slot: i32, by_slot: i32, head_pc: i32, after_pc: i32 },
    call: struct { block: *const Sb3Block, callee: usize, callee_slot: i32, next: i32, resume_pc: i32 },
    call_resume: struct { callee: usize, callee_slot: i32, next: i32 },
    stop: struct { block: *const Sb3Block, next: i32 },
    delete_clone: struct { next: i32 },
    done,
};

const Compiler = struct {
    alloc: Allocator,
    ctx: *CompileCtx,
    target: *const Sb3Target,
    target_index: usize,
    script_index: usize,
    arg_defs: []const ArgDef,
    nodes: ArrayList(Node) = .empty,
    next_slot: i32 = 1,
    arg_slots_by_name: StringHashMap(i32),
    arg_slots_by_reporter: StringHashMap(i32),
    frame_ref_slots: ArrayList(i32) = .empty,
    i32_tmp_local: u32 = I32_TMP_LOCAL,
    f64_tmp_local: u32 = F64_TMP_LOCAL,
    f64_tmp2_local: u32 = F64_TMP2_LOCAL,
    f64_cmp_a_local: u32 = F64_CMP_A_LOCAL,
    f64_cmp_b_local: u32 = F64_CMP_B_LOCAL,
    i64_tmp_local: u32 = I64_TMP_LOCAL,
    i32_tmp2_local: u32 = I32_TMP2_LOCAL,
    direct_mode: bool = false,
    direct_arg_locals: StringHashMap(u32),
    direct_extra_locals: ArrayList(ValType) = .empty,
    direct_next_local: u32 = 0,
    direct_tick_local: u32 = 0,
    is_warp: bool = false,
    direct_promoted_locals: StringHashMap(u32),
    direct_promoted_layouts: StringHashMap(*const MemoryVarLayout),
    direct_inline_depth: u32 = 0,
    /// Enclosing direct-loop depth (0 = outermost). Statically bounded
    /// inner loops skip the per-iteration warp watchdog (P8): the
    /// outermost loop (or any unbounded loop) still ticks.
    direct_loop_depth: u32 = 0,

    fn init(alloc: Allocator, target: *const Sb3Target, ctx: *CompileCtx, arg_defs: []const ArgDef, target_index: usize, script_index: usize) Compiler {
        var c = Compiler{
            .alloc = alloc,
            .ctx = ctx,
            .target = target,
            .target_index = target_index,
            .script_index = script_index,
            .arg_defs = arg_defs,
            .arg_slots_by_name = StringHashMap(i32).init(alloc),
            .arg_slots_by_reporter = StringHashMap(i32).init(alloc),
            .direct_arg_locals = StringHashMap(u32).init(alloc),
            .direct_promoted_locals = StringHashMap(u32).init(alloc),
            .direct_promoted_layouts = StringHashMap(*const MemoryVarLayout).init(alloc),
        };
        for (arg_defs) |a| {
            c.arg_slots_by_name.put(a.name, a.slot) catch {};
            c.next_slot = @max(c.next_slot, a.slot + 1);
        }
        return c;
    }

    fn allocSlot(self: *Compiler) i32 {
        defer self.next_slot += 1;
        return self.next_slot;
    }

    fn frameSlotCount(self: *const Compiler) i32 {
        return self.next_slot;
    }

    fn blockById(self: *Compiler, id: []const u8) CompileError!*const Sb3Block {
        return self.target.blockById(id) orelse error.MissingBlock;
    }

    fn fieldVal(self: *Compiler, block: *const Sb3Block, name: []const u8) ?JsonValue {
        _ = self;
        const f = block.fields.get(name) orelse return null;
        if (f.len == 0) return null;
        return f[0];
    }

    fn fieldStr(self: *Compiler, block: *const Sb3Block, name: []const u8, fallback: []const u8) ![]const u8 {
        const v = self.fieldVal(block, name) orelse return fallback;
        return jsonScalarToString(self.alloc, v);
    }

    fn fieldVarToken(self: *Compiler, block: *const Sb3Block, name: []const u8) JsonValue {
        _ = self;
        const f = block.fields.get(name) orelse return .{ .string = "" };
        if (f.len == 0) return .{ .string = "" };
        if (f.len >= 2) return f[1];
        return f[0];
    }

    fn tokenText(self: *Compiler, token: JsonValue) ![]const u8 {
        return jsonScalarToString(self.alloc, token);
    }

    fn inputSpec(self: *Compiler, block: *const Sb3Block, name: []const u8) InputSpec {
        const raw = block.inputs.get(name) orelse return .{};
        if (raw.len == 0) return .{};
        const second = raw[1];
        if (second == .array) {
            const arr = second.array.items;
            var ptype: ?i64 = null;
            if (arr.len > 0) {
                ptype = switch (arr[0]) {
                    .integer => |i| i,
                    .float => |f| @intFromFloat(f),
                    else => null,
                };
            }
            if ((ptype == 12 or ptype == 13) and arr.len >= 3) {
                return .{ .has_literal = true, .literal = arr[2], .primitive_type = ptype };
            }
            const lit: JsonValue = if (arr.len >= 2) arr[1] else arr[0];
            return .{ .has_literal = true, .literal = lit, .primitive_type = ptype };
        }
        if (second == .string) {
            if (self.target.blockById(second.string) != null) {
                return .{ .block_id = second.string };
            }
            if (raw.len > 0 and raw[0] == .integer and raw[0].integer == 3) {
                return .{ .has_literal = true, .literal = second };
            }
            return .{ .block_id = second.string };
        }
        if (second == .null and raw.len < 2) return .{};
        return .{ .has_literal = true, .literal = second };
    }

    fn pushNode(self: *Compiler, node: Node) CompileError!i32 {
        try self.nodes.append(self.alloc, node);
        return @intCast(self.nodes.items.len - 1);
    }

    fn compileChain(self: *Compiler, first_id: ?[]const u8, continuation: i32) CompileError!i32 {
        const first = first_id orelse return continuation;
        var chain = ArrayList([]const u8).empty;
        defer chain.deinit(self.alloc);
        var seen = StringHashMap(void).init(self.alloc);
        var cur: ?[]const u8 = first;
        while (cur) |id| {
            if (seen.contains(id)) return error.Cycle;
            try seen.put(id, {});
            const b = try self.blockById(id);
            try chain.append(self.alloc, id);
            if (chain.items.len > 100000) return error.Cycle;
            cur = b.next;
        }
        var next_pc = continuation;
        var i: usize = chain.items.len;
        while (i > 0) {
            i -= 1;
            next_pc = try self.buildStatement(try self.blockById(chain.items[i]), next_pc);
        }
        return next_pc;
    }

    fn substackEntry(self: *Compiler, block: *const Sb3Block, input_name: []const u8, continuation: i32) CompileError!i32 {
        const spec = self.inputSpec(block, input_name);
        if (spec.block_id) |bid| return self.compileChain(bid, continuation);
        return continuation;
    }

    fn buildStatement(self: *Compiler, block: *const Sb3Block, next_pc: i32) CompileError!i32 {
        const op = block.opcode;
        if (isHatOpcode(op)) return next_pc;

        if (std.mem.eql(u8, op, "control_if")) {
            const then_pc = try self.substackEntry(block, "SUBSTACK", next_pc);
            const cond_spec = self.inputSpec(block, "CONDITION");
            return self.pushNode(.{ .jump_cond = .{ .cond_id = cond_spec.block_id, .cond_spec = cond_spec, .then_pc = then_pc, .else_pc = next_pc } });
        }
        if (std.mem.eql(u8, op, "control_if_else")) {
            const else_pc = try self.substackEntry(block, "SUBSTACK2", next_pc);
            const then_pc = try self.substackEntry(block, "SUBSTACK", next_pc);
            const cond_spec = self.inputSpec(block, "CONDITION");
            return self.pushNode(.{ .jump_cond = .{ .cond_id = cond_spec.block_id, .cond_spec = cond_spec, .then_pc = then_pc, .else_pc = else_pc } });
        }
        if (std.mem.eql(u8, op, "control_repeat")) {
            const counter_slot = self.allocSlot();
            const limit_slot = self.allocSlot();
            const tail_idx = try self.pushNode(.{ .repeat_tail = .{ .counter_slot = counter_slot, .limit_slot = limit_slot, .head_pc = -1, .after_pc = next_pc } });
            const body_pc = try self.substackEntry(block, "SUBSTACK", tail_idx);
            const head_idx = try self.pushNode(.{ .repeat_head = .{ .counter_slot = counter_slot, .limit_slot = limit_slot, .body_pc = body_pc, .after_pc = next_pc } });
            self.nodes.items[@intCast(tail_idx)].repeat_tail.head_pc = head_idx;
            return self.pushNode(.{ .repeat_init = .{ .block = block, .counter_slot = counter_slot, .limit_slot = limit_slot, .next = head_idx } });
        }
        if (std.mem.eql(u8, op, "control_forever")) {
            const tail_idx = try self.pushNode(.{ .yield_jump = .{ .target = -1 } });
            const body_pc = try self.substackEntry(block, "SUBSTACK", tail_idx);
            self.nodes.items[@intCast(tail_idx)].yield_jump.target = body_pc;
            return body_pc;
        }
        if (std.mem.eql(u8, op, "control_repeat_until")) {
            const tail_idx = try self.pushNode(.{ .yield_jump = .{ .target = -1 } });
            const body_pc = try self.substackEntry(block, "SUBSTACK", tail_idx);
            const cond_spec = self.inputSpec(block, "CONDITION");
            const head_idx = try self.pushNode(.{ .jump_cond = .{ .cond_id = cond_spec.block_id, .cond_spec = cond_spec, .then_pc = next_pc, .else_pc = body_pc } });
            self.nodes.items[@intCast(tail_idx)].yield_jump.target = head_idx;
            return head_idx;
        }
        if (std.mem.eql(u8, op, "control_while")) {
            const tail_idx = try self.pushNode(.{ .yield_jump = .{ .target = -1 } });
            const body_pc = try self.substackEntry(block, "SUBSTACK", tail_idx);
            const cond_spec = self.inputSpec(block, "CONDITION");
            const head_idx = try self.pushNode(.{ .jump_cond = .{ .cond_id = cond_spec.block_id, .cond_spec = cond_spec, .then_pc = body_pc, .else_pc = next_pc } });
            self.nodes.items[@intCast(tail_idx)].yield_jump.target = head_idx;
            return head_idx;
        }
        if (std.mem.eql(u8, op, "control_for_each")) {
            const idx_slot = self.allocSlot();
            const len_slot = self.allocSlot();
            const tail_idx = try self.pushNode(.{ .for_each_tail = .{ .idx_slot = idx_slot, .len_slot = len_slot, .head_pc = -1, .after_pc = next_pc } });
            const body_pc = try self.substackEntry(block, "SUBSTACK", tail_idx);
            const set_idx = try self.pushNode(.{ .for_each_set = .{ .block = block, .idx_slot = idx_slot, .next = body_pc } });
            const head_idx = try self.pushNode(.{ .for_each_head = .{ .idx_slot = idx_slot, .len_slot = len_slot, .body_pc = set_idx, .after_pc = next_pc } });
            self.nodes.items[@intCast(tail_idx)].for_each_tail.head_pc = head_idx;
            return self.pushNode(.{ .for_each_init = .{ .block = block, .idx_slot = idx_slot, .len_slot = len_slot, .next = head_idx } });
        }
        if (std.mem.eql(u8, op, "control_for")) {
            const counter_slot = self.allocSlot();
            const to_slot = self.allocSlot();
            const by_slot = self.allocSlot();
            const tail_idx = try self.pushNode(.{ .for_tail = .{ .counter_slot = counter_slot, .to_slot = to_slot, .by_slot = by_slot, .head_pc = -1, .after_pc = next_pc } });
            const body_pc = try self.substackEntry(block, "SUBSTACK", tail_idx);
            const head_idx = try self.pushNode(.{ .for_head = .{ .counter_slot = counter_slot, .to_slot = to_slot, .by_slot = by_slot, .body_pc = body_pc, .after_pc = next_pc } });
            self.nodes.items[@intCast(tail_idx)].for_tail.head_pc = head_idx;
            return self.pushNode(.{ .for_init = .{ .block = block, .counter_slot = counter_slot, .to_slot = to_slot, .by_slot = by_slot, .next = head_idx } });
        }
        if (std.mem.eql(u8, op, "control_wait")) {
            return self.pushNode(.{ .wait = .{ .block = block, .slot = self.allocSlot(), .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "control_wait_until")) {
            return self.pushNode(.{ .wait_until = .{ .block = block, .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "motion_glidesecstoxy") or std.mem.eql(u8, op, "motion_glideto")) {
            return self.pushNode(.{ .glide = .{ .block = block, .slot = self.allocSlot(), .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "event_broadcastandwait")) {
            return self.pushNode(.{ .broadcast_wait = .{ .block = block, .slot = self.allocSlot(), .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "sensing_askandwait")) {
            return self.pushNode(.{ .ask_wait = .{ .block = block, .slot = self.allocSlot(), .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "sound_playuntil") or std.mem.eql(u8, op, "sound_playuntildone")) {
            return self.pushNode(.{ .sound_until = .{ .block = block, .slot = self.allocSlot(), .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "control_stop")) {
            return self.pushNode(.{ .stop = .{ .block = block, .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "control_delete_this_clone")) {
            return self.pushNode(.{ .delete_clone = .{ .next = next_pc } });
        }
        if (std.mem.eql(u8, op, "procedures_call")) {
            const code_v = (if (block.mutation) |m| jsonGet(m, "proccode") else null) orelse JsonValue{ .string = "" };
            const code = switch (code_v) {
                .string => |s| s,
                else => try jsonScalarToString(self.alloc, code_v),
            };
            const callee = self.ctx.resolveProcedure(self.target_index, code) orelse return next_pc;
            const callee_slot = self.allocSlot();
            try self.frame_ref_slots.append(self.alloc, callee_slot);
            const resume_idx = try self.pushNode(.{ .call_resume = .{ .callee = callee, .callee_slot = callee_slot, .next = next_pc } });
            return self.pushNode(.{ .call = .{ .block = block, .callee = callee, .callee_slot = callee_slot, .next = next_pc, .resume_pc = resume_idx } });
        }
        // Default: exec node (emission validates the opcode).
        return self.pushNode(.{ .exec = .{ .block = block, .next = next_pc } });
    }
};

fn isHatOpcode(op: []const u8) bool {
    const hats = [_][]const u8{
        "event_whenflagclicked",        "event_whenkeypressed",  "event_whenbroadcastreceived",
        "event_whenbackdropswitchesto", "event_whengreaterthan", "control_start_as_clone",
        "procedures_definition",
    };
    for (hats) |h| {
        if (std.mem.eql(u8, op, h)) return true;
    }
    return false;
}

fn isMenuOpcode(op: []const u8) bool {
    if (std.mem.endsWith(u8, op, "_menu")) return true;
    const menus = [_][]const u8{ "looks_costume", "looks_backdrops", "sound_sounds_menu", "sensing_keyoptions", "sensing_of_object_menu", "sensing_touchingobjectmenu" };
    for (menus) |m| {
        if (std.mem.eql(u8, op, m)) return true;
    }
    return false;
}

fn isExprOpcode(op: []const u8) bool {
    const exprs = [_][]const u8{
        "operator_add",              "operator_subtract",                          "operator_multiply",                    "operator_divide",
        "operator_random",           "operator_gt",                                "operator_lt",                          "operator_equals",
        "operator_and",              "operator_or",                                "operator_not",                         "operator_join",
        "operator_letter_of",        "operator_length",                            "operator_contains",                    "operator_mod",
        "operator_round",            "operator_mathop",                            "motion_xposition",                     "motion_yposition",
        "motion_direction",          "motion_size",                                "motion_costumenumbername",             "looks_costumenumbername",
        "looks_backdropnumbername",  "looks_size",                                 "sensing_timer",                        "sensing_current",
        "sensing_mousex",            "sensing_mousey",                             "sensing_mousedown",                    "sensing_keypressed",
        "sensing_touchingobject",    "sensing_touchingcolor",                      "sensing_coloristouching",              "sensing_coloristouchingcolor",
        "sensing_distanceto",        "sensing_answer",                             "sensing_loudness",                     "sensing_loud",
        "sensing_username",          "sensing_dayssince2000",                      "sensing_of",                           "data_variable",
        "data_listcontents",         "data_itemoflist",                            "data_lengthoflist",                    "data_itemnumoflist",
        "data_listcontainsitem",     "procedures_argument_reporter_string_number", "procedures_argument_reporter_boolean", "argument_reporter_string_number",
        "argument_reporter_boolean", "control_get_counter",                        "sound_volume",                         "looks_ghosteffect",
        "looks_brightnesseffect",
    };
    for (exprs) |e| {
        if (std.mem.eql(u8, op, e)) return true;
    }
    return false;
}

const MATHOP1 = struct {
    fn index(name: []const u8) ?i32 {
        const table = [_]struct { name: []const u8, idx: i32 }{
            .{ .name = "abs", .idx = 0 },
            .{ .name = "floor", .idx = 1 },
            .{ .name = "ceil", .idx = 2 },
            .{ .name = "ceiling", .idx = 2 },
            .{ .name = "sqrt", .idx = 3 },
            .{ .name = "sin", .idx = 4 },
            .{ .name = "cos", .idx = 5 },
            .{ .name = "tan", .idx = 6 },
            .{ .name = "asin", .idx = 7 },
            .{ .name = "acos", .idx = 8 },
            .{ .name = "atan", .idx = 9 },
            .{ .name = "ln", .idx = 10 },
            .{ .name = "log", .idx = 11 },
            .{ .name = "exp", .idx = 12 },
            .{ .name = "e ^", .idx = 12 },
            .{ .name = "round", .idx = 13 },
            .{ .name = "10 ^", .idx = 14 },
        };
        for (table) |row| {
            if (std.mem.eql(u8, name, row.name)) return row.idx;
        }
        return null;
    }
};

fn currentUnitIndex(name_lower: []const u8) i32 {
    const table = [_]struct { name: []const u8, idx: i32 }{
        .{ .name = "year", .idx = 0 },
        .{ .name = "month", .idx = 1 },
        .{ .name = "date", .idx = 2 },
        .{ .name = "dayofweek", .idx = 3 },
        .{ .name = "hour", .idx = 4 },
        .{ .name = "minute", .idx = 5 },
        .{ .name = "second", .idx = 6 },
    };
    for (table) |row| {
        if (std.mem.eql(u8, name_lower, row.name)) return row.idx;
    }
    return -1;
}

// ----- emission helpers shared by continuation + direct modes -----

fn fbStr(s: []const u8) JsonValue {
    return .{ .string = s };
}
fn fbNum(f: f64) JsonValue {
    return .{ .float = f };
}
fn fbBool(b: bool) JsonValue {
    return .{ .bool = b };
}

fn callHost(self: *Compiler, out: *ArrayList(u8), name: []const u8) CompileError!void {
    try eCall(out, self.alloc, impIdx(name));
}

fn callCore(self: *Compiler, out: *ArrayList(u8), idx: i32) CompileError!void {
    if (idx < 0) return error.Unsupported;
    try eCall(out, self.alloc, @intCast(idx));
}

fn emitFrameSlotAddr(self: *Compiler, out: *ArrayList(u8), frame_local: u32, slot: i32, offset: u32) CompileError!void {
    try eLocalGet(out, self.alloc, frame_local);
    try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.frame_stride_bytes));
    try eOp(out, self.alloc, OP.i32_mul);
    const base: i32 = @intCast(self.ctx.memory_layout.frame_base + @as(usize, @intCast(slot)) * 16 + offset);
    try eI32Const(out, self.alloc, base);
    try eOp(out, self.alloc, OP.i32_add);
}

fn slotGetF(self: *Compiler, out: *ArrayList(u8), frame_local: u32, slot: i32) CompileError!void {
    try emitFrameSlotAddr(self, out, frame_local, slot, 0);
    try eF64Load(out, self.alloc, 0);
}

fn slotTagGet(self: *Compiler, out: *ArrayList(u8), frame_local: u32, slot: i32) CompileError!void {
    try emitFrameSlotAddr(self, out, frame_local, slot, 8);
    try eI32Load(out, self.alloc, 0);
}

fn slotHandleGet(self: *Compiler, out: *ArrayList(u8), frame_local: u32, slot: i32) CompileError!void {
    try emitFrameSlotAddr(self, out, frame_local, slot, 12);
    try eI32Load(out, self.alloc, 0);
}

fn emitVarAddr(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryVarLayout) CompileError!void {
    if (layout.is_stage) {
        try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.stage_var_base + layout.slot * 8));
    } else {
        try eGlobalGet(out, self.alloc, self.ctx.core.cur_target_var_base);
        try eI32Const(out, self.alloc, @intCast(layout.slot * 8));
        try eOp(out, self.alloc, OP.i32_add);
    }
}

fn emitVarLoadVal(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryVarLayout) CompileError!void {
    try emitVarAddr(self, out, layout);
    try eI64Load(out, self.alloc, 0);
}

fn emitVarStoreVal(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryVarLayout) CompileError!void {
    // Value (i64) must already be emitted after the address by the caller.
    _ = layout;
    try eI64Store(out, self.alloc, 0);
}

fn storeVarVal(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryVarLayout, val_out: *ArrayList(u8)) CompileError!void {
    try emitVarAddr(self, out, layout);
    try out.appendSlice(self.alloc, val_out.items);
    try eI64Store(out, self.alloc, 0);
}

fn emitListHdr(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout) CompileError!void {
    try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.list_header_base + layout.slot * 16));
}

fn varLayoutKey(alloc: Allocator, ti: usize, key: []const u8) ![]u8 {
    return std.fmt.allocPrint(alloc, "{d}:{s}", .{ ti, key });
}

fn fastVarForToken(self: *Compiler, token: JsonValue) CompileError!?*const MemoryVarLayout {
    const text = try self.tokenText(token);
    if (text.len == 0) return null;
    const stage_index = self.ctx.stage_index;
    const stage = &self.ctx.project.targets[stage_index];
    var owner: ?usize = null;
    var key: ?[]const u8 = null;
    if (stage.variableByKey(text) != null) {
        owner = stage_index;
        key = text;
    } else if (!self.target.is_stage and self.target.variableByKey(text) != null) {
        owner = self.target_index;
        key = text;
    } else {
        for (stage.variables) |v| {
            if (std.mem.eql(u8, v.name, text)) {
                owner = stage_index;
                key = v.key;
                break;
            }
        }
        if (key == null and !self.target.is_stage) {
            for (self.target.variables) |v| {
                if (std.mem.eql(u8, v.name, text)) {
                    owner = self.target_index;
                    key = v.key;
                    break;
                }
            }
        }
    }
    if (key == null or owner == null) return null;
    const map_key = try varLayoutKey(self.alloc, owner.?, key.?);
    return self.ctx.memory_var_by_key.get(map_key);
}

fn fastListForToken(self: *Compiler, token: JsonValue) CompileError!?*const MemoryListLayout {
    const text = try self.tokenText(token);
    if (text.len == 0) return null;
    const stage_index = self.ctx.stage_index;
    const stage = &self.ctx.project.targets[stage_index];
    var owner: ?usize = null;
    var key: ?[]const u8 = null;
    if (!self.target.is_stage and self.target.listByKey(text) != null) {
        owner = self.target_index;
        key = text;
    } else if (stage.listByKey(text) != null) {
        owner = stage_index;
        key = text;
    } else {
        if (!self.target.is_stage) {
            for (self.target.lists) |l| {
                if (std.mem.eql(u8, l.name, text)) {
                    owner = self.target_index;
                    key = l.key;
                    break;
                }
            }
        }
        if (key == null) {
            for (stage.lists) |l| {
                if (std.mem.eql(u8, l.name, text)) {
                    owner = stage_index;
                    key = l.key;
                    break;
                }
            }
        }
    }
    if (key == null or owner == null) return null;
    const map_key = try varLayoutKey(self.alloc, owner.?, key.?);
    return self.ctx.memory_list_by_key.get(map_key);
}

fn isProjectNumericOnlyList(self: *Compiler, layout: *const MemoryListLayout) CompileError!bool {
    const key = try varLayoutKey(self.alloc, layout.target_index, layout.key);
    return self.ctx.project_numeric_only_lists.contains(key);
}

fn fastNumericListForToken(self: *Compiler, token: JsonValue) CompileError!?*const MemoryListLayout {
    const layout = (try fastListForToken(self, token)) orelse return null;
    if (!try isProjectNumericOnlyList(self, layout)) return null;
    return layout;
}

fn directPromoKey(self: *Compiler, layout: *const MemoryVarLayout) CompileError![]u8 {
    return std.fmt.allocPrint(self.alloc, "{d}:{d}:{s}", .{ layout.target_index, @intFromBool(layout.is_stage), layout.key });
}

fn directPromotedLocalForToken(self: *Compiler, token: JsonValue) CompileError!?u32 {
    if (!self.direct_mode or self.direct_promoted_locals.count() == 0) return null;
    const layout = (try fastVarForToken(self, token)) orelse return null;
    const key = try directPromoKey(self, layout);
    return self.direct_promoted_locals.get(key);
}

fn emitValToNumberTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: i64 Val -> f64
    try eLocalTee(out, self.alloc, self.i64_tmp_local);
    try eI64Const(out, self.alloc, 48);
    try eOp(out, self.alloc, OP.i64_shr_u);
    try eOp(out, self.alloc, OP.i32_wrap_i64);
    try eI32Const(out, self.alloc, 0xfff8);
    try eOp(out, self.alloc, OP.i32_and);
    try eI32Const(out, self.alloc, 0x7ff8);
    try eOp(out, self.alloc, OP.i32_ne);
    try eIfT(out, self.alloc, vt_f64);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    try eOp(out, self.alloc, OP.f64_reinterpret_i64);
    try eElse(out, self.alloc);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    if (self.ctx.core.val_to_number >= 0) {
        try eCall(out, self.alloc, @intCast(self.ctx.core.val_to_number));
    } else {
        try callHost(self, out, "valToHandle");
        try callHost(self, out, "valNumber");
    }
    try eEnd(out, self.alloc);
}

fn emitNumCanonicalTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: f64 -> i64 Val (NaN canonicalized)
    try eLocalTee(out, self.alloc, self.f64_tmp_local);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.f64_ne);
    try eIfT(out, self.alloc, vt_i64);
    try eI64Const(out, self.alloc, VAL_NAN);
    try eElse(out, self.alloc);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.i64_reinterpret_f64);
    try eEnd(out, self.alloc);
}

fn emitNumCanonicalUncheckedTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    try eOp(out, self.alloc, OP.i64_reinterpret_f64);
}

/// Inline string length: stack i64 Val -> f64 length. Heap strings
/// (tag 0x7ff9, flat or Cons -- both store the total unit length at
/// header +0) load the length directly; VAL_EMPTY_STR is 0; every
/// other value (numbers, bools, colors) falls back to `$strLength`.
/// Callers guard `str_length >= 0` so the fallback call always exists.
fn emitStrLengthInlineTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    try eLocalTee(out, self.alloc, self.i64_tmp_local);
    try eI64Const(out, self.alloc, VAL_EMPTY_STR);
    try eOp(out, self.alloc, OP.i64_eq);
    try eIfT(out, self.alloc, vt_f64);
    try eF64Const(out, self.alloc, 0);
    try eElse(out, self.alloc);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    try eI64Const(out, self.alloc, 48);
    try eOp(out, self.alloc, OP.i64_shr_u);
    try eOp(out, self.alloc, OP.i32_wrap_i64);
    try eI32Const(out, self.alloc, 0x7ff9);
    try eOp(out, self.alloc, OP.i32_eq);
    try eIfT(out, self.alloc, vt_f64);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    try eOp(out, self.alloc, OP.i32_wrap_i64);
    try eI32Load(out, self.alloc, 0);
    try eOp(out, self.alloc, OP.f64_convert_i32_u);
    try eElse(out, self.alloc);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    try callCore(self, out, self.ctx.core.str_length);
    try eEnd(out, self.alloc);
    try eEnd(out, self.alloc);
}

fn nanZeroTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: f64 -> f64 (NaN -> 0)
    try eLocalTee(out, self.alloc, self.f64_tmp_local);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.f64_eq);
    try eIfT(out, self.alloc, vt_f64);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eElse(out, self.alloc);
    try eF64Const(out, self.alloc, 0);
    try eEnd(out, self.alloc);
}

fn emitLimitPrecisionTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: f64 -> f64 (snap to integer within 1e-9, Scratch precision)
    try eLocalSet(out, self.alloc, self.f64_tmp_local);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.f64_nearest);
    try eOp(out, self.alloc, OP.f64_sub);
    try eOp(out, self.alloc, OP.f64_abs);
    try eF64Const(out, self.alloc, 1e-9);
    try eOp(out, self.alloc, OP.f64_lt);
    try eIfT(out, self.alloc, vt_f64);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.f64_nearest);
    try eElse(out, self.alloc);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eEnd(out, self.alloc);
}

fn emitScratchModTail(self: *Compiler, out: *ArrayList(u8), check_zero: bool) CompileError!void {
    // Stack: a f64, b f64 -> Scratch floored mod (NaN when b == 0 if checked)
    try eLocalSet(out, self.alloc, self.f64_tmp2_local); // b
    try eLocalSet(out, self.alloc, self.f64_tmp_local); // a
    const body = struct {
        fn emit(s: *Compiler, o: *ArrayList(u8)) CompileError!void {
            try eLocalGet(o, s.alloc, s.f64_tmp_local);
            try eLocalGet(o, s.alloc, s.f64_tmp_local);
            try eLocalGet(o, s.alloc, s.f64_tmp2_local);
            try eOp(o, s.alloc, OP.f64_div);
            try eOp(o, s.alloc, OP.f64_floor);
            try eLocalGet(o, s.alloc, s.f64_tmp2_local);
            try eOp(o, s.alloc, OP.f64_mul);
            try eOp(o, s.alloc, OP.f64_sub);
        }
    };
    if (!check_zero) {
        try body.emit(self, out);
        return;
    }
    try eLocalGet(out, self.alloc, self.f64_tmp2_local);
    try eF64Const(out, self.alloc, 0);
    try eOp(out, self.alloc, OP.f64_eq);
    try eIfT(out, self.alloc, vt_f64);
    try eF64Const(out, self.alloc, std.math.nan(f64));
    try eElse(out, self.alloc);
    try body.emit(self, out);
    try eEnd(out, self.alloc);
}

fn emitScratchRoundTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: x f64 -> Math.round(x)
    try eLocalSet(out, self.alloc, self.f64_tmp_local);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.f64_abs);
    try eF64Const(out, self.alloc, 4503599627370496);
    try eOp(out, self.alloc, OP.f64_ge);
    try eIfT(out, self.alloc, vt_f64);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eElse(out, self.alloc);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 0.5);
    try eOp(out, self.alloc, OP.f64_add);
    try eOp(out, self.alloc, OP.f64_floor);
    try eEnd(out, self.alloc);
}

fn emitI32BoolToValTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: i32 bool -> i64 VAL_TRUE/VAL_FALSE
    try eIfT(out, self.alloc, vt_i64);
    try eI64Const(out, self.alloc, VAL_TRUE);
    try eElse(out, self.alloc);
    try eI64Const(out, self.alloc, VAL_FALSE);
    try eEnd(out, self.alloc);
}

fn emitValLiteral(self: *Compiler, out: *ArrayList(u8), value: JsonValue) CompileError!void {
    switch (value) {
        .bool => |b| try eI64Const(out, self.alloc, if (b) VAL_TRUE else VAL_FALSE),
        .integer => |i| {
            const f: f64 = @floatFromInt(i);
            try eI64Const(out, self.alloc, encodeNumberValue(f));
        },
        .float => |f| try eI64Const(out, self.alloc, encodeNumberValue(f)),
        .string => |s| {
            if (s.len == 0) {
                try eI64Const(out, self.alloc, VAL_EMPTY_STR);
            } else if (self.ctx.static_pool.lookup(s)) |pooled| {
                try eI64Const(out, self.alloc, pooled.value);
            } else {
                try constHandleEmit(self, out, value);
                try callHost(self, out, "handleToVal");
            }
        },
        .null => try eI64Const(out, self.alloc, VAL_UNDEFINED),
        else => {
            try constHandleEmit(self, out, value);
            try callHost(self, out, "handleToVal");
        },
    }
}

fn constHandleEmit(self: *Compiler, out: *ArrayList(u8), value: JsonValue) CompileError!void {
    try eI32Const(out, self.alloc, try self.ctx.constHandleIndex(value));
}

fn boolHandleEmit(self: *Compiler, out: *ArrayList(u8), v: bool) CompileError!void {
    try eI32Const(out, self.alloc, @intFromBool(v));
    try callHost(self, out, "boolValue");
}

fn blockLiteral(self: *Compiler, block: *const Sb3Block) ?JsonValue {
    _ = self;
    if (block.fields.get("TEXT")) |f| {
        if (f.len > 0) return f[0];
    }
    if (block.fields.get("VALUE")) |f| {
        if (f.len > 0) return f[0];
    }
    if (block.fields.get("COLOUR")) |f| {
        if (f.len > 0) return f[0];
    }
    if (block.fields.get("COLOR")) |f| {
        if (f.len > 0) return f[0];
    }
    var it = block.fields.iterator();
    while (it.next()) |kv| {
        if (kv.value_ptr.len > 0) return kv.value_ptr.*[0];
    }
    return null;
}

fn isShadowLiteralBlock(self: *Compiler, block: *const Sb3Block) bool {
    _ = self;
    return block.shadow or std.mem.eql(u8, block.opcode, "text") or std.mem.eql(u8, block.opcode, "math_number") or std.mem.eql(u8, block.opcode, "colour_picker");
}

fn emitFastVarNum(self: *Compiler, out: *ArrayList(u8), token: JsonValue) CompileError!bool {
    if (self.direct_mode) {
        if (try directPromotedLocalForToken(self, token)) |local| {
            try eLocalGet(out, self.alloc, local);
            return true;
        }
    }
    const layout = (try fastVarForToken(self, token)) orelse return false;
    try emitVarLoadVal(self, out, layout);
    try emitValToNumberTail(self, out);
    return true;
}

fn emitFastVarHandle(self: *Compiler, out: *ArrayList(u8), token: JsonValue) CompileError!bool {
    if (self.direct_mode) {
        if (try directPromotedLocalForToken(self, token)) |local| {
            try eLocalGet(out, self.alloc, local);
            try emitNumCanonicalUncheckedTail(self, out);
            try callHost(self, out, "valToHandle");
            return true;
        }
    }
    const layout = (try fastVarForToken(self, token)) orelse return false;
    try emitVarLoadVal(self, out, layout);
    try callHost(self, out, "valToHandle");
    return true;
}

fn emitInputSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue) CompileError!void {
    if (spec.block_id) |bid| {
        try emitExprVal(self, out, bid);
        return;
    }
    if (spec.has_literal) {
        const lit = spec.literal orelse fbStr("");
        if (spec.primitive_type == 12) {
            if (try emitFastVarHandle(self, out, lit)) return;
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "varGetH");
            return;
        }
        if (spec.primitive_type == 13) {
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "listContentsH");
            return;
        }
        try constHandleEmit(self, out, lit);
        return;
    }
    try constHandleEmit(self, out, fallback);
}

fn exprInput(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block, name: []const u8, fallback: JsonValue) CompileError!void {
    try emitInputSpec(self, out, self.inputSpec(block, name), fallback);
}

fn emitValInputSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue) CompileError!void {
    if (spec.block_id) |bid| {
        try emitValExpr(self, out, bid);
        return;
    }
    if (spec.has_literal) {
        const lit = spec.literal orelse fbStr("");
        if (spec.primitive_type == 12) {
            if (self.direct_mode) {
                if (try directPromotedLocalForToken(self, lit)) |local| {
                    try eLocalGet(out, self.alloc, local);
                    try emitNumCanonicalUncheckedTail(self, out);
                    return;
                }
            }
            if (try fastVarForToken(self, lit)) |layout| {
                try emitVarLoadVal(self, out, layout);
                return;
            }
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "varGetH");
            try callHost(self, out, "handleToVal");
            return;
        }
        if (spec.primitive_type == 13) {
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "listContentsH");
            try callHost(self, out, "handleToVal");
            return;
        }
        try emitValLiteral(self, out, lit);
        return;
    }
    try emitValLiteral(self, out, fallback);
}

fn valInput(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block, name: []const u8, fallback: JsonValue) CompileError!void {
    try emitValInputSpec(self, out, self.inputSpec(block, name), fallback);
}

fn literalStaticNumber(value: JsonValue, primitive_type: ?i64) ?struct { val: f64, may_nan: bool } {
    if (primitive_type == 12 or primitive_type == 13) return null;
    return switch (value) {
        .float => |f| if (std.math.isNan(f)) .{ .val = 0, .may_nan = true } else .{ .val = f, .may_nan = false },
        .integer => |i| .{ .val = @floatFromInt(i), .may_nan = false },
        .string => |s| blk: {
            const n = numericLiteralValue(value) orelse break :blk null;
            _ = s;
            break :blk .{ .val = n, .may_nan = false };
        },
        else => null,
    };
}

fn staticNonZeroFiniteLiteral(self: *Compiler, spec: InputSpec) ?f64 {
    if (spec.block_id == null) {
        if (!spec.has_literal) return null;
        const lit = spec.literal orelse return null;
        const n = numericLiteralValue(lit) orelse return null;
        if (n != 0 and std.math.isFinite(n)) return n;
        return null;
    }
    const b = self.target.blockById(spec.block_id.?) orelse return null;
    if (!(b.shadow or std.mem.eql(u8, b.opcode, "text") or std.mem.eql(u8, b.opcode, "math_number"))) return null;
    const lit = blockLiteral(self, b) orelse return null;
    const n = numericLiteralValue(lit) orelse return null;
    if (n != 0 and std.math.isFinite(n)) return n;
    return null;
}

fn reciprocalForDivisor(d: f64) ?f64 {
    if (d == 0 or !std.math.isFinite(d)) return null;
    const a = @abs(d);
    // Exact iff |d| is a power of two with representable reciprocal.
    const fr = std.math.frexp(a);
    const e: i32 = fr.exponent;
    if (fr.significand != 0.5) return null;
    if (e < -1022 or e > 1023) return null;
    // d = +/- 2^(e-1); reciprocal = +/- 2^-(e-1)
    const sign: f64 = if (d < 0) -1 else 1;
    return sign * std.math.exp2(@as(f64, @floatFromInt(-(e - 1))));
}

fn operandMayNaN(self: *Compiler, spec: InputSpec, fallback: JsonValue) CompileError!bool {
    if (spec.block_id == null) {
        if (spec.has_literal) {
            const lit = spec.literal orelse fallback;
            switch (lit) {
                .float => |f| return std.math.isNan(f),
                .string => |s| return std.math.isNan(jsStringToNumber(s)),
                else => return false,
            }
        }
        return false;
    }
    const b = try self.blockById(spec.block_id.?);
    if (std.mem.eql(u8, b.opcode, "data_variable")) return false;
    if (isArgReporter(b.opcode)) return !self.direct_mode;
    var tmp = ArrayList(u8).empty;
    defer tmp.deinit(self.alloc);
    var may: bool = true;
    const ok = try emitNumStaticBlock(self, &tmp, spec.block_id.?, &may);
    if (ok) return may;
    return true;
}

fn isArgReporter(op: []const u8) bool {
    return std.mem.eql(u8, op, "procedures_argument_reporter_string_number") or
        std.mem.eql(u8, op, "procedures_argument_reporter_boolean") or
        std.mem.eql(u8, op, "argument_reporter_string_number") or
        std.mem.eql(u8, op, "argument_reporter_boolean");
}

fn emitNumStaticSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue, may_nan: *bool) CompileError!bool {
    if (spec.block_id == null) {
        if (spec.has_literal) {
            const lit = spec.literal orelse fallback;
            if (spec.primitive_type == 12) {
                const ok = try emitFastVarNum(self, out, lit);
                if (ok) may_nan.* = false;
                return ok;
            }
            if (spec.primitive_type == 13) return false;
            if (literalStaticNumber(lit, spec.primitive_type)) |ln| {
                try eF64Const(out, self.alloc, ln.val);
                may_nan.* = ln.may_nan;
                return true;
            }
            return false;
        }
        if (literalStaticNumber(fallback, null)) |ln| {
            try eF64Const(out, self.alloc, ln.val);
            may_nan.* = ln.may_nan;
            return true;
        }
        return false;
    }
    return emitNumStaticBlock(self, out, spec.block_id.?, may_nan);
}

fn emitNumStaticBlock(self: *Compiler, out: *ArrayList(u8), block_id: []const u8, may_nan: *bool) CompileError!bool {
    const block = try self.blockById(block_id);
    const op = block.opcode;
    may_nan.* = false;

    if (isShadowLiteralBlock(self, block)) {
        const lit = blockLiteral(self, block) orelse fbStr("");
        if (literalStaticNumber(lit, null)) |ln| {
            try eF64Const(out, self.alloc, ln.val);
            may_nan.* = ln.may_nan;
            return true;
        }
        return false;
    }

    if (std.mem.eql(u8, op, "operator_add") or std.mem.eql(u8, op, "operator_subtract") or std.mem.eql(u8, op, "operator_multiply")) {
        const lspec = self.inputSpec(block, "NUM1");
        const rspec = self.inputSpec(block, "NUM2");
        try emitNumInputSpec(self, out, lspec, fbNum(0));
        try emitNumInputSpec(self, out, rspec, fbNum(0));
        try eOp(out, self.alloc, if (std.mem.eql(u8, op, "operator_add")) OP.f64_add else if (std.mem.eql(u8, op, "operator_subtract")) OP.f64_sub else OP.f64_mul);
        may_nan.* = (try operandMayNaN(self, lspec, fbNum(0))) or (try operandMayNaN(self, rspec, fbNum(0)));
        return true;
    }
    if (std.mem.eql(u8, op, "operator_divide")) {
        const lspec = self.inputSpec(block, "NUM1");
        const rspec = self.inputSpec(block, "NUM2");
        const l_dirty = try operandMayNaN(self, lspec, fbNum(0));
        const r_dirty = try operandMayNaN(self, rspec, fbNum(0));
        if (staticNonZeroFiniteLiteral(self, rspec)) |divisor| {
            if (reciprocalForDivisor(divisor)) |recip| {
                try emitNumInputSpec(self, out, lspec, fbNum(0));
                try eF64Const(out, self.alloc, recip);
                try eOp(out, self.alloc, OP.f64_mul);
                may_nan.* = l_dirty or r_dirty;
                return true;
            }
        }
        try emitNumInputSpec(self, out, lspec, fbNum(0));
        try emitNumInputSpec(self, out, rspec, fbNum(0));
        try eOp(out, self.alloc, OP.f64_div);
        may_nan.* = l_dirty or r_dirty or (staticNonZeroFiniteLiteral(self, rspec) == null);
        return true;
    }
    if (std.mem.eql(u8, op, "operator_random")) {
        const from_spec = self.inputSpec(block, "FROM");
        const to_spec = self.inputSpec(block, "TO");
        var tmp_f = ArrayList(u8).empty;
        defer tmp_f.deinit(self.alloc);
        var tmp_t = ArrayList(u8).empty;
        defer tmp_t.deinit(self.alloc);
        var may_f: bool = false;
        var may_t: bool = false;
        const ok_f = try emitNumStaticSpec(self, &tmp_f, from_spec, fbNum(0), &may_f);
        const ok_t = try emitNumStaticSpec(self, &tmp_t, to_spec, fbNum(10), &may_t);
        if (ok_f and ok_t) {
            const is_int: i32 = if (isIntRandomSpec(self, from_spec) and isIntRandomSpec(self, to_spec)) 1 else 0;
            try out.appendSlice(self.alloc, tmp_f.items);
            try nanZeroTail(self, out);
            try out.appendSlice(self.alloc, tmp_t.items);
            try nanZeroTail(self, out);
            try eI32Const(out, self.alloc, is_int);
            try eCall(out, self.alloc, self.ctx.helpers.random_f64);
            may_nan.* = true;
            return true;
        }
        try exprInput(self, out, block, "FROM", fbNum(0));
        try exprInput(self, out, block, "TO", fbNum(10));
        try callHost(self, out, "randomRange");
        try callHost(self, out, "valNumber");
        may_nan.* = false;
        return true;
    }
    if (std.mem.eql(u8, op, "operator_mod")) {
        const lspec = self.inputSpec(block, "NUM1");
        const rspec = self.inputSpec(block, "NUM2");
        const l_dirty = try operandMayNaN(self, lspec, fbNum(0));
        const r_dirty = try operandMayNaN(self, rspec, fbNum(0));
        const unchecked = !l_dirty and !r_dirty and (staticNonZeroFiniteLiteral(self, rspec) != null);
        try emitNumInputSpec(self, out, lspec, fbNum(0));
        try emitNumInputSpec(self, out, rspec, fbNum(0));
        try emitScratchModTail(self, out, !unchecked);
        may_nan.* = if (unchecked) false else (l_dirty or r_dirty or (staticNonZeroFiniteLiteral(self, rspec) == null));
        return true;
    }
    if (std.mem.eql(u8, op, "operator_round")) {
        try emitNumInputSpec(self, out, self.inputSpec(block, "NUM"), fbNum(0));
        try emitScratchRoundTail(self, out);
        may_nan.* = false;
        return true;
    }
    if (std.mem.eql(u8, op, "operator_mathop")) {
        const oper_raw = try self.fieldStr(block, "OPERATOR", "abs");
        var oper_buf: [32]u8 = undefined;
        const oper = lowerAsciiInto(oper_raw, &oper_buf);
        if (std.mem.eql(u8, oper, "atan2") or std.mem.eql(u8, oper, "pow")) {
            try eI32Const(out, self.alloc, if (std.mem.eql(u8, oper, "atan2")) 0 else 1);
            try emitNumInputSpec(self, out, self.inputSpec(block, "NUM1"), fbNum(0));
            try emitNumInputSpec(self, out, self.inputSpec(block, "NUM2"), fbNum(0));
            try callHost(self, out, "mathOp2F");
            may_nan.* = true;
            return true;
        }
        const idx = MATHOP1.index(oper) orelse {
            try eF64Const(out, self.alloc, 0);
            may_nan.* = false;
            return true;
        };
        try emitNumInputSpec(self, out, self.inputSpec(block, "NUM"), fbNum(0));
        if (std.mem.eql(u8, oper, "abs")) {
            try eOp(out, self.alloc, OP.f64_abs);
            may_nan.* = false;
        } else if (std.mem.eql(u8, oper, "floor")) {
            try eOp(out, self.alloc, OP.f64_floor);
            may_nan.* = false;
        } else if (std.mem.eql(u8, oper, "ceiling") or std.mem.eql(u8, oper, "ceil")) {
            try eOp(out, self.alloc, OP.f64_ceil);
            may_nan.* = false;
        } else if (std.mem.eql(u8, oper, "sqrt")) {
            try eOp(out, self.alloc, OP.f64_sqrt);
            may_nan.* = true;
        } else if (std.mem.eql(u8, oper, "sin")) {
            try eCall(out, self.alloc, self.ctx.helpers.sin_deg);
            may_nan.* = true;
        } else if (std.mem.eql(u8, oper, "cos")) {
            try eCall(out, self.alloc, self.ctx.helpers.cos_deg);
            may_nan.* = true;
        } else if (std.mem.eql(u8, oper, "e ^")) {
            try eCall(out, self.alloc, self.ctx.helpers.exp_f64);
            may_nan.* = true;
        } else if (std.mem.eql(u8, oper, "ln")) {
            try eCall(out, self.alloc, self.ctx.helpers.ln_f64);
            may_nan.* = true;
        } else {
            // mathOp1F expects (idx, x): x is already on the stack, so this
            // path needs the index below x - re-emit via tmp local.
            try eLocalSet(out, self.alloc, self.f64_tmp_local);
            try eI32Const(out, self.alloc, idx);
            try eLocalGet(out, self.alloc, self.f64_tmp_local);
            try callHost(self, out, "mathOp1F");
            may_nan.* = true;
        }
        return true;
    }
    if (std.mem.eql(u8, op, "motion_xposition")) {
        try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.sprite_xy_base));
        try eF64Load(out, self.alloc, 0);
        try emitLimitPrecisionTail(self, out);
        may_nan.* = false;
        return true;
    }
    if (std.mem.eql(u8, op, "motion_yposition")) {
        try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.sprite_xy_base + 8));
        try eF64Load(out, self.alloc, 0);
        try emitLimitPrecisionTail(self, out);
        may_nan.* = false;
        return true;
    }
    if (std.mem.eql(u8, op, "motion_direction")) {
        try callHost(self, out, "getDirection");
        return true;
    }
    if (std.mem.eql(u8, op, "motion_size") or std.mem.eql(u8, op, "looks_size")) {
        try callHost(self, out, "getSizeF");
        return true;
    }
    if (std.mem.eql(u8, op, "looks_ghosteffect")) {
        try constHandleEmit(self, out, fbStr("ghost"));
        try callHost(self, out, "getEffectF");
        return true;
    }
    if (std.mem.eql(u8, op, "looks_brightnesseffect")) {
        try constHandleEmit(self, out, fbStr("brightness"));
        try callHost(self, out, "getEffectF");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_timer")) {
        try callHost(self, out, "timerF");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_distanceto")) {
        const fb = self.fieldVal(block, "DISTANCETOMENU") orelse fbStr("");
        try exprInput(self, out, block, "DISTANCETOMENU", fb);
        try callHost(self, out, "distanceToF");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_loudness")) {
        try callHost(self, out, "loudnessF");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_dayssince2000")) {
        try callHost(self, out, "daysSince2000F");
        return true;
    }
    if (std.mem.eql(u8, op, "sound_volume")) {
        try callHost(self, out, "soundVolumeF");
        return true;
    }
    if (std.mem.eql(u8, op, "operator_length")) {
        try valInput(self, out, block, "STRING", fbStr(""));
        if (self.ctx.core.str_length >= 0) {
            // Inline tag check + direct WStr header load; $strLength
            // only for non-string values.
            try emitStrLengthInlineTail(self, out);
        } else {
            // val is on stack as i64; convert through handle path:
            try callHost(self, out, "valToHandle");
            try callHost(self, out, "lengthOf");
            try callHost(self, out, "valNumber");
        }
        may_nan.* = false;
        return true;
    }
    if (std.mem.eql(u8, op, "data_lengthoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try eI32Load(out, self.alloc, 4);
            try eOp(out, self.alloc, OP.f64_convert_i32_s);
            may_nan.* = false;
            return true;
        }
        try listTokenEmit(self, out, block);
        try callHost(self, out, "listLengthH");
        try callHost(self, out, "valNumber");
        return true;
    }
    if (std.mem.eql(u8, op, "data_itemoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        const idx_spec = self.inputSpec(block, "INDEX");
        if (try fastNumericListForToken(self, token)) |layout| {
            if (!isKeywordIndexSpec(self, idx_spec)) {
                try emitListLoadF64(self, out, layout, idx_spec);
                may_nan.* = false;
                return true;
            }
            return false;
        }
        try listTokenEmit(self, out, block);
        try emitNumInputSpec(self, out, idx_spec, fbNum(1));
        try callHost(self, out, "listItemNumF64");
        may_nan.* = true;
        return true;
    }
    if (std.mem.eql(u8, op, "data_itemnumoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try valInput(self, out, block, "ITEM", fbStr(""));
            try callCore(self, out, self.ctx.core.list_index_of_fn);
            try eOp(out, self.alloc, OP.f64_convert_i32_s);
            may_nan.* = false;
            return true;
        }
        try listTokenEmit(self, out, block);
        try exprInput(self, out, block, "ITEM", fbStr(""));
        try callHost(self, out, "listIndexOfH");
        try callHost(self, out, "valNumber");
        return true;
    }
    if (std.mem.eql(u8, op, "data_variable")) {
        const token = self.fieldVarToken(block, "VARIABLE");
        const ok = try emitFastVarNum(self, out, token);
        may_nan.* = false;
        return ok;
    }
    if (isArgReporter(op)) {
        const name = try self.fieldStr(block, "VALUE", "");
        if (self.direct_mode) {
            if (self.direct_arg_locals.get(name)) |local| {
                try eLocalGet(out, self.alloc, local);
                may_nan.* = false;
                return true;
            }
            try eF64Const(out, self.alloc, 0);
            may_nan.* = false;
            return true;
        }
        const slot = self.arg_slots_by_reporter.get(name) orelse self.arg_slots_by_name.get(name);
        if (slot) |s| {
            try slotGetF(self, out, 0, s);
            may_nan.* = true;
            return true;
        }
        try eF64Const(out, self.alloc, 0);
        may_nan.* = false;
        return true;
    }
    if (std.mem.eql(u8, op, "control_get_counter")) {
        try callHost(self, out, "counterH");
        try callHost(self, out, "valNumber");
        return true;
    }
    return false;
}

fn lowerAsciiInto(s: []const u8, buf: []u8) []const u8 {
    const n = @min(s.len, buf.len);
    for (s[0..n], 0..) |c, i| buf[i] = std.ascii.toLower(c);
    return buf[0..n];
}

fn isIntRandomSpec(self: *Compiler, spec: InputSpec) bool {
    if (spec.has_literal and spec.block_id == null) {
        const lit = spec.literal orelse return true;
        return switch (lit) {
            .string => |s| std.mem.indexOfScalar(u8, s, '.') == null,
            .integer => true,
            .float => |f| f == @trunc(f),
            else => true,
        };
    }
    if (spec.block_id) |bid| {
        const b = self.target.blockById(bid) orelse return true;
        if (b.shadow or std.mem.eql(u8, b.opcode, "text") or std.mem.eql(u8, b.opcode, "math_number")) {
            const lit = blockLiteral(self, b) orelse return true;
            return switch (lit) {
                .string => |s| std.mem.indexOfScalar(u8, s, '.') == null,
                .integer => true,
                .float => |f| f == @trunc(f),
                else => true,
            };
        }
        return false;
    }
    return true;
}

fn listTokenEmit(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block) CompileError!void {
    const token = self.fieldVarToken(block, "LIST");
    if (try emitFastListHandle(self, out, token)) return;
    try constHandleEmit(self, out, token);
}

fn emitFastListHandle(self: *Compiler, out: *ArrayList(u8), token: JsonValue) CompileError!bool {
    // No handle fast path in this port (listContents uses host var by
    // token); numeric lists go through header paths instead.
    _ = self;
    _ = out;
    _ = token;
    return false;
}

/// Numeric-only list indexed load with the index already in
/// `f64_tmp_local`: result f64 (0 when out of range). Bounds are a
/// single unsigned check `(trunc(idx) - 1) <u len` after an f64
/// guard `1 <= idx < 2^31` that keeps the trunc trap-free (NaN,
/// infinities and huge indices fail the guard); trunc towards zero
/// matches the old floor+trunc for the guarded positive range.
fn emitListLoadF64FromTmp(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout) CompileError!void {
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.f64_ge);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 2147483648);
    try eOp(out, self.alloc, OP.f64_lt);
    try eOp(out, self.alloc, OP.i32_and);
    try eIfT(out, self.alloc, vt_f64);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eI32Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.i32_sub);
    try eLocalSet(out, self.alloc, self.i32_tmp_local);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 4);
    try eOp(out, self.alloc, OP.i32_lt_u);
    try eIfT(out, self.alloc, vt_f64);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 0);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, 3);
    try eOp(out, self.alloc, OP.i32_shl);
    try eOp(out, self.alloc, OP.i32_add);
    try eF64Load(out, self.alloc, 0);
    try eElse(out, self.alloc);
    try eF64Const(out, self.alloc, 0);
    try eEnd(out, self.alloc);
    try eElse(out, self.alloc);
    try eF64Const(out, self.alloc, 0);
    try eEnd(out, self.alloc);
}

fn emitListLoadF64(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout, idx_spec: InputSpec) CompileError!void {
    // Numeric-only list: bounds-checked f64 load. Index (f64) -> tmp.
    try emitNumInputSpec(self, out, idx_spec, fbNum(1));
    try eLocalSet(out, self.alloc, self.f64_tmp_local);
    try emitListLoadF64FromTmp(self, out, layout);
}

/// Val form of the numeric-only indexed load: result i64 numeric bits
/// in range, `VAL_EMPTY_STR` out of range (Scratch semantics), with
/// the same single unsigned `(idx - 1) <u len` bounds check.
fn emitListLoadValInline(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout, idx_spec: InputSpec) CompileError!void {
    try emitNumInputSpec(self, out, idx_spec, fbNum(1));
    try eLocalSet(out, self.alloc, self.f64_tmp_local);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.f64_ge);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 2147483648);
    try eOp(out, self.alloc, OP.f64_lt);
    try eOp(out, self.alloc, OP.i32_and);
    try eIfT(out, self.alloc, vt_i64);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eI32Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.i32_sub);
    try eLocalSet(out, self.alloc, self.i32_tmp_local);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 4);
    try eOp(out, self.alloc, OP.i32_lt_u);
    try eIfT(out, self.alloc, vt_i64);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 0);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, 3);
    try eOp(out, self.alloc, OP.i32_shl);
    try eOp(out, self.alloc, OP.i32_add);
    try eF64Load(out, self.alloc, 0);
    try emitNumCanonicalTail(self, out);
    try eElse(out, self.alloc);
    try eI64Const(out, self.alloc, VAL_EMPTY_STR);
    try eEnd(out, self.alloc);
    try eElse(out, self.alloc);
    try eI64Const(out, self.alloc, VAL_EMPTY_STR);
    try eEnd(out, self.alloc);
}

fn isKeywordIndexSpec(self: *Compiler, spec: InputSpec) bool {
    const keywords = [_][]const u8{ "last", "random", "any", "all" };
    if (spec.has_literal and spec.block_id == null) {
        const s = switch (spec.literal orelse return false) {
            .string => |str| str,
            else => return false,
        };
        for (keywords) |k| {
            if (std.mem.eql(u8, s, k)) return true;
        }
        return false;
    }
    if (spec.block_id) |bid| {
        const b = self.target.blockById(bid) orelse return false;
        if (b.shadow or std.mem.eql(u8, b.opcode, "text") or std.mem.eql(u8, b.opcode, "math_number")) {
            const lit = blockLiteral(self, b) orelse return false;
            if (lit != .string) return false;
            for (keywords) |k| {
                if (std.mem.eql(u8, lit.string, k)) return true;
            }
        }
    }
    return false;
}

fn keywordIndexLiteral(self: *Compiler, spec: InputSpec) ?[]const u8 {
    if (spec.has_literal and spec.block_id == null) {
        const lit = spec.literal orelse return null;
        if (lit != .string) return null;
        if (isKeywordIndexSpec(self, spec)) return lit.string;
        return null;
    }
    if (spec.block_id) |bid| {
        const b = self.target.blockById(bid) orelse return null;
        if (b.shadow or std.mem.eql(u8, b.opcode, "text") or std.mem.eql(u8, b.opcode, "math_number")) {
            const lit = blockLiteral(self, b) orelse return null;
            if (lit != .string) return null;
            if (isKeywordIndexSpec(self, spec)) return lit.string;
        }
    }
    return null;
}

fn emitStrictNumericSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue, may_nan: *bool) CompileError!bool {
    if (spec.block_id == null) {
        if (spec.has_literal) {
            if (spec.primitive_type == 12) {
                if (self.direct_mode and (try directPromotedLocalForToken(self, spec.literal orelse fbStr("")) != null)) {
                    const ok = try emitFastVarNum(self, out, spec.literal orelse fbStr(""));
                    may_nan.* = false;
                    return ok;
                }
                return false;
            }
            if (spec.primitive_type == 13) return false;
            const lit = spec.literal orelse fallback;
            if (literalStaticNumber(lit, spec.primitive_type)) |ln| {
                try eF64Const(out, self.alloc, ln.val);
                may_nan.* = ln.may_nan;
                return true;
            }
            return false;
        }
        if (literalStaticNumber(fallback, null)) |ln| {
            try eF64Const(out, self.alloc, ln.val);
            may_nan.* = ln.may_nan;
            return true;
        }
        return false;
    }
    const b = self.target.blockById(spec.block_id.?) orelse return false;
    if (isShadowLiteralBlock(self, b)) {
        const lit = blockLiteral(self, b) orelse fbStr("");
        if (literalStaticNumber(lit, null)) |ln| {
            try eF64Const(out, self.alloc, ln.val);
            may_nan.* = ln.may_nan;
            return true;
        }
        return false;
    }
    if (std.mem.eql(u8, b.opcode, "data_variable")) {
        const token = self.fieldVarToken(b, "VARIABLE");
        if (self.direct_mode and (try directPromotedLocalForToken(self, token) != null)) {
            const ok = try emitFastVarNum(self, out, token);
            may_nan.* = false;
            return ok;
        }
        return false;
    }
    if (try isNumericResultSpec(self, spec)) {
        return emitNumStaticSpec(self, out, spec, fallback, may_nan);
    }
    if (isArgReporter(b.opcode)) {
        return emitNumStaticSpec(self, out, spec, fallback, may_nan);
    }
    return false;
}

fn emitCompareNumericSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue, may_nan: *bool) CompileError!bool {
    if (spec.block_id == null and spec.has_literal and spec.primitive_type == 12) {
        if (self.direct_mode and (try directPromotedLocalForToken(self, spec.literal orelse fbStr("")) != null)) {
            const ok = try emitFastVarNum(self, out, spec.literal orelse fbStr(""));
            may_nan.* = false;
            return ok;
        }
        return false;
    }
    if (spec.block_id) |bid| {
        const b = self.target.blockById(bid) orelse return false;
        if (std.mem.eql(u8, b.opcode, "data_variable")) {
            const token = self.fieldVarToken(b, "VARIABLE");
            if (self.direct_mode and (try directPromotedLocalForToken(self, token) != null)) {
                const ok = try emitFastVarNum(self, out, token);
                may_nan.* = false;
                return ok;
            }
            return false;
        }
    }
    return emitNumStaticSpec(self, out, spec, fallback, may_nan);
}

fn isNumericResultSpec(self: *Compiler, spec: InputSpec) CompileError!bool {
    const bid = spec.block_id orelse return false;
    const block = try self.blockById(bid);
    if (block.shadow) return false;
    if (self.direct_mode and (std.mem.eql(u8, block.opcode, "argument_reporter_string_number") or std.mem.eql(u8, block.opcode, "procedures_argument_reporter_string_number"))) {
        return true;
    }
    if (std.mem.eql(u8, block.opcode, "data_itemoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        return (try fastNumericListForToken(self, token)) != null;
    }
    const numeric_ops = [_][]const u8{
        "operator_add",       "operator_subtract", "operator_multiply",      "operator_divide",
        "operator_random",    "operator_mod",      "operator_round",         "operator_mathop",
        "operator_length",    "data_lengthoflist", "data_itemnumoflist",     "control_get_counter",
        "motion_xposition",   "motion_yposition",  "motion_direction",       "motion_size",
        "looks_size",         "looks_ghosteffect", "looks_brightnesseffect", "sensing_timer",
        "sensing_distanceto", "sensing_loudness",  "sensing_dayssince2000",  "sound_volume",
    };
    for (numeric_ops) |op| {
        if (std.mem.eql(u8, block.opcode, op)) return true;
    }
    return false;
}

const CmpKind = enum { lt, gt, eq };

fn emitNumericCompare(self: *Compiler, out: *ArrayList(u8), kind: CmpKind, left: *ArrayList(u8), right: *ArrayList(u8)) CompileError!void {
    // Both operands already emitted into temp buffers by the caller and
    // inlined in order here.
    try out.appendSlice(self.alloc, left.items);
    try out.appendSlice(self.alloc, right.items);
    try eOp(out, self.alloc, switch (kind) {
        .lt => OP.f64_lt,
        .gt => OP.f64_gt,
        .eq => OP.f64_eq,
    });
}

fn emitBoolStaticBlock(self: *Compiler, out: *ArrayList(u8), block_id: []const u8) CompileError!bool {
    const block = try self.blockById(block_id);
    const op = block.opcode;

    if (std.mem.eql(u8, op, "operator_lt") or std.mem.eql(u8, op, "operator_gt") or std.mem.eql(u8, op, "operator_equals")) {
        const kind: CmpKind = if (std.mem.eql(u8, op, "operator_lt")) .lt else if (std.mem.eql(u8, op, "operator_gt")) .gt else .eq;
        const lspec = self.inputSpec(block, "OPERAND1");
        const rspec = self.inputSpec(block, "OPERAND2");
        var lbuf = ArrayList(u8).empty;
        defer lbuf.deinit(self.alloc);
        var rbuf = ArrayList(u8).empty;
        defer rbuf.deinit(self.alloc);
        var may_l: bool = false;
        var may_r: bool = false;
        const lok = try emitCompareNumericSpec(self, &lbuf, lspec, fbNum(0), &may_l);
        const rok = try emitCompareNumericSpec(self, &rbuf, rspec, fbNum(0), &may_r);
        if (lok and rok) {
            try emitNumericCompare(self, out, kind, &lbuf, &rbuf);
            return true;
        }
        // Val compare fallback (full Scratch equality semantics).
        try valInput(self, out, block, "OPERAND1", fbNum(0));
        try valInput(self, out, block, "OPERAND2", fbNum(0));
        if (self.ctx.core.val_compare >= 0) {
            try eCall(out, self.alloc, @intCast(self.ctx.core.val_compare));
        } else {
            return false;
        }
        switch (kind) {
            .eq => try eOp(out, self.alloc, OP.i32_eqz),
            .lt => {
                try eI32Const(out, self.alloc, 0);
                try eOp(out, self.alloc, OP.i32_lt_s);
            },
            .gt => {
                try eI32Const(out, self.alloc, 0);
                try eOp(out, self.alloc, OP.i32_gt_s);
            },
        }
        return true;
    }
    if (std.mem.eql(u8, op, "operator_and")) {
        try emitBoolInputSpec(self, out, self.inputSpec(block, "OPERAND1"), false);
        try emitBoolInputSpec(self, out, self.inputSpec(block, "OPERAND2"), false);
        try eOp(out, self.alloc, OP.i32_and);
        return true;
    }
    if (std.mem.eql(u8, op, "operator_or")) {
        try emitBoolInputSpec(self, out, self.inputSpec(block, "OPERAND1"), false);
        try emitBoolInputSpec(self, out, self.inputSpec(block, "OPERAND2"), false);
        try eOp(out, self.alloc, OP.i32_or);
        return true;
    }
    if (std.mem.eql(u8, op, "operator_not")) {
        try emitBoolInputSpec(self, out, self.inputSpec(block, "OPERAND"), false);
        try eOp(out, self.alloc, OP.i32_eqz);
        return true;
    }
    if (std.mem.eql(u8, op, "operator_contains")) {
        try valInput(self, out, block, "STRING1", fbStr(""));
        try valInput(self, out, block, "STRING2", fbStr(""));
        if (self.ctx.core.str_contains >= 0) {
            try eCall(out, self.alloc, @intCast(self.ctx.core.str_contains));
            return true;
        }
        return false;
    }
    if (std.mem.eql(u8, op, "data_listcontainsitem")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try valInput(self, out, block, "ITEM", fbStr(""));
            try callCore(self, out, self.ctx.core.list_contains_fn);
            return true;
        }
        try listTokenEmit(self, out, block);
        try exprInput(self, out, block, "ITEM", fbStr(""));
        try callHost(self, out, "listContainsH");
        try callHost(self, out, "valBool");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_mousedown")) {
        try callHost(self, out, "mouseDownH");
        try callHost(self, out, "valBool");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_keypressed")) {
        const fb = self.fieldVal(block, "KEY_OPTION") orelse fbStr("");
        try exprInput(self, out, block, "KEY_OPTION", fb);
        try callHost(self, out, "keyPressedH");
        try callHost(self, out, "valBool");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_touchingobject")) {
        var spec = self.inputSpec(block, "TOUCHINGOBJECTID");
        if (spec.block_id == null and !spec.has_literal) {
            spec = self.inputSpec(block, "TOUCHINGOBJECTMENU");
        }
        const fb = self.fieldVal(block, "TOUCHINGOBJECTMENU") orelse fbStr("");
        try emitInputSpec(self, out, spec, fb);
        try callHost(self, out, "touchingObjectH");
        try callHost(self, out, "valBool");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_touchingcolor")) {
        try exprInput(self, out, block, "COLOR", fbStr(""));
        try callHost(self, out, "touchingColorH");
        try callHost(self, out, "valBool");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_coloristouching") or std.mem.eql(u8, op, "sensing_coloristouchingcolor")) {
        const fb = self.fieldVal(block, "COLOR1") orelse (self.fieldVal(block, "COLOR") orelse fbStr(""));
        try exprInput(self, out, block, "COLOR", fb);
        try exprInput(self, out, block, "COLOR2", fbStr(""));
        try callHost(self, out, "colorIsTouchingH");
        try callHost(self, out, "valBool");
        return true;
    }
    if (std.mem.eql(u8, op, "sensing_loud")) {
        try eI32Const(out, self.alloc, 0);
        try callHost(self, out, "loudnessF");
        try callHost(self, out, "numValue");
        try constHandleEmit(self, out, fbNum(10));
        try callHost(self, out, "cmpOp");
        return true;
    }
    return false;
}

fn emitBoolInputSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: bool) CompileError!void {
    if (spec.has_literal and spec.block_id == null) {
        const lit = spec.literal orelse fbBool(fallback);
        if (spec.primitive_type == 12) {
            if (self.direct_mode) {
                if (try directPromotedLocalForToken(self, lit)) |local| {
                    try eLocalGet(out, self.alloc, local);
                    try eF64Const(out, self.alloc, 0);
                    try eOp(out, self.alloc, OP.f64_ne);
                    return;
                }
            }
            var tmp = ArrayList(u8).empty;
            defer tmp.deinit(self.alloc);
            if (try emitFastVarNum(self, &tmp, lit)) {
                try out.appendSlice(self.alloc, tmp.items);
                try eF64Const(out, self.alloc, 0);
                try eOp(out, self.alloc, OP.f64_ne);
                return;
            }
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "varGetH");
            try callHost(self, out, "valBool");
            return;
        }
        if (spec.primitive_type == 13) {
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "listContentsH");
            try callHost(self, out, "valBool");
            return;
        }
        try eI32Const(out, self.alloc, @intFromBool(compileTimeToBoolean(lit)));
        return;
    }
    if (spec.block_id) |bid| {
        const b = try self.blockById(bid);
        if (isArgReporter(b.opcode)) {
            const name = try self.fieldStr(b, "VALUE", "");
            if (self.direct_mode) {
                if (self.direct_arg_locals.get(name)) |local| {
                    try eLocalGet(out, self.alloc, local);
                    try eF64Const(out, self.alloc, 0);
                    try eOp(out, self.alloc, OP.f64_ne);
                    return;
                }
                try eI32Const(out, self.alloc, 0);
                return;
            }
            const slot = self.arg_slots_by_reporter.get(name) orelse self.arg_slots_by_name.get(name);
            if (slot) |s| {
                try slotTagGet(self, out, 0, s);
                try eOp(out, self.alloc, OP.i32_eqz);
                try eIfT(out, self.alloc, vt_i32);
                try slotGetF(self, out, 0, s);
                try eF64Const(out, self.alloc, 0);
                try eOp(out, self.alloc, OP.f64_ne);
                try eElse(out, self.alloc);
                try slotHandleGet(self, out, 0, s);
                try callHost(self, out, "valBool");
                try eEnd(out, self.alloc);
                return;
            }
            try eI32Const(out, self.alloc, 0);
            return;
        }
        var tmp = ArrayList(u8).empty;
        defer tmp.deinit(self.alloc);
        if (try emitBoolStaticBlock(self, &tmp, bid)) {
            try out.appendSlice(self.alloc, tmp.items);
            return;
        }
        try emitValExpr(self, out, bid);
        if (self.ctx.core.val_to_bool >= 0) {
            try eCall(out, self.alloc, @intCast(self.ctx.core.val_to_bool));
        } else {
            try callHost(self, out, "valToHandle");
            try callHost(self, out, "valBool");
        }
        return;
    }
    try eI32Const(out, self.alloc, @intFromBool(fallback));
}

fn emitNumInputSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue) CompileError!void {
    if (spec.has_literal and spec.block_id == null) {
        const lit = spec.literal orelse fallback;
        if (spec.primitive_type == 12) {
            var tmp = ArrayList(u8).empty;
            defer tmp.deinit(self.alloc);
            if (try emitFastVarNum(self, &tmp, lit)) {
                try out.appendSlice(self.alloc, tmp.items);
                return;
            }
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "varGetH");
            try callHost(self, out, "valNumber");
            return;
        }
        if (spec.primitive_type == 13) {
            try constHandleEmit(self, out, lit);
            try callHost(self, out, "listContentsH");
            try callHost(self, out, "valNumber");
            return;
        }
        try eF64Const(out, self.alloc, compileTimeToNumber(lit));
        return;
    }
    if (spec.block_id == null) {
        try eF64Const(out, self.alloc, compileTimeToNumber(fallback));
        return;
    }
    const bid = spec.block_id.?;
    const block = try self.blockById(bid);
    if (isArgReporter(block.opcode)) {
        const name = try self.fieldStr(block, "VALUE", "");
        if (self.direct_mode) {
            if (self.direct_arg_locals.get(name)) |local| {
                try eLocalGet(out, self.alloc, local);
                return;
            }
            try eF64Const(out, self.alloc, 0);
            return;
        }
        const slot = self.arg_slots_by_reporter.get(name) orelse self.arg_slots_by_name.get(name);
        if (slot) |s| {
            try slotGetF(self, out, 0, s);
            try nanZeroTail(self, out);
            return;
        }
        // fall through to generic paths below
    }
    if (std.mem.eql(u8, block.opcode, "data_variable")) {
        const token = self.fieldVarToken(block, "VARIABLE");
        var tmp = ArrayList(u8).empty;
        defer tmp.deinit(self.alloc);
        if (try emitFastVarNum(self, &tmp, token)) {
            try out.appendSlice(self.alloc, tmp.items);
            return;
        }
    }
    var tmp = ArrayList(u8).empty;
    defer tmp.deinit(self.alloc);
    var may: bool = false;
    if (try emitNumStaticBlock(self, &tmp, bid, &may)) {
        try out.appendSlice(self.alloc, tmp.items);
        if (may) try nanZeroTail(self, out);
        return;
    }
    tmp.clearRetainingCapacity();
    if (try emitBoolStaticBlock(self, &tmp, bid)) {
        try out.appendSlice(self.alloc, tmp.items);
        try eOp(out, self.alloc, OP.f64_convert_i32_s);
        return;
    }
    try emitExprVal(self, out, bid);
    try callHost(self, out, "valNumber");
}

fn numInput(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block, name: []const u8, fallback: JsonValue) CompileError!void {
    try emitNumInputSpec(self, out, self.inputSpec(block, name), fallback);
}

fn valInputHasNonAscii(self: *Compiler, block: *const Sb3Block, name: []const u8) bool {
    const spec = self.inputSpec(block, name);
    const check = struct {
        fn nonAscii(s: []const u8) bool {
            var i: usize = 0;
            while (i < s.len) {
                if (decodeUtf8(s, &i) > 127) return true;
            }
            return false;
        }
    };
    if (spec.has_literal and spec.block_id == null) {
        const lit = spec.literal orelse return false;
        return switch (lit) {
            .string => |s| check.nonAscii(s),
            else => false,
        };
    }
    if (spec.block_id) |bid| {
        const b = self.target.blockById(bid) orelse return false;
        if (b.shadow or std.mem.eql(u8, b.opcode, "text") or std.mem.eql(u8, b.opcode, "math_number")) {
            const lit = blockLiteral(self, b) orelse return false;
            return switch (lit) {
                .string => |s| check.nonAscii(s),
                else => false,
            };
        }
    }
    return false;
}

fn emitValToBoolTail(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    if (self.ctx.core.val_to_bool >= 0) {
        try eCall(out, self.alloc, @intCast(self.ctx.core.val_to_bool));
    } else {
        try callHost(self, out, "valToHandle");
        try callHost(self, out, "valBool");
    }
}

fn emitLetterOfVal(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block) CompileError!void {
    // Compile-time fold for literal index + literal string (UTF-16 units).
    const letter_spec = self.inputSpec(block, "LETTER");
    const string_spec = self.inputSpec(block, "STRING");
    const letter_lit: ?JsonValue = if (letter_spec.has_literal and letter_spec.block_id == null) letter_spec.literal else null;
    const string_lit: ?JsonValue = blk: {
        if (string_spec.has_literal and string_spec.block_id == null) break :blk string_spec.literal;
        if (string_spec.block_id) |bid| {
            const b = self.target.blockById(bid) orelse break :blk null;
            if (b.shadow or std.mem.eql(u8, b.opcode, "text")) break :blk blockLiteral(self, b);
        }
        break :blk null;
    };
    if (letter_lit) |ll| {
        if (string_lit) |sl| {
            if (sl == .string) {
                const idx_f = compileTimeToNumber(ll);
                const one_based = @trunc(idx_f);
                if (one_based >= 1 and one_based == idx_f) {
                    const idx: usize = @intFromFloat(one_based - 1);
                    // collect UTF-16 units
                    var units = ArrayList(u16).empty;
                    defer units.deinit(self.alloc);
                    var i: usize = 0;
                    while (i < sl.string.len) {
                        const cp = decodeUtf8(sl.string, &i);
                        if (cp > 0xffff) {
                            const v: u32 = @intCast(cp - 0x10000);
                            try units.append(self.alloc, @intCast(0xd800 + (v >> 10)));
                            try units.append(self.alloc, @intCast(0xdc00 + (v & 0x3ff)));
                        } else {
                            try units.append(self.alloc, @intCast(cp));
                        }
                    }
                    if (idx < units.items.len) {
                        const unit = units.items[idx];
                        var buf: [4]u8 = undefined;
                        const enc_len = std.unicode.utf8Encode(@intCast(unit), &buf) catch {
                            try eI64Const(out, self.alloc, VAL_EMPTY_STR);
                            return;
                        };
                        const s = buf[0..enc_len];
                        try emitValLiteral(self, out, .{ .string = s });
                        return;
                    }
                    try eI64Const(out, self.alloc, VAL_EMPTY_STR);
                    return;
                }
            }
        }
    }
    if (self.ctx.core.str_letter_of >= 0) {
        try valInput(self, out, block, "LETTER", fbNum(1));
        try emitValToNumberTail(self, out);
        try eOp(out, self.alloc, OP.i64_reinterpret_f64);
        try valInput(self, out, block, "STRING", fbStr(""));
        try eCall(out, self.alloc, @intCast(self.ctx.core.str_letter_of));
        return;
    }
    try exprInput(self, out, block, "LETTER", fbNum(1));
    try exprInput(self, out, block, "STRING", fbStr(""));
    try callHost(self, out, "letterOf");
    try callHost(self, out, "handleToVal");
}

fn emitValExpr(self: *Compiler, out: *ArrayList(u8), block_id: []const u8) CompileError!void {
    const block = try self.blockById(block_id);
    const op = block.opcode;
    if (isMenuOpcode(op)) {
        var it = block.fields.iterator();
        const first: JsonValue = blk: {
            while (it.next()) |kv| {
                if (kv.value_ptr.len > 0) break :blk kv.value_ptr.*[0];
            }
            break :blk fbStr("");
        };
        try emitValLiteral(self, out, first);
        return;
    }
    if (isShadowLiteralBlock(self, block)) {
        const v = blockLiteral(self, block) orelse fbStr("");
        try emitValLiteral(self, out, v);
        return;
    }

    const arith = struct {
        fn emit(s: *Compiler, o: *ArrayList(u8), b: *const Sb3Block, opcode: u8) CompileError!void {
            try valInput(s, o, b, "NUM1", fbNum(0));
            try emitValToNumberTail(s, o);
            try valInput(s, o, b, "NUM2", fbNum(0));
            try emitValToNumberTail(s, o);
            try eOp(o, s.alloc, opcode);
            try emitNumCanonicalTail(s, o);
        }
    };

    if (std.mem.eql(u8, op, "data_variable")) {
        const token = self.fieldVarToken(block, "VARIABLE");
        if (self.direct_mode) {
            if (try directPromotedLocalForToken(self, token)) |local| {
                try eLocalGet(out, self.alloc, local);
                try emitNumCanonicalUncheckedTail(self, out);
                return;
            }
        }
        if (try fastVarForToken(self, token)) |layout| {
            try emitVarLoadVal(self, out, layout);
            return;
        }
        try constHandleEmit(self, out, token);
        try callHost(self, out, "varGetH");
        try callHost(self, out, "handleToVal");
        return;
    }
    if (std.mem.eql(u8, op, "operator_add")) {
        try arith.emit(self, out, block, OP.f64_add);
        return;
    }
    if (std.mem.eql(u8, op, "operator_subtract")) {
        try arith.emit(self, out, block, OP.f64_sub);
        return;
    }
    if (std.mem.eql(u8, op, "operator_multiply")) {
        try arith.emit(self, out, block, OP.f64_mul);
        return;
    }
    if (std.mem.eql(u8, op, "operator_divide")) {
        try arith.emit(self, out, block, OP.f64_div);
        return;
    }
    if (std.mem.eql(u8, op, "operator_mod")) {
        try valInput(self, out, block, "NUM1", fbNum(0));
        try emitValToNumberTail(self, out);
        try valInput(self, out, block, "NUM2", fbNum(0));
        try emitValToNumberTail(self, out);
        try emitScratchModTail(self, out, true);
        try emitNumCanonicalTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_round")) {
        try valInput(self, out, block, "NUM", fbNum(0));
        try emitValToNumberTail(self, out);
        try emitScratchRoundTail(self, out);
        try emitNumCanonicalTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_mathop")) {
        const oper_raw = try self.fieldStr(block, "OPERATOR", "abs");
        var oper_buf: [32]u8 = undefined;
        const oper = lowerAsciiInto(oper_raw, &oper_buf);
        if (std.mem.eql(u8, oper, "atan2") or std.mem.eql(u8, oper, "pow")) {
            try eI32Const(out, self.alloc, if (std.mem.eql(u8, oper, "atan2")) 0 else 1);
            try valInput(self, out, block, "NUM1", fbNum(0));
            try emitValToNumberTail(self, out);
            try valInput(self, out, block, "NUM2", fbNum(0));
            try emitValToNumberTail(self, out);
            try callHost(self, out, "mathOp2F");
            try emitNumCanonicalTail(self, out);
            return;
        }
        const idx = MATHOP1.index(oper) orelse {
            try emitValLiteral(self, out, fbNum(0));
            return;
        };
        try valInput(self, out, block, "NUM", fbNum(0));
        try emitValToNumberTail(self, out);
        if (std.mem.eql(u8, oper, "abs")) {
            try eOp(out, self.alloc, OP.f64_abs);
        } else if (std.mem.eql(u8, oper, "floor")) {
            try eOp(out, self.alloc, OP.f64_floor);
        } else if (std.mem.eql(u8, oper, "ceiling") or std.mem.eql(u8, oper, "ceil")) {
            try eOp(out, self.alloc, OP.f64_ceil);
        } else if (std.mem.eql(u8, oper, "sqrt")) {
            try eOp(out, self.alloc, OP.f64_sqrt);
        } else if (std.mem.eql(u8, oper, "sin")) {
            try eCall(out, self.alloc, self.ctx.helpers.sin_deg);
        } else if (std.mem.eql(u8, oper, "cos")) {
            try eCall(out, self.alloc, self.ctx.helpers.cos_deg);
        } else if (std.mem.eql(u8, oper, "e ^")) {
            try eCall(out, self.alloc, self.ctx.helpers.exp_f64);
        } else if (std.mem.eql(u8, oper, "ln")) {
            try eCall(out, self.alloc, self.ctx.helpers.ln_f64);
        } else {
            try eLocalSet(out, self.alloc, self.f64_tmp_local);
            try eI32Const(out, self.alloc, idx);
            try eLocalGet(out, self.alloc, self.f64_tmp_local);
            try callHost(self, out, "mathOp1F");
        }
        try emitNumCanonicalTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_join")) {
        if (self.ctx.core.str_concat >= 0) {
            try valInput(self, out, block, "STRING1", fbStr(""));
            try valInput(self, out, block, "STRING2", fbStr(""));
            try eCall(out, self.alloc, @intCast(self.ctx.core.str_concat));
            return;
        }
        try exprInput(self, out, block, "STRING1", fbStr(""));
        try exprInput(self, out, block, "STRING2", fbStr(""));
        try callHost(self, out, "concat");
        try callHost(self, out, "handleToVal");
        return;
    }
    if (std.mem.eql(u8, op, "operator_letter_of")) {
        try emitLetterOfVal(self, out, block);
        return;
    }
    if (std.mem.eql(u8, op, "operator_length")) {
        if (self.ctx.core.str_length >= 0) {
            try valInput(self, out, block, "STRING", fbStr(""));
            try emitStrLengthInlineTail(self, out);
            try emitNumCanonicalTail(self, out);
            return;
        }
        try exprInput(self, out, block, "STRING", fbStr(""));
        try callHost(self, out, "lengthOf");
        try callHost(self, out, "handleToVal");
        return;
    }
    if (std.mem.eql(u8, op, "operator_contains")) {
        if (valInputHasNonAscii(self, block, "STRING1") or valInputHasNonAscii(self, block, "STRING2") or self.ctx.core.str_contains < 0) {
            try valInput(self, out, block, "STRING1", fbStr(""));
            try callHost(self, out, "valToHandle");
            try valInput(self, out, block, "STRING2", fbStr(""));
            try callHost(self, out, "valToHandle");
            try callHost(self, out, "stringContains");
            try callHost(self, out, "handleToVal");
            return;
        }
        try valInput(self, out, block, "STRING1", fbStr(""));
        try valInput(self, out, block, "STRING2", fbStr(""));
        try eCall(out, self.alloc, @intCast(self.ctx.core.str_contains));
        try emitI32BoolToValTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_equals") or std.mem.eql(u8, op, "operator_lt") or std.mem.eql(u8, op, "operator_gt")) {
        const kind: CmpKind = if (std.mem.eql(u8, op, "operator_lt")) .lt else if (std.mem.eql(u8, op, "operator_gt")) .gt else .eq;
        var lbuf = ArrayList(u8).empty;
        defer lbuf.deinit(self.alloc);
        var rbuf = ArrayList(u8).empty;
        defer rbuf.deinit(self.alloc);
        var may_l: bool = false;
        var may_r: bool = false;
        const lspec = self.inputSpec(block, "OPERAND1");
        const rspec = self.inputSpec(block, "OPERAND2");
        const lok = try emitStrictNumericSpec(self, &lbuf, lspec, fbNum(0), &may_l);
        const rok = try emitStrictNumericSpec(self, &rbuf, rspec, fbNum(0), &may_r);
        if (lok and rok) {
            try emitNumericCompare(self, out, kind, &lbuf, &rbuf);
            try emitI32BoolToValTail(self, out);
            return;
        }
        if (self.ctx.core.val_compare >= 0) {
            try valInput(self, out, block, "OPERAND1", fbNum(0));
            try valInput(self, out, block, "OPERAND2", fbNum(0));
            try eCall(out, self.alloc, @intCast(self.ctx.core.val_compare));
            switch (kind) {
                .eq => try eOp(out, self.alloc, OP.i32_eqz),
                .lt => {
                    try eI32Const(out, self.alloc, 0);
                    try eOp(out, self.alloc, OP.i32_lt_s);
                },
                .gt => {
                    try eI32Const(out, self.alloc, 0);
                    try eOp(out, self.alloc, OP.i32_gt_s);
                },
            }
            try emitI32BoolToValTail(self, out);
            return;
        }
        const op_index: i32 = switch (kind) {
            .gt => 0,
            .lt => 1,
            .eq => 2,
        };
        try eI32Const(out, self.alloc, op_index);
        try valInput(self, out, block, "OPERAND1", fbNum(0));
        try callHost(self, out, "valToHandle");
        try valInput(self, out, block, "OPERAND2", fbNum(0));
        try callHost(self, out, "valToHandle");
        try callHost(self, out, "cmpOpI");
        try emitI32BoolToValTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_and") or std.mem.eql(u8, op, "operator_or")) {
        try valInput(self, out, block, "OPERAND1", fbStr(""));
        try emitValToBoolTail(self, out);
        try valInput(self, out, block, "OPERAND2", fbStr(""));
        try emitValToBoolTail(self, out);
        try eOp(out, self.alloc, if (std.mem.eql(u8, op, "operator_and")) OP.i32_and else OP.i32_or);
        try emitI32BoolToValTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_not")) {
        try valInput(self, out, block, "OPERAND", fbStr(""));
        try emitValToBoolTail(self, out);
        try eOp(out, self.alloc, OP.i32_eqz);
        try emitI32BoolToValTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "motion_xposition")) {
        try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.sprite_xy_base));
        try eF64Load(out, self.alloc, 0);
        try emitLimitPrecisionTail(self, out);
        try emitNumCanonicalTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "motion_yposition")) {
        try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.sprite_xy_base + 8));
        try eF64Load(out, self.alloc, 0);
        try emitLimitPrecisionTail(self, out);
        try emitNumCanonicalTail(self, out);
        return;
    }
    if (std.mem.eql(u8, op, "operator_random")) {
        var tmp_f = ArrayList(u8).empty;
        defer tmp_f.deinit(self.alloc);
        var tmp_t = ArrayList(u8).empty;
        defer tmp_t.deinit(self.alloc);
        var may_f: bool = false;
        var may_t: bool = false;
        const ok_f = try emitNumStaticSpec(self, &tmp_f, self.inputSpec(block, "FROM"), fbNum(0), &may_f);
        const ok_t = try emitNumStaticSpec(self, &tmp_t, self.inputSpec(block, "TO"), fbNum(10), &may_t);
        if (ok_f and ok_t) {
            const is_int: i32 = if (isIntRandomSpec(self, self.inputSpec(block, "FROM")) and isIntRandomSpec(self, self.inputSpec(block, "TO"))) 1 else 0;
            try out.appendSlice(self.alloc, tmp_f.items);
            try nanZeroTail(self, out);
            try out.appendSlice(self.alloc, tmp_t.items);
            try nanZeroTail(self, out);
            try eI32Const(out, self.alloc, is_int);
            try eCall(out, self.alloc, self.ctx.helpers.random_f64);
            try emitNumCanonicalTail(self, out);
            return;
        }
        // fall through to generic handle path
    }
    if (std.mem.eql(u8, op, "data_lengthoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try eI32Load(out, self.alloc, 4);
            try eOp(out, self.alloc, OP.f64_convert_i32_s);
            try emitNumCanonicalTail(self, out);
            return;
        }
    }
    if (std.mem.eql(u8, op, "data_itemoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        const idx_spec = self.inputSpec(block, "INDEX");
        if (try fastNumericListForToken(self, token)) |layout| {
            if (!isKeywordIndexSpec(self, idx_spec)) {
                try emitListLoadValInline(self, out, layout, idx_spec);
                return;
            }
        }
    }
    if (std.mem.eql(u8, op, "data_itemnumoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try valInput(self, out, block, "ITEM", fbStr(""));
            try callCore(self, out, self.ctx.core.list_index_of_fn);
            try eOp(out, self.alloc, OP.f64_convert_i32_s);
            try emitNumCanonicalTail(self, out);
            return;
        }
    }
    if (std.mem.eql(u8, op, "data_listcontainsitem")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try valInput(self, out, block, "ITEM", fbStr(""));
            try callCore(self, out, self.ctx.core.list_contains_fn);
            try emitI32BoolToValTail(self, out);
            return;
        }
    }
    if (isArgReporter(op)) {
        const name = try self.fieldStr(block, "VALUE", "");
        const is_bool_reporter = std.mem.endsWith(u8, op, "_boolean");
        if (self.direct_mode) {
            if (self.direct_arg_locals.get(name)) |local| {
                if (is_bool_reporter) {
                    try eLocalGet(out, self.alloc, local);
                    try eF64Const(out, self.alloc, 0);
                    try eOp(out, self.alloc, OP.f64_ne);
                    try eIfT(out, self.alloc, vt_i64);
                    try eI64Const(out, self.alloc, VAL_TRUE);
                    try eElse(out, self.alloc);
                    try eI64Const(out, self.alloc, VAL_FALSE);
                    try eEnd(out, self.alloc);
                } else {
                    try eLocalGet(out, self.alloc, local);
                    try emitNumCanonicalTail(self, out);
                }
                return;
            }
            try emitValLiteral(self, out, if (is_bool_reporter) fbBool(false) else fbNum(0));
            return;
        }
        const slot = self.arg_slots_by_reporter.get(name) orelse self.arg_slots_by_name.get(name);
        if (slot) |s| {
            try slotTagGet(self, out, 0, s);
            try eOp(out, self.alloc, OP.i32_eqz);
            try eIfT(out, self.alloc, vt_i64);
            if (is_bool_reporter) {
                try slotGetF(self, out, 0, s);
                try eF64Const(out, self.alloc, 0);
                try eOp(out, self.alloc, OP.f64_ne);
                try eIfT(out, self.alloc, vt_i64);
                try eI64Const(out, self.alloc, VAL_TRUE);
                try eElse(out, self.alloc);
                try eI64Const(out, self.alloc, VAL_FALSE);
                try eEnd(out, self.alloc);
            } else {
                try slotGetF(self, out, 0, s);
                try emitNumCanonicalTail(self, out);
            }
            try eElse(out, self.alloc);
            try slotHandleGet(self, out, 0, s);
            try callHost(self, out, "handleToVal");
            try eEnd(out, self.alloc);
            return;
        }
    }
    // Generic fallback: handle path -> Val.
    try emitExprVal(self, out, block_id);
    try callHost(self, out, "handleToVal");
}

fn emitExprVal(self: *Compiler, out: *ArrayList(u8), block_id: []const u8) !void {
    const block = try self.blockById(block_id);
    const op = block.opcode;
    if (isMenuOpcode(op)) {
        var it = block.fields.iterator();
        while (it.next()) |kv| {
            if (kv.value_ptr.len > 0) {
                try constHandleEmit(self, out, kv.value_ptr.*[0]);
                return;
            }
        }
        try constHandleEmit(self, out, fbStr(""));
        return;
    }
    if (isShadowLiteralBlock(self, block)) {
        const v = blockLiteral(self, block) orelse fbStr("");
        try constHandleEmit(self, out, v);
        return;
    }
    const excluded_from_num =
        std.mem.eql(u8, op, "data_itemoflist") or std.mem.eql(u8, op, "data_variable") or isArgReporter(op);
    if (!excluded_from_num) {
        var tmp = ArrayList(u8).empty;
        defer tmp.deinit(self.alloc);
        var may: bool = false;
        if (try emitNumStaticBlock(self, &tmp, block_id, &may)) {
            try out.appendSlice(self.alloc, tmp.items);
            try callHost(self, out, "numValue");
            return;
        }
        tmp.clearRetainingCapacity();
        if (try emitBoolStaticBlock(self, &tmp, block_id)) {
            try out.appendSlice(self.alloc, tmp.items);
            try callHost(self, out, "boolValue");
            return;
        }
    }

    if (std.mem.eql(u8, op, "operator_add") or std.mem.eql(u8, op, "operator_subtract") or std.mem.eql(u8, op, "operator_multiply") or std.mem.eql(u8, op, "operator_divide")) {
        const idx: i32 = if (std.mem.eql(u8, op, "operator_add")) 0 else if (std.mem.eql(u8, op, "operator_subtract")) 1 else if (std.mem.eql(u8, op, "operator_multiply")) 2 else 3;
        try eI32Const(out, self.alloc, idx);
        try exprInput(self, out, block, "NUM1", fbStr(""));
        try exprInput(self, out, block, "NUM2", fbStr(""));
        try callHost(self, out, "arithOp");
        return;
    }
    if (std.mem.eql(u8, op, "operator_random")) {
        try exprInput(self, out, block, "FROM", fbNum(0));
        try exprInput(self, out, block, "TO", fbNum(10));
        try callHost(self, out, "randomRange");
        return;
    }
    if (std.mem.eql(u8, op, "operator_gt") or std.mem.eql(u8, op, "operator_lt") or std.mem.eql(u8, op, "operator_equals")) {
        const idx: i32 = if (std.mem.eql(u8, op, "operator_gt")) 0 else if (std.mem.eql(u8, op, "operator_lt")) 1 else 2;
        try eI32Const(out, self.alloc, idx);
        try exprInput(self, out, block, "OPERAND1", fbStr(""));
        try exprInput(self, out, block, "OPERAND2", fbStr(""));
        try callHost(self, out, "cmpOp");
        return;
    }
    if (std.mem.eql(u8, op, "operator_and") or std.mem.eql(u8, op, "operator_or")) {
        try eI32Const(out, self.alloc, if (std.mem.eql(u8, op, "operator_and")) 0 else 1);
        try exprInput(self, out, block, "OPERAND1", fbStr(""));
        try exprInput(self, out, block, "OPERAND2", fbStr(""));
        try callHost(self, out, "boolOp");
        return;
    }
    if (std.mem.eql(u8, op, "operator_not")) {
        try exprInput(self, out, block, "OPERAND", fbStr(""));
        try callHost(self, out, "boolNot");
        return;
    }
    if (std.mem.eql(u8, op, "operator_join")) {
        try exprInput(self, out, block, "STRING1", fbStr(""));
        try exprInput(self, out, block, "STRING2", fbStr(""));
        try callHost(self, out, "concat");
        return;
    }
    if (std.mem.eql(u8, op, "operator_letter_of")) {
        try exprInput(self, out, block, "LETTER", fbNum(1));
        try exprInput(self, out, block, "STRING", fbStr(""));
        try callHost(self, out, "letterOf");
        return;
    }
    if (std.mem.eql(u8, op, "operator_length")) {
        try exprInput(self, out, block, "STRING", fbStr(""));
        try callHost(self, out, "lengthOf");
        return;
    }
    if (std.mem.eql(u8, op, "operator_contains")) {
        if (valInputHasNonAscii(self, block, "STRING1") or valInputHasNonAscii(self, block, "STRING2") or self.ctx.core.str_contains < 0) {
            try exprInput(self, out, block, "STRING1", fbStr(""));
            try exprInput(self, out, block, "STRING2", fbStr(""));
            try callHost(self, out, "stringContains");
            return;
        }
        try valInput(self, out, block, "STRING1", fbStr(""));
        try valInput(self, out, block, "STRING2", fbStr(""));
        try eCall(out, self.alloc, @intCast(self.ctx.core.str_contains));
        try callHost(self, out, "boolValue");
        return;
    }
    if (std.mem.eql(u8, op, "operator_mod")) {
        try exprInput(self, out, block, "NUM1", fbStr(""));
        try exprInput(self, out, block, "NUM2", fbStr(""));
        try callHost(self, out, "modOp");
        return;
    }
    if (std.mem.eql(u8, op, "operator_round")) {
        try exprInput(self, out, block, "NUM", fbStr(""));
        try callHost(self, out, "roundOp");
        return;
    }
    if (std.mem.eql(u8, op, "operator_mathop")) {
        const oper_raw = try self.fieldStr(block, "OPERATOR", "abs");
        var oper_buf: [32]u8 = undefined;
        const oper = lowerAsciiInto(oper_raw, &oper_buf);
        if (std.mem.eql(u8, oper, "atan2") or std.mem.eql(u8, oper, "pow")) {
            try eI32Const(out, self.alloc, if (std.mem.eql(u8, oper, "atan2")) 0 else 1);
            try exprInput(self, out, block, "NUM1", fbStr(""));
            try exprInput(self, out, block, "NUM2", fbStr(""));
            try callHost(self, out, "mathOp2");
            return;
        }
        const idx = MATHOP1.index(oper) orelse {
            try constHandleEmit(self, out, fbNum(0));
            return;
        };
        try eI32Const(out, self.alloc, idx);
        try exprInput(self, out, block, "NUM", fbStr(""));
        try callHost(self, out, "mathOp1");
        return;
    }
    if (std.mem.eql(u8, op, "motion_xposition")) {
        try callHost(self, out, "xPos");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "motion_yposition")) {
        try callHost(self, out, "yPos");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "motion_direction")) {
        try callHost(self, out, "getDirection");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "motion_size") or std.mem.eql(u8, op, "looks_size")) {
        try callHost(self, out, "getSizeF");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "motion_costumenumbername") or std.mem.eql(u8, op, "looks_costumenumbername")) {
        const mode = try self.fieldStr(block, "NUMBER_NAME", "number");
        try eI32Const(out, self.alloc, if (std.mem.eql(u8, mode, "name")) 1 else 0);
        try callHost(self, out, "costumeNumberName");
        return;
    }
    if (std.mem.eql(u8, op, "looks_backdropnumbername")) {
        const mode = try self.fieldStr(block, "NUMBER_NAME", "number");
        try eI32Const(out, self.alloc, if (std.mem.eql(u8, mode, "name")) 1 else 0);
        try callHost(self, out, "backdropNumberName");
        return;
    }
    if (std.mem.eql(u8, op, "looks_ghosteffect")) {
        try constHandleEmit(self, out, fbStr("ghost"));
        try callHost(self, out, "getEffectF");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "looks_brightnesseffect")) {
        try constHandleEmit(self, out, fbStr("brightness"));
        try callHost(self, out, "getEffectF");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_timer")) {
        try callHost(self, out, "timerF");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_current")) {
        const unit_raw = try self.fieldStr(block, "CURRENTMENU", "");
        var unit_buf: [32]u8 = undefined;
        const unit = lowerAsciiInto(unit_raw, &unit_buf);
        try eI32Const(out, self.alloc, currentUnitIndex(unit));
        try callHost(self, out, "currentUnitH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_mousex")) {
        try callHost(self, out, "mouseXH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_mousey")) {
        try callHost(self, out, "mouseYH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_mousedown")) {
        try callHost(self, out, "mouseDownH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_keypressed")) {
        const fb = self.fieldVal(block, "KEY_OPTION") orelse fbStr("");
        try exprInput(self, out, block, "KEY_OPTION", fb);
        try callHost(self, out, "keyPressedH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_touchingobject")) {
        var spec = self.inputSpec(block, "TOUCHINGOBJECTID");
        if (spec.block_id == null and !spec.has_literal) spec = self.inputSpec(block, "TOUCHINGOBJECTMENU");
        const fb = self.fieldVal(block, "TOUCHINGOBJECTMENU") orelse fbStr("");
        try emitInputSpec(self, out, spec, fb);
        try callHost(self, out, "touchingObjectH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_touchingcolor")) {
        try exprInput(self, out, block, "COLOR", fbStr(""));
        try callHost(self, out, "touchingColorH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_coloristouching") or std.mem.eql(u8, op, "sensing_coloristouchingcolor")) {
        const fb = self.fieldVal(block, "COLOR1") orelse (self.fieldVal(block, "COLOR") orelse fbStr(""));
        try exprInput(self, out, block, "COLOR", fb);
        try exprInput(self, out, block, "COLOR2", fbStr(""));
        try callHost(self, out, "colorIsTouchingH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_distanceto")) {
        const fb = self.fieldVal(block, "DISTANCETOMENU") orelse fbStr("");
        try exprInput(self, out, block, "DISTANCETOMENU", fb);
        try callHost(self, out, "distanceToF");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_answer")) {
        try callHost(self, out, "answerH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_loudness")) {
        try callHost(self, out, "loudnessF");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_loud")) {
        try eI32Const(out, self.alloc, 0);
        try callHost(self, out, "loudnessF");
        try callHost(self, out, "numValue");
        try constHandleEmit(self, out, fbNum(10));
        try callHost(self, out, "cmpOp");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_dayssince2000")) {
        try callHost(self, out, "daysSince2000F");
        try callHost(self, out, "numValue");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_username")) {
        try callHost(self, out, "usernameH");
        return;
    }
    if (std.mem.eql(u8, op, "sensing_of")) {
        const prop = try self.fieldStr(block, "PROPERTY", "");
        const fb = self.fieldVal(block, "OBJECT") orelse fbStr("");
        try exprInput(self, out, block, "OBJECT", fb);
        try constHandleEmit(self, out, .{ .string = prop });
        try callHost(self, out, "ofPropertyH");
        return;
    }
    if (std.mem.eql(u8, op, "data_variable")) {
        const token = self.fieldVarToken(block, "VARIABLE");
        var tmp = ArrayList(u8).empty;
        defer tmp.deinit(self.alloc);
        if (try emitFastVarHandle(self, &tmp, token)) {
            try out.appendSlice(self.alloc, tmp.items);
            return;
        }
        try constHandleEmit(self, out, token);
        try callHost(self, out, "varGetH");
        return;
    }
    if (std.mem.eql(u8, op, "data_listcontents")) {
        try constHandleEmit(self, out, self.fieldVal(block, "LIST") orelse fbStr(""));
        try callHost(self, out, "listContentsH");
        return;
    }
    if (std.mem.eql(u8, op, "data_itemoflist")) {
        try listTokenEmit(self, out, block);
        try exprInput(self, out, block, "INDEX", fbNum(1));
        try callHost(self, out, "listItemH");
        return;
    }
    if (std.mem.eql(u8, op, "data_lengthoflist")) {
        try listTokenEmit(self, out, block);
        try callHost(self, out, "listLengthH");
        return;
    }
    if (std.mem.eql(u8, op, "data_itemnumoflist")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try valInput(self, out, block, "ITEM", fbStr(""));
            if (self.ctx.core.list_index_of_fn >= 0) {
                try eCall(out, self.alloc, @intCast(self.ctx.core.list_index_of_fn));
                try eOp(out, self.alloc, OP.f64_convert_i32_s);
                try callHost(self, out, "numValue");
                return;
            }
        }
        try listTokenEmit(self, out, block);
        try exprInput(self, out, block, "ITEM", fbStr(""));
        try callHost(self, out, "listIndexOfH");
        return;
    }
    if (std.mem.eql(u8, op, "data_listcontainsitem")) {
        const token = self.fieldVarToken(block, "LIST");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListHdr(self, out, layout);
            try valInput(self, out, block, "ITEM", fbStr(""));
            if (self.ctx.core.list_contains_fn >= 0) {
                try eCall(out, self.alloc, @intCast(self.ctx.core.list_contains_fn));
                try callHost(self, out, "boolValue");
                return;
            }
        }
        try listTokenEmit(self, out, block);
        try exprInput(self, out, block, "ITEM", fbStr(""));
        try callHost(self, out, "listContainsH");
        return;
    }
    if (std.mem.eql(u8, op, "control_get_counter")) {
        try callHost(self, out, "counterH");
        return;
    }
    if (std.mem.eql(u8, op, "sound_volume")) {
        try callHost(self, out, "soundVolumeF");
        try callHost(self, out, "numValue");
        return;
    }
    if (isArgReporter(op)) {
        const name = try self.fieldStr(block, "VALUE", "");
        if (self.direct_mode) {
            if (self.direct_arg_locals.get(name)) |local| {
                try eLocalGet(out, self.alloc, local);
                try callHost(self, out, "numValue");
                return;
            }
            try constHandleEmit(self, out, fbNum(0));
            return;
        }
        const slot = self.arg_slots_by_reporter.get(name) orelse self.arg_slots_by_name.get(name);
        if (slot) |s| {
            try slotTagGet(self, out, 0, s);
            try eOp(out, self.alloc, OP.i32_eqz);
            try eIfT(out, self.alloc, vt_i32);
            try slotGetF(self, out, 0, s);
            try callHost(self, out, "numValue");
            try eElse(out, self.alloc);
            try slotHandleGet(self, out, 0, s);
            try eEnd(out, self.alloc);
            return;
        }
        try constHandleEmit(self, out, fbNum(0));
        return;
    }
    return error.UnknownOpcode;
}

fn emitDirectPromoF64Value(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue) CompileError!void {
    // Promoted-variable primitive spec -> bare register read.
    if (spec.block_id == null and spec.has_literal and spec.primitive_type == 12) {
        if (try directPromotedLocalForToken(self, spec.literal orelse fbStr(""))) |local| {
            try eLocalGet(out, self.alloc, local);
            return;
        }
    }
    if (spec.block_id) |bid| {
        const b = try self.blockById(bid);
        if (std.mem.eql(u8, b.opcode, "data_variable")) {
            const token = self.fieldVarToken(b, "VARIABLE");
            if (try directPromotedLocalForToken(self, token)) |local| {
                try eLocalGet(out, self.alloc, local);
                return;
            }
        }
    }
    var tmp = ArrayList(u8).empty;
    defer tmp.deinit(self.alloc);
    var may: bool = false;
    if (try emitNumStaticSpec(self, &tmp, spec, fallback, &may)) {
        try out.appendSlice(self.alloc, tmp.items);
        if (may) try nanZeroTail(self, out);
        return;
    }
    try emitNumInputSpec(self, out, spec, fallback);
}

/// Emit a spec as NaN-boxed numeric bits (i64 on stack): static numeric
/// producers become their f64 value canonicalized (NaN preserved as
/// VAL_NAN, unlike `emitNumInputSpec` which zeroes NaN for arithmetic
/// contexts); anything else goes through val -> f64 -> canonical.
/// Used for storage into provably numeric vars / numeric-only lists so
/// stored bits are always numeric f64, never string-tagged canonical
/// numeric literals (`"5"` would otherwise be stored as a string handle).
fn emitNumericValSpec(self: *Compiler, out: *ArrayList(u8), spec: InputSpec, fallback: JsonValue) CompileError!void {
    var tmp = ArrayList(u8).empty;
    defer tmp.deinit(self.alloc);
    var may_nan: bool = false;
    if (try emitNumStaticSpec(self, &tmp, spec, fallback, &may_nan)) {
        try out.appendSlice(self.alloc, tmp.items);
        try emitNumCanonicalTail(self, out);
        return;
    }
    try emitValInputSpec(self, out, spec, fallback);
    try emitValToNumberTail(self, out);
    try emitNumCanonicalTail(self, out);
}

fn emitSetVariableFast(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block) CompileError!bool {
    const token = self.fieldVarToken(block, "VARIABLE");
    if (self.direct_mode) {
        if (try directPromotedLocalForToken(self, token)) |local| {
            try emitDirectPromoF64Value(self, out, self.inputSpec(block, "VALUE"), fbStr(""));
            try eLocalSet(out, self.alloc, local);
            return true;
        }
    }
    const layout = (try fastVarForToken(self, token)) orelse return false;
    var valbuf = ArrayList(u8).empty;
    defer valbuf.deinit(self.alloc);
    // Provably numeric vars always store numeric bits (P4): canonical
    // numeric literals / numeric producers must not be stored as
    // string-tagged values a direct f64 load would misread.
    const num_key = try varLayoutKey(self.alloc, layout.target_index, layout.key);
    if (self.ctx.project_numeric_vars.contains(num_key)) {
        try emitNumericValSpec(self, &valbuf, self.inputSpec(block, "VALUE"), fbNum(0));
    } else {
        try emitValInputSpec(self, &valbuf, self.inputSpec(block, "VALUE"), fbStr(""));
    }
    try storeVarVal(self, out, layout, &valbuf);
    return true;
}

fn emitChangeVariableFast(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block) CompileError!bool {
    const token = self.fieldVarToken(block, "VARIABLE");
    if (self.direct_mode) {
        if (try directPromotedLocalForToken(self, token)) |local| {
            try eLocalGet(out, self.alloc, local);
            try emitDirectPromoF64Value(self, out, self.inputSpec(block, "VALUE"), fbNum(0));
            try eOp(out, self.alloc, OP.f64_add);
            try eLocalSet(out, self.alloc, local);
            return true;
        }
    }
    const layout = (try fastVarForToken(self, token)) orelse return false;
    try emitVarAddr(self, out, layout);
    try emitVarLoadVal(self, out, layout);
    try emitValToNumberTail(self, out);
    try emitValInputSpec(self, out, self.inputSpec(block, "VALUE"), fbNum(0));
    try emitValToNumberTail(self, out);
    try eOp(out, self.alloc, OP.f64_add);
    try emitNumCanonicalTail(self, out);
    try eI64Store(out, self.alloc, 0);
    return true;
}

fn emitListClearInline(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout) CompileError!void {
    try emitListHdr(self, out, layout);
    try eI32Const(out, self.alloc, 0);
    try eI32Store(out, self.alloc, 4);
}

fn emitListDeleteLastInline(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout) CompileError!void {
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 4);
    try eLocalTee(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, 0);
    try eOp(out, self.alloc, OP.i32_gt_s);
    try eIf(out, self.alloc);
    try emitListHdr(self, out, layout);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.i32_sub);
    try eI32Store(out, self.alloc, 4);
    try eEnd(out, self.alloc);
}

/// Inline list push for a known header pointer (numeric-only list):
/// `len < cap` stores the 8-byte value directly at
/// `data_ptr + len * 8` and increments `len` in place; only the cold
/// `len >= cap` path calls `$listAdd` (grow + append).
fn emitListAddInline(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout, spec: InputSpec, fallback: JsonValue) CompileError!void {
    try emitNumericValSpec(self, out, spec, fallback);
    try eLocalSet(out, self.alloc, self.i64_tmp_local);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 4);
    try eLocalTee(out, self.alloc, self.i32_tmp_local);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 8);
    try eOp(out, self.alloc, OP.i32_ge_s);
    try eIf(out, self.alloc);
    try emitListHdr(self, out, layout);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    try callCore(self, out, self.ctx.core.list_add_fn);
    try eElse(out, self.alloc);
    try emitListHdr(self, out, layout);
    try eI32Load(out, self.alloc, 0);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, 3);
    try eOp(out, self.alloc, OP.i32_shl);
    try eOp(out, self.alloc, OP.i32_add);
    try eLocalGet(out, self.alloc, self.i64_tmp_local);
    try eI64Store(out, self.alloc, 0);
    try emitListHdr(self, out, layout);
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.i32_add);
    try eI32Store(out, self.alloc, 4);
    try eEnd(out, self.alloc);
}

fn emitExec(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block) CompileError!void {
    const op = block.opcode;
    if (isExprOpcode(op) or isMenuOpcode(op)) {
        try emitExprVal(self, out, block.id);
        try eDrop(out, self.alloc);
        return;
    }
    const fldHandle = struct {
        fn emit(s: *Compiler, o: *ArrayList(u8), b: *const Sb3Block, name: []const u8) CompileError!void {
            try constHandleEmit(s, o, s.fieldVal(b, name) orelse fbStr(""));
        }
    };

    if (std.mem.eql(u8, op, "motion_movesteps")) {
        try exprInput(self, out, block, "STEPS", fbNum(10));
        try callHost(self, out, "moveStepsH");
    } else if (std.mem.eql(u8, op, "motion_turnright")) {
        try exprInput(self, out, block, "DEGREES", fbNum(15));
        try callHost(self, out, "turnRightH");
    } else if (std.mem.eql(u8, op, "motion_turnleft")) {
        try exprInput(self, out, block, "DEGREES", fbNum(15));
        try callHost(self, out, "turnLeftH");
    } else if (std.mem.eql(u8, op, "motion_gotoxy")) {
        try exprInput(self, out, block, "X", fbNum(0));
        try exprInput(self, out, block, "Y", fbNum(0));
        try callHost(self, out, "gotoXYH");
    } else if (std.mem.eql(u8, op, "motion_goto")) {
        try exprInput(self, out, block, "TO", fbStr("_random_"));
        try callHost(self, out, "gotoMenuH");
    } else if (std.mem.eql(u8, op, "motion_pointtowards")) {
        try exprInput(self, out, block, "TOWARDS", fbStr("_mouse_"));
        try callHost(self, out, "pointTowardsH");
    } else if (std.mem.eql(u8, op, "motion_pointindirection")) {
        try exprInput(self, out, block, "DIRECTION", fbNum(90));
        try callHost(self, out, "pointInDirectionH");
    } else if (std.mem.eql(u8, op, "motion_changexby")) {
        try numInput(self, out, block, "DX", fbNum(0));
        try eI32Const(out, self.alloc, 0);
        try eCall(out, self.alloc, self.ctx.helpers.fast_change_xy);
    } else if (std.mem.eql(u8, op, "motion_setx")) {
        try exprInput(self, out, block, "X", fbNum(0));
        try callHost(self, out, "setXPosH");
    } else if (std.mem.eql(u8, op, "motion_changeyby")) {
        try numInput(self, out, block, "DY", fbNum(0));
        try eI32Const(out, self.alloc, 1);
        try eCall(out, self.alloc, self.ctx.helpers.fast_change_xy);
    } else if (std.mem.eql(u8, op, "motion_sety")) {
        try exprInput(self, out, block, "Y", fbNum(0));
        try callHost(self, out, "setYPosH");
    } else if (std.mem.eql(u8, op, "motion_ifonedgebounce")) {
        try callHost(self, out, "bounceEdge");
    } else if (std.mem.eql(u8, op, "motion_setrotationstyle")) {
        try fldHandle.emit(self, out, block, "STYLE");
        try callHost(self, out, "setRotationStyleH");
    } else if (std.mem.eql(u8, op, "looks_say")) {
        try exprInput(self, out, block, "MESSAGE", fbStr("Hello!"));
        try callHost(self, out, "sayH");
    } else if (std.mem.eql(u8, op, "looks_sayforsecs")) {
        try exprInput(self, out, block, "MESSAGE", fbStr("Hello!"));
        try exprInput(self, out, block, "SECS", fbNum(2));
        try callHost(self, out, "sayForH");
    } else if (std.mem.eql(u8, op, "looks_think")) {
        try exprInput(self, out, block, "MESSAGE", fbStr("Hmm..."));
        try callHost(self, out, "thinkH");
    } else if (std.mem.eql(u8, op, "looks_thinkforsecs")) {
        try exprInput(self, out, block, "MESSAGE", fbStr("Hmm..."));
        try exprInput(self, out, block, "SECS", fbNum(2));
        try callHost(self, out, "thinkForH");
    } else if (std.mem.eql(u8, op, "looks_show")) {
        try eI32Const(out, self.alloc, 1);
        try callHost(self, out, "setVisibleI");
    } else if (std.mem.eql(u8, op, "looks_hide")) {
        try eI32Const(out, self.alloc, 0);
        try callHost(self, out, "setVisibleI");
    } else if (std.mem.eql(u8, op, "looks_switchcostumeto")) {
        try exprInput(self, out, block, "COSTUME", fbNum(1));
        try callHost(self, out, "setCostumeH");
    } else if (std.mem.eql(u8, op, "looks_nextcostume")) {
        try callHost(self, out, "nextCostume");
    } else if (std.mem.eql(u8, op, "looks_switchbackdropto") or std.mem.eql(u8, op, "looks_switchbackdroptoandwait")) {
        try exprInput(self, out, block, "BACKDROP", fbNum(1));
        try callHost(self, out, "setBackdropH");
    } else if (std.mem.eql(u8, op, "looks_nextbackdrop")) {
        try callHost(self, out, "nextBackdrop");
    } else if (std.mem.eql(u8, op, "looks_changesizeby")) {
        try exprInput(self, out, block, "CHANGE", fbNum(10));
        try callHost(self, out, "changeSizeByH");
    } else if (std.mem.eql(u8, op, "looks_setsize") or std.mem.eql(u8, op, "looks_setsizeto")) {
        try exprInput(self, out, block, "SIZE", fbNum(100));
        try callHost(self, out, "setSizeH");
    } else if (std.mem.eql(u8, op, "looks_changeeffectby") or std.mem.eql(u8, op, "looks_changegrapheffect")) {
        try fldHandle.emit(self, out, block, "EFFECT");
        try exprInput(self, out, block, "CHANGE", fbNum(0));
        try callHost(self, out, "changeEffectH");
    } else if (std.mem.eql(u8, op, "looks_seteffectto") or std.mem.eql(u8, op, "looks_setgraphiceffect")) {
        try fldHandle.emit(self, out, block, "EFFECT");
        try exprInput(self, out, block, "VALUE", fbNum(0));
        try callHost(self, out, "setEffectH");
    } else if (std.mem.eql(u8, op, "looks_cleargraphiceffects")) {
        try callHost(self, out, "clearEffects");
    } else if (std.mem.eql(u8, op, "looks_goforwardordward") or std.mem.eql(u8, op, "looks_goforwardordwardordward") or std.mem.eql(u8, op, "looks_goforwardordwardordwardord")) {
        try eI32Const(out, self.alloc, 0);
        try exprInput(self, out, block, "NUM", fbNum(1));
        try callHost(self, out, "goLayersH");
    } else if (std.mem.eql(u8, op, "looks_gobackwardordward") or std.mem.eql(u8, op, "looks_gobackwardordwardordward")) {
        try eI32Const(out, self.alloc, 1);
        try exprInput(self, out, block, "NUM", fbNum(1));
        try callHost(self, out, "goLayersH");
    } else if (std.mem.eql(u8, op, "looks_goforwardbackwardlayers")) {
        const fb_str = try self.fieldStr(block, "FORWARD_BACKWARD", "forward");
        try eI32Const(out, self.alloc, if (std.mem.eql(u8, fb_str, "backward")) 1 else 0);
        try exprInput(self, out, block, "NUM", fbNum(1));
        try callHost(self, out, "goLayersH");
    } else if (std.mem.eql(u8, op, "looks_gotofrontback")) {
        try fldHandle.emit(self, out, block, "FRONT_BACK");
        try callHost(self, out, "goToFrontBackH");
    } else if (std.mem.eql(u8, op, "looks_stamp")) {
        try callHost(self, out, "stamp");
    } else if (std.mem.eql(u8, op, "sound_play")) {
        try exprInput(self, out, block, "SOUND_MENU", fbStr(""));
        try callHost(self, out, "soundPlayH");
    } else if (std.mem.eql(u8, op, "sound_stopallsounds")) {
        try callHost(self, out, "soundStopAll");
    } else if (std.mem.eql(u8, op, "sound_cleareffects")) {
        try callHost(self, out, "clearSoundEffects");
    } else if (std.mem.eql(u8, op, "sound_seteffectto") or std.mem.eql(u8, op, "sound_seteffectsbysound")) {
        try fldHandle.emit(self, out, block, "EFFECT");
        try exprInput(self, out, block, "VALUE", fbNum(0));
        try callHost(self, out, "setSoundEffectH");
    } else if (std.mem.eql(u8, op, "sound_changeeffectby")) {
        try fldHandle.emit(self, out, block, "EFFECT");
        try exprInput(self, out, block, "VALUE", fbNum(0));
        try callHost(self, out, "changeSoundEffectH");
    } else if (std.mem.eql(u8, op, "sound_changevolumeby")) {
        try exprInput(self, out, block, "VOLUME", fbNum(0));
        try callHost(self, out, "changeVolumeByH");
    } else if (std.mem.eql(u8, op, "sound_setvolumeto")) {
        try exprInput(self, out, block, "VOLUME", fbNum(100));
        try callHost(self, out, "setVolumeToH");
    } else if (std.mem.eql(u8, op, "event_broadcast")) {
        try exprInput(self, out, block, "BROADCAST_INPUT", fbStr(""));
        try callHost(self, out, "broadcastH");
    } else if (std.mem.eql(u8, op, "control_create_clone_of")) {
        try exprInput(self, out, block, "CLONE_OPTION", fbStr("_myself_"));
        try callHost(self, out, "createCloneH");
    } else if (std.mem.eql(u8, op, "data_setvariableto")) {
        if (!try emitSetVariableFast(self, out, block)) {
            try constHandleEmit(self, out, self.fieldVarToken(block, "VARIABLE"));
            try exprInput(self, out, block, "VALUE", fbStr(""));
            try callHost(self, out, "varSetH");
        }
    } else if (std.mem.eql(u8, op, "data_changevariableby")) {
        if (!try emitChangeVariableFast(self, out, block)) {
            try constHandleEmit(self, out, self.fieldVarToken(block, "VARIABLE"));
            try exprInput(self, out, block, "VALUE", fbStr(""));
            try callHost(self, out, "varChangeByH");
        }
    } else if (std.mem.eql(u8, op, "data_addtolist")) {
        const token = self.fieldVal(block, "LIST") orelse fbStr("");
        const input_name: []const u8 = if (block.inputs.contains("ITEM")) "ITEM" else "VALUE";
        if (try fastNumericListForToken(self, token)) |layout| {
            // Numeric-only storage: store numeric bits, never string tags.
            // Inline push on the known header (direct and frame paths
            // share this emitter): len < cap stores in place, $listAdd
            // only on the cold grow path.
            if (self.ctx.core.list_add_fn >= 0) {
                try emitListAddInline(self, out, layout, self.inputSpec(block, input_name), fbNum(0));
            } else {
                try emitListHdr(self, out, layout);
                try emitNumericValSpec(self, out, self.inputSpec(block, input_name), fbNum(0));
                try callCore(self, out, self.ctx.core.list_add_fn);
            }
        } else {
            try constHandleEmit(self, out, token);
            try exprInput(self, out, block, input_name, fbStr(""));
            try callHost(self, out, "listAddH");
        }
    } else if (std.mem.eql(u8, op, "data_deleteoflist")) {
        const token = self.fieldVal(block, "LIST") orelse fbStr("");
        var handled = false;
        if (try fastNumericListForToken(self, token)) |layout| {
            const idx_spec = self.inputSpec(block, "INDEX");
            if (!isKeywordIndexSpec(self, idx_spec)) {
                try emitListHdr(self, out, layout);
                try numInput(self, out, block, "INDEX", fbNum(1));
                try callCore(self, out, self.ctx.core.list_delete_num_fn);
                handled = true;
            } else if (keywordIndexLiteral(self, idx_spec)) |kw| {
                if (std.mem.eql(u8, kw, "all")) {
                    try emitListClearInline(self, out, layout);
                    handled = true;
                } else if (std.mem.eql(u8, kw, "last")) {
                    try emitListDeleteLastInline(self, out, layout);
                    handled = true;
                }
            }
        }
        if (!handled) {
            try constHandleEmit(self, out, token);
            try exprInput(self, out, block, "INDEX", fbNum(1));
            try callHost(self, out, "listDeleteH");
        }
    } else if (std.mem.eql(u8, op, "data_deletealloflist")) {
        const token = self.fieldVal(block, "LIST") orelse fbStr("");
        if (try fastNumericListForToken(self, token)) |layout| {
            try emitListClearInline(self, out, layout);
        } else {
            try constHandleEmit(self, out, token);
            try callHost(self, out, "listClearH");
        }
    } else if (std.mem.eql(u8, op, "data_insertatlist")) {
        const token = self.fieldVal(block, "LIST") orelse fbStr("");
        var handled = false;
        if (try fastNumericListForToken(self, token)) |layout| {
            const idx_spec = self.inputSpec(block, "INDEX");
            if (!isKeywordIndexSpec(self, idx_spec)) {
                try emitListHdr(self, out, layout);
                try numInput(self, out, block, "INDEX", fbNum(1));
                try emitNumericValSpec(self, out, self.inputSpec(block, "ITEM"), fbNum(0));
                try callCore(self, out, self.ctx.core.list_insert_num_fn);
                handled = true;
            }
        }
        if (!handled) {
            try constHandleEmit(self, out, token);
            try exprInput(self, out, block, "INDEX", fbNum(1));
            try exprInput(self, out, block, "ITEM", fbStr(""));
            try callHost(self, out, "listInsertH");
        }
    } else if (std.mem.eql(u8, op, "data_replaceitemoflist")) {
        const token = self.fieldVal(block, "LIST") orelse fbStr("");
        var handled = false;
        if (try fastNumericListForToken(self, token)) |layout| {
            const idx_spec = self.inputSpec(block, "INDEX");
            if (!isKeywordIndexSpec(self, idx_spec)) {
                try emitListHdr(self, out, layout);
                try numInput(self, out, block, "INDEX", fbNum(1));
                try emitNumericValSpec(self, out, self.inputSpec(block, "ITEM"), fbNum(0));
                try callCore(self, out, self.ctx.core.list_replace_num_fn);
                handled = true;
            }
        }
        if (!handled) {
            try constHandleEmit(self, out, token);
            try exprInput(self, out, block, "INDEX", fbNum(1));
            try exprInput(self, out, block, "ITEM", fbStr(""));
            try callHost(self, out, "listReplaceH");
        }
    } else if (std.mem.eql(u8, op, "pen_penUp") or std.mem.eql(u8, op, "pen_penup")) {
        try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.sprite_xy_base + 16));
        try eI32Const(out, self.alloc, 0);
        try eI32Store(out, self.alloc, 0);
    } else if (std.mem.eql(u8, op, "pen_penDown") or std.mem.eql(u8, op, "pen_pendown")) {
        try eCall(out, self.alloc, self.ctx.helpers.fast_pen_down);
    } else if (std.mem.eql(u8, op, "pen_stamp")) {
        try callHost(self, out, "stamp");
    } else if (std.mem.eql(u8, op, "pen_clear")) {
        try callHost(self, out, "penClear");
    } else if (std.mem.eql(u8, op, "pen_setPenColorToColor") or std.mem.eql(u8, op, "pen_setpencolortovalue")) {
        const c_spec = self.inputSpec(block, "COLOR");
        var handled = false;
        if (try isNumericResultSpec(self, c_spec)) {
            var tmp = ArrayList(u8).empty;
            defer tmp.deinit(self.alloc);
            var may: bool = false;
            if (try emitNumStaticSpec(self, &tmp, c_spec, fbNum(0), &may)) {
                try out.appendSlice(self.alloc, tmp.items);
                if (may) try nanZeroTail(self, out);
                try eCall(out, self.alloc, self.ctx.helpers.fast_set_pen_color);
                handled = true;
            }
        }
        if (!handled) {
            if (c_spec.has_literal and c_spec.block_id == null) {
                const lit = c_spec.literal orelse fbStr("");
                const n = numericLiteralValue(lit);
                const finite = if (n) |nv| std.math.isFinite(nv) else false;
                const non_empty_str = switch (lit) {
                    .string => |s| s.len != 0,
                    else => true,
                };
                if (finite and non_empty_str and c_spec.primitive_type != 12 and c_spec.primitive_type != 13) {
                    try eF64Const(out, self.alloc, n.?);
                    try eCall(out, self.alloc, self.ctx.helpers.fast_set_pen_color);
                    handled = true;
                }
            }
        }
        if (!handled) {
            try exprInput(self, out, block, "COLOR", fbStr(""));
            try callHost(self, out, "setPenColorH");
        }
    } else if (std.mem.eql(u8, op, "pen_changePenColorParamBy")) {
        const fb = self.fieldVal(block, "COLOR_PARAM") orelse fbStr("");
        try exprInput(self, out, block, "COLOR_PARAM", fb);
        try exprInput(self, out, block, "VALUE", fbNum(0));
        try callHost(self, out, "changePenColorParamH");
    } else if (std.mem.eql(u8, op, "pen_setPenColorParamTo")) {
        const fb = self.fieldVal(block, "COLOR_PARAM") orelse fbStr("");
        try exprInput(self, out, block, "COLOR_PARAM", fb);
        try exprInput(self, out, block, "VALUE", fbNum(0));
        try callHost(self, out, "setPenColorParamH");
    } else if (std.mem.eql(u8, op, "pen_changePenSizeBy")) {
        try exprInput(self, out, block, "SIZE", fbNum(0));
        try callHost(self, out, "changePenSizeByH");
    } else if (std.mem.eql(u8, op, "pen_setPenSizeTo")) {
        try exprInput(self, out, block, "SIZE", fbNum(1));
        try callHost(self, out, "setPenSizeToH");
    } else if (std.mem.eql(u8, op, "control_incr_counter")) {
        try callHost(self, out, "counterIncr");
    } else if (std.mem.eql(u8, op, "control_clear_counter")) {
        try callHost(self, out, "counterClear");
    } else if (std.mem.eql(u8, op, "sensing_setdragmode")) {
        try fldHandle.emit(self, out, block, "DRAG_MODE");
        try callHost(self, out, "setDragModeH");
    } else if (std.mem.eql(u8, op, "sensing_resettimer")) {
        try callHost(self, out, "resetTimer");
    } else if (std.mem.eql(u8, op, "data_showvariable")) {
        try constHandleEmit(self, out, self.fieldVal(block, "VARIABLE") orelse fbStr(""));
        try eI32Const(out, self.alloc, 0);
        try eI32Const(out, self.alloc, 1);
        try callHost(self, out, "setMonitorVisibleH");
    } else if (std.mem.eql(u8, op, "data_hidevariable")) {
        try constHandleEmit(self, out, self.fieldVal(block, "VARIABLE") orelse fbStr(""));
        try eI32Const(out, self.alloc, 0);
        try eI32Const(out, self.alloc, 0);
        try callHost(self, out, "setMonitorVisibleH");
    } else if (std.mem.eql(u8, op, "data_showlist")) {
        try constHandleEmit(self, out, self.fieldVal(block, "LIST") orelse fbStr(""));
        try eI32Const(out, self.alloc, 1);
        try eI32Const(out, self.alloc, 1);
        try callHost(self, out, "setMonitorVisibleH");
    } else if (std.mem.eql(u8, op, "data_hidelist")) {
        try constHandleEmit(self, out, self.fieldVal(block, "LIST") orelse fbStr(""));
        try eI32Const(out, self.alloc, 1);
        try eI32Const(out, self.alloc, 0);
        try callHost(self, out, "setMonitorVisibleH");
    } else if (std.mem.eql(u8, op, "data_variable") or std.mem.eql(u8, op, "data_listcontents")) {
        // Top-level reporter shadows used as statements: drop the value.
        try emitExprVal(self, out, block.id);
        try eDrop(out, self.alloc);
    } else {
        return error.UnknownOpcode;
    }
}

// ----- continuation (frame) function emission -----

const FRAME_LOCAL: u32 = 0;
const PC_LOCAL: u32 = 1;
const RESULT_LOCAL: u32 = 2;
const WARPCOUNT_LOCAL: u32 = 3;
const FRAMETMP_LOCAL: u32 = 4;

fn savePc(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, 0, 0);
    try eLocalGet(out, self.alloc, PC_LOCAL);
    try eOp(out, self.alloc, OP.f64_convert_i32_s);
    try eF64Store(out, self.alloc, 0);
}

fn setPc(self: *Compiler, out: *ArrayList(u8), v: i32) CompileError!void {
    try eI32Const(out, self.alloc, v);
    try eLocalSet(out, self.alloc, PC_LOCAL);
}

fn contBr(self: *Compiler, out: *ArrayList(u8), target: i32, case_idx: i64, n: i64, extra: i64) CompileError!void {
    try setPc(self, out, target);
    try eBr(out, self.alloc, @intCast(n - 1 - case_idx + extra));
}

fn yieldReturn(self: *Compiler, out: *ArrayList(u8), target: i32, code: i32) CompileError!void {
    try setPc(self, out, target);
    try savePc(self, out);
    try eI32Const(out, self.alloc, code);
    try eReturn(out, self.alloc);
}

fn loopYield(self: *Compiler, out: *ArrayList(u8), warp: bool, is_procedure: bool, target: i32, case_idx: i64, n: i64, extra: i64) CompileError!void {
    if (warp) {
        try contBr(self, out, target, case_idx, n, extra);
    } else {
        try yieldReturn(self, out, target, if (is_procedure) 4 else 3);
    }
}

fn emitForCond(self: *Compiler, out: *ArrayList(u8), counter_slot: i32, to_slot: i32, by_slot: i32) CompileError!void {
    try slotGetF(self, out, 0, by_slot);
    try eF64Const(out, self.alloc, 0);
    try eOp(out, self.alloc, OP.f64_lt);
    try eIfT(out, self.alloc, vt_i32);
    try slotGetF(self, out, 0, counter_slot);
    try slotGetF(self, out, 0, to_slot);
    try eOp(out, self.alloc, OP.f64_ge);
    try eElse(out, self.alloc);
    try slotGetF(self, out, 0, counter_slot);
    try slotGetF(self, out, 0, to_slot);
    try eOp(out, self.alloc, OP.f64_le);
    try eEnd(out, self.alloc);
}

fn emitFunction(self: *Compiler, out: *ArrayList(u8), warp: bool, entry_pc: i32, is_procedure: bool) CompileError!void {
    const n: i64 = @intCast(self.nodes.items.len);
    // pc = (i32) slotGet(frame, 0); fresh frames -> entry
    try slotGetF(self, out, FRAME_LOCAL, 0);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try eLocalGet(out, self.alloc, PC_LOCAL);
    try eOp(out, self.alloc, OP.i32_eqz);
    try eIf(out, self.alloc);
    try eI32Const(out, self.alloc, entry_pc);
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try eEnd(out, self.alloc);

    try eBlock(out, self.alloc); // exit
    try eLoop(out, self.alloc);
    if (warp) {
        try eLocalGet(out, self.alloc, WARPCOUNT_LOCAL);
        try eI32Const(out, self.alloc, 1);
        try eOp(out, self.alloc, OP.i32_add);
        try eLocalTee(out, self.alloc, WARPCOUNT_LOCAL);
        try eI32Const(out, self.alloc, 1024);
        try eOp(out, self.alloc, OP.i32_ge_s);
        try eIf(out, self.alloc);
        // save pc, warpTick(frame), reset count
        try emitFrameSlotAddr(self, out, FRAME_LOCAL, 0, 0);
        try eLocalGet(out, self.alloc, PC_LOCAL);
        try eOp(out, self.alloc, OP.f64_convert_i32_s);
        try eF64Store(out, self.alloc, 0);
        try eLocalGet(out, self.alloc, FRAME_LOCAL);
        try callHost(self, out, "warpTick");
        try eI32Const(out, self.alloc, 0);
        try eLocalSet(out, self.alloc, WARPCOUNT_LOCAL);
        try eEnd(out, self.alloc);
    }
    var bi: i64 = 0;
    while (bi < n) : (bi += 1) try eBlock(out, self.alloc);
    const targets = try self.alloc.alloc(u32, @intCast(n));
    for (targets, 0..) |*t, i| t.* = @intCast(i);
    try eLocalGet(out, self.alloc, PC_LOCAL);
    try eBrTable(out, self.alloc, targets, @intCast(n + 1));

    var ci: i64 = 0;
    while (ci < n) : (ci += 1) {
        try eEnd(out, self.alloc); // close case block
        const node = self.nodes.items[@intCast(ci)];
        const loop_depth: i64 = n - 1 - ci;
        switch (node) {
            .done => {
                try eI32Const(out, self.alloc, 0);
                try eReturn(out, self.alloc);
            },
            .exec => |nd| {
                try emitExec(self, out, nd.block);
                try contBr(self, out, nd.next, ci, n, 0);
            },
            .wait => |nd| {
                try eLocalGet(out, self.alloc, FRAME_LOCAL);
                try eI32Const(out, self.alloc, nd.slot);
                try exprInput(self, out, nd.block, "DURATION", fbNum(0));
                try callHost(self, out, "waitPoll");
                try eIf(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 1);
                try eEnd(out, self.alloc);
                try yieldReturn(self, out, @intCast(ci), 1);
            },
            .glide => |nd| {
                if (std.mem.eql(u8, nd.block.opcode, "motion_glideto")) {
                    try eLocalGet(out, self.alloc, FRAME_LOCAL);
                    try eI32Const(out, self.alloc, nd.slot);
                    try exprInput(self, out, nd.block, "SECS", fbNum(0));
                    try exprInput(self, out, nd.block, "TO", fbStr("_random_"));
                    try callHost(self, out, "glideToPoll");
                } else {
                    try eLocalGet(out, self.alloc, FRAME_LOCAL);
                    try eI32Const(out, self.alloc, nd.slot);
                    try exprInput(self, out, nd.block, "SECS", fbNum(0));
                    try exprInput(self, out, nd.block, "X", fbNum(0));
                    try exprInput(self, out, nd.block, "Y", fbNum(0));
                    try callHost(self, out, "glidePoll");
                }
                try eIf(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 1);
                try eEnd(out, self.alloc);
                try yieldReturn(self, out, @intCast(ci), 1);
            },
            .broadcast_wait => |nd| {
                try eLocalGet(out, self.alloc, FRAME_LOCAL);
                try eI32Const(out, self.alloc, nd.slot);
                try exprInput(self, out, nd.block, "BROADCAST_INPUT", fbStr(""));
                try callHost(self, out, "broadcastWaitPoll");
                try eIf(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 1);
                try eEnd(out, self.alloc);
                try yieldReturn(self, out, @intCast(ci), 5);
            },
            .ask_wait => |nd| {
                try eLocalGet(out, self.alloc, FRAME_LOCAL);
                try eI32Const(out, self.alloc, nd.slot);
                try exprInput(self, out, nd.block, "QUESTION", fbStr(""));
                try callHost(self, out, "askWaitPoll");
                try eIf(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 1);
                try eEnd(out, self.alloc);
                try yieldReturn(self, out, @intCast(ci), 1);
            },
            .sound_until => |nd| {
                try eLocalGet(out, self.alloc, FRAME_LOCAL);
                try eI32Const(out, self.alloc, nd.slot);
                try exprInput(self, out, nd.block, "SOUND_MENU", fbStr(""));
                try callHost(self, out, "soundPlayUntilPoll");
                try eIf(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 1);
                try eEnd(out, self.alloc);
                try yieldReturn(self, out, @intCast(ci), 1);
            },
            .wait_until => |nd| {
                try emitBoolInputSpec(self, out, self.inputSpec(nd.block, "CONDITION"), false);
                try eIf(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 1);
                try eEnd(out, self.alloc);
                try yieldReturn(self, out, @intCast(ci), if (is_procedure) 4 else 3);
            },
            .jump_cond => |nd| {
                if (nd.cond_spec) |spec| {
                    try emitBoolInputSpec(self, out, spec, false);
                } else if (nd.cond_id) |cid| {
                    var tmp = ArrayList(u8).empty;
                    defer tmp.deinit(self.alloc);
                    if (try emitBoolStaticBlock(self, &tmp, cid)) {
                        try out.appendSlice(self.alloc, tmp.items);
                    } else {
                        try emitExprVal(self, out, cid);
                        try callHost(self, out, "valBool");
                    }
                } else {
                    try eI32Const(out, self.alloc, 0);
                }
                try eIf(out, self.alloc);
                try contBr(self, out, nd.then_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.else_pc, ci, n, 0);
            },
            .jump => |nd| {
                try contBr(self, out, nd.target, ci, n, 0);
            },
            .yield_jump => |nd| {
                try loopYield(self, out, warp, is_procedure, nd.target, ci, n, 0);
            },
            .repeat_init => |nd| {
                // limit = nearest(numInput TIMES)
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.limit_slot, 0);
                try numInput(self, out, nd.block, "TIMES", fbNum(0));
                try eOp(out, self.alloc, OP.f64_nearest);
                try eF64Store(out, self.alloc, 0);
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.counter_slot, 0);
                try eF64Const(out, self.alloc, 0);
                try eF64Store(out, self.alloc, 0);
                try contBr(self, out, nd.next, ci, n, 0);
            },
            .repeat_head => |nd| {
                try slotGetF(self, out, FRAME_LOCAL, nd.counter_slot);
                try slotGetF(self, out, FRAME_LOCAL, nd.limit_slot);
                try eOp(out, self.alloc, OP.f64_lt);
                try eIf(out, self.alloc);
                try contBr(self, out, nd.body_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.after_pc, ci, n, 0);
            },
            .repeat_tail => |nd| {
                // counter += 1
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.counter_slot, 0);
                try slotGetF(self, out, FRAME_LOCAL, nd.counter_slot);
                try eF64Const(out, self.alloc, 1);
                try eOp(out, self.alloc, OP.f64_add);
                try eF64Store(out, self.alloc, 0);
                try slotGetF(self, out, FRAME_LOCAL, nd.counter_slot);
                try slotGetF(self, out, FRAME_LOCAL, nd.limit_slot);
                try eOp(out, self.alloc, OP.f64_lt);
                try eIf(out, self.alloc);
                try loopYield(self, out, warp, is_procedure, nd.head_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.after_pc, ci, n, 0);
            },
            .for_each_init => |nd| {
                const list_spec = self.inputSpec(nd.block, "LIST");
                const use_list = list_spec.block_id != null or list_spec.has_literal;
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.idx_slot, 0);
                try eF64Const(out, self.alloc, 0);
                try eF64Store(out, self.alloc, 0);
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.len_slot, 0);
                if (use_list) {
                    try emitInputSpec(self, out, list_spec, self.fieldVal(nd.block, "LIST") orelse fbStr(""));
                    try callHost(self, out, "listLengthH");
                    try callHost(self, out, "valNumber");
                } else {
                    try numInput(self, out, nd.block, "VALUE", fbNum(0));
                }
                try eF64Store(out, self.alloc, 0);
                try contBr(self, out, nd.next, ci, n, 0);
            },
            .for_each_head => |nd| {
                try slotGetF(self, out, FRAME_LOCAL, nd.idx_slot);
                try slotGetF(self, out, FRAME_LOCAL, nd.len_slot);
                try eOp(out, self.alloc, OP.f64_lt);
                try eIf(out, self.alloc);
                try contBr(self, out, nd.body_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.after_pc, ci, n, 0);
            },
            .for_each_set => |nd| {
                const var_token = try forEachVarToken(self, nd.block);
                const list_spec = self.inputSpec(nd.block, "LIST");
                const use_list = list_spec.block_id != null or list_spec.has_literal;
                // idx += 1
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.idx_slot, 0);
                try slotGetF(self, out, FRAME_LOCAL, nd.idx_slot);
                try eF64Const(out, self.alloc, 1);
                try eOp(out, self.alloc, OP.f64_add);
                try eF64Store(out, self.alloc, 0);
                try constHandleEmit(self, out, var_token);
                if (use_list) {
                    try emitInputSpec(self, out, list_spec, self.fieldVal(nd.block, "LIST") orelse fbStr(""));
                    try slotGetF(self, out, FRAME_LOCAL, nd.idx_slot);
                    try callHost(self, out, "numValue");
                    try callHost(self, out, "listItemH");
                } else {
                    try slotGetF(self, out, FRAME_LOCAL, nd.idx_slot);
                    try callHost(self, out, "numValue");
                }
                try callHost(self, out, "varSetH");
                try contBr(self, out, nd.next, ci, n, 0);
            },
            .for_each_tail => |nd| {
                try slotGetF(self, out, FRAME_LOCAL, nd.idx_slot);
                try slotGetF(self, out, FRAME_LOCAL, nd.len_slot);
                try eOp(out, self.alloc, OP.f64_lt);
                try eIf(out, self.alloc);
                try loopYield(self, out, warp, is_procedure, nd.head_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.after_pc, ci, n, 0);
            },
            .for_init => |nd| {
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.counter_slot, 0);
                try numInput(self, out, nd.block, "FROM", fbNum(0));
                try eF64Store(out, self.alloc, 0);
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.to_slot, 0);
                try numInput(self, out, nd.block, "TO", fbNum(0));
                try eF64Store(out, self.alloc, 0);
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.by_slot, 0);
                try numInput(self, out, nd.block, "BY", fbNum(1));
                try eF64Store(out, self.alloc, 0);
                try contBr(self, out, nd.next, ci, n, 0);
            },
            .for_head => |nd| {
                try emitForCond(self, out, nd.counter_slot, nd.to_slot, nd.by_slot);
                try eIf(out, self.alloc);
                try contBr(self, out, nd.body_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.after_pc, ci, n, 0);
            },
            .for_tail => |nd| {
                try emitFrameSlotAddr(self, out, FRAME_LOCAL, nd.counter_slot, 0);
                try slotGetF(self, out, FRAME_LOCAL, nd.counter_slot);
                try slotGetF(self, out, FRAME_LOCAL, nd.by_slot);
                try eOp(out, self.alloc, OP.f64_add);
                try eF64Store(out, self.alloc, 0);
                try emitForCond(self, out, nd.counter_slot, nd.to_slot, nd.by_slot);
                try eIf(out, self.alloc);
                try loopYield(self, out, warp, is_procedure, nd.head_pc, ci, n, 1);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.after_pc, ci, n, 0);
            },
            .call => |nd| {
                try emitCall(self, out, nd, ci, loop_depth, warp);
            },
            .call_resume => |nd| {
                try emitCallResume(self, out, nd, ci, warp);
            },
            .stop => |nd| {
                const opt = try self.fieldStr(nd.block, "STOP_OPTION", "this script");
                if (std.mem.eql(u8, opt, "all")) {
                    try callHost(self, out, "stopAllH");
                    try eI32Const(out, self.alloc, 2);
                    try eReturn(out, self.alloc);
                } else if (std.mem.eql(u8, opt, "other scripts in sprite") or std.mem.eql(u8, opt, "other scripts in stage")) {
                    try callHost(self, out, "stopOthers");
                    try contBr(self, out, nd.next, ci, n, 0);
                } else if (std.mem.eql(u8, opt, "this script")) {
                    try eI32Const(out, self.alloc, 2);
                    try eReturn(out, self.alloc);
                } else {
                    try contBr(self, out, nd.next, ci, n, 0);
                }
            },
            .delete_clone => |nd| {
                try callHost(self, out, "deleteClone");
                try eIf(out, self.alloc);
                try eI32Const(out, self.alloc, 2);
                try eReturn(out, self.alloc);
                try eEnd(out, self.alloc);
                try contBr(self, out, nd.next, ci, n, 0);
            },
        }
    }
    try eEnd(out, self.alloc); // loop
    try eEnd(out, self.alloc); // exit
    try eI32Const(out, self.alloc, 0);
}

fn forEachVarToken(self: *Compiler, block: *const Sb3Block) CompileError!JsonValue {
    _ = self;
    const f = block.fields.get("VARIABLE") orelse return fbStr("");
    if (f.len == 0) return fbStr("");
    if (f.len >= 2) return f[1];
    return f[0];
}

fn mutationArgIds(self: *Compiler, block: *const Sb3Block) CompileError![]const []const u8 {
    const m = block.mutation orelse return &.{};
    const arr = parseJsonArrayField(self.alloc, jsonGet(m, "argumentids"));
    var out = try self.alloc.alloc([]const u8, arr.len);
    for (arr, 0..) |item, i| {
        out[i] = try jsonScalarToString(self.alloc, item);
    }
    return out;
}

fn emitFrameFree(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    // Stack: i32 frame id -> marks frame slot tag = 3 (poison/free)
    try eLocalSet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.frame_base));
    try eLocalGet(out, self.alloc, self.i32_tmp_local);
    try eI32Const(out, self.alloc, @intCast(self.ctx.memory_layout.frame_stride_bytes));
    try eOp(out, self.alloc, OP.i32_mul);
    try eOp(out, self.alloc, OP.i32_add);
    try eI32Const(out, self.alloc, 8);
    try eOp(out, self.alloc, OP.i32_add);
    try eI32Const(out, self.alloc, 3);
    try eI32Store(out, self.alloc, 0);
}

fn emitCallDirect(self: *Compiler, out: *ArrayList(u8), node: anytype, loop_depth: i64) CompileError!void {
    const callee_script = &self.ctx.scripts[node.callee];
    const direct_idx = self.ctx.direct_proc_func_idx.get(node.callee) orelse return error.Unsupported;
    const arg_ids = try mutationArgIds(self, node.block);
    for (callee_script.args, 0..) |arg, ai| {
        const arg_id: []const u8 = if (ai < arg_ids.len) arg_ids[ai] else arg.name;
        try emitNumInputSpec(self, out, self.inputSpec(node.block, arg_id), arg.default_value);
    }
    try eCall(out, self.alloc, direct_idx);
    try setPc(self, out, node.next);
    try eBr(out, self.alloc, @intCast(loop_depth));
}

fn slotSetTagged(self: *Compiler, out: *ArrayList(u8), frame_local: u32, slot: i32, value_bytes: []const u8, tag_bytes: []const u8, handle_bytes: []const u8) CompileError!void {
    try out.appendSlice(self.alloc, value_bytes);
    try eLocalSet(out, self.alloc, self.f64_tmp_local);
    try emitFrameSlotAddr(self, out, frame_local, slot, 0);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Store(out, self.alloc, 0);
    try emitFrameSlotAddr(self, out, frame_local, slot, 8);
    try out.appendSlice(self.alloc, tag_bytes);
    try eI32Store(out, self.alloc, 0);
    try emitFrameSlotAddr(self, out, frame_local, slot, 12);
    try out.appendSlice(self.alloc, handle_bytes);
    try eI32Store(out, self.alloc, 0);
}

fn emitTempBytes(self: *Compiler, tmp: *ArrayList(u8)) ![]u8 {
    _ = self;
    return tmp.items;
}

fn emitProcedureArgStore(self: *Compiler, out: *ArrayList(u8), frame_local: u32, slot: i32, spec: InputSpec, fallback: JsonValue) CompileError!void {
    if (try isNumericResultSpec(self, spec)) {
        var tmp = ArrayList(u8).empty;
        defer tmp.deinit(self.alloc);
        var may: bool = false;
        if (try emitNumStaticSpec(self, &tmp, spec, fbNum(0), &may)) {
            var tag = ArrayList(u8).empty;
            defer tag.deinit(self.alloc);
            try eI32Const(&tag, self.alloc, 0);
            var han = ArrayList(u8).empty;
            defer han.deinit(self.alloc);
            try eI32Const(&han, self.alloc, 0);
            try slotSetTagged(self, out, frame_local, slot, tmp.items, tag.items, han.items);
            return;
        }
    }
    if (spec.has_literal and spec.block_id == null and spec.primitive_type != 12 and spec.primitive_type != 13) {
        const lit = spec.literal orelse fallback;
        var val = ArrayList(u8).empty;
        defer val.deinit(self.alloc);
        try eF64Const(&val, self.alloc, compileTimeToNumber(lit));
        var tag = ArrayList(u8).empty;
        defer tag.deinit(self.alloc);
        try eI32Const(&tag, self.alloc, 1);
        var han = ArrayList(u8).empty;
        defer han.deinit(self.alloc);
        try constHandleEmit(self, &han, lit);
        try slotSetTagged(self, out, frame_local, slot, val.items, tag.items, han.items);
        return;
    }
    if (spec.block_id) |bid| {
        var tmp = ArrayList(u8).empty;
        defer tmp.deinit(self.alloc);
        if (try emitBoolStaticBlock(self, &tmp, bid)) {
            try out.appendSlice(self.alloc, tmp.items);
            try eLocalSet(out, self.alloc, self.i32_tmp_local);
            var val = ArrayList(u8).empty;
            defer val.deinit(self.alloc);
            try eLocalGet(&val, self.alloc, self.i32_tmp_local);
            try eOp(&val, self.alloc, OP.f64_convert_i32_s);
            var tag = ArrayList(u8).empty;
            defer tag.deinit(self.alloc);
            try eI32Const(&tag, self.alloc, 1);
            var han = ArrayList(u8).empty;
            defer han.deinit(self.alloc);
            try eI32Const(&han, self.alloc, 2);
            try eLocalGet(&han, self.alloc, self.i32_tmp_local);
            try eOp(&han, self.alloc, OP.i32_sub);
            try slotSetTagged(self, out, frame_local, slot, val.items, tag.items, han.items);
            return;
        }
    }
    // slotSetRaw path
    var han = ArrayList(u8).empty;
    defer han.deinit(self.alloc);
    try emitInputSpec(self, &han, spec, fallback);
    try out.appendSlice(self.alloc, han.items);
    try eLocalSet(out, self.alloc, self.i32_tmp_local);
    var val = ArrayList(u8).empty;
    defer val.deinit(self.alloc);
    try eLocalGet(&val, self.alloc, self.i32_tmp_local);
    try callHost(self, &val, "valNumber");
    var tag = ArrayList(u8).empty;
    defer tag.deinit(self.alloc);
    try eI32Const(&tag, self.alloc, 1);
    var han2 = ArrayList(u8).empty;
    defer han2.deinit(self.alloc);
    try eLocalGet(&han2, self.alloc, self.i32_tmp_local);
    try slotSetTagged(self, out, frame_local, slot, val.items, tag.items, han2.items);
}

fn emitCallFrame(self: *Compiler, out: *ArrayList(u8), node: anytype, case_idx: i64, loop_depth: i64, caller_warp: bool) CompileError!void {
    const callee_script = &self.ctx.scripts[node.callee];
    const callee_func_idx = self.ctx.script_func_base + @as(u32, @intCast(node.callee));
    try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eOp(out, self.alloc, OP.i32_eqz);
    try eIf(out, self.alloc);
    try eI32Const(out, self.alloc, @intCast(node.callee));
    try callHost(self, out, "frameNew");
    try eLocalSet(out, self.alloc, FRAMETMP_LOCAL);
    // slotSetF(calleeSlot, frameTmp converted)
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, node.callee_slot, 0);
    try eLocalGet(out, self.alloc, FRAMETMP_LOCAL);
    try eOp(out, self.alloc, OP.f64_convert_i32_s);
    try eF64Store(out, self.alloc, 0);
    const arg_ids = try mutationArgIds(self, node.block);
    for (callee_script.args, 0..) |arg, ai| {
        const arg_id: []const u8 = if (ai < arg_ids.len) arg_ids[ai] else arg.name;
        try emitProcedureArgStore(self, out, FRAMETMP_LOCAL, arg.slot, self.inputSpec(node.block, arg_id), arg.default_value);
    }
    if (node.callee == self.script_index and !callee_script.warp) {
        try eI32Const(out, self.alloc, node.resume_pc);
        try eLocalSet(out, self.alloc, PC_LOCAL);
        try emitFrameSlotAddr(self, out, FRAME_LOCAL, 0, 0);
        try eLocalGet(out, self.alloc, PC_LOCAL);
        try eOp(out, self.alloc, OP.f64_convert_i32_s);
        try eF64Store(out, self.alloc, 0);
        try eI32Const(out, self.alloc, 4);
        try eReturn(out, self.alloc);
    }
    try eEnd(out, self.alloc);
    try eI32Const(out, self.alloc, node.resume_pc);
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, 0, 0);
    try eLocalGet(out, self.alloc, PC_LOCAL);
    try eOp(out, self.alloc, OP.f64_convert_i32_s);
    try eF64Store(out, self.alloc, 0);
    if (callee_script.warp) {
        try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
        try eOp(out, self.alloc, OP.i32_trunc_f64_s);
        try callHost(self, out, "warpTick");
    }
    try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eCall(out, self.alloc, callee_func_idx);
    try eLocalSet(out, self.alloc, RESULT_LOCAL);
    // clearAndGo fragment (inlined into if)
    try eLocalGet(out, self.alloc, RESULT_LOCAL);
    try eOp(out, self.alloc, OP.i32_eqz);
    try eLocalGet(out, self.alloc, RESULT_LOCAL);
    try eI32Const(out, self.alloc, 2);
    try eOp(out, self.alloc, OP.i32_eq);
    try eOp(out, self.alloc, OP.i32_or);
    try eIf(out, self.alloc);
    try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try emitFrameFree(self, out);
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, node.callee_slot, 0);
    try eF64Const(out, self.alloc, 0);
    try eF64Store(out, self.alloc, 0);
    try eI32Const(out, self.alloc, node.next);
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try eBr(out, self.alloc, @intCast(loop_depth + 1));
    try eEnd(out, self.alloc);
    if (caller_warp) {
        try eLocalGet(out, self.alloc, RESULT_LOCAL);
        try eI32Const(out, self.alloc, 4);
        try eOp(out, self.alloc, OP.i32_eq);
        try eIf(out, self.alloc);
        try eI32Const(out, self.alloc, @intCast(case_idx));
        try eLocalSet(out, self.alloc, PC_LOCAL);
        try eBr(out, self.alloc, @intCast(loop_depth + 1));
        try eEnd(out, self.alloc);
    }
    try eI32Const(out, self.alloc, node.resume_pc);
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, 0, 0);
    try eLocalGet(out, self.alloc, PC_LOCAL);
    try eOp(out, self.alloc, OP.f64_convert_i32_s);
    try eF64Store(out, self.alloc, 0);
    try eLocalGet(out, self.alloc, RESULT_LOCAL);
    try eReturn(out, self.alloc);
}

fn emitCallResume(self: *Compiler, out: *ArrayList(u8), node: anytype, case_idx: i64, caller_warp: bool) CompileError!void {
    const n: i64 = @intCast(self.nodes.items.len);
    const loop_depth: i64 = n - 1 - case_idx;
    const callee_script = &self.ctx.scripts[node.callee];
    const callee_func_idx = self.ctx.script_func_base + @as(u32, @intCast(node.callee));
    if (callee_script.warp) {
        try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
        try eOp(out, self.alloc, OP.i32_trunc_f64_s);
        try callHost(self, out, "warpTick");
    }
    try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eCall(out, self.alloc, callee_func_idx);
    try eLocalSet(out, self.alloc, RESULT_LOCAL);
    try eLocalGet(out, self.alloc, RESULT_LOCAL);
    try eOp(out, self.alloc, OP.i32_eqz);
    try eLocalGet(out, self.alloc, RESULT_LOCAL);
    try eI32Const(out, self.alloc, 2);
    try eOp(out, self.alloc, OP.i32_eq);
    try eOp(out, self.alloc, OP.i32_or);
    try eIf(out, self.alloc);
    try slotGetF(self, out, FRAME_LOCAL, node.callee_slot);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try emitFrameFree(self, out);
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, node.callee_slot, 0);
    try eF64Const(out, self.alloc, 0);
    try eF64Store(out, self.alloc, 0);
    try eI32Const(out, self.alloc, node.next);
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try eBr(out, self.alloc, @intCast(loop_depth + 1));
    try eEnd(out, self.alloc);
    if (caller_warp) {
        try eLocalGet(out, self.alloc, RESULT_LOCAL);
        try eI32Const(out, self.alloc, 4);
        try eOp(out, self.alloc, OP.i32_eq);
        try eIf(out, self.alloc);
        try eI32Const(out, self.alloc, @intCast(case_idx));
        try eLocalSet(out, self.alloc, PC_LOCAL);
        try eBr(out, self.alloc, @intCast(loop_depth + 1));
        try eEnd(out, self.alloc);
    }
    try eI32Const(out, self.alloc, @intCast(case_idx));
    try eLocalSet(out, self.alloc, PC_LOCAL);
    try emitFrameSlotAddr(self, out, FRAME_LOCAL, 0, 0);
    try eLocalGet(out, self.alloc, PC_LOCAL);
    try eOp(out, self.alloc, OP.f64_convert_i32_s);
    try eF64Store(out, self.alloc, 0);
    try eLocalGet(out, self.alloc, RESULT_LOCAL);
    try eReturn(out, self.alloc);
}

fn emitCall(self: *Compiler, out: *ArrayList(u8), node: anytype, case_idx: i64, loop_depth: i64, caller_warp: bool) CompileError!void {
    const callee_script = &self.ctx.scripts[node.callee];
    const direct_idx = self.ctx.direct_proc_func_idx.get(node.callee);
    const callee_has_loop = self.ctx.direct_proc_has_loop.get(node.callee) orelse false;
    const callee_is_recursive = self.ctx.direct_proc_is_recursive.get(node.callee) orelse false;
    const want_direct_static = caller_warp or callee_script.warp or (!callee_has_loop and !callee_is_recursive);
    if (direct_idx != null and want_direct_static) {
        try emitCallDirect(self, out, node, loop_depth);
        return;
    }
    if (direct_idx != null and !caller_warp and !callee_script.warp and (callee_has_loop or callee_is_recursive)) {
        try callHost(self, out, "threadCount");
        try eI32Const(out, self.alloc, 1);
        try eOp(out, self.alloc, OP.i32_le_s);
        try eIf(out, self.alloc);
        try emitCallDirect(self, out, node, loop_depth + 1);
        try eElse(out, self.alloc);
        try emitCallFrame(self, out, node, case_idx, loop_depth + 1, caller_warp);
        try eEnd(out, self.alloc);
        return;
    }
    try emitCallFrame(self, out, node, case_idx, loop_depth, caller_warp);
}

// ----- direct (frameless) procedure emission -----

const DIRECT_INLINE_MAX_DEPTH: u32 = 2;
const DIRECT_INLINE_MAX_BLOCKS: usize = 200;

fn allocDirectI32Local(self: *Compiler) CompileError!u32 {
    const idx = self.direct_next_local;
    self.direct_next_local += 1;
    try self.direct_extra_locals.append(self.alloc, vt_i32);
    return idx;
}

fn allocDirectF64Local(self: *Compiler) CompileError!u32 {
    const idx = self.direct_next_local;
    self.direct_next_local += 1;
    try self.direct_extra_locals.append(self.alloc, vt_f64);
    return idx;
}

/// P8: emit the warp watchdog for this loop iff it is the outermost
/// direct loop or is not statically bounded. Statically bounded inner
/// loops (repeat / for-each / literal-bounded for) rely on the enclosing
/// loop's watchdog, avoiding per-iteration tick checks in the hottest
/// inner loops.
fn emitDirectLoopWatchdog(self: *Compiler, out: *ArrayList(u8), outer_depth: u32, statically_bounded: bool) CompileError!void {
    if (outer_depth == 0 or !statically_bounded) {
        try emitDirectWatchdog(self, out);
    }
}

/// A `control_for` whose FROM/TO/BY are all numeric literals with BY != 0
/// provably terminates (unlike a runtime BY of 0, which never progresses).
fn forLoopStaticallyBounded(self: *Compiler, block: *const Sb3Block) bool {
    const names = [_][]const u8{ "FROM", "TO", "BY" };
    for (names) |name| {
        const spec = self.inputSpec(block, name);
        if (spec.block_id != null or !spec.has_literal) return false;
        if (numericLiteralValue(spec.literal orelse return false) == null) return false;
    }
    const by = numericLiteralValue(self.inputSpec(block, "BY").literal orelse return false) orelse return false;
    return by != 0 and std.math.isFinite(by);
}

fn emitDirectWatchdog(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    if (!self.is_warp) return;
    try eLocalGet(out, self.alloc, self.direct_tick_local);
    try eI32Const(out, self.alloc, 1);
    try eOp(out, self.alloc, OP.i32_add);
    try eLocalTee(out, self.alloc, self.direct_tick_local);
    try eI32Const(out, self.alloc, 65535);
    try eOp(out, self.alloc, OP.i32_and);
    try eOp(out, self.alloc, OP.i32_eqz);
    try eIf(out, self.alloc);
    try eI32Const(out, self.alloc, 0);
    try callHost(self, out, "warpTick");
    try eEnd(out, self.alloc);
}

fn emitDirectPromoFlush(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    var it = self.direct_promoted_layouts.iterator();
    while (it.next()) |kv| {
        const layout = kv.value_ptr.*;
        const local = self.direct_promoted_locals.get(kv.key_ptr.*) orelse continue;
        try emitVarAddr(self, out, layout);
        try eLocalGet(out, self.alloc, local);
        try emitNumCanonicalTail(self, out);
        try eI64Store(out, self.alloc, 0);
    }
}

fn emitDirectPromoReload(self: *Compiler, out: *ArrayList(u8)) CompileError!void {
    var it = self.direct_promoted_layouts.iterator();
    while (it.next()) |kv| {
        const layout = kv.value_ptr.*;
        const local = self.direct_promoted_locals.get(kv.key_ptr.*) orelse continue;
        try emitVarLoadVal(self, out, layout);
        try emitValToNumberTail(self, out);
        try eLocalSet(out, self.alloc, local);
    }
}

fn initialIsNumericStrict(v: JsonValue) bool {
    return switch (v) {
        .integer, .float => true,
        .string => |s| s.len != 0 and numericLiteralValue(v) != null and jsStringToNumber(s) == (numericLiteralValue(v) orelse std.math.nan(f64)),
        .bool => false,
        else => false,
    };
}

fn specIsPromoNumeric(self: *Compiler, spec: InputSpec, depth: u32) CompileError!bool {
    if (depth > 8) return false;
    if (spec.block_id == null) {
        if (!spec.has_literal) return false;
        const lit = spec.literal orelse return false;
        if (spec.primitive_type == 12) {
            const layout = (try fastVarForToken(self, lit)) orelse return false;
            const key = try directPromoKey(self, layout);
            if (self.ctx.project_non_numeric_vars.contains(key)) return false;
            return initialIsNumericStrict(layout.initial);
        }
        if (spec.primitive_type == 13) return false;
        return numericLiteralValue(lit) != null;
    }
    const b = try self.blockById(spec.block_id.?);
    if (isShadowLiteralBlock(self, b)) {
        const lit = blockLiteral(self, b) orelse return false;
        return numericLiteralValue(lit) != null;
    }
    if (std.mem.eql(u8, b.opcode, "data_variable")) {
        const token = self.fieldVarToken(b, "VARIABLE");
        const layout = (try fastVarForToken(self, token)) orelse return false;
        const key = try directPromoKey(self, layout);
        if (self.ctx.project_non_numeric_vars.contains(key)) return false;
        return initialIsNumericStrict(layout.initial);
    }
    if (isArgReporter(b.opcode)) return true;
    if (try isNumericResultSpec(self, spec)) return true;
    return false;
}

/// Conservative promotion analysis: a fast var is promoted iff its initial
/// value is strictly numeric, it is not project-marked non-numeric, and
/// every write reachable from `root_id` (including inlined callees) provably
/// stores a numeric f64. Returns layout key -> layout for promotable vars.
fn analyzeDirectVarPromotion(self: *Compiler, root_id: ?[]const u8) CompileError!?StringHashMap(*const MemoryVarLayout) {
    const root = root_id orelse return null;
    var candidates = StringHashMap(*const MemoryVarLayout).init(self.alloc);
    var disqualified = StringHashMap(void).init(self.alloc);
    var visited_blocks = StringHashMap(void).init(self.alloc);
    var visited_procs = StringHashMap(void).init(self.alloc);
    try collectPromoCandidates(self, root, &candidates, &disqualified, &visited_blocks, &visited_procs);
    var it = candidates.iterator();
    while (it.next()) |kv| {
        if (disqualified.contains(kv.key_ptr.*)) {
            _ = candidates.remove(kv.key_ptr.*);
        }
    }
    if (candidates.count() == 0) return null;
    return candidates;
}

fn collectPromoCandidates(self: *Compiler, start_id: []const u8, candidates: *StringHashMap(*const MemoryVarLayout), disqualified: *StringHashMap(void), visited_blocks: *StringHashMap(void), visited_procs: *StringHashMap(void)) CompileError!void {
    var cur: ?[]const u8 = start_id;
    while (cur) |id| {
        if (visited_blocks.contains(id)) break;
        try visited_blocks.put(id, {});
        const block = self.target.blockById(id) orelse break;
        // recurse into input sub-blocks first
        var input_it = block.inputs.iterator();
        while (input_it.next()) |kv| {
            for (kv.value_ptr.*) |item| {
                if (item == .string) {
                    if (self.target.blockById(item.string) != null) {
                        try collectPromoCandidates(self, item.string, candidates, disqualified, visited_blocks, visited_procs);
                    }
                }
            }
        }
        const op = block.opcode;
        if (std.mem.eql(u8, op, "data_setvariableto") or std.mem.eql(u8, op, "data_changevariableby")) {
            const token = self.fieldVarToken(block, "VARIABLE");
            if (try fastVarForToken(self, token)) |layout| {
                const key = try directPromoKey(self, layout);
                if (!candidates.contains(key)) {
                    try candidates.put(key, layout);
                }
                const is_change = std.mem.eql(u8, op, "data_changevariableby");
                const spec = self.inputSpec(block, "VALUE");
                const ok = (try specIsPromoNumeric(self, spec, 0)) and initialIsNumericStrict(layout.initial) and !self.ctx.project_non_numeric_vars.contains(key);
                if (!ok) try disqualified.put(key, {});
                _ = is_change;
            }
        } else if (std.mem.eql(u8, op, "control_for_each")) {
            const token = try forEachVarToken(self, block);
            if (try fastVarForToken(self, token)) |layout| {
                const key = try directPromoKey(self, layout);
                if (!candidates.contains(key)) try candidates.put(key, layout);
                const list_spec = self.inputSpec(block, "LIST");
                const use_list = list_spec.block_id != null or list_spec.has_literal;
                var ok = true;
                if (use_list) {
                    const list_token = self.fieldVal(block, "LIST") orelse fbStr("");
                    ok = (try fastNumericListForToken(self, list_token)) != null;
                }
                if (!initialIsNumericStrict(layout.initial) or self.ctx.project_non_numeric_vars.contains(key)) ok = false;
                if (!ok) try disqualified.put(key, {});
            }
        } else if (std.mem.eql(u8, op, "procedures_call")) {
            const code_v = (if (block.mutation) |m| jsonGet(m, "proccode") else null) orelse fbStr("");
            const code = switch (code_v) {
                .string => |s| s,
                else => try jsonScalarToString(self.alloc, code_v),
            };
            if (self.ctx.resolveProcedure(self.target_index, code)) |callee_idx| {
                const callee_script = &self.ctx.scripts[callee_idx];
                const proc_key = try std.fmt.allocPrint(self.alloc, "{d}", .{callee_idx});
                if (!visited_procs.contains(proc_key)) {
                    try visited_procs.put(proc_key, {});
                    const callee_target = &self.ctx.project.targets[callee_script.target_index];
                    if (callee_target.blockById(callee_script.block_id)) |hat| {
                        if (hat.next) |root| {
                            // Only same-target callees share this compiler's
                            // promotion scope (cross-target calls flush).
                            if (callee_script.target_index == self.target_index) {
                                try collectPromoCandidates(self, root, candidates, disqualified, visited_blocks, visited_procs);
                            }
                        }
                    }
                }
            }
        }
        cur = block.next;
    }
}

fn emitDirectFunction(self: *Compiler, out: *ArrayList(u8), locals_out: *ArrayList(ValType), root_id: ?[]const u8) CompileError!void {
    self.direct_mode = true;
    self.direct_inline_depth = 0;
    self.direct_loop_depth = 0;
    self.is_warp = self.ctx.scripts[self.script_index].warp;
    self.direct_arg_locals.clearRetainingCapacity();
    for (self.arg_defs, 0..) |arg, idx| {
        try self.direct_arg_locals.put(arg.name, @intCast(idx));
    }
    const base: u32 = @intCast(self.arg_defs.len);
    self.i32_tmp_local = base + 0;
    self.f64_tmp_local = base + 1;
    self.f64_tmp2_local = base + 2;
    self.f64_cmp_a_local = base + 3;
    self.f64_cmp_b_local = base + 4;
    self.i64_tmp_local = base + 5;
    self.i32_tmp2_local = base + 6;
    self.direct_extra_locals.clearRetainingCapacity();
    const tmps = [_]ValType{ vt_i32, vt_f64, vt_f64, vt_f64, vt_f64, vt_i64, vt_i32 };
    for (tmps) |t| try self.direct_extra_locals.append(self.alloc, t);
    self.direct_next_local = base + 7;
    self.direct_tick_local = try allocDirectI32Local(
        self,
    );
    self.direct_promoted_locals.clearRetainingCapacity();
    self.direct_promoted_layouts.clearRetainingCapacity();
    if (try analyzeDirectVarPromotion(self, root_id)) |promotable| {
        var it = promotable.iterator();
        while (it.next()) |kv| {
            const local = try allocDirectF64Local(
                self,
            );
            try self.direct_promoted_locals.put(kv.key_ptr.*, local);
            try self.direct_promoted_layouts.put(kv.key_ptr.*, kv.value_ptr.*);
        }
    }
    // entry: load promoted registers from memory
    {
        var it = self.direct_promoted_layouts.iterator();
        while (it.next()) |kv| {
            const layout = kv.value_ptr.*;
            const local = self.direct_promoted_locals.get(kv.key_ptr.*).?;
            try emitVarLoadVal(self, out, layout);
            try emitValToNumberTail(self, out);
            try eLocalSet(out, self.alloc, local);
        }
    }
    try emitDirectChain(self, out, root_id);
    try emitDirectPromoFlush(self, out);

    self.direct_mode = false;
    self.direct_loop_depth = 0;
    self.is_warp = false;
    self.direct_promoted_locals.clearRetainingCapacity();
    self.direct_promoted_layouts.clearRetainingCapacity();
    self.i32_tmp_local = I32_TMP_LOCAL;
    self.f64_tmp_local = F64_TMP_LOCAL;
    self.f64_tmp2_local = F64_TMP2_LOCAL;
    self.f64_cmp_a_local = F64_CMP_A_LOCAL;
    self.f64_cmp_b_local = F64_CMP_B_LOCAL;
    self.i64_tmp_local = I64_TMP_LOCAL;
    self.i32_tmp2_local = I32_TMP2_LOCAL;
    try locals_out.appendSlice(self.alloc, self.direct_extra_locals.items);
}

fn directCalleeRoot(self: *Compiler, callee_idx: usize) ?[]const u8 {
    const callee_script = &self.ctx.scripts[callee_idx];
    const callee_target = &self.ctx.project.targets[callee_script.target_index];
    const hat = callee_target.blockById(callee_script.block_id) orelse return null;
    return hat.next;
}

fn countDirectBlocks(self: *Compiler, callee_idx: usize) usize {
    const callee_script = &self.ctx.scripts[callee_idx];
    const callee_target = &self.ctx.project.targets[callee_script.target_index];
    const hat = callee_target.blockById(callee_script.block_id) orelse return 0;
    var visited = StringHashMap(void).init(self.alloc);
    var count: usize = 0;
    var stack = ArrayList([]const u8).empty;
    defer stack.deinit(self.alloc);
    if (hat.next) |n| stack.append(self.alloc, n) catch return 100000;
    while (stack.pop()) |id| {
        if (visited.contains(id)) continue;
        visited.put(id, {}) catch {};
        const b = callee_target.blockById(id) orelse continue;
        count += 1;
        if (count > DIRECT_INLINE_MAX_BLOCKS) return count;
        if (b.next) |n| stack.append(self.alloc, n) catch {};
        var it = b.inputs.iterator();
        while (it.next()) |kv| {
            for (kv.value_ptr.*) |item| {
                if (item == .string and callee_target.blockById(item.string) != null) {
                    stack.append(self.alloc, item.string) catch {};
                }
            }
        }
    }
    return count;
}

fn isDirectInlineEligible(self: *Compiler, callee_idx: usize) bool {
    if (!self.ctx.direct_proc_func_idx.contains(callee_idx)) return false;
    if (self.ctx.direct_proc_is_recursive.get(callee_idx) orelse false) return false;
    if (countDirectBlocks(self, callee_idx) > DIRECT_INLINE_MAX_BLOCKS) return false;
    return true;
}

fn emitRepeatCountGuarded(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block, cnt_local: u32) CompileError!void {
    // Trap-free Scratch repeat count: NaN/<=0 -> 0, clamp to i32 range.
    try numInput(self, out, block, "TIMES", fbNum(0));
    try eLocalTee(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 0.5);
    try eOp(out, self.alloc, OP.f64_ge);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 2147483647);
    try eOp(out, self.alloc, OP.f64_le);
    try eOp(out, self.alloc, OP.i32_and);
    try eIfT(out, self.alloc, vt_i32);
    try eLocalGet(out, self.alloc, self.f64_tmp_local);
    try eF64Const(out, self.alloc, 0.5);
    try eOp(out, self.alloc, OP.f64_add);
    try eOp(out, self.alloc, OP.f64_floor);
    try eOp(out, self.alloc, OP.i32_trunc_f64_s);
    try eElse(out, self.alloc);
    try eI32Const(out, self.alloc, 0);
    try eEnd(out, self.alloc);
    try eLocalSet(out, self.alloc, cnt_local);
}

fn emitListLoadF64FromStack(self: *Compiler, out: *ArrayList(u8), layout: *const MemoryListLayout) CompileError!void {
    // Stack: f64 index -> f64 item (numeric-only list, bounds-checked)
    try eLocalSet(out, self.alloc, self.f64_tmp_local);
    try emitListLoadF64FromTmp(self, out, layout);
}

fn emitDirectForEachSet(self: *Compiler, out: *ArrayList(u8), block: *const Sb3Block, idx_local: u32, list_spec: InputSpec, use_list: bool) CompileError!void {
    // idx_local holds the 1-based f64 index (already incremented).
    const var_token = try forEachVarToken(self, block);
    const promoted = try directPromotedLocalForToken(self, var_token);
    if (use_list) {
        const list_token = self.fieldVal(block, "LIST") orelse fbStr("");
        if (try fastNumericListForToken(self, list_token)) |layout| {
            if (promoted) |pl| {
                try eLocalGet(out, self.alloc, idx_local);
                try emitListLoadF64FromStack(self, out, layout);
                try eLocalSet(out, self.alloc, pl);
                return;
            }
            if (try fastVarForToken(self, var_token)) |vlayout| {
                try emitVarAddr(self, out, vlayout);
                try eLocalGet(out, self.alloc, idx_local);
                try emitListLoadF64FromStack(self, out, layout);
                try emitNumCanonicalTail(self, out);
                try eI64Store(out, self.alloc, 0);
                return;
            }
            try constHandleEmit(self, out, var_token);
            try emitListHdr(self, out, layout);
            try eLocalGet(out, self.alloc, idx_local);
            try callCore(self, out, self.ctx.core.list_item_num_fn);
            try callHost(self, out, "numValue");
            try callHost(self, out, "varSetH");
            return;
        }
        try constHandleEmit(self, out, var_token);
        try emitInputSpec(self, out, list_spec, self.fieldVal(block, "LIST") orelse fbStr(""));
        try eLocalGet(out, self.alloc, idx_local);
        try callHost(self, out, "numValue");
        try callHost(self, out, "listItemH");
        try callHost(self, out, "varSetH");
        return;
    }
    if (promoted) |pl| {
        try eLocalGet(out, self.alloc, idx_local);
        try eLocalSet(out, self.alloc, pl);
        return;
    }
    if (try fastVarForToken(self, var_token)) |vlayout| {
        try emitVarAddr(self, out, vlayout);
        try eLocalGet(out, self.alloc, idx_local);
        try emitNumCanonicalTail(self, out);
        try eI64Store(out, self.alloc, 0);
        return;
    }
    try constHandleEmit(self, out, var_token);
    try eLocalGet(out, self.alloc, idx_local);
    try callHost(self, out, "numValue");
    try callHost(self, out, "varSetH");
}

fn emitDirectChain(self: *Compiler, out: *ArrayList(u8), start_id: ?[]const u8) CompileError!void {
    var cur: ?[]const u8 = start_id;
    var guard: usize = 0;
    while (cur) |id| {
        guard += 1;
        if (guard > 100000) return error.Cycle;
        const block = try self.blockById(id);
        const op = block.opcode;
        if (std.mem.eql(u8, op, "control_if")) {
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            try emitBoolInputSpec(self, out, self.inputSpec(block, "CONDITION"), false);
            try eIf(out, self.alloc);
            try emitDirectChain(self, out, sub_id);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_if_else")) {
            const then_id = self.inputSpec(block, "SUBSTACK").block_id;
            const else_id = self.inputSpec(block, "SUBSTACK2").block_id;
            try emitBoolInputSpec(self, out, self.inputSpec(block, "CONDITION"), false);
            try eIf(out, self.alloc);
            try emitDirectChain(self, out, then_id);
            try eElse(out, self.alloc);
            try emitDirectChain(self, out, else_id);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_repeat")) {
            const cnt_local = try allocDirectI32Local(
                self,
            );
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            const outer_depth = self.direct_loop_depth;
            var body = ArrayList(u8).empty;
            defer body.deinit(self.alloc);
            self.direct_loop_depth = outer_depth + 1;
            try emitDirectChain(self, &body, sub_id);
            self.direct_loop_depth = outer_depth;
            try emitRepeatCountGuarded(self, out, block, cnt_local);
            try eLocalGet(out, self.alloc, cnt_local);
            try eI32Const(out, self.alloc, 0);
            try eOp(out, self.alloc, OP.i32_gt_s);
            try eIf(out, self.alloc);
            try eLoop(out, self.alloc);
            try out.appendSlice(self.alloc, body.items);
            // repeat is statically bounded: inner loops skip the watchdog.
            try emitDirectLoopWatchdog(self, out, outer_depth, true);
            try eLocalGet(out, self.alloc, cnt_local);
            try eI32Const(out, self.alloc, 1);
            try eOp(out, self.alloc, OP.i32_sub);
            try eLocalTee(out, self.alloc, cnt_local);
            try eI32Const(out, self.alloc, 0);
            try eOp(out, self.alloc, OP.i32_gt_s);
            try eBrIf(out, self.alloc, 0);
            try eEnd(out, self.alloc);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_repeat_until")) {
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            const cond_spec = self.inputSpec(block, "CONDITION");
            const outer_depth = self.direct_loop_depth;
            var body = ArrayList(u8).empty;
            defer body.deinit(self.alloc);
            self.direct_loop_depth = outer_depth + 1;
            try emitDirectChain(self, &body, sub_id);
            self.direct_loop_depth = outer_depth;
            try eBlock(out, self.alloc);
            try eLoop(out, self.alloc);
            try emitBoolInputSpec(self, out, cond_spec, false);
            try eBrIf(out, self.alloc, 1);
            try out.appendSlice(self.alloc, body.items);
            // Unbounded: always tick (even when nested).
            try emitDirectLoopWatchdog(self, out, outer_depth, false);
            try eBr(out, self.alloc, 0);
            try eEnd(out, self.alloc);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_while")) {
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            const cond_spec = self.inputSpec(block, "CONDITION");
            const outer_depth = self.direct_loop_depth;
            var body = ArrayList(u8).empty;
            defer body.deinit(self.alloc);
            self.direct_loop_depth = outer_depth + 1;
            try emitDirectChain(self, &body, sub_id);
            self.direct_loop_depth = outer_depth;
            try eBlock(out, self.alloc);
            try eLoop(out, self.alloc);
            try emitBoolInputSpec(self, out, cond_spec, false);
            try eOp(out, self.alloc, OP.i32_eqz);
            try eBrIf(out, self.alloc, 1);
            try out.appendSlice(self.alloc, body.items);
            try emitDirectLoopWatchdog(self, out, outer_depth, false);
            try eBr(out, self.alloc, 0);
            try eEnd(out, self.alloc);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_forever")) {
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            const outer_depth = self.direct_loop_depth;
            var body = ArrayList(u8).empty;
            defer body.deinit(self.alloc);
            self.direct_loop_depth = outer_depth + 1;
            try emitDirectChain(self, &body, sub_id);
            self.direct_loop_depth = outer_depth;
            try eLoop(out, self.alloc);
            try out.appendSlice(self.alloc, body.items);
            try emitDirectLoopWatchdog(self, out, outer_depth, false);
            try eBr(out, self.alloc, 0);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_for_each")) {
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            const list_spec = self.inputSpec(block, "LIST");
            const use_list = list_spec.block_id != null or list_spec.has_literal;
            const len_local = try allocDirectF64Local(
                self,
            );
            var len_init = ArrayList(u8).empty;
            defer len_init.deinit(self.alloc);
            if (use_list) {
                const list_token = self.fieldVal(block, "LIST") orelse fbStr("");
                if (try fastNumericListForToken(self, list_token)) |layout| {
                    try emitListHdr(self, &len_init, layout);
                    try eI32Load(&len_init, self.alloc, 4);
                    try eOp(&len_init, self.alloc, OP.f64_convert_i32_s);
                } else {
                    try emitInputSpec(self, &len_init, list_spec, self.fieldVal(block, "LIST") orelse fbStr(""));
                    try callHost(self, &len_init, "listLengthH");
                    try callHost(self, &len_init, "valNumber");
                }
            } else {
                try numInput(self, &len_init, block, "VALUE", fbNum(0));
            }
            const var_token = try forEachVarToken(self, block);
            const promoted_loop = if (!use_list) try directPromotedLocalForToken(self, var_token) else null;
            const outer_depth = self.direct_loop_depth;
            var body = ArrayList(u8).empty;
            defer body.deinit(self.alloc);
            self.direct_loop_depth = outer_depth + 1;
            try emitDirectChain(self, &body, sub_id);
            self.direct_loop_depth = outer_depth;
            if (promoted_loop) |pl| {
                try out.appendSlice(self.alloc, len_init.items);
                try eLocalSet(out, self.alloc, len_local);
                try eF64Const(out, self.alloc, 0);
                try eLocalSet(out, self.alloc, pl);
                try eBlock(out, self.alloc);
                try eLoop(out, self.alloc);
                try eLocalGet(out, self.alloc, pl);
                try eLocalGet(out, self.alloc, len_local);
                try eOp(out, self.alloc, OP.f64_lt);
                try eOp(out, self.alloc, OP.i32_eqz);
                try eBrIf(out, self.alloc, 1);
                try eLocalGet(out, self.alloc, pl);
                try eF64Const(out, self.alloc, 1);
                try eOp(out, self.alloc, OP.f64_add);
                try eLocalSet(out, self.alloc, pl);
                try out.appendSlice(self.alloc, body.items);
                try emitDirectLoopWatchdog(self, out, outer_depth, true);
                try eBr(out, self.alloc, 0);
                try eEnd(out, self.alloc);
                try eEnd(out, self.alloc);
            } else {
                const idx_local = try allocDirectF64Local(
                    self,
                );
                var set_bytes = ArrayList(u8).empty;
                defer set_bytes.deinit(self.alloc);
                try emitDirectForEachSet(self, &set_bytes, block, idx_local, list_spec, use_list);
                try out.appendSlice(self.alloc, len_init.items);
                try eLocalSet(out, self.alloc, len_local);
                try eF64Const(out, self.alloc, 0);
                try eLocalSet(out, self.alloc, idx_local);
                try eBlock(out, self.alloc);
                try eLoop(out, self.alloc);
                try eLocalGet(out, self.alloc, idx_local);
                try eLocalGet(out, self.alloc, len_local);
                try eOp(out, self.alloc, OP.f64_lt);
                try eOp(out, self.alloc, OP.i32_eqz);
                try eBrIf(out, self.alloc, 1);
                try eLocalGet(out, self.alloc, idx_local);
                try eF64Const(out, self.alloc, 1);
                try eOp(out, self.alloc, OP.f64_add);
                try eLocalTee(out, self.alloc, idx_local);
                try eLocalSet(out, self.alloc, idx_local);
                try out.appendSlice(self.alloc, set_bytes.items);
                try out.appendSlice(self.alloc, body.items);
                try emitDirectLoopWatchdog(self, out, outer_depth, true);
                try eBr(out, self.alloc, 0);
                try eEnd(out, self.alloc);
                try eEnd(out, self.alloc);
            }
        } else if (std.mem.eql(u8, op, "control_for")) {
            const sub_id = self.inputSpec(block, "SUBSTACK").block_id;
            const counter_local = try allocDirectF64Local(
                self,
            );
            const to_local = try allocDirectF64Local(
                self,
            );
            const by_local = try allocDirectF64Local(
                self,
            );
            const outer_depth = self.direct_loop_depth;
            const statically_bounded = forLoopStaticallyBounded(self, block);
            var body = ArrayList(u8).empty;
            defer body.deinit(self.alloc);
            self.direct_loop_depth = outer_depth + 1;
            try emitDirectChain(self, &body, sub_id);
            self.direct_loop_depth = outer_depth;
            try numInput(self, out, block, "FROM", fbNum(0));
            try eLocalSet(out, self.alloc, counter_local);
            try numInput(self, out, block, "TO", fbNum(0));
            try eLocalSet(out, self.alloc, to_local);
            try numInput(self, out, block, "BY", fbNum(1));
            try eLocalSet(out, self.alloc, by_local);
            try eBlock(out, self.alloc);
            try eLoop(out, self.alloc);
            // cond: (by < 0) ? counter >= to : counter <= to
            try eLocalGet(out, self.alloc, by_local);
            try eF64Const(out, self.alloc, 0);
            try eOp(out, self.alloc, OP.f64_lt);
            try eIfT(out, self.alloc, vt_i32);
            try eLocalGet(out, self.alloc, counter_local);
            try eLocalGet(out, self.alloc, to_local);
            try eOp(out, self.alloc, OP.f64_ge);
            try eElse(out, self.alloc);
            try eLocalGet(out, self.alloc, counter_local);
            try eLocalGet(out, self.alloc, to_local);
            try eOp(out, self.alloc, OP.f64_le);
            try eEnd(out, self.alloc);
            try eOp(out, self.alloc, OP.i32_eqz);
            try eBrIf(out, self.alloc, 1);
            try out.appendSlice(self.alloc, body.items);
            try emitDirectLoopWatchdog(self, out, outer_depth, statically_bounded);
            try eLocalGet(out, self.alloc, counter_local);
            try eLocalGet(out, self.alloc, by_local);
            try eOp(out, self.alloc, OP.f64_add);
            try eLocalSet(out, self.alloc, counter_local);
            try eBr(out, self.alloc, 0);
            try eEnd(out, self.alloc);
            try eEnd(out, self.alloc);
        } else if (std.mem.eql(u8, op, "control_stop")) {
            const opt_raw = try self.fieldStr(block, "STOP_OPTION", "all");
            var opt_buf: [48]u8 = undefined;
            const opt = lowerAsciiInto(opt_raw, &opt_buf);
            if (std.mem.eql(u8, opt, "this script")) {
                try emitDirectPromoFlush(self, out);
                try eReturn(out, self.alloc);
                return;
            }
            if (std.mem.eql(u8, opt, "all")) {
                try callHost(self, out, "stopAllH");
                try emitDirectPromoFlush(self, out);
                try eReturn(out, self.alloc);
                return;
            }
            if (std.mem.eql(u8, opt, "other scripts in sprite") or std.mem.eql(u8, opt, "other scripts in stage")) {
                try callHost(self, out, "stopOthers");
            } else {
                try emitExec(self, out, block);
            }
        } else if (std.mem.eql(u8, op, "procedures_call")) {
            const code_v = (if (block.mutation) |m| jsonGet(m, "proccode") else null) orelse fbStr("");
            const code = switch (code_v) {
                .string => |s| s,
                else => try jsonScalarToString(self.alloc, code_v),
            };
            const callee_idx = self.ctx.resolveProcedure(self.target_index, code);
            if (callee_idx == null) {
                // Undefined procedure call: no-op (matches continuation builder).
            } else if (self.direct_inline_depth < DIRECT_INLINE_MAX_DEPTH and isDirectInlineEligible(self, callee_idx.?)) {
                const callee_script = &self.ctx.scripts[callee_idx.?];
                const callee_root = directCalleeRoot(self, callee_idx.?);
                const arg_ids = try mutationArgIds(self, block);
                var inlined_locals = try self.alloc.alloc(u32, callee_script.args.len);
                for (callee_script.args, 0..) |arg, ai| {
                    const local = try allocDirectF64Local(
                        self,
                    );
                    inlined_locals[ai] = local;
                    const arg_id: []const u8 = if (ai < arg_ids.len) arg_ids[ai] else arg.name;
                    try emitNumInputSpec(self, out, self.inputSpec(block, arg_id), arg.default_value);
                    try eLocalSet(out, self.alloc, local);
                }
                var saved = StringHashMap(u32).init(self.alloc);
                var saved_it = self.direct_arg_locals.iterator();
                while (saved_it.next()) |kv| try saved.put(kv.key_ptr.*, kv.value_ptr.*);
                self.direct_arg_locals.clearRetainingCapacity();
                for (callee_script.args, 0..) |arg, ai| {
                    try self.direct_arg_locals.put(arg.name, inlined_locals[ai]);
                }
                self.direct_inline_depth += 1;
                try emitDirectChain(self, out, callee_root);
                self.direct_inline_depth -= 1;
                self.direct_arg_locals.clearRetainingCapacity();
                var restore_it = saved.iterator();
                while (restore_it.next()) |kv| try self.direct_arg_locals.put(kv.key_ptr.*, kv.value_ptr.*);
            } else {
                const direct_idx = self.ctx.direct_proc_func_idx.get(callee_idx.?) orelse return error.Unsupported;
                try emitDirectPromoFlush(self, out);
                const callee_script = &self.ctx.scripts[callee_idx.?];
                const arg_ids = try mutationArgIds(self, block);
                for (callee_script.args, 0..) |arg, ai| {
                    const arg_id: []const u8 = if (ai < arg_ids.len) arg_ids[ai] else arg.name;
                    try emitNumInputSpec(self, out, self.inputSpec(block, arg_id), arg.default_value);
                }
                try eCall(out, self.alloc, direct_idx);
                try emitDirectPromoReload(self, out);
            }
        } else {
            try emitExec(self, out, block);
        }
        cur = block.next;
    }
}

// ----- auxiliary helpers 0..13 (port of compileSb3 helper bodies) -----

fn emitHelperRandomF64(b: *Builder, alloc: Allocator, rng_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    const rb: i32 = @intCast(rng_base);
    // t = s0 (local5), s = s1 (local4)
    try eI32Const(&body, alloc, rb);
    try eI64Load(&body, alloc, 0);
    try eLocalSet(&body, alloc, 5);
    try eI32Const(&body, alloc, rb + 8);
    try eI64Load(&body, alloc, 0);
    try eLocalSet(&body, alloc, 4);
    try eI32Const(&body, alloc, rb);
    try eLocalGet(&body, alloc, 4);
    try eI64Store(&body, alloc, 0);
    // t ^= t << 23
    try eLocalGet(&body, alloc, 5);
    try eLocalGet(&body, alloc, 5);
    try eI64Const(&body, alloc, 23);
    try eOp(&body, alloc, OP.i64_shl);
    try eOp(&body, alloc, OP.i64_xor);
    try eLocalSet(&body, alloc, 5);
    // t ^= t >> 17
    try eLocalGet(&body, alloc, 5);
    try eLocalGet(&body, alloc, 5);
    try eI64Const(&body, alloc, 17);
    try eOp(&body, alloc, OP.i64_shr_u);
    try eOp(&body, alloc, OP.i64_xor);
    try eLocalSet(&body, alloc, 5);
    // t ^= s ^ (s >> 26)
    try eLocalGet(&body, alloc, 5);
    try eLocalGet(&body, alloc, 4);
    try eLocalGet(&body, alloc, 4);
    try eI64Const(&body, alloc, 26);
    try eOp(&body, alloc, OP.i64_shr_u);
    try eOp(&body, alloc, OP.i64_xor);
    try eOp(&body, alloc, OP.i64_xor);
    try eLocalSet(&body, alloc, 5);
    try eI32Const(&body, alloc, rb + 8);
    try eLocalGet(&body, alloc, 5);
    try eI64Store(&body, alloc, 0);
    // r = f64((t + s) >> 11) * 2^-53  -> local8
    try eLocalGet(&body, alloc, 5);
    try eLocalGet(&body, alloc, 4);
    try eOp(&body, alloc, OP.i64_add);
    try eI64Const(&body, alloc, 11);
    try eOp(&body, alloc, OP.i64_shr_u);
    try eOp(&body, alloc, OP.f64_convert_i64_u);
    try eF64Const(&body, alloc, 1.0 / 9007199254740992.0);
    try eOp(&body, alloc, OP.f64_mul);
    try eLocalSet(&body, alloc, 8);
    // low/high (locals 6,7)
    try eLocalGet(&body, alloc, 0);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_le);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eLocalSet(&body, alloc, 6);
    try eLocalGet(&body, alloc, 1);
    try eLocalSet(&body, alloc, 7);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eLocalSet(&body, alloc, 6);
    try eLocalGet(&body, alloc, 0);
    try eLocalSet(&body, alloc, 7);
    try eEnd(&body, alloc);
    // result
    try eLocalGet(&body, alloc, 2);
    try eIfT(&body, alloc, vt_f64);
    try eLocalGet(&body, alloc, 6);
    try eLocalGet(&body, alloc, 6);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.f64_eq);
    try eLocalGet(&body, alloc, 7);
    try eLocalGet(&body, alloc, 7);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.f64_eq);
    try eOp(&body, alloc, OP.i32_and);
    try eIfT(&body, alloc, vt_f64);
    try eLocalGet(&body, alloc, 6);
    try eLocalGet(&body, alloc, 8);
    try eLocalGet(&body, alloc, 7);
    try eLocalGet(&body, alloc, 6);
    try eOp(&body, alloc, OP.f64_sub);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_add);
    try eOp(&body, alloc, OP.f64_mul);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.f64_add);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 6);
    try eLocalGet(&body, alloc, 8);
    try eLocalGet(&body, alloc, 7);
    try eLocalGet(&body, alloc, 6);
    try eOp(&body, alloc, OP.f64_sub);
    try eOp(&body, alloc, OP.f64_mul);
    try eOp(&body, alloc, OP.f64_add);
    try eEnd(&body, alloc);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 6);
    try eLocalGet(&body, alloc, 8);
    try eLocalGet(&body, alloc, 7);
    try eLocalGet(&body, alloc, 6);
    try eOp(&body, alloc, OP.f64_sub);
    try eOp(&body, alloc, OP.f64_mul);
    try eOp(&body, alloc, OP.f64_add);
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_f64, vt_f64, vt_i32 }, &.{vt_f64}, &.{ vt_i64, vt_i64, vt_i64, vt_f64, vt_f64, vt_f64 }, body.items, null);
}

fn listHdrExpr(body: *ArrayList(u8), alloc: Allocator, list_hdr_base: usize, slot_local: u32, hdr_local: u32) CompileError!void {
    try eI32Const(body, alloc, @intCast(list_hdr_base));
    try eLocalGet(body, alloc, slot_local);
    try eI32Const(body, alloc, 16);
    try eOp(body, alloc, OP.i32_mul);
    try eOp(body, alloc, OP.i32_add);
    try eLocalTee(body, alloc, hdr_local);
}

fn emitHelperListItemNum(b: *Builder, alloc: Allocator, list_hdr_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try listHdrExpr(&body, alloc, list_hdr_base, 0, 3);
    try eI32Load(&body, alloc, 12);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eq);
    try eIfT(&body, alloc, vt_f64);
    try eLocalGet(&body, alloc, 3);
    try eI32Load(&body, alloc, 4);
    try eLocalSet(&body, alloc, 4);
    try eLocalGet(&body, alloc, 1);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_ge);
    try eLocalGet(&body, alloc, 1);
    try eLocalGet(&body, alloc, 4);
    try eOp(&body, alloc, OP.f64_convert_i32_s);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_add);
    try eOp(&body, alloc, OP.f64_lt);
    try eOp(&body, alloc, OP.i32_and);
    try eIfT(&body, alloc, vt_f64);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_sub);
    try eI32Const(&body, alloc, 3);
    try eOp(&body, alloc, OP.i32_shl);
    try eLocalGet(&body, alloc, 3);
    try eI32Load(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_add);
    try eF64Load(&body, alloc, 0);
    try eElse(&body, alloc);
    try eF64Const(&body, alloc, 0);
    try eEnd(&body, alloc);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 2);
    try eLocalGet(&body, alloc, 1);
    try eCall(&body, alloc, impIdx("listItemNumF64"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_i32, vt_f64, vt_i32 }, &.{vt_f64}, &.{ vt_i32, vt_i32, vt_i32 }, body.items, null);
}

fn emitHelperListReplaceF64(b: *Builder, alloc: Allocator, list_hdr_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try listHdrExpr(&body, alloc, list_hdr_base, 0, 4);
    try eI32Load(&body, alloc, 12);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eq);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 4);
    try eI32Load(&body, alloc, 4);
    try eLocalSet(&body, alloc, 5);
    try eLocalGet(&body, alloc, 1);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_ge);
    try eLocalGet(&body, alloc, 1);
    try eLocalGet(&body, alloc, 5);
    try eOp(&body, alloc, OP.f64_convert_i32_s);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_add);
    try eOp(&body, alloc, OP.f64_lt);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_sub);
    try eI32Const(&body, alloc, 3);
    try eOp(&body, alloc, OP.i32_shl);
    try eLocalGet(&body, alloc, 4);
    try eI32Load(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_add);
    try eLocalGet(&body, alloc, 2);
    try eF64Store(&body, alloc, 0);
    try eEnd(&body, alloc);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 3);
    try eLocalGet(&body, alloc, 1);
    try eLocalGet(&body, alloc, 2);
    try eCall(&body, alloc, impIdx("listReplaceF64"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_i32, vt_f64, vt_f64, vt_i32 }, &.{}, &.{ vt_i32, vt_i32 }, body.items, null);
}

fn emitHelperListAddF64(b: *Builder, alloc: Allocator, list_hdr_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try listHdrExpr(&body, alloc, list_hdr_base, 0, 3);
    try eI32Load(&body, alloc, 12);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eq);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 3);
    try eI32Load(&body, alloc, 4);
    try eLocalTee(&body, alloc, 4);
    try eLocalGet(&body, alloc, 3);
    try eI32Load(&body, alloc, 8);
    try eOp(&body, alloc, OP.i32_ge_s);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eCall(&body, alloc, impIdx("listGrow"));
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 3);
    try eI32Load(&body, alloc, 0);
    try eLocalGet(&body, alloc, 4);
    try eI32Const(&body, alloc, 3);
    try eOp(&body, alloc, OP.i32_shl);
    try eOp(&body, alloc, OP.i32_add);
    try eLocalGet(&body, alloc, 1);
    try eF64Store(&body, alloc, 0);
    try eLocalGet(&body, alloc, 3);
    try eLocalGet(&body, alloc, 4);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_add);
    try eI32Store(&body, alloc, 4);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 2);
    try eLocalGet(&body, alloc, 1);
    try eCall(&body, alloc, impIdx("listAddF64"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_i32, vt_f64, vt_i32 }, &.{}, &.{ vt_i32, vt_i32 }, body.items, null);
}

fn emitHelperListClear(b: *Builder, alloc: Allocator, list_hdr_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try listHdrExpr(&body, alloc, list_hdr_base, 0, 2);
    try eI32Load(&body, alloc, 12);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eq);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 2);
    try eI32Const(&body, alloc, 0);
    try eI32Store(&body, alloc, 4);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eCall(&body, alloc, impIdx("listClearH"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_i32, vt_i32 }, &.{}, &.{vt_i32}, body.items, null);
}

fn emitHelperListLength(b: *Builder, alloc: Allocator, list_hdr_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try listHdrExpr(&body, alloc, list_hdr_base, 0, 2);
    try eI32Load(&body, alloc, 12);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eq);
    try eIfT(&body, alloc, vt_f64);
    try eLocalGet(&body, alloc, 2);
    try eI32Load(&body, alloc, 4);
    try eOp(&body, alloc, OP.f64_convert_i32_s);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eCall(&body, alloc, impIdx("listLengthH"));
    try eCall(&body, alloc, impIdx("valNumber"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_i32, vt_i32 }, &.{vt_f64}, &.{vt_i32}, body.items, null);
}

fn emitHelperSinDeg(b: *Builder, alloc: Allocator) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    // d = deg - floor(deg/360)*360 -> local1
    try eLocalGet(&body, alloc, 0);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 360);
    try eOp(&body, alloc, OP.f64_div);
    try eOp(&body, alloc, OP.f64_floor);
    try eF64Const(&body, alloc, 360);
    try eOp(&body, alloc, OP.f64_mul);
    try eOp(&body, alloc, OP.f64_sub);
    try eLocalTee(&body, alloc, 1);
    try eF64Const(&body, alloc, 180);
    try eOp(&body, alloc, OP.f64_gt);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eF64Const(&body, alloc, 360);
    try eOp(&body, alloc, OP.f64_sub);
    try eLocalSet(&body, alloc, 1);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eF64Const(&body, alloc, 90);
    try eOp(&body, alloc, OP.f64_gt);
    try eIf(&body, alloc);
    try eF64Const(&body, alloc, 180);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_sub);
    try eLocalSet(&body, alloc, 1);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eF64Const(&body, alloc, -90);
    try eOp(&body, alloc, OP.f64_lt);
    try eIf(&body, alloc);
    try eF64Const(&body, alloc, -180);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_sub);
    try eLocalSet(&body, alloc, 1);
    try eEnd(&body, alloc);
    // r = d * pi/180 -> local2, r2 -> local3
    try eLocalGet(&body, alloc, 1);
    try eF64Const(&body, alloc, std.math.pi / 180.0);
    try eOp(&body, alloc, OP.f64_mul);
    try eLocalTee(&body, alloc, 2);
    try eLocalGet(&body, alloc, 2);
    try eOp(&body, alloc, OP.f64_mul);
    try eLocalSet(&body, alloc, 3);
    const coeffs = [_]f64{ -0.16666666666666666, 0.008333333333333333, -0.0001984126984126984, 2.7557319223985893e-6, -2.505210838544172e-8, 1.6059043836821613e-10, -7.647163731819816e-13 };
    // r * (1 + r2*(c1 + r2*(... + r2*c7))): push all operands, then
    // (mul,add) pairs from the innermost term outward, final mul by r.
    try eLocalGet(&body, alloc, 2);
    try eF64Const(&body, alloc, 1);
    for (coeffs) |c| {
        try eLocalGet(&body, alloc, 3);
        try eF64Const(&body, alloc, c);
    }
    for (coeffs) |_| {
        try eOp(&body, alloc, OP.f64_mul);
        try eOp(&body, alloc, OP.f64_add);
    }
    try eOp(&body, alloc, OP.f64_mul);
    try eF64Const(&body, alloc, 1e10);
    try eOp(&body, alloc, OP.f64_mul);
    try eOp(&body, alloc, OP.f64_nearest);
    try eF64Const(&body, alloc, 1e10);
    try eOp(&body, alloc, OP.f64_div);
    return bAddFunction(b, alloc, null, &.{vt_f64}, &.{vt_f64}, &.{ vt_f64, vt_f64, vt_f64 }, body.items, null);
}

fn emitHelperCosDeg(b: *Builder, alloc: Allocator, sin_deg_idx: u32) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 90);
    try eOp(&body, alloc, OP.f64_add);
    try eCall(&body, alloc, sin_deg_idx);
    return bAddFunction(b, alloc, null, &.{vt_f64}, &.{vt_f64}, &.{}, body.items, null);
}

fn emitHelperExpF64(b: *Builder, alloc: Allocator) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 709.78);
    try eOp(&body, alloc, OP.f64_gt);
    try eIf(&body, alloc);
    try eF64Const(&body, alloc, std.math.inf(f64));
    try eReturn(&body, alloc);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, -708);
    try eOp(&body, alloc, OP.f64_lt);
    try eIf(&body, alloc);
    try eF64Const(&body, alloc, 0);
    try eReturn(&body, alloc);
    try eEnd(&body, alloc);
    // k = i32(floor(x*LOG2E + 0.5)) -> local1
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, std.math.log2e);
    try eOp(&body, alloc, OP.f64_mul);
    try eF64Const(&body, alloc, 0.5);
    try eOp(&body, alloc, OP.f64_add);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eLocalTee(&body, alloc, 1);
    // r = x - k*LN2 -> local2
    try eOp(&body, alloc, OP.f64_convert_i32_s);
    try eF64Const(&body, alloc, std.math.ln2);
    try eOp(&body, alloc, OP.f64_mul);
    try eLocalSet(&body, alloc, 2);
    try eLocalGet(&body, alloc, 0);
    try eLocalGet(&body, alloc, 2);
    try eOp(&body, alloc, OP.f64_sub);
    try eLocalSet(&body, alloc, 2);
    const coeffs = [_]f64{ 1.0, 0.5, 1.0 / 6.0, 1.0 / 24.0, 1.0 / 120.0, 1.0 / 720.0, 1.0 / 5040.0, 1.0 / 40320.0, 1.0 / 362880.0 };
    try eF64Const(&body, alloc, 1);
    for (coeffs) |c| {
        try eLocalGet(&body, alloc, 2);
        try eF64Const(&body, alloc, c);
    }
    for (coeffs) |_| {
        try eOp(&body, alloc, OP.f64_mul);
        try eOp(&body, alloc, OP.f64_add);
    }
    // * 2^k via reinterpret((k+1023)<<52)
    try eLocalGet(&body, alloc, 1);
    try eI32Const(&body, alloc, 1023);
    try eOp(&body, alloc, OP.i32_add);
    try eOp(&body, alloc, OP.i64_extend_i32_s);
    try eI64Const(&body, alloc, 52);
    try eOp(&body, alloc, OP.i64_shl);
    try eOp(&body, alloc, OP.f64_reinterpret_i64);
    try eOp(&body, alloc, OP.f64_mul);
    return bAddFunction(b, alloc, null, &.{vt_f64}, &.{vt_f64}, &.{ vt_i32, vt_f64 }, body.items, null);
}

fn emitHelperLnF64(b: *Builder, alloc: Allocator) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    // locals: 1=bits(i64) 2=k(i32) 3=m(f64) 4=y(f64) 5=y2(f64)
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_le);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_eq);
    try eIfT(&body, alloc, vt_f64);
    try eF64Const(&body, alloc, -std.math.inf(f64));
    try eElse(&body, alloc);
    try eF64Const(&body, alloc, std.math.nan(f64));
    try eEnd(&body, alloc);
    try eReturn(&body, alloc);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eOp(&body, alloc, OP.i64_reinterpret_f64);
    try eLocalTee(&body, alloc, 1);
    try eI64Const(&body, alloc, 52);
    try eOp(&body, alloc, OP.i64_shr_u);
    try eOp(&body, alloc, OP.i32_wrap_i64);
    try eI32Const(&body, alloc, 1023);
    try eOp(&body, alloc, OP.i32_sub);
    try eLocalSet(&body, alloc, 2);
    try eLocalGet(&body, alloc, 1);
    try eI64Const(&body, alloc, 0x000f_ffff_ffff_ffff);
    try eOp(&body, alloc, OP.i64_and);
    try eI64Const(&body, alloc, @bitCast(@as(u64, 0x3ff0_0000_0000_0000)));
    try eOp(&body, alloc, OP.i64_or);
    try eOp(&body, alloc, OP.f64_reinterpret_i64);
    try eLocalTee(&body, alloc, 3);
    try eF64Const(&body, alloc, std.math.sqrt2);
    try eOp(&body, alloc, OP.f64_gt);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 3);
    try eF64Const(&body, alloc, 0.5);
    try eOp(&body, alloc, OP.f64_mul);
    try eLocalSet(&body, alloc, 3);
    try eLocalGet(&body, alloc, 2);
    try eI32Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_add);
    try eLocalSet(&body, alloc, 2);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 3);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_sub);
    try eLocalGet(&body, alloc, 3);
    try eF64Const(&body, alloc, 1);
    try eOp(&body, alloc, OP.f64_add);
    try eOp(&body, alloc, OP.f64_div);
    try eLocalTee(&body, alloc, 4);
    try eLocalGet(&body, alloc, 4);
    try eOp(&body, alloc, OP.f64_mul);
    try eLocalSet(&body, alloc, 5);
    try eLocalGet(&body, alloc, 2);
    try eOp(&body, alloc, OP.f64_convert_i32_s);
    try eF64Const(&body, alloc, std.math.ln2);
    try eOp(&body, alloc, OP.f64_mul);
    try eF64Const(&body, alloc, 2);
    try eLocalGet(&body, alloc, 4);
    try eOp(&body, alloc, OP.f64_mul);
    const coeffs = [_]f64{ 1.0 / 3.0, 1.0 / 5.0, 1.0 / 7.0, 1.0 / 9.0, 1.0 / 11.0, 1.0 / 13.0, 1.0 / 15.0, 1.0 / 17.0 };
    try eF64Const(&body, alloc, 1);
    for (coeffs) |c| {
        try eLocalGet(&body, alloc, 5);
        try eF64Const(&body, alloc, c);
    }
    // k*LN2 + 2y*poly: 9 (mul,add) pairs collapse the pushed operands.
    var pair_i: usize = 0;
    while (pair_i < coeffs.len + 1) : (pair_i += 1) {
        try eOp(&body, alloc, OP.f64_mul);
        try eOp(&body, alloc, OP.f64_add);
    }
    return bAddFunction(b, alloc, null, &.{vt_f64}, &.{vt_f64}, &.{ vt_i64, vt_i32, vt_f64, vt_f64, vt_f64 }, body.items, null);
}

fn emitHelperFastPenDown(b: *Builder, alloc: Allocator, sp_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    const sp: i32 = @intCast(sp_base);
    // locals: 0=px 1=py (no params)
    try eI32Const(&body, alloc, sp + 24);
    try eI32Load(&body, alloc, 0);
    try eIf(&body, alloc);
    try eI32Const(&body, alloc, sp + 16);
    try eI32Const(&body, alloc, 1);
    try eI32Store(&body, alloc, 0);
    try eI32Const(&body, alloc, sp + 0);
    try eF64Load(&body, alloc, 0);
    try eF64Const(&body, alloc, 240.5);
    try eOp(&body, alloc, OP.f64_add);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eLocalTee(&body, alloc, 0);
    try eI32Const(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_ge_s);
    try eLocalGet(&body, alloc, 0);
    try eI32Const(&body, alloc, 480);
    try eOp(&body, alloc, OP.i32_lt_s);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eF64Const(&body, alloc, 179.5);
    try eI32Const(&body, alloc, sp + 8);
    try eF64Load(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_sub);
    try eOp(&body, alloc, OP.f64_floor);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eLocalTee(&body, alloc, 1);
    try eI32Const(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_ge_s);
    try eLocalGet(&body, alloc, 1);
    try eI32Const(&body, alloc, 360);
    try eOp(&body, alloc, OP.i32_lt_s);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eI32Const(&body, alloc, sp + 32);
    try eI32Load(&body, alloc, 0);
    try eLocalGet(&body, alloc, 1);
    try eI32Const(&body, alloc, 480);
    try eOp(&body, alloc, OP.i32_mul);
    try eLocalGet(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_add);
    try eI32Const(&body, alloc, 2);
    try eOp(&body, alloc, OP.i32_shl);
    try eOp(&body, alloc, OP.i32_add);
    try eI32Const(&body, alloc, sp + 20);
    try eI32Load(&body, alloc, 0);
    try eI32Store(&body, alloc, 0);
    try eI32Const(&body, alloc, sp + 28);
    try eI32Const(&body, alloc, 1);
    try eI32Store(&body, alloc, 0);
    try eEnd(&body, alloc);
    try eEnd(&body, alloc);
    try eElse(&body, alloc);
    try eI32Const(&body, alloc, 1);
    try eCall(&body, alloc, impIdx("penUpDownI"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{}, &.{}, &.{ vt_i32, vt_i32 }, body.items, null);
}

fn emitHelperFastPenUp(b: *Builder, alloc: Allocator, sp_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    try eI32Const(&body, alloc, @intCast(sp_base + 16));
    try eI32Const(&body, alloc, 0);
    try eI32Store(&body, alloc, 0);
    return bAddFunction(b, alloc, null, &.{}, &.{}, &.{}, body.items, null);
}

fn emitHelperFastSetPenColor(b: *Builder, alloc: Allocator, sp_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    const sp: i32 = @intCast(sp_base);
    try eI32Const(&body, alloc, sp + 24);
    try eI32Load(&body, alloc, 0);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_ge);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 4294967296);
    try eOp(&body, alloc, OP.f64_lt);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 2147483648);
    try eOp(&body, alloc, OP.f64_ge);
    try eIfT(&body, alloc, vt_i32);
    try eLocalGet(&body, alloc, 0);
    try eF64Const(&body, alloc, 4294967296);
    try eOp(&body, alloc, OP.f64_sub);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_trunc_f64_s);
    try eEnd(&body, alloc);
    try eLocalTee(&body, alloc, 1);
    try eI32Const(&body, alloc, 24);
    try eOp(&body, alloc, OP.i32_shr_u);
    try eLocalTee(&body, alloc, 2);
    try eOp(&body, alloc, OP.i32_eqz);
    try eLocalGet(&body, alloc, 2);
    try eI32Const(&body, alloc, 255);
    try eOp(&body, alloc, OP.i32_eq);
    try eOp(&body, alloc, OP.i32_or);
    try eIf(&body, alloc);
    try eI32Const(&body, alloc, sp + 20);
    try eLocalGet(&body, alloc, 1);
    try eI32Const(&body, alloc, 16);
    try eOp(&body, alloc, OP.i32_shr_u);
    try eI32Const(&body, alloc, 0xff);
    try eOp(&body, alloc, OP.i32_and);
    try eLocalGet(&body, alloc, 1);
    try eI32Const(&body, alloc, 0xff00);
    try eOp(&body, alloc, OP.i32_and);
    try eOp(&body, alloc, OP.i32_or);
    try eLocalGet(&body, alloc, 1);
    try eI32Const(&body, alloc, 0xff);
    try eOp(&body, alloc, OP.i32_and);
    try eI32Const(&body, alloc, 16);
    try eOp(&body, alloc, OP.i32_shl);
    try eOp(&body, alloc, OP.i32_or);
    try eI32Const(&body, alloc, -16777216);
    try eOp(&body, alloc, OP.i32_or);
    try eI32Store(&body, alloc, 0);
    try eReturn(&body, alloc);
    try eEnd(&body, alloc);
    try eEnd(&body, alloc);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eCall(&body, alloc, impIdx("setPenColorF"));
    return bAddFunction(b, alloc, null, &.{vt_f64}, &.{}, &.{ vt_i32, vt_i32 }, body.items, null);
}

fn emitHelperFastChangeXY(b: *Builder, alloc: Allocator, sp_base: usize) CompileError!u32 {
    var body = ArrayList(u8).empty;
    defer body.deinit(alloc);
    const sp: i32 = @intCast(sp_base);
    try eI32Const(&body, alloc, sp + 24);
    try eI32Load(&body, alloc, 0);
    try eI32Const(&body, alloc, sp + 16);
    try eI32Load(&body, alloc, 0);
    try eOp(&body, alloc, OP.i32_eqz);
    try eOp(&body, alloc, OP.i32_and);
    try eLocalGet(&body, alloc, 0);
    try eLocalGet(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_eq);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eqz);
    try eIf(&body, alloc);
    try eI32Const(&body, alloc, sp + 0);
    try eF64Load(&body, alloc, 0);
    try eLocalGet(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_add);
    try eLocalTee(&body, alloc, 2);
    try eF64Const(&body, alloc, -240);
    try eOp(&body, alloc, OP.f64_ge);
    try eLocalGet(&body, alloc, 2);
    try eF64Const(&body, alloc, 240);
    try eOp(&body, alloc, OP.f64_le);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eI32Const(&body, alloc, sp + 0);
    try eLocalGet(&body, alloc, 2);
    try eF64Store(&body, alloc, 0);
    try eReturn(&body, alloc);
    try eEnd(&body, alloc);
    try eElse(&body, alloc);
    try eI32Const(&body, alloc, sp + 8);
    try eF64Load(&body, alloc, 0);
    try eLocalGet(&body, alloc, 0);
    try eOp(&body, alloc, OP.f64_add);
    try eLocalTee(&body, alloc, 2);
    try eF64Const(&body, alloc, -180);
    try eOp(&body, alloc, OP.f64_ge);
    try eLocalGet(&body, alloc, 2);
    try eF64Const(&body, alloc, 180);
    try eOp(&body, alloc, OP.f64_le);
    try eOp(&body, alloc, OP.i32_and);
    try eIf(&body, alloc);
    try eI32Const(&body, alloc, sp + 8);
    try eLocalGet(&body, alloc, 2);
    try eF64Store(&body, alloc, 0);
    try eReturn(&body, alloc);
    try eEnd(&body, alloc);
    try eEnd(&body, alloc);
    try eEnd(&body, alloc);
    try eLocalGet(&body, alloc, 1);
    try eOp(&body, alloc, OP.i32_eqz);
    try eIf(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eCall(&body, alloc, impIdx("changeXByF"));
    try eElse(&body, alloc);
    try eLocalGet(&body, alloc, 0);
    try eCall(&body, alloc, impIdx("changeYByF"));
    try eEnd(&body, alloc);
    return bAddFunction(b, alloc, null, &.{ vt_f64, vt_i32 }, &.{}, &.{vt_f64}, body.items, null);
}

// ----- runtime core/ops/lists: sibling modules with internal fallbacks -----
// The sibling emitters add exactly 25 functions (core 8 + ops 8 + lists 9)
// in order. Fallbacks below keep identical signatures/layout; string
// parsing is the only stubbed part (numCache fast path only).

fn assignIntField(obj: anytype, comptime names: []const []const u8, value: usize) void {
    inline for (names) |n| {
        if (@hasField(@TypeOf(obj.*), n)) {
            const FT = @TypeOf(@field(obj.*, n));
            switch (@typeInfo(FT)) {
                .optional => |opt| {
                    const child = opt.child;
                    const uv: child = @intCast(value);
                    @field(obj.*, n) = uv;
                },
                .int => @field(obj.*, n) = @intCast(value),
                else => {},
            }
        }
    }
}

fn assignBoolField(obj: anytype, comptime names: []const []const u8, value: bool) void {
    inline for (names) |n| {
        if (@hasField(@TypeOf(obj.*), n)) {
            @field(obj.*, n) = value;
        }
    }
}

fn getRefIndex(refs: anytype, comptime camel: []const u8, comptime snake: []const u8) i32 {
    const T = @TypeOf(refs);
    if (@hasField(T, camel)) {
        return @intCast(@field(refs, camel));
    }
    if (@hasField(T, snake)) {
        return @intCast(@field(refs, snake));
    }
    return -1;
}

fn getRefGlobal(refs: anytype, comptime camel: []const u8, comptime snake: []const u8, fallback: u32) u32 {
    const v = getRefIndex(refs, camel, snake);
    if (v < 0) return fallback;
    return @intCast(v);
}

fn setStaticStringsField(opts: anytype, pool: *WasmStaticStringPool) void {
    inline for (.{ "staticStrings", "static_strings" }) |fname| {
        if (@hasField(@TypeOf(opts.*), fname)) {
            const FT = @TypeOf(@field(opts.*, fname));
            const ChildT = if (@typeInfo(FT) == .optional) @typeInfo(FT).optional.child else FT;
            var ss: ChildT = std.mem.zeroes(ChildT);
            assignIntField(&ss, &.{ "truePtr", "true_ptr" }, pool.lookup("true").?.ptr);
            assignIntField(&ss, &.{ "falsePtr", "false_ptr" }, pool.lookup("false").?.ptr);
            assignIntField(&ss, &.{ "nanPtr", "nan_ptr" }, pool.lookup("NaN").?.ptr);
            assignIntField(&ss, &.{ "infPtr", "inf_ptr" }, pool.lookup("Infinity").?.ptr);
            assignIntField(&ss, &.{ "negInfPtr", "neg_inf_ptr" }, pool.lookup("-Infinity").?.ptr);
            @field(opts.*, fname) = ss;
        }
    }
}

fn assignIfNonNeg(obj: anytype, comptime names: []const []const u8, value: i32) void {
    if (value < 0) return;
    assignIntField(obj, names, @intCast(value));
}

fn refsFromCore(refs: anytype) RuntimeRefs {
    return .{
        .heap_ptr_global = getRefGlobal(refs, "heapPtr", "heap_ptr", 0),
        .cur_target_var_base = getRefGlobal(refs, "curTargetVarBase", "cur_target_var_base", 1),
        .alloc_fn = getRefIndex(refs, "alloc", "alloc"),
        .str_flatten = getRefIndex(refs, "strFlatten", "str_flatten"),
        .num_canonical = getRefIndex(refs, "numCanonical", "num_canonical"),
        .parse_str_to_num = getRefIndex(refs, "parseStrToNum", "parse_str_to_num"),
        .val_to_number = getRefIndex(refs, "valToNumber", "val_to_number"),
        .val_to_bool = getRefIndex(refs, "valToBool", "val_to_bool"),
        .int_to_str = getRefIndex(refs, "intToStr", "int_to_str"),
        .val_to_string = getRefIndex(refs, "valToString", "val_to_string"),
    };
}

fn applyOpsRefs(core: *RuntimeRefs, refs: anytype) void {
    core.str_concat = getRefIndex(refs, "strConcat", "str_concat");
    core.str_length = getRefIndex(refs, "strLength", "str_length");
    core.str_letter_of = getRefIndex(refs, "strLetterOf", "str_letter_of");
    core.str_contains = getRefIndex(refs, "strContains", "str_contains");
    core.val_compare = getRefIndex(refs, "valCompare", "val_compare");
    core.scratch_mod = getRefIndex(refs, "scratchMod", "scratch_mod");
    core.scratch_round = getRefIndex(refs, "scratchRound", "scratch_round");
    const flat = getRefIndex(refs, "strFlatten", "str_flatten");
    if (flat >= 0) core.str_flatten = flat;
}

fn applyListsRefs(core: *RuntimeRefs, refs: anytype) void {
    core.list_clear_fn = getRefIndex(refs, "listClear", "list_clear");
    core.list_length_fn = getRefIndex(refs, "listLength", "list_length");
    core.list_add_fn = getRefIndex(refs, "listAdd", "list_add");
    core.list_item_num_fn = getRefIndex(refs, "listItemNum", "list_item_num");
    core.list_replace_num_fn = getRefIndex(refs, "listReplaceNum", "list_replace_num");
    core.list_delete_num_fn = getRefIndex(refs, "listDeleteNum", "list_delete_num");
    core.list_insert_num_fn = getRefIndex(refs, "listInsertNum", "list_insert_num");
    core.list_index_of_fn = getRefIndex(refs, "listIndexOf", "list_index_of");
    core.list_contains_fn = getRefIndex(refs, "listContains", "list_contains");
}

fn trySiblingCore(b: *Builder, alloc: Allocator, heap_base: usize, pool: *WasmStaticStringPool) CompileError!?RuntimeRefs {
    if (comptime @hasDecl(encoder_mod, "WasmModuleBuilder") and (@hasDecl(runtime_core_mod, "emitRuntimeCore") or @hasDecl(runtime_core_mod, "emit_runtime_core"))) {
        const use_camel = comptime @hasDecl(runtime_core_mod, "emitRuntimeCore");
        const FnT = if (use_camel) @TypeOf(runtime_core_mod.emitRuntimeCore) else @TypeOf(runtime_core_mod.emit_runtime_core);
        const alloc_first = comptime (fnParamCount(FnT) >= 3 and fnParamType(FnT, 0) == Allocator);
        const opts_idx = if (alloc_first) @as(usize, 2) else @as(usize, 1);
        const Opts = fnParamType(FnT, opts_idx);
        var opts: Opts = std.mem.zeroes(Opts);
        assignIntField(&opts, &.{ "initialHeapPtr", "initial_heap_ptr" }, heap_base);
        assignBoolField(&opts, &.{ "emitMemory", "emit_memory" }, false);
        assignIntField(&opts, &.{ "formatF64FuncIdx", "format_f64_func_idx" }, impIdx("formatF64"));
        if (pool.small_int_table_base) |tb| {
            assignIntField(&opts, &.{ "smallIntTableBase", "small_int_table_base" }, tb);
        }
        setStaticStringsField(&opts, pool);
        const refs_or_err = if (comptime use_camel) blk: {
            if (comptime alloc_first) {
                break :blk runtime_core_mod.emitRuntimeCore(alloc, b, opts);
            } else {
                break :blk runtime_core_mod.emitRuntimeCore(b, opts);
            }
        } else blk: {
            if (comptime alloc_first) {
                break :blk runtime_core_mod.emit_runtime_core(alloc, b, opts);
            } else {
                break :blk runtime_core_mod.emit_runtime_core(b, opts);
            }
        };
        const refs = switch (@typeInfo(@TypeOf(refs_or_err))) {
            .error_union => try refs_or_err,
            else => refs_or_err,
        };
        return refsFromCore(refs);
    }
    return null;
}

fn trySiblingOps(b: *Builder, alloc: Allocator, core: *RuntimeRefs, ascii_table_base: usize) CompileError!bool {
    if (comptime @hasDecl(encoder_mod, "WasmModuleBuilder") and (@hasDecl(runtime_ops_mod, "emitRuntimeOps") or @hasDecl(runtime_ops_mod, "emit_runtime_ops"))) {
        const use_camel = comptime @hasDecl(runtime_ops_mod, "emitRuntimeOps");
        const FnT = if (use_camel) @TypeOf(runtime_ops_mod.emitRuntimeOps) else @TypeOf(runtime_ops_mod.emit_runtime_ops);
        const alloc_first = comptime (fnParamCount(FnT) >= 1 and fnParamType(FnT, 0) == Allocator);
        const core_idx = if (alloc_first) @as(usize, 2) else @as(usize, 1);
        const CoreRefsT = fnParamType(FnT, core_idx);
        var core_refs: CoreRefsT = std.mem.zeroes(CoreRefsT);
        assignIfNonNeg(&core_refs, &.{"alloc"}, core.alloc_fn);
        assignIfNonNeg(&core_refs, &.{ "valToNumber", "val_to_number" }, core.val_to_number);
        assignIfNonNeg(&core_refs, &.{ "parseStrToNum", "parse_str_to_num" }, core.parse_str_to_num);
        assignIfNonNeg(&core_refs, &.{ "valToString", "val_to_string" }, core.val_to_string);
        const has_opts = comptime (fnParamCount(FnT) > core_idx + 1);
        const refs_or_err = blk: {
            if (comptime has_opts) {
                const OptsT = fnParamType(FnT, core_idx + 1);
                var opts: OptsT = std.mem.zeroes(OptsT);
                assignIntField(&opts, &.{ "asciiTableBase", "ascii_table_base" }, ascii_table_base);
                if (comptime use_camel) {
                    if (comptime alloc_first) {
                        break :blk runtime_ops_mod.emitRuntimeOps(alloc, b, core_refs, opts);
                    } else {
                        break :blk runtime_ops_mod.emitRuntimeOps(b, core_refs, opts);
                    }
                } else {
                    if (comptime alloc_first) {
                        break :blk runtime_ops_mod.emit_runtime_ops(alloc, b, core_refs, opts);
                    } else {
                        break :blk runtime_ops_mod.emit_runtime_ops(b, core_refs, opts);
                    }
                }
            } else {
                if (comptime use_camel) {
                    if (comptime alloc_first) {
                        break :blk runtime_ops_mod.emitRuntimeOps(alloc, b, core_refs);
                    } else {
                        break :blk runtime_ops_mod.emitRuntimeOps(b, core_refs);
                    }
                } else {
                    if (comptime alloc_first) {
                        break :blk runtime_ops_mod.emit_runtime_ops(alloc, b, core_refs);
                    } else {
                        break :blk runtime_ops_mod.emit_runtime_ops(b, core_refs);
                    }
                }
            }
        };
        const refs = switch (@typeInfo(@TypeOf(refs_or_err))) {
            .error_union => try refs_or_err,
            else => refs_or_err,
        };
        applyOpsRefs(core, refs);
        return true;
    }
    return false;
}

fn trySiblingLists(b: *Builder, alloc: Allocator, core: *RuntimeRefs) CompileError!bool {
    const has_camel = comptime @hasDecl(runtime_lists_mod, "emitRuntimeLists");
    const has_snake = comptime @hasDecl(runtime_lists_mod, "emit_runtime_lists");
    const has_with_alloc = comptime @hasDecl(runtime_lists_mod, "emit_runtime_lists_with_allocator");
    if (comptime @hasDecl(encoder_mod, "WasmModuleBuilder") and (has_camel or has_snake or has_with_alloc)) {
        const use_camel = comptime has_camel;
        const use_with_alloc = comptime !has_camel and !has_snake and has_with_alloc;
        const FnT = if (use_camel) @TypeOf(runtime_lists_mod.emitRuntimeLists) else if (use_with_alloc) @TypeOf(runtime_lists_mod.emit_runtime_lists_with_allocator) else @TypeOf(runtime_lists_mod.emit_runtime_lists);
        const alloc_first = comptime (fnParamCount(FnT) >= 1 and fnParamType(FnT, 0) == Allocator);
        const builder_first_with_alloc = comptime (!alloc_first and fnParamCount(FnT) >= 3 and fnParamType(FnT, 1) == Allocator);
        const refs_idx: usize = if (alloc_first) 2 else if (builder_first_with_alloc) 2 else 1;
        const RefsT = fnParamType(FnT, refs_idx);
        var refs_arg: RefsT = std.mem.zeroes(RefsT);
        assignIfNonNeg(&refs_arg, &.{"alloc"}, core.alloc_fn);
        assignIfNonNeg(&refs_arg, &.{ "valToNumber", "val_to_number" }, core.val_to_number);
        assignIfNonNeg(&refs_arg, &.{ "valCompare", "val_compare" }, core.val_compare);
        assignIfNonNeg(&refs_arg, &.{ "parseStrToNum", "parse_str_to_num" }, core.parse_str_to_num);
        const refs_or_err = blk: {
            if (comptime use_camel) {
                if (comptime alloc_first) {
                    break :blk runtime_lists_mod.emitRuntimeLists(alloc, b, refs_arg);
                } else {
                    break :blk runtime_lists_mod.emitRuntimeLists(b, refs_arg);
                }
            } else if (comptime use_with_alloc) {
                break :blk runtime_lists_mod.emit_runtime_lists_with_allocator(b, alloc, refs_arg);
            } else {
                if (comptime alloc_first) {
                    break :blk runtime_lists_mod.emit_runtime_lists(alloc, b, refs_arg);
                } else {
                    break :blk runtime_lists_mod.emit_runtime_lists(b, refs_arg);
                }
            }
        };
        const refs = switch (@typeInfo(@TypeOf(refs_or_err))) {
            .error_union => try refs_or_err,
            else => refs_or_err,
        };
        applyListsRefs(core, refs);
        return true;
    }
    return false;
}

// --- internal fallback emitters (used only without sibling modules) ---

fn emitFallbackCore(b: *Builder, alloc: Allocator, heap_base: usize) CompileError!RuntimeRefs {
    var refs = RuntimeRefs{};
    var init_heap = ArrayList(u8).empty;
    defer init_heap.deinit(alloc);
    try eI32Const(&init_heap, alloc, @intCast(heap_base));
    refs.heap_ptr_global = try bAddGlobal(b, alloc, vt_i32, true, init_heap.items, "$heapPtr");
    var init_zero = ArrayList(u8).empty;
    defer init_zero.deinit(alloc);
    try eI32Const(&init_zero, alloc, 0);
    refs.cur_target_var_base = try bAddGlobal(b, alloc, vt_i32, true, init_zero.items, "$curTargetVarBase");

    // $alloc bump allocator
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI32Const(&body, alloc, 7);
        try eOp(&body, alloc, OP.i32_add);
        try eI32Const(&body, alloc, -8);
        try eOp(&body, alloc, OP.i32_and);
        try eLocalSet(&body, alloc, 1);
        try eGlobalGet(&body, alloc, refs.heap_ptr_global);
        try eLocalTee(&body, alloc, 2);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalSet(&body, alloc, 3);
        try eLocalGet(&body, alloc, 3);
        try eMemorySize(&body, alloc);
        try eI32Const(&body, alloc, 16);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_gt_u);
        try eIf(&body, alloc);
        try eLocalGet(&body, alloc, 3);
        try eMemorySize(&body, alloc);
        try eI32Const(&body, alloc, 16);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_sub);
        try eI32Const(&body, alloc, 65535);
        try eOp(&body, alloc, OP.i32_add);
        try eI32Const(&body, alloc, 16);
        try eOp(&body, alloc, OP.i32_shr_u);
        try eMemoryGrow(&body, alloc);
        try eLocalTee(&body, alloc, 4);
        try eI32Const(&body, alloc, -1);
        try eOp(&body, alloc, OP.i32_eq);
        try eIf(&body, alloc);
        try eUnreachable(&body, alloc);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 3);
        try eGlobalSet(&body, alloc, refs.heap_ptr_global);
        try eLocalGet(&body, alloc, 2);
        refs.alloc_fn = @intCast(try bAddFunction(b, alloc, "$alloc", &.{vt_i32}, &.{vt_i32}, &.{ vt_i32, vt_i32, vt_i32, vt_i32 }, body.items, "$alloc"));
    }
    // $coreFlatten identity (cons strings are not flattened by the fallback)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        refs.str_flatten = @intCast(try bAddFunction(b, alloc, "$coreFlatten", &.{vt_i32}, &.{vt_i32}, &.{}, body.items, "$coreFlatten"));
    }
    // $numCanonical
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_ne);
        try eIfT(&body, alloc, vt_i64);
        try eI64Const(&body, alloc, VAL_NAN);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.i64_reinterpret_f64);
        try eEnd(&body, alloc);
        refs.num_canonical = @intCast(try bAddFunction(b, alloc, "$numCanonical", &.{vt_f64}, &.{vt_i64}, &.{}, body.items, "$numCanonical"));
    }
    // $parseStrToNum: numCache fast path only (sibling module does full parse)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        // if (flags & NUM_CACHED) && state == NUMBER: load numCache else 0
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalTee(&body, alloc, 1); // flags -> local1 (extra local)
        try eI32Const(&body, alloc, WSTR_FLAG_NUM_CACHED);
        try eOp(&body, alloc, OP.i32_and);
        try eLocalGet(&body, alloc, 1);
        try eI32Const(&body, alloc, WSTR_NUM_STATE_SHIFT);
        try eOp(&body, alloc, OP.i32_shr_u);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_and);
        try eI32Const(&body, alloc, WSTR_NUM_NUMBER);
        try eOp(&body, alloc, OP.i32_eq);
        try eOp(&body, alloc, OP.i32_and);
        try eIfT(&body, alloc, vt_f64);
        try eLocalGet(&body, alloc, 0);
        try eF64Load(&body, alloc, 8);
        try eElse(&body, alloc);
        try eF64Const(&body, alloc, 0);
        try eEnd(&body, alloc);
        refs.parse_str_to_num = @intCast(try bAddFunction(b, alloc, "$parseStrToNum", &.{vt_i32}, &.{vt_f64}, &.{vt_i32}, body.items, "$parseStrToNum"));
    }
    // $valToNumber
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, VAL_TRUE);
        try eOp(&body, alloc, OP.i64_eq);
        try eIf(&body, alloc);
        try eF64Const(&body, alloc, 1);
        try eReturn(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, VAL_FALSE);
        try eOp(&body, alloc, OP.i64_eq);
        try eIf(&body, alloc);
        try eF64Const(&body, alloc, 0);
        try eReturn(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eOp(&body, alloc, OP.i64_eq);
        try eIf(&body, alloc);
        try eF64Const(&body, alloc, 0);
        try eReturn(&body, alloc);
        try eEnd(&body, alloc);
        // numeric? (top16 & 0xfff8) != 0x7ff8 -> reinterpret; string -> parse
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, 48);
        try eOp(&body, alloc, OP.i64_shr_u);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Const(&body, alloc, 0xfff8);
        try eOp(&body, alloc, OP.i32_and);
        try eI32Const(&body, alloc, 0x7ff8);
        try eOp(&body, alloc, OP.i32_ne);
        try eIfT(&body, alloc, vt_f64);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eCall(&body, alloc, @intCast(refs.parse_str_to_num));
        try eEnd(&body, alloc);
        refs.val_to_number = @intCast(try bAddFunction(b, alloc, "$valToNumber", &.{vt_i64}, &.{vt_f64}, &.{}, body.items, "$valToNumber"));
    }
    // $valToBool
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, VAL_TRUE);
        try eOp(&body, alloc, OP.i64_eq);
        try eIf(&body, alloc);
        try eI32Const(&body, alloc, 1);
        try eReturn(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, 48);
        try eOp(&body, alloc, OP.i64_shr_u);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Const(&body, alloc, 0xfff8);
        try eOp(&body, alloc, OP.i32_and);
        try eI32Const(&body, alloc, 0x7ff8);
        try eOp(&body, alloc, OP.i32_ne);
        try eIfT(&body, alloc, vt_i32);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eOp(&body, alloc, OP.f64_eq);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eF64Const(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_ne);
        try eOp(&body, alloc, OP.i32_and);
        try eElse(&body, alloc);
        try eI32Const(&body, alloc, 0);
        try eEnd(&body, alloc);
        refs.val_to_bool = @intCast(try bAddFunction(b, alloc, "$valToBool", &.{vt_i64}, &.{vt_i32}, &.{}, body.items, "$valToBool"));
    }
    // $intToStr stub
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        refs.int_to_str = @intCast(try bAddFunction(b, alloc, "$intToStr", &.{vt_i32}, &.{vt_i64}, &.{}, body.items, "$intToStr"));
    }
    // $valToString stub: strings/bools/empty pass through
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, 48);
        try eOp(&body, alloc, OP.i64_shr_u);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Const(&body, alloc, 0x7ff9);
        try eOp(&body, alloc, OP.i32_eq);
        try eIfT(&body, alloc, vt_i64);
        try eLocalGet(&body, alloc, 0);
        try eElse(&body, alloc);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eEnd(&body, alloc);
        refs.val_to_string = @intCast(try bAddFunction(b, alloc, "$valToString", &.{vt_i64}, &.{vt_i64}, &.{}, body.items, "$valToString"));
    }
    return refs;
}

fn emitFallbackOps(b: *Builder, alloc: Allocator, refs: *RuntimeRefs) CompileError!void {
    // $strFlatten identity
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        refs.str_flatten = @intCast(try bAddFunction(b, alloc, "$strFlatten", &.{vt_i32}, &.{vt_i32}, &.{}, body.items, "$strFlatten"));
    }
    // $strConcat stub
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eOp(&body, alloc, OP.i64_eq);
        try eIfT(&body, alloc, vt_i64);
        try eLocalGet(&body, alloc, 1);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 1);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eOp(&body, alloc, OP.i64_eq);
        try eIfT(&body, alloc, vt_i64);
        try eLocalGet(&body, alloc, 0);
        try eElse(&body, alloc);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        refs.str_concat = @intCast(try bAddFunction(b, alloc, "$strConcat", &.{ vt_i64, vt_i64 }, &.{vt_i64}, &.{}, body.items, "$strConcat"));
    }
    // $strLength: flat strings only
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eOp(&body, alloc, OP.i64_eq);
        try eIfT(&body, alloc, vt_f64);
        try eF64Const(&body, alloc, 0);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Load(&body, alloc, 4);
        try eI32Const(&body, alloc, WSTR_FLAG_CONS);
        try eOp(&body, alloc, OP.i32_and);
        try eI32Const(&body, alloc, 0);
        try eOp(&body, alloc, OP.i32_ne);
        try eIfT(&body, alloc, vt_f64);
        try eF64Const(&body, alloc, 0);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Load(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_convert_i32_s);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        refs.str_length = @intCast(try bAddFunction(b, alloc, "$strLength", &.{vt_i64}, &.{vt_f64}, &.{}, body.items, "$strLength"));
    }
    // $strLetterOf stub
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        refs.str_letter_of = @intCast(try bAddFunction(b, alloc, "$strLetterOf", &.{ vt_i64, vt_i64 }, &.{vt_i64}, &.{}, body.items, "$strLetterOf"));
    }
    // $strContains stub
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eI32Const(&body, alloc, 0);
        refs.str_contains = @intCast(try bAddFunction(b, alloc, "$strContains", &.{ vt_i64, vt_i64 }, &.{vt_i32}, &.{}, body.items, "$strContains"));
    }
    // $valCompare: numeric fast path, else bitwise
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        // if numeric(a) && numeric(b): f64 compare; else a==b ? 0 : 1-ish via eq
        try eLocalGet(&body, alloc, 0);
        try eI64Const(&body, alloc, 48);
        try eOp(&body, alloc, OP.i64_shr_u);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Const(&body, alloc, 0xfff8);
        try eOp(&body, alloc, OP.i32_and);
        try eI32Const(&body, alloc, 0x7ff8);
        try eOp(&body, alloc, OP.i32_ne);
        try eLocalGet(&body, alloc, 1);
        try eI64Const(&body, alloc, 48);
        try eOp(&body, alloc, OP.i64_shr_u);
        try eOp(&body, alloc, OP.i32_wrap_i64);
        try eI32Const(&body, alloc, 0xfff8);
        try eOp(&body, alloc, OP.i32_and);
        try eI32Const(&body, alloc, 0x7ff8);
        try eOp(&body, alloc, OP.i32_ne);
        try eOp(&body, alloc, OP.i32_and);
        try eIfT(&body, alloc, vt_i32);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eOp(&body, alloc, OP.f64_eq);
        try eIfT(&body, alloc, vt_i32);
        try eI32Const(&body, alloc, 0);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_reinterpret_i64);
        try eOp(&body, alloc, OP.f64_lt);
        try eIfT(&body, alloc, vt_i32);
        try eI32Const(&body, alloc, -1);
        try eElse(&body, alloc);
        try eI32Const(&body, alloc, 1);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.i64_eq);
        try eIfT(&body, alloc, vt_i32);
        try eI32Const(&body, alloc, 0);
        try eElse(&body, alloc);
        try eI32Const(&body, alloc, 1);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        refs.val_compare = @intCast(try bAddFunction(b, alloc, "$valCompare", &.{ vt_i64, vt_i64 }, &.{vt_i32}, &.{}, body.items, "$valCompare"));
    }
    // $scratchMod
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 1);
        try eF64Const(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_eq);
        try eIfT(&body, alloc, vt_f64);
        try eF64Const(&body, alloc, std.math.nan(f64));
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_div);
        try eOp(&body, alloc, OP.f64_floor);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_mul);
        try eOp(&body, alloc, OP.f64_sub);
        try eEnd(&body, alloc);
        refs.scratch_mod = @intCast(try bAddFunction(b, alloc, "$scratchMod", &.{ vt_f64, vt_f64 }, &.{vt_f64}, &.{}, body.items, "$scratchMod"));
    }
    // $scratchRound
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eOp(&body, alloc, OP.f64_abs);
        try eF64Const(&body, alloc, 4503599627370496);
        try eOp(&body, alloc, OP.f64_ge);
        try eIfT(&body, alloc, vt_f64);
        try eLocalGet(&body, alloc, 0);
        try eElse(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eF64Const(&body, alloc, 0.5);
        try eOp(&body, alloc, OP.f64_add);
        try eOp(&body, alloc, OP.f64_floor);
        try eEnd(&body, alloc);
        refs.scratch_round = @intCast(try bAddFunction(b, alloc, "$scratchRound", &.{vt_f64}, &.{vt_f64}, &.{}, body.items, "$scratchRound"));
    }
}

fn emitFallbackGrow(body: *ArrayList(u8), alloc: Allocator, refs: *const RuntimeRefs, hdr_local: u32, len_local: u32, cap_local: u32, data_local: u32, newcap_local: u32, newdata_local: u32, i_local: u32) CompileError!void {
    // if len >= cap: newCap = max(8, cap*2); newData = alloc(newCap*8); copy; store data/cap
    try eLocalGet(body, alloc, len_local);
    try eLocalGet(body, alloc, cap_local);
    try eOp(body, alloc, OP.i32_ge_s);
    try eIf(body, alloc);
    try eLocalGet(body, alloc, cap_local);
    try eI32Const(body, alloc, 2);
    try eOp(body, alloc, OP.i32_mul);
    try eI32Const(body, alloc, 8);
    try eOp(body, alloc, OP.i32_max_s);
    try eLocalTee(body, alloc, newcap_local);
    try eI32Const(body, alloc, 3);
    try eOp(body, alloc, OP.i32_shl);
    try eCall(body, alloc, @intCast(refs.alloc_fn));
    try eLocalSet(body, alloc, newdata_local);
    // copy loop i=0..len
    try eI32Const(body, alloc, 0);
    try eLocalSet(body, alloc, i_local);
    try eBlock(body, alloc);
    try eLoop(body, alloc);
    try eLocalGet(body, alloc, i_local);
    try eLocalGet(body, alloc, len_local);
    try eOp(body, alloc, OP.i32_ge_s);
    try eBrIf(body, alloc, 1);
    try eLocalGet(body, alloc, newdata_local);
    try eLocalGet(body, alloc, i_local);
    try eI32Const(body, alloc, 3);
    try eOp(body, alloc, OP.i32_shl);
    try eOp(body, alloc, OP.i32_add);
    try eLocalGet(body, alloc, data_local);
    try eLocalGet(body, alloc, i_local);
    try eI32Const(body, alloc, 3);
    try eOp(body, alloc, OP.i32_shl);
    try eOp(body, alloc, OP.i32_add);
    try eI64Load(body, alloc, 0);
    try eI64Store(body, alloc, 0);
    try eLocalGet(body, alloc, i_local);
    try eI32Const(body, alloc, 1);
    try eOp(body, alloc, OP.i32_add);
    try eLocalSet(body, alloc, i_local);
    try eBr(body, alloc, 0);
    try eEnd(body, alloc); // loop
    try eEnd(body, alloc); // block
    try eLocalGet(body, alloc, hdr_local);
    try eLocalGet(body, alloc, newdata_local);
    try eI32Store(body, alloc, 0);
    try eLocalGet(body, alloc, hdr_local);
    try eLocalGet(body, alloc, newcap_local);
    try eI32Store(body, alloc, 8);
    try eEnd(body, alloc); // if grow
}

fn emitFallbackLists(b: *Builder, alloc: Allocator, refs: *RuntimeRefs) CompileError!void {
    // $listClear(hdr)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI32Const(&body, alloc, 0);
        try eI32Store(&body, alloc, 4);
        refs.list_clear_fn = @intCast(try bAddFunction(b, alloc, "$listClear", &.{vt_i32}, &.{}, &.{}, body.items, "$listClear"));
    }
    // $listLength(hdr) -> f64
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eOp(&body, alloc, OP.f64_convert_i32_s);
        refs.list_length_fn = @intCast(try bAddFunction(b, alloc, "$listLength", &.{vt_i32}, &.{vt_f64}, &.{}, body.items, "$listLength"));
    }
    // $listAdd(hdr, val)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        // locals: 2=len 3=cap 4=data 5=newCap 6=newData 7=i
        try eLocalGet(&body, alloc, 1);
        try eLocalSet(&body, alloc, 8); // val saved (extra local index 8)
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalSet(&body, alloc, 2);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 8);
        try eLocalSet(&body, alloc, 3);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalSet(&body, alloc, 4);
        try emitFallbackGrow(&body, alloc, refs, 0, 2, 3, 4, 5, 6, 7);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalGet(&body, alloc, 2);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalGet(&body, alloc, 8);
        try eI64Store(&body, alloc, 0);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 2);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eI32Store(&body, alloc, 4);
        refs.list_add_fn = @intCast(try bAddFunction(b, alloc, "$listAdd", &.{ vt_i32, vt_i64 }, &.{}, &.{ vt_i32, vt_i32, vt_i32, vt_i32, vt_i32, vt_i32, vt_i64 }, body.items, "$listAdd"));
    }
    // $listItemNum(hdr, idx f64) -> i64
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        // locals 2=len 3=data 4=f 5=i
        try eLocalGet(&body, alloc, 1);
        try eLocalSet(&body, alloc, 4);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalSet(&body, alloc, 2);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalSet(&body, alloc, 3);
        try eLocalGet(&body, alloc, 4);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_ge);
        try eLocalGet(&body, alloc, 4);
        try eLocalGet(&body, alloc, 2);
        try eOp(&body, alloc, OP.f64_convert_i32_s);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_add);
        try eOp(&body, alloc, OP.f64_lt);
        try eOp(&body, alloc, OP.i32_and);
        try eIfT(&body, alloc, vt_i64);
        try eLocalGet(&body, alloc, 3);
        try eLocalGet(&body, alloc, 4);
        try eOp(&body, alloc, OP.f64_floor);
        try eOp(&body, alloc, OP.i32_trunc_f64_s);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eLocalTee(&body, alloc, 5);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eI64Load(&body, alloc, 0);
        try eElse(&body, alloc);
        try eI64Const(&body, alloc, VAL_EMPTY_STR);
        try eEnd(&body, alloc);
        refs.list_item_num_fn = @intCast(try bAddFunction(b, alloc, "$listItemNum", &.{ vt_i32, vt_f64 }, &.{vt_i64}, &.{ vt_i32, vt_i32, vt_f64, vt_i32 }, body.items, "$listItemNum"));
    }
    // $listReplaceNum(hdr, idx, val)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalSet(&body, alloc, 3);
        try eLocalGet(&body, alloc, 1);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_ge);
        try eLocalGet(&body, alloc, 1);
        try eLocalGet(&body, alloc, 3);
        try eOp(&body, alloc, OP.f64_convert_i32_s);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_add);
        try eOp(&body, alloc, OP.f64_lt);
        try eOp(&body, alloc, OP.i32_and);
        try eIf(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_floor);
        try eOp(&body, alloc, OP.i32_trunc_f64_s);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalGet(&body, alloc, 2);
        try eI64Store(&body, alloc, 0);
        try eEnd(&body, alloc);
        refs.list_replace_num_fn = @intCast(try bAddFunction(b, alloc, "$listReplaceNum", &.{ vt_i32, vt_f64, vt_i64 }, &.{}, &.{ vt_i32, vt_f64, vt_i32 }, body.items, "$listReplaceNum"));
    }
    // $listDeleteNum(hdr, idx)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        // locals 2=data 4=f 6=dst 7=src 8=len  (matches TS layout roughly)
        try eLocalGet(&body, alloc, 1);
        try eLocalSet(&body, alloc, 4);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalSet(&body, alloc, 2);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalSet(&body, alloc, 8);
        try eLocalGet(&body, alloc, 4);
        try eOp(&body, alloc, OP.f64_floor);
        try eOp(&body, alloc, OP.i32_trunc_f64_s);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eLocalSet(&body, alloc, 6);
        try eLocalGet(&body, alloc, 4);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_ge);
        try eLocalGet(&body, alloc, 4);
        try eLocalGet(&body, alloc, 8);
        try eOp(&body, alloc, OP.f64_convert_i32_s);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_add);
        try eOp(&body, alloc, OP.f64_lt);
        try eOp(&body, alloc, OP.i32_and);
        try eIf(&body, alloc);
        try eLocalGet(&body, alloc, 6);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalSet(&body, alloc, 7);
        try eBlock(&body, alloc);
        try eLoop(&body, alloc);
        try eLocalGet(&body, alloc, 7);
        try eLocalGet(&body, alloc, 8);
        try eOp(&body, alloc, OP.i32_ge_s);
        try eBrIf(&body, alloc, 1);
        try eLocalGet(&body, alloc, 2);
        try eLocalGet(&body, alloc, 6);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalGet(&body, alloc, 2);
        try eLocalGet(&body, alloc, 7);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eI64Load(&body, alloc, 0);
        try eI64Store(&body, alloc, 0);
        try eLocalGet(&body, alloc, 6);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalTee(&body, alloc, 6);
        try eLocalGet(&body, alloc, 7);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalSet(&body, alloc, 7);
        try eBr(&body, alloc, 0);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eI32Store(&body, alloc, 4);
        try eEnd(&body, alloc);
        refs.list_delete_num_fn = @intCast(try bAddFunction(b, alloc, "$listDeleteNum", &.{ vt_i32, vt_f64 }, &.{}, &.{ vt_i32, vt_i32, vt_f64, vt_i32, vt_i32, vt_i32, vt_i32 }, body.items, "$listDeleteNum"));
    }
    // $listInsertNum(hdr, idx, val)
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 2);
        try eLocalSet(&body, alloc, 9); // val
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalSet(&body, alloc, 3); // len ... shifted indices below use TS-ish layout: 3=len 4=cap 5=data 6=newCap 7=newData 8=i 9=val; f at 10, dst 11, src 12
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 8);
        try eLocalSet(&body, alloc, 4);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalSet(&body, alloc, 5);
        try emitFallbackGrow(&body, alloc, refs, 0, 3, 4, 5, 6, 7, 8);
        try eLocalGet(&body, alloc, 1);
        try eLocalSet(&body, alloc, 10);
        try eLocalGet(&body, alloc, 10);
        try eOp(&body, alloc, OP.f64_floor);
        try eOp(&body, alloc, OP.i32_trunc_f64_s);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eLocalSet(&body, alloc, 11);
        try eLocalGet(&body, alloc, 10);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_ge);
        try eLocalGet(&body, alloc, 10);
        try eLocalGet(&body, alloc, 3);
        try eOp(&body, alloc, OP.f64_convert_i32_s);
        try eF64Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.f64_add);
        try eOp(&body, alloc, OP.f64_lt);
        try eOp(&body, alloc, OP.i32_and);
        try eIf(&body, alloc);
        // shift right from len-1 down to idx
        try eLocalGet(&body, alloc, 3);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eLocalSet(&body, alloc, 12);
        try eBlock(&body, alloc);
        try eLoop(&body, alloc);
        try eLocalGet(&body, alloc, 12);
        try eLocalGet(&body, alloc, 11);
        try eOp(&body, alloc, OP.i32_lt_s);
        try eBrIf(&body, alloc, 1);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalGet(&body, alloc, 12);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalGet(&body, alloc, 12);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eI64Load(&body, alloc, 0);
        try eI64Store(&body, alloc, 0);
        try eLocalGet(&body, alloc, 12);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_sub);
        try eLocalSet(&body, alloc, 12);
        try eBr(&body, alloc, 0);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalGet(&body, alloc, 11);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalGet(&body, alloc, 9);
        try eI64Store(&body, alloc, 0);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eI32Store(&body, alloc, 4);
        try eEnd(&body, alloc);
        refs.list_insert_num_fn = @intCast(try bAddFunction(b, alloc, "$listInsertNum", &.{ vt_i32, vt_f64, vt_i64 }, &.{}, &.{ vt_i32, vt_i32, vt_i32, vt_i32, vt_i32, vt_i32, vt_i64, vt_f64, vt_i32, vt_i32 }, body.items, "$listInsertNum"));
    }
    // $listIndexOf(hdr, needle) -> i32
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        // locals 2=len 3=data 4=i
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 4);
        try eLocalSet(&body, alloc, 2);
        try eLocalGet(&body, alloc, 0);
        try eI32Load(&body, alloc, 0);
        try eLocalSet(&body, alloc, 3);
        try eI32Const(&body, alloc, 0);
        try eLocalSet(&body, alloc, 4);
        try eBlock(&body, alloc);
        try eLoop(&body, alloc);
        try eLocalGet(&body, alloc, 4);
        try eLocalGet(&body, alloc, 2);
        try eOp(&body, alloc, OP.i32_ge_s);
        try eBrIf(&body, alloc, 1);
        try eLocalGet(&body, alloc, 3);
        try eLocalGet(&body, alloc, 4);
        try eI32Const(&body, alloc, 3);
        try eOp(&body, alloc, OP.i32_shl);
        try eOp(&body, alloc, OP.i32_add);
        try eI64Load(&body, alloc, 0);
        try eLocalGet(&body, alloc, 1);
        try eOp(&body, alloc, OP.i64_eq);
        try eIf(&body, alloc);
        try eLocalGet(&body, alloc, 4);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eReturn(&body, alloc);
        try eEnd(&body, alloc);
        try eLocalGet(&body, alloc, 4);
        try eI32Const(&body, alloc, 1);
        try eOp(&body, alloc, OP.i32_add);
        try eLocalSet(&body, alloc, 4);
        try eBr(&body, alloc, 0);
        try eEnd(&body, alloc);
        try eEnd(&body, alloc);
        try eI32Const(&body, alloc, 0);
        refs.list_index_of_fn = @intCast(try bAddFunction(b, alloc, "$listIndexOf", &.{ vt_i32, vt_i64 }, &.{vt_i32}, &.{ vt_i32, vt_i32, vt_i32 }, body.items, "$listIndexOf"));
    }
    // $listContains(hdr, needle) -> i32
    {
        var body = ArrayList(u8).empty;
        defer body.deinit(alloc);
        try eLocalGet(&body, alloc, 0);
        try eLocalGet(&body, alloc, 1);
        try eCall(&body, alloc, @intCast(refs.list_index_of_fn));
        try eI32Const(&body, alloc, 0);
        try eOp(&body, alloc, OP.i32_ne);
        refs.list_contains_fn = @intCast(try bAddFunction(b, alloc, "$listContains", &.{ vt_i32, vt_i64 }, &.{vt_i32}, &.{}, body.items, "$listContains"));
    }
}

// ----- xyo-mir -> mir_lower integration (best-effort, direct fallback) -----

const MirVarRefT = if (@hasDecl(mir_lower, "MirMemoryVarRef")) mir_lower.MirMemoryVarRef else struct { slot: u32 = 0, is_stage: bool = false };
const MirModuleT = if (@hasDecl(xyo_mir, "Module")) xyo_mir.Module else struct {};
const MirListRefT = if (@hasDecl(mir_lower, "MirMemoryListRef")) mir_lower.MirMemoryListRef else struct { slot: u32 = 0, numeric_only: bool = false };

const MirResolveState = struct { ctx: *CompileCtx };

/// Single-threaded compile assumption for the fn-pointer resolvers
/// (mir_lower contexts carry plain function pointers, like the TS closures).
var g_mir_resolve_state: ?*MirResolveState = null;

fn makeVarRef(comptime RefT: type, slot: u32, is_stage: bool) RefT {
    var r: RefT = std.mem.zeroes(RefT);
    assignIntField(&r, &.{"slot"}, slot);
    assignBoolField(&r, &.{ "isStage", "is_stage" }, is_stage);
    return r;
}

fn makeListRef(comptime RefT: type, slot: u32, numeric_only: bool) RefT {
    var r: RefT = std.mem.zeroes(RefT);
    assignIntField(&r, &.{"slot"}, slot);
    assignBoolField(&r, &.{ "numericOnly", "numeric_only" }, numeric_only);
    return r;
}

fn mirResolveVarWithState(ctx: *CompileCtx, scratch_id: []const u8, name: []const u8) ?MirVarRefT {
    const stage = &ctx.project.targets[ctx.stage_index];
    if (stage.variableByKey(scratch_id) != null) {
        const key = varLayoutKey(ctx.alloc, ctx.stage_index, scratch_id) catch return null;
        if (ctx.memory_var_by_key.get(key)) |layout| {
            return makeVarRef(MirVarRefT, @intCast(layout.slot), true);
        }
    }
    for (stage.variables) |v| {
        if (std.mem.eql(u8, v.name, name)) {
            const key = varLayoutKey(ctx.alloc, ctx.stage_index, v.key) catch return null;
            if (ctx.memory_var_by_key.get(key)) |layout| {
                return makeVarRef(MirVarRefT, @intCast(layout.slot), true);
            }
        }
    }
    return null;
}

fn mirResolveListWithState(ctx: *CompileCtx, scratch_id: []const u8, name: []const u8) ?MirListRefT {
    const stage = &ctx.project.targets[ctx.stage_index];
    const findLayout = struct {
        fn f(c: *CompileCtx, s: *const Sb3Target, key_in: []const u8) ?*const MemoryListLayout {
            _ = s;
            const k = varLayoutKey(c.alloc, c.stage_index, key_in) catch return null;
            return c.memory_list_by_key.get(k);
        }
    };
    if (stage.listByKey(scratch_id) != null) {
        if (findLayout.f(ctx, stage, scratch_id)) |layout| {
            const key = varLayoutKey(ctx.alloc, layout.target_index, layout.key) catch return null;
            return makeListRef(MirListRefT, @intCast(layout.slot), ctx.project_numeric_only_lists.contains(key));
        }
    }
    for (stage.lists) |l| {
        if (std.mem.eql(u8, l.name, name)) {
            if (findLayout.f(ctx, stage, l.key)) |layout| {
                const key = varLayoutKey(ctx.alloc, layout.target_index, layout.key) catch return null;
                return makeListRef(MirListRefT, @intCast(layout.slot), ctx.project_numeric_only_lists.contains(key));
            }
        }
    }
    return null;
}

fn mirResolveVar(scratch_id: []const u8, name: []const u8) ?MirVarRefT {
    const state = g_mir_resolve_state orelse return null;
    return mirResolveVarWithState(state.ctx, scratch_id, name);
}

fn mirResolveList(scratch_id: []const u8, name: []const u8) ?MirListRefT {
    const state = g_mir_resolve_state orelse return null;
    return mirResolveListWithState(state.ctx, scratch_id, name);
}

fn mirResolveVarCtx(ctx_ptr: *anyopaque, scratch_id: []const u8, name: []const u8) ?MirVarRefT {
    const state: *MirResolveState = @ptrCast(@alignCast(ctx_ptr));
    return mirResolveVarWithState(state.ctx, scratch_id, name);
}

fn mirResolveListCtx(ctx_ptr: *anyopaque, scratch_id: []const u8, name: []const u8) ?MirListRefT {
    const state: *MirResolveState = @ptrCast(@alignCast(ctx_ptr));
    return mirResolveListWithState(state.ctx, scratch_id, name);
}

fn makeMirBinding(comptime BT: type, scratch_id: []const u8, name: []const u8, ref_any: anytype) BT {
    var b: BT = undefined;
    inline for (@typeInfo(BT).@"struct".fields) |f| {
        if (comptime std.mem.eql(u8, f.name, "scratch_id") or std.mem.eql(u8, f.name, "scratchId") or std.mem.eql(u8, f.name, "scratchID")) {
            @field(b, f.name) = scratch_id;
        } else if (comptime std.mem.eql(u8, f.name, "name")) {
            @field(b, f.name) = name;
        } else if (comptime std.mem.eql(u8, f.name, "ref")) {
            @field(b, f.name) = ref_any;
        }
    }
    return b;
}

const MirLowered = struct {
    locals: []const ValType,
    body: []const u8,
};

fn convertMirLocals(alloc: Allocator, locals_any: anytype) ![]const ValType {
    var out = try alloc.alloc(ValType, locals_any.len);
    for (locals_any, 0..) |item, i| {
        out[i] = switch (@typeInfo(@TypeOf(item))) {
            .@"enum" => @intFromEnum(item),
            .int => @intCast(item),
            else => @intCast(item),
        };
    }
    return out;
}

fn extractMirResult(alloc: Allocator, result: anytype) ?MirLowered {
    const RT = @TypeOf(result);
    if (@typeInfo(RT) == .optional) {
        const inner = result orelse return null;
        return extractMirResult(alloc, inner);
    }
    if (!@hasField(RT, "locals") or !@hasField(RT, "body")) {
        if (@hasField(RT, "locals") and @hasField(RT, "body")) unreachable;
        return null;
    }
    const locals = convertMirLocals(alloc, result.locals) catch return null;
    return .{ .locals = locals, .body = result.body };
}

fn obtainMirJson(alloc: Allocator, options: CompileOptions, sb3_bytes: ?[]const u8) ?[]const u8 {
    if (options.mir_module_json) |j| return j;
    if (!options.use_mir) return null;
    const bytes = sb3_bytes orelse {
        if (options.mir_module_value) |v| {
            return std.json.Stringify.valueAlloc(alloc, v, .{}) catch return null;
        }
        return null;
    };
    if (options.mir_optimizer) |opt| {
        return opt(alloc, bytes) catch return null;
    }
    if (comptime @hasDecl(xyo_mir, "optimizeSb3Json")) {
        return xyo_mir.optimizeSb3Json(alloc, bytes) catch return null;
    }
    if (comptime @hasDecl(xyo_mir, "lowerSb3")) {
        return xyo_mir.lowerSb3(alloc, bytes, .json, true) catch return null;
    }
    return null;
}

fn obtainMirModule(alloc: Allocator, options: CompileOptions, sb3_bytes: ?[]const u8) ?MirModuleT {
    if (comptime !@hasDecl(xyo_mir, "sb3_parser")) return null;
    if (comptime !@hasDecl(xyo_mir, "lower_sb3")) return null;
    const bytes = sb3_bytes orelse return null;
    const project = xyo_mir.sb3_parser.parseSb3Bytes(alloc, bytes, "project", null) catch return null;
    var module = xyo_mir.lower_sb3.lowerProject(alloc, &project) catch return null;
    if (options.use_mir) {
        if (comptime @hasDecl(xyo_mir, "opt")) {
            _ = xyo_mir.opt.optimizeModule(alloc, &module) catch {};
        }
    }
    return module;
}

/// Shared MIR adapter. `for_script` selects top-level script lowering
/// (`mir_lower.tryLowerScript`) instead of warp-procedure lowering
/// (`mir_lower.tryLowerMirDirectProcedure`); both fall back cleanly to
/// the direct/frame emitters on any mismatch (`null`).
fn tryMirLowerImpl(alloc: Allocator, ctx: *CompileCtx, script: *const CompiledScript, mir_json: ?[]const u8, mir_value: ?JsonValue, mir_module: ?*MirModuleT, for_script: bool) ?MirLowered {
    if (comptime !@hasDecl(mir_lower, "tryLowerMirDirectProcedure")) return null;
    if (comptime !@hasDecl(mir_lower, "MirLowerContext")) return null;
    const CtxT = mir_lower.MirLowerContext;
    if (script.args.len != 0) return null;
    if (!for_script and script.proc_code == null) return null;
    const proc_code = script.proc_code orelse "";

    var mctx: CtxT = undefined;
    // Field-wise initialization: `std.mem.zeroes` cannot zero structs with
    // non-nullable fn-pointer fields (the TS-shaped MirLowerContext).
    inline for (@typeInfo(CtxT).@"struct".fields) |f| {
        switch (@typeInfo(f.type)) {
            .int => @field(mctx, f.name) = 0,
            .float => @field(mctx, f.name) = 0,
            .bool => @field(mctx, f.name) = false,
            .optional => @field(mctx, f.name) = null,
            .pointer => |ptr| {
                if (ptr.size == .slice and ptr.child == u8) {
                    @field(mctx, f.name) = "";
                } else if (@TypeOf(&mirResolveVar) == f.type) {
                    @field(mctx, f.name) = &mirResolveVar;
                } else if (@TypeOf(&mirResolveList) == f.type) {
                    @field(mctx, f.name) = &mirResolveList;
                }
            },
            .@"enum" => @field(mctx, f.name) = @enumFromInt(0),
            else => {},
        }
    }
    assignIntField(&mctx, &.{ "targetIndex", "target_index" }, script.target_index);
    if (comptime @hasField(CtxT, "proccode")) {
        mctx.proccode = proc_code;
    } else if (comptime @hasField(CtxT, "procCode")) {
        mctx.procCode = proc_code;
    } else if (comptime @hasField(CtxT, "proccode_str")) {
        mctx.proccode_str = proc_code;
    }
    // Top-level scripts are lowered frameless (run-to-completion, like
    // warp procedures); eligibility (yield-free, bounded) is checked by
    // the caller before `tryMirLowerScript` is attempted.
    assignBoolField(&mctx, &.{ "isWarp", "is_warp" }, if (for_script) true else script.warp);
    assignIntField(&mctx, &.{ "argCount", "arg_count" }, script.args.len);
    assignIntField(&mctx, &.{ "stageVarBase", "stage_var_base" }, ctx.memory_layout.stage_var_base);
    assignIntField(&mctx, &.{ "listHeaderBase", "list_header_base" }, ctx.memory_layout.list_header_base);
    assignIntField(&mctx, &.{ "warpTickImportIdx", "warp_tick_import_idx" }, impIdx("warpTick"));
    // Restore the MIR watchdog (field-wise init above zeroes ints):
    // mir_lower skips it for loops whose proven total trip bound is at
    // or below the interval, so only large/unbounded loops tick (P8).
    assignIntField(&mctx, &.{ "watchdogInterval", "watchdog_interval" }, 65535);
    if (ctx.core.list_add_fn >= 0) assignIntField(&mctx, &.{ "listAddFuncIdx", "list_add_func_idx" }, @intCast(ctx.core.list_add_fn));
    if (ctx.core.val_to_number >= 0) assignIntField(&mctx, &.{ "valToNumberFuncIdx", "val_to_number_func_idx" }, @intCast(ctx.core.val_to_number));
    if (ctx.core.num_canonical >= 0) assignIntField(&mctx, &.{ "numCanonicalFuncIdx", "num_canonical_func_idx" }, @intCast(ctx.core.num_canonical));

    // Resolver fields: only assign when the sibling's fn-pointer type matches
    // the TS-shaped trampolines exactly; otherwise bail to direct mode.
    if (comptime @hasField(CtxT, "resolveVar") or @hasField(CtxT, "resolve_var")) {
        const FT = if (@hasField(CtxT, "resolveVar")) @TypeOf(mctx.resolveVar) else @TypeOf(mctx.resolve_var);
        if (comptime FT != @TypeOf(&mirResolveVar)) return null;
        if (@hasField(CtxT, "resolveVar")) {
            mctx.resolveVar = &mirResolveVar;
        } else {
            mctx.resolve_var = &mirResolveVar;
        }
    }
    if (comptime @hasField(CtxT, "resolveList") or @hasField(CtxT, "resolve_list")) {
        const FT = if (@hasField(CtxT, "resolveList")) @TypeOf(mctx.resolveList) else @TypeOf(mctx.resolve_list);
        if (comptime FT != @TypeOf(&mirResolveList)) return null;
        if (@hasField(CtxT, "resolveList")) {
            mctx.resolveList = &mirResolveList;
        } else {
            mctx.resolve_list = &mirResolveList;
        }
    }

    const MirFnT = @TypeOf(mir_lower.tryLowerMirDirectProcedure);
    if (fnParamCount(MirFnT) < 2) return null;
    const Arg0 = fnParamType(MirFnT, 0);
    const CtxArg = fnParamType(MirFnT, 1);
    const ctx_by_value = comptime CtxArg == CtxT;
    const ctx_by_ptr = comptime CtxArg == *const CtxT;
    const ctx2_by_ptr = comptime fnParamCount(MirFnT) >= 3 and fnParamType(MirFnT, 2) == *const CtxT;
    if (comptime !ctx_by_value and !ctx_by_ptr and !ctx2_by_ptr) return null;

    // Bindings-based resolution (real mir_lower shape): stage vars/lists.
    const state_ptr = alloc.create(MirResolveState) catch return null;
    state_ptr.* = .{ .ctx = ctx };
    if (comptime @hasField(CtxT, "varBindings") and @hasDecl(mir_lower, "VarBinding")) {
        const VB = mir_lower.VarBinding;
        var count: usize = 0;
        for (ctx.memory_layout.vars) |v| {
            if (v.is_stage) count += 1;
        }
        const bindings = alloc.alloc(VB, count) catch return null;
        var bi: usize = 0;
        for (ctx.memory_layout.vars) |v| {
            if (!v.is_stage) continue;
            bindings[bi] = makeMirBinding(VB, v.key, v.name, makeVarRef(MirVarRefT, @intCast(v.slot), true));
            bi += 1;
        }
        mctx.varBindings = bindings;
    }
    if (comptime @hasField(CtxT, "listBindings") and @hasDecl(mir_lower, "ListBinding")) {
        const LB = mir_lower.ListBinding;
        var count: usize = 0;
        for (ctx.memory_layout.lists) |l| {
            if (l.is_stage) count += 1;
        }
        const bindings = alloc.alloc(LB, count) catch return null;
        var bi: usize = 0;
        for (ctx.memory_layout.lists) |l| {
            if (!l.is_stage) continue;
            const key = varLayoutKey(alloc, l.target_index, l.key) catch return null;
            const numeric_only = ctx.project_numeric_only_lists.contains(key);
            bindings[bi] = makeMirBinding(LB, l.key, l.name, makeListRef(MirListRefT, @intCast(l.slot), numeric_only));
            bi += 1;
        }
        mctx.listBindings = bindings;
    }
    if (comptime @hasField(CtxT, "resolveVarFn") and @hasField(CtxT, "resolveVarCtx")) {
        const FT = @TypeOf(mctx.resolveVarFn);
        const inner = if (@typeInfo(FT) == .optional) @typeInfo(FT).optional.child else FT;
        if (comptime inner == @TypeOf(&mirResolveVarCtx)) {
            mctx.resolveVarFn = &mirResolveVarCtx;
            mctx.resolveVarCtx = state_ptr;
        }
    }
    if (comptime @hasField(CtxT, "resolveListFn") and @hasField(CtxT, "resolveListCtx")) {
        const FT = @TypeOf(mctx.resolveListFn);
        const inner = if (@typeInfo(FT) == .optional) @typeInfo(FT).optional.child else FT;
        if (comptime inner == @TypeOf(&mirResolveListCtx)) {
            mctx.resolveListFn = &mirResolveListCtx;
            mctx.resolveListCtx = state_ptr;
        }
    }

    var state = MirResolveState{ .ctx = ctx };
    _ = &state;
    g_mir_resolve_state = state_ptr;
    defer g_mir_resolve_state = null;

    // Top-level script path: `mir_lower.tryLowerScript(allocator,
    // *const mir.Target, *const mir.Script, *const MirLowerContext)`.
    // SB3-derived MIR scripts carry `warp = false` (warp is a procedure
    // attribute); the caller has already proven this script yield-free
    // and bounded on the SB3 side, so frameless warp-style lowering is
    // semantics-preserving here. The MIR script is matched by its
    // source block id (the hat block); anything else falls back.
    if (for_script) {
        if (comptime !@hasDecl(mir_lower, "tryLowerScript")) return null;
        const module_ptr = mir_module orelse return null;
        if (script.target_index >= module_ptr.targets.len) return null;
        const mtarget = &module_ptr.targets[script.target_index];
        for (mtarget.scripts) |*ms| {
            const src = ms.source orelse continue;
            if (!std.mem.eql(u8, src.block_id, script.block_id)) continue;
            if (ms.may_yield) return null;
            var copy = ms.*;
            copy.warp = true;
            const result = mir_lower.tryLowerScript(alloc, mtarget, &copy, &mctx) catch return null;
            return extractMirResult(alloc, result);
        }
        return null;
    }

    // Real mir_lower shape: (allocator, *const mir.Module, *const MirLowerContext).
    if (comptime fnParamCount(MirFnT) >= 3 and Arg0 == Allocator and fnParamType(MirFnT, 2) == *const CtxT) {
        const module_ptr = mir_module orelse return null;
        const result = mir_lower.tryLowerMirDirectProcedure(alloc, module_ptr, &mctx) catch return null;
        return extractMirResult(alloc, result);
    }

    if (comptime @hasDecl(mir_lower, "MirModule") and Arg0 == mir_lower.MirModule) {
        const json_bytes = mir_json orelse return null;
        const module = std.json.parseFromSliceLeaky(mir_lower.MirModule, alloc, json_bytes, .{ .ignore_unknown_fields = true }) catch return null;
        const result = mir_lower.tryLowerMirDirectProcedure(module, mctx);
        return extractMirResult(alloc, result);
    }
    if (comptime Arg0 == JsonValue) {
        const value = mir_value orelse blk: {
            const json_bytes = mir_json orelse return null;
            break :blk std.json.parseFromSliceLeaky(JsonValue, alloc, json_bytes, .{}) catch return null;
        };
        const result = mir_lower.tryLowerMirDirectProcedure(value, mctx);
        return extractMirResult(alloc, result);
    }
    if (comptime Arg0 == []const u8) {
        const json_bytes = mir_json orelse return null;
        const result = mir_lower.tryLowerMirDirectProcedure(json_bytes, mctx);
        return extractMirResult(alloc, result);
    }
    return null;
}

fn tryMirLowerDirect(alloc: Allocator, ctx: *CompileCtx, script: *const CompiledScript, mir_json: ?[]const u8, mir_value: ?JsonValue, mir_module: ?*MirModuleT) ?MirLowered {
    return tryMirLowerImpl(alloc, ctx, script, mir_json, mir_value, mir_module, false);
}

fn tryMirLowerScript(alloc: Allocator, ctx: *CompileCtx, script: *const CompiledScript, mir_module: ?*MirModuleT) ?MirLowered {
    return tryMirLowerImpl(alloc, ctx, script, null, null, mir_module, true);
}

/// SB3-side eligibility for frameless MIR lowering of a top-level
/// script: the direct-eligibility walk must accept the body (no waits,
/// glides, broadcast-and-wait, ask, sound-until-done, clone deletes or
/// `forever`) and contain no unbounded loop (`repeat_until`/`while`).
/// Procedure calls are left to `mir_lower` (unsupported shapes return
/// null and fall back to the frame emitter).
fn scriptMirEligible(alloc: Allocator, ctx: *CompileCtx, script: *const CompiledScript) bool {
    const target = &ctx.project.targets[script.target_index];
    const hat = target.blockById(script.block_id) orelse return false;
    if (hat.next == null) return false;
    var walk = EligWalk{ .callees = std.AutoHashMap(usize, void).init(alloc) };
    var visited = StringHashMap(void).init(alloc);
    eligWalkChain(alloc, ctx, target, script, hat.next, &walk, &visited) catch return false;
    return walk.ok and !walk.has_unbounded;
}

// ----- direct eligibility + project-wide numeric analyses -----

const DirectAnalysis = struct {
    candidate: std.AutoHashMap(usize, void),
    has_loop: std.AutoHashMap(usize, bool),
    is_recursive: std.AutoHashMap(usize, bool),
    func_idx: std.AutoHashMap(usize, u32),
    order: []const usize,
};

const EligWalk = struct {
    ok: bool = true,
    has_loop: bool = false,
    has_unbounded: bool = false,
    reads_input: bool = false,
    callees: std.AutoHashMap(usize, void),
};

fn isDirectForbidden(op: []const u8) bool {
    const forbidden = [_][]const u8{
        "control_wait",         "control_wait_until",  "control_delete_this_clone",
        "motion_glidesecstoxy", "motion_glideto",      "event_broadcastandwait",
        "sensing_askandwait",   "sound_playuntildone", "sound_playuntil",
    };
    for (forbidden) |f| {
        if (std.mem.eql(u8, op, f)) return true;
    }
    return false;
}

fn eligWalkChain(alloc: Allocator, ctx: *CompileCtx, target: *const Sb3Target, script: *const CompiledScript, start_id: ?[]const u8, walk: *EligWalk, visited: *StringHashMap(void)) CompileError!void {
    var cur = start_id;
    while (cur) |id| {
        if (!walk.ok) return;
        if (visited.contains(id)) break;
        try visited.put(id, {});
        const b = target.blockById(id) orelse break;
        if (isDirectForbidden(b.opcode)) {
            walk.ok = false;
            return;
        }
        if (std.mem.eql(u8, b.opcode, "control_stop")) {
            const opt_v = b.fields.get("STOP_OPTION");
            const opt_s: []const u8 = blk: {
                if (opt_v) |f| {
                    if (f.len > 0) break :blk try jsonScalarToString(alloc, f[0]);
                }
                break :blk "all";
            };
            var buf: [48]u8 = undefined;
            const opt = lowerAsciiInto(opt_s, &buf);
            if (!std.mem.eql(u8, opt, "this script")) {
                walk.ok = false;
                return;
            }
        }
        if (std.mem.eql(u8, b.opcode, "sensing_mousedown") or std.mem.eql(u8, b.opcode, "sensing_keypressed")) {
            walk.reads_input = true;
        }
        if (std.mem.eql(u8, b.opcode, "control_repeat") or std.mem.eql(u8, b.opcode, "control_for_each") or std.mem.eql(u8, b.opcode, "control_for")) {
            walk.has_loop = true;
        }
        if (std.mem.eql(u8, b.opcode, "control_repeat_until") or std.mem.eql(u8, b.opcode, "control_while")) {
            walk.has_loop = true;
            walk.has_unbounded = true;
        }
        if (std.mem.eql(u8, b.opcode, "control_forever")) {
            walk.ok = false;
            return;
        }
        if (std.mem.eql(u8, b.opcode, "procedures_call")) {
            const code_v = (if (b.mutation) |m| jsonGet(m, "proccode") else null) orelse fbStr("");
            const code = switch (code_v) {
                .string => |s| s,
                else => try jsonScalarToString(alloc, code_v),
            };
            const callee = ctx.resolveProcedure(script.target_index, code) orelse {
                walk.ok = false;
                return;
            };
            try walk.callees.put(callee, {});
        }
        var input_it = b.inputs.iterator();
        while (input_it.next()) |kv| {
            for (kv.value_ptr.*) |item| {
                if (item == .string and target.blockById(item.string) != null) {
                    try eligWalkChain(alloc, ctx, target, script, item.string, walk, visited);
                    if (!walk.ok) return;
                }
            }
        }
        cur = b.next;
    }
}

fn analyzeDirectEligibility(alloc: Allocator, ctx: *CompileCtx, scripts: []const CompiledScript, has_mir: bool) CompileError!DirectAnalysis {
    _ = has_mir; // P1: MIR availability no longer raises/lowers a trip cliff.
    var candidate = std.AutoHashMap(usize, void).init(alloc);
    var has_loop_map = std.AutoHashMap(usize, bool).init(alloc);
    var proc_callees = std.AutoHashMap(usize, std.AutoHashMap(usize, void)).init(alloc);
    var unbounded = std.AutoHashMap(usize, void).init(alloc);
    var reads_input_map = std.AutoHashMap(usize, bool).init(alloc);

    // procs with non-numeric string-literal call arguments stay frame-based
    var non_numeric_call_arg = std.AutoHashMap(usize, void).init(alloc);
    for (ctx.project.targets, 0..) |*target, ti| {
        for (target.blocks) |block| {
            if (!std.mem.eql(u8, block.opcode, "procedures_call")) continue;
            const code_v = (if (block.mutation) |m| jsonGet(m, "proccode") else null) orelse fbStr("");
            const code = switch (code_v) {
                .string => |s| s,
                else => try jsonScalarToString(alloc, code_v),
            };
            const callee = ctx.resolveProcedure(ti, code) orelse continue;
            var input_it = block.inputs.iterator();
            while (input_it.next()) |kv| {
                for (kv.value_ptr.*[0..@min(kv.value_ptr.len, 2)]) |item| {
                    _ = item;
                }
                if (kv.value_ptr.len >= 2 and kv.value_ptr.*[1] == .array and kv.value_ptr.*[1].array.items.len >= 2) {
                    const payload = kv.value_ptr.*[1].array.items;
                    const ptype = jsonAsF64(payload[0]) orelse 0;
                    if (ptype == 10) {
                        const lit = payload[1];
                        if (lit == .string and lit.string.len > 0) {
                            const parsed = jsStringToNumber(lit.string);
                            const roundtrip = try std.fmt.allocPrint(alloc, "{d}", .{parsed});
                            if (!std.mem.eql(u8, roundtrip, lit.string)) {
                                try non_numeric_call_arg.put(callee, {});
                            }
                        }
                    }
                }
            }
        }
    }

    for (scripts) |*script| {
        if (!script.is_procedure) continue;
        if (non_numeric_call_arg.contains(script.index)) continue;
        const target = &ctx.project.targets[script.target_index];
        const hat = target.blockById(script.block_id) orelse continue;
        var walk = EligWalk{ .callees = std.AutoHashMap(usize, void).init(alloc) };
        var visited = StringHashMap(void).init(alloc);
        try eligWalkChain(alloc, ctx, target, script, hat.next, &walk, &visited);
        if (!walk.ok) continue;
        // P1: no static nested-repeat-product cliff. Hot warp procedures
        // with huge static trip products are exactly the ones that must
        // reach the direct/MIR emitters; trip counts are runtime values
        // in the emitted loop counters / MIR bounds, not compile-time
        // eligibility criteria.
        try candidate.put(script.index, {});
        try has_loop_map.put(script.index, walk.has_loop);
        try proc_callees.put(script.index, walk.callees);
        if (walk.has_unbounded) try unbounded.put(script.index, {});
        try reads_input_map.put(script.index, walk.reads_input);
    }

    // fixed-point prune: callees must be eligible; propagate has_loop
    var changed = true;
    while (changed) {
        changed = false;
        var cand_it = candidate.keyIterator();
        var to_remove = ArrayList(usize).empty;
        defer to_remove.deinit(alloc);
        while (cand_it.next()) |idx_ptr| {
            const idx = idx_ptr.*;
            const callees = proc_callees.get(idx) orelse continue;
            var callee_it = callees.keyIterator();
            while (callee_it.next()) |c_ptr| {
                const c = c_ptr.*;
                if (!candidate.contains(c)) {
                    try to_remove.append(alloc, idx);
                    changed = true;
                    break;
                }
                if (has_loop_map.get(c) orelse false) {
                    try has_loop_map.put(idx, true);
                }
            }
        }
        for (to_remove.items) |idx| {
            _ = candidate.remove(idx);
        }
        to_remove.clearRetainingCapacity();
    }

    // non-warp unbounded loops that (transitively) poll input stay frame-based
    const readsTransitive = struct {
        fn f(alloc2: Allocator, callees_map: *std.AutoHashMap(usize, std.AutoHashMap(usize, void)), reads_map: *std.AutoHashMap(usize, bool), idx: usize, seen: *std.AutoHashMap(usize, void)) CompileError!bool {
            if (seen.contains(idx)) return false;
            try seen.put(idx, {});
            if (reads_map.get(idx) orelse false) return true;
            const callees = callees_map.get(idx) orelse return false;
            var it = callees.keyIterator();
            while (it.next()) |c| {
                if (try f(alloc2, callees_map, reads_map, c.*, seen)) return true;
            }
            return false;
        }
    };
    {
        var cand_it = candidate.keyIterator();
        var to_remove = ArrayList(usize).empty;
        defer to_remove.deinit(alloc);
        while (cand_it.next()) |idx_ptr| {
            const idx = idx_ptr.*;
            if (!unbounded.contains(idx)) continue;
            if (scripts[idx].warp) continue;
            var seen = std.AutoHashMap(usize, void).init(alloc);
            if (try readsTransitive.f(alloc, &proc_callees, &reads_input_map, idx, &seen)) {
                try to_remove.append(alloc, idx);
            }
        }
        for (to_remove.items) |idx| {
            _ = candidate.remove(idx);
            _ = unbounded.remove(idx);
        }
    }

    // recursion detection
    var is_recursive = std.AutoHashMap(usize, bool).init(alloc);
    {
        var cand_it = candidate.keyIterator();
        while (cand_it.next()) |idx_ptr| {
            const idx = idx_ptr.*;
            var stack = ArrayList(usize).empty;
            defer stack.deinit(alloc);
            if (proc_callees.get(idx)) |callees| {
                var it = callees.keyIterator();
                while (it.next()) |c| try stack.append(alloc, c.*);
            }
            var seen = std.AutoHashMap(usize, void).init(alloc);
            var rec = false;
            while (stack.pop()) |cur| {
                if (cur == idx) {
                    rec = true;
                    break;
                }
                if (seen.contains(cur)) continue;
                try seen.put(cur, {});
                if (proc_callees.get(cur)) |nexts| {
                    var it = nexts.keyIterator();
                    while (it.next()) |nx| {
                        if (nx.* == idx) {
                            rec = true;
                            break;
                        }
                        if (!seen.contains(nx.*)) try stack.append(alloc, nx.*);
                    }
                }
                if (rec) break;
            }
            try is_recursive.put(idx, rec);
        }
    }

    return .{
        .candidate = candidate,
        .has_loop = has_loop_map,
        .is_recursive = is_recursive,
        .func_idx = std.AutoHashMap(usize, u32).init(alloc),
        .order = &.{},
    };
}

fn isNonNumericLiteralVal(v: JsonValue) bool {
    return switch (v) {
        .float, .integer => false,
        .bool => true,
        .string => |s| blk: {
            const t = std.mem.trim(u8, s, " \t\n\r\x0b\x0c");
            break :blk t.len == 0 or std.math.isNan(jsStringToNumber(t));
        },
        else => false,
    };
}

fn computeProjectNonNumericVars(alloc: Allocator, project: *const Sb3Project, memory_vars: []const MemoryVarLayout, var_by_key: *const StringHashMap(*const MemoryVarLayout), stage_index: usize) CompileError!StringHashMap(void) {
    var set = StringHashMap(void).init(alloc);
    const mark = struct {
        fn f(alloc2: Allocator, s: *StringHashMap(void), layout: *const MemoryVarLayout) CompileError!void {
            const key = try std.fmt.allocPrint(alloc2, "{d}:{d}:{s}", .{ layout.target_index, @intFromBool(layout.is_stage), layout.key });
            try s.put(key, {});
        }
    };
    for (memory_vars) |*layout| {
        if (isNonNumericLiteralVal(layout.initial)) try mark.f(alloc, &set, layout);
    }
    for (project.targets, 0..) |*target, ti| {
        for (target.blocks) |block| {
            if (!std.mem.eql(u8, block.opcode, "data_setvariableto")) continue;
            const vf = block.fields.get("VARIABLE") orelse continue;
            const token: JsonValue = if (vf.len >= 2) vf[1] else if (vf.len >= 1) vf[0] else fbStr("");
            const token_text = try jsonScalarToString(alloc, token);
            const key1 = try varLayoutKey(alloc, ti, token_text);
            const key2 = try varLayoutKey(alloc, stage_index, token_text);
            const layout = var_by_key.get(key1) orelse var_by_key.get(key2) orelse continue;
            const val_inp = block.inputs.get("VALUE") orelse continue;
            if (val_inp.len < 2) continue;
            const first = val_inp[1];
            if (first == .array and first.array.items.len >= 2) {
                const ptype = jsonAsF64(first.array.items[0]) orelse 0;
                if (ptype >= 4 and ptype <= 10 and isNonNumericLiteralVal(first.array.items[1])) {
                    try mark.f(alloc, &set, layout);
                }
            } else if (first == .string) {
                if (target.blockById(first.string)) |vb| {
                    if (std.mem.eql(u8, vb.opcode, "operator_join") or std.mem.eql(u8, vb.opcode, "operator_letter_of") or std.mem.eql(u8, vb.opcode, "sensing_answer") or std.mem.eql(u8, vb.opcode, "sensing_username")) {
                        try mark.f(alloc, &set, layout);
                    }
                }
            }
        }
    }
    return set;
}

const NumericOnlyAnalysis = struct {
    lists: StringHashMap(void),
    vars: StringHashMap(void),
};

/// Canonical numeric literal: a finite JSON number, or a string `s` with
/// `String(Number(s)) === s` (JS formatting approximated by Zig `{d}`).
/// Non-canonical numeric strings ("01", "1.0") are rejected so that
/// storing them as numeric bits cannot change their observable form.
fn isCanonicalNumericLiteral(v: JsonValue) bool {
    return switch (v) {
        .integer => true,
        .float => |f| std.math.isFinite(f),
        .string => |s| blk: {
            if (s.len == 0) break :blk false;
            const n = numericLiteralValue(v) orelse break :blk false;
            if (!std.math.isFinite(n)) break :blk false;
            var buf: [64]u8 = undefined;
            const formatted = std.fmt.bufPrint(&buf, "{d}", .{n}) catch break :blk false;
            break :blk std.mem.eql(u8, formatted, s);
        },
        else => false,
    };
}

fn fieldTokenText(alloc: Allocator, block: *const Sb3Block, name: []const u8) Allocator.Error![]const u8 {
    const fld = block.fields.get(name) orelse return "";
    const token: JsonValue = if (fld.len >= 2) fld[1] else if (fld.len >= 1) fld[0] else return "";
    return try jsonScalarToString(alloc, token);
}

fn blockLiteralValue(block: *const Sb3Block) JsonValue {
    if (block.fields.get("TEXT")) |f| {
        if (f.len > 0) return f[0];
    }
    if (block.fields.get("VALUE")) |f| {
        if (f.len > 0) return f[0];
    }
    if (block.fields.get("COLOUR")) |f| {
        if (f.len > 0) return f[0];
    }
    if (block.fields.get("COLOR")) |f| {
        if (f.len > 0) return f[0];
    }
    var it = block.fields.iterator();
    while (it.next()) |kv| {
        if (kv.value_ptr.len > 0) return kv.value_ptr.*[0];
    }
    return .{ .string = "" };
}

/// List resolution mirroring `fastListForToken` (own target by key, then
/// stage by key, then name on either target).
fn resolveListLayoutKey(alloc: Allocator, project: *const Sb3Project, stage_index: usize, ti: usize, text: []const u8) !?[]u8 {
    if (text.len == 0) return null;
    const target = &project.targets[ti];
    if (target.listByKey(text) != null) return try varLayoutKey(alloc, ti, text);
    const stage = &project.targets[stage_index];
    if (stage.listByKey(text) != null) return try varLayoutKey(alloc, stage_index, text);
    if (!target.is_stage) {
        for (target.lists) |l| {
            if (std.mem.eql(u8, l.name, text)) return try varLayoutKey(alloc, ti, l.key);
        }
    }
    for (stage.lists) |l| {
        if (std.mem.eql(u8, l.name, text)) return try varLayoutKey(alloc, stage_index, l.key);
    }
    return null;
}

/// Variable resolution mirroring `fastVarForToken` (stage by key/name
/// first, then own target).
fn resolveVarLayoutKey(alloc: Allocator, project: *const Sb3Project, stage_index: usize, ti: usize, text: []const u8) !?[]u8 {
    if (text.len == 0) return null;
    const target = &project.targets[ti];
    const stage = &project.targets[stage_index];
    if (stage.variableByKey(text) != null) return try varLayoutKey(alloc, stage_index, text);
    if (!target.is_stage and target.variableByKey(text) != null) return try varLayoutKey(alloc, ti, text);
    for (stage.variables) |v| {
        if (std.mem.eql(u8, v.name, text)) return try varLayoutKey(alloc, stage_index, v.key);
    }
    if (!target.is_stage) {
        for (target.variables) |v| {
            if (std.mem.eql(u8, v.name, text)) return try varLayoutKey(alloc, ti, v.key);
        }
    }
    return null;
}

/// Is the value written through `input_name` of `block` provably numeric
/// (as stored NaN-boxed bits), given the current candidate sets?
/// Producers accepted: canonical numeric literals; numeric ops and
/// numeric reporters; reads of candidate numeric vars and items of
/// candidate numeric-only lists; numeric argument reporters. Boolean
/// reporters are deliberately excluded: their bits are not numeric.
fn numericWriteValueIsNumeric(alloc: Allocator, project: *const Sb3Project, stage_index: usize, ti: usize, target: *const Sb3Target, block: *const Sb3Block, input_name: []const u8, cand_lists: *const StringHashMap(void), cand_vars: *const StringHashMap(void)) CompileError!bool {
    const raw = block.inputs.get(input_name) orelse return false;
    if (raw.len < 2) return false;
    const payload = raw[1];
    if (payload == .array and payload.array.items.len >= 2) {
        const ptype = jsonAsF64(payload.array.items[0]) orelse 0;
        if (ptype == 12 or ptype == 13) return false;
        return isCanonicalNumericLiteral(payload.array.items[1]);
    }
    if (payload != .string) return false;
    const vb = target.blockById(payload.string) orelse {
        if (raw.len >= 3 and raw[2] == .array and raw[2].array.items.len >= 2) {
            const shadow = raw[2].array.items;
            const ptype = jsonAsF64(shadow[0]) orelse 0;
            if (ptype == 12 or ptype == 13) return false;
            return isCanonicalNumericLiteral(shadow[1]);
        }
        return false;
    };
    const op = vb.opcode;
    if (std.mem.eql(u8, op, "text") or std.mem.eql(u8, op, "math_number") or std.mem.eql(u8, op, "colour_picker")) {
        return isCanonicalNumericLiteral(blockLiteralValue(vb));
    }
    if (std.mem.eql(u8, op, "data_variable")) {
        const text = try fieldTokenText(alloc, vb, "VARIABLE");
        const key = (try resolveVarLayoutKey(alloc, project, stage_index, ti, text)) orelse return false;
        return cand_vars.contains(key);
    }
    if (std.mem.eql(u8, op, "data_itemoflist")) {
        const text = try fieldTokenText(alloc, vb, "LIST");
        const key = (try resolveListLayoutKey(alloc, project, stage_index, ti, text)) orelse return false;
        return cand_lists.contains(key);
    }
    if (std.mem.eql(u8, op, "data_lengthoflist") or std.mem.eql(u8, op, "data_itemnumoflist") or std.mem.eql(u8, op, "control_get_counter")) {
        return true;
    }
    const numeric_ops = [_][]const u8{
        "operator_add",                               "operator_subtract",                    "operator_multiply",               "operator_divide",
        "operator_random",                            "operator_mod",                         "operator_round",                  "operator_mathop",
        "operator_length",                            "motion_xposition",                     "motion_yposition",                "motion_direction",
        "motion_size",                                "looks_size",                           "looks_ghosteffect",               "looks_brightnesseffect",
        "sensing_timer",                              "sensing_distanceto",                   "sensing_loudness",                "sensing_dayssince2000",
        "sensing_mousex",                             "sensing_mousey",                       "sound_volume",                    "procedures_argument_reporter_string_number",
        "argument_reporter_string_number",
    };
    for (numeric_ops) |nop| {
        if (std.mem.eql(u8, op, nop)) return true;
    }
    return false;
}

/// P4 (enabled): project-wide numeric-only lists and numeric vars by
/// greatest fixed point. A list/var is a candidate when its initial
/// value is canonical-numeric (empty list initial counts); candidates
/// are then iteratively disqualified when any reachable write
/// (`add`/`replace`/`insert` for lists, `set` for vars, for-each
/// assignment for vars) is not provably numeric. Because qualification
/// is a fixed point, writes through numeric vars and items of
/// numeric-only lists qualify (`add (i) to L`, `add (item of M) to L`)
/// while any string-capable write disqualifies the whole list/var.
/// Qualified lists emit direct `f64.load` item reads with no tag
/// checks and store numeric bits on every write (see
/// `emitNumericValSpec`); qualified vars likewise always store
/// numeric bits.
fn computeProjectNumericOnlyLists(alloc: Allocator, project: *const Sb3Project, memory_lists: []const MemoryListLayout, memory_vars: []const MemoryVarLayout, stage_index: usize) CompileError!NumericOnlyAnalysis {
    var cand_lists = StringHashMap(void).init(alloc);
    var cand_vars = StringHashMap(void).init(alloc);
    for (memory_lists) |*layout| {
        var all_numeric = true;
        for (layout.initial) |item| {
            if (!isCanonicalNumericLiteral(item)) {
                all_numeric = false;
                break;
            }
        }
        if (all_numeric) {
            const key = try varLayoutKey(alloc, layout.target_index, layout.key);
            try cand_lists.put(key, {});
        }
    }
    for (memory_vars) |*layout| {
        if (isCanonicalNumericLiteral(layout.initial)) {
            const key = try varLayoutKey(alloc, layout.target_index, layout.key);
            try cand_vars.put(key, {});
        }
    }
    var changed = true;
    while (changed) {
        changed = false;
        for (project.targets, 0..) |*target, ti| {
            for (target.blocks) |block| {
                const op = block.opcode;
                if (std.mem.eql(u8, op, "data_addtolist") or std.mem.eql(u8, op, "data_replaceitemoflist") or std.mem.eql(u8, op, "data_insertatlist")) {
                    const text = try fieldTokenText(alloc, block, "LIST");
                    const key = (try resolveListLayoutKey(alloc, project, stage_index, ti, text)) orelse continue;
                    if (!cand_lists.contains(key)) continue;
                    const input_name: []const u8 = if (block.inputs.contains("ITEM")) "ITEM" else "VALUE";
                    if (!try numericWriteValueIsNumeric(alloc, project, stage_index, ti, target, block, input_name, &cand_lists, &cand_vars)) {
                        _ = cand_lists.remove(key);
                        changed = true;
                    }
                } else if (std.mem.eql(u8, op, "data_setvariableto")) {
                    const text = try fieldTokenText(alloc, block, "VARIABLE");
                    const key = (try resolveVarLayoutKey(alloc, project, stage_index, ti, text)) orelse continue;
                    if (!cand_vars.contains(key)) continue;
                    if (!try numericWriteValueIsNumeric(alloc, project, stage_index, ti, target, block, "VALUE", &cand_lists, &cand_vars)) {
                        _ = cand_vars.remove(key);
                        changed = true;
                    }
                } else if (std.mem.eql(u8, op, "control_for_each")) {
                    const text = try fieldTokenText(alloc, block, "VARIABLE");
                    const key = (try resolveVarLayoutKey(alloc, project, stage_index, ti, text)) orelse continue;
                    if (!cand_vars.contains(key)) continue;
                    var use_list = false;
                    if (block.inputs.get("LIST")) |raw| {
                        if (raw.len >= 2) {
                            if (raw[1] == .array) {
                                use_list = true;
                            } else if (raw[1] == .string and target.blockById(raw[1].string) != null) {
                                use_list = true;
                            }
                        }
                    }
                    if (use_list) {
                        const ltext = try fieldTokenText(alloc, block, "LIST");
                        const lkey = try resolveListLayoutKey(alloc, project, stage_index, ti, ltext);
                        const ok = if (lkey) |k| cand_lists.contains(k) else false;
                        if (!ok) {
                            _ = cand_vars.remove(key);
                            changed = true;
                        }
                    }
                }
            }
        }
    }
    return .{ .lists = cand_lists, .vars = cand_vars };
}

// ----- main entry points -----

const CORE_OPS_COUNT: u32 = 25;

fn compileProjectInternal(alloc: Allocator, arena: *std.heap.ArenaAllocator, parent_allocator: Allocator, project_in: Sb3Project, mir_input_bytes: ?[]const u8, options: CompileOptions) CompileError!CompiledProject {
    var project = project_in;
    const constants = ArrayList(ConstantValue).empty;
    const constants_ptr = try alloc.create(ArrayList(ConstantValue));
    constants_ptr.* = constants;
    defer constants_ptr.deinit(alloc);

    var const_map = StringHashMap(u32).init(alloc);
    var const_handle_map = StringHashMap(i32).init(alloc);
    var next_const_handle: i32 = 3;

    // ---- collect scripts & procedures ----
    var scripts_list = ArrayList(CompiledScript).empty;
    var proc_by_target_code = StringHashMap(usize).init(alloc);
    var proc_by_code = StringHashMap(usize).init(alloc);

    for (project.targets, 0..) |*target, target_index| {
        for (target.blocks) |block| {
            if (!std.mem.eql(u8, block.opcode, "procedures_definition")) continue;
            var mutation: ?JsonValue = null;
            var prototype: ?*const Sb3Block = null;
            if (block.inputs.get("custom_block")) |inp| {
                if (inp.len >= 2 and inp[1] == .string) {
                    prototype = target.blockById(inp[1].string);
                }
            }
            if (prototype) |p| {
                if (p.mutation) |m| mutation = m;
            }
            if (mutation == null) mutation = block.mutation;
            const mut = mutation orelse JsonValue{ .object = undefined };
            const has_mut = mutation != null and mut == .object;
            const code_v = if (has_mut) (jsonGet(mut, "proccode") orelse JsonValue{ .string = block.id }) else JsonValue{ .string = block.id };
            const code = switch (code_v) {
                .string => |s| s,
                else => try jsonScalarToString(alloc, code_v),
            };
            const arg_ids = if (has_mut) parseJsonArrayField(alloc, jsonGet(mut, "argumentids")) else &.{};
            const arg_names = if (has_mut) parseJsonArrayField(alloc, jsonGet(mut, "argumentnames")) else &.{};
            const arg_defaults = if (has_mut) parseJsonArrayField(alloc, jsonGet(mut, "argumentdefaults")) else &.{};
            var args = try alloc.alloc(ArgDef, arg_ids.len);
            for (arg_ids, 0..) |id_v, i| {
                const id_s = try jsonScalarToString(alloc, id_v);
                const name_s: []const u8 = if (i < arg_names.len) try jsonScalarToString(alloc, arg_names[i]) else id_s;
                const def_v: JsonValue = if (i < arg_defaults.len) arg_defaults[i] else fbStr("");
                args[i] = .{ .name = name_s, .slot = @intCast(i + 1), .default_value = def_v };
            }
            const idx = scripts_list.items.len;
            try scripts_list.append(alloc, .{
                .index = idx,
                .export_name = try std.fmt.allocPrint(alloc, "script_{d}", .{idx}),
                .target_index = target_index,
                .target_name = target.name,
                .hat_opcode = block.opcode,
                .block_id = block.id,
                .is_procedure = true,
                .warp = if (has_mut) parseWarp(mut) else false,
                .proc_code = code,
                .args = args,
            });
            const pt_key = try std.fmt.allocPrint(alloc, "{d}:{s}", .{ target_index, code });
            try proc_by_target_code.put(pt_key, idx);
            if (!proc_by_code.contains(code)) try proc_by_code.put(code, idx);
        }
    }
    for (project.targets, 0..) |*target, target_index| {
        for (target.blocks) |block| {
            if (!block.top_level) continue;
            if (std.mem.eql(u8, block.opcode, "procedures_definition")) continue;
            const is_hat = isHatOpcode(block.opcode) and !std.mem.eql(u8, block.opcode, "procedures_definition");
            const has_chain = block.next != null;
            if (!is_hat and !has_chain) continue;
            if (!is_hat and isExprOpcode(block.opcode)) continue;
            if (!is_hat and isMenuOpcode(block.opcode)) continue;
            const idx = scripts_list.items.len;
            try scripts_list.append(alloc, .{
                .index = idx,
                .export_name = try std.fmt.allocPrint(alloc, "script_{d}", .{idx}),
                .target_index = target_index,
                .target_name = target.name,
                .hat_opcode = block.opcode,
                .block_id = block.id,
                .is_procedure = false,
                .warp = false,
                .proc_code = null,
                .args = &.{},
            });
        }
    }
    const scripts_slice_owned = try scripts_list.toOwnedSlice(alloc);
    const scripts = try alloc.alloc(CompiledScript, scripts_slice_owned.len);
    @memcpy(scripts, scripts_slice_owned);

    var stage_index: usize = 0;
    for (project.targets, 0..) |*t, i| {
        if (t.is_stage) {
            stage_index = i;
            break;
        }
    }

    // ---- unified NaN-boxed layout ----
    var memory_vars = ArrayList(MemoryVarLayout).empty;
    var stage_slot_counter: usize = 0;
    var per_target_local_counters = try alloc.alloc(usize, project.targets.len);
    @memset(per_target_local_counters, 0);
    for (project.targets, 0..) |*target, target_index| {
        for (target.variables) |v| {
            var slot: usize = undefined;
            if (target.is_stage) {
                slot = stage_slot_counter;
                stage_slot_counter += 1;
            } else {
                slot = per_target_local_counters[target_index];
                per_target_local_counters[target_index] += 1;
            }
            try memory_vars.append(alloc, .{
                .key = v.key,
                .name = v.name,
                .target_index = target_index,
                .is_stage = target.is_stage,
                .slot = slot,
                .initial = v.initial,
            });
        }
    }
    const memory_vars_slice = try memory_vars.toOwnedSlice(alloc);
    var memory_var_by_key = StringHashMap(*const MemoryVarLayout).init(alloc);
    for (memory_vars_slice) |*layout| {
        const k = try varLayoutKey(alloc, layout.target_index, layout.key);
        try memory_var_by_key.put(k, layout);
    }

    var collect_strings = StringHashMap(void).init(alloc);
    const addStr = struct {
        fn f(set: *StringHashMap(void), v: JsonValue) !void {
            if (v == .string and v.string.len != 0) try set.put(v.string, {});
        }
    };
    for (project.targets) |*target| {
        for (target.variables) |v| try addStr.f(&collect_strings, v.initial);
        for (target.lists) |l| {
            for (l.initial) |item| try addStr.f(&collect_strings, item);
        }
        for (target.blocks) |block| {
            var field_it = block.fields.iterator();
            while (field_it.next()) |kv| {
                if (kv.value_ptr.len > 0) try addStr.f(&collect_strings, kv.value_ptr.*[0]);
            }
            var input_it = block.inputs.iterator();
            while (input_it.next()) |kv| {
                for (kv.value_ptr.*[1..]) |payload| {
                    if (payload == .array and payload.array.items.len >= 2) {
                        try addStr.f(&collect_strings, payload.array.items[1]);
                    } else if (payload == .string) {
                        try addStr.f(&collect_strings, payload);
                    }
                }
            }
        }
    }

    const stage_var_base: usize = 8;
    const static_pool_base = alignUp8(stage_var_base + stage_slot_counter * 8);
    var static_pool = try WasmStaticStringPool.init(alloc, static_pool_base, true);
    {
        var it = collect_strings.keyIterator();
        while (it.next()) |s| {
            _ = static_pool.intern(s.*) catch {};
        }
    }
    const ascii_table_base = alignUp8(static_pool.base + static_pool.byteLength());
    const local_var_base = alignUp8(ascii_table_base + 128 * 8);
    var target_local_var_bases = try alloc.alloc(usize, project.targets.len);
    var target_local_var_counts = try alloc.alloc(usize, project.targets.len);
    {
        var offset: usize = 0;
        for (project.targets, 0..) |_, ti| {
            const cnt = per_target_local_counters[ti];
            target_local_var_bases[ti] = local_var_base + offset * 8;
            target_local_var_counts[ti] = cnt;
            offset += cnt;
        }
    }
    var memory_lists = ArrayList(MemoryListLayout).empty;
    for (project.targets, 0..) |*target, target_index| {
        for (target.lists) |l| {
            try memory_lists.append(alloc, .{
                .key = l.key,
                .name = l.name,
                .target_index = target_index,
                .is_stage = target.is_stage,
                .slot = memory_lists.items.len,
                .initial = l.initial,
            });
        }
    }
    const memory_lists_slice = try memory_lists.toOwnedSlice(alloc);
    var memory_list_by_key = StringHashMap(*const MemoryListLayout).init(alloc);
    for (memory_lists_slice) |*layout| {
        const k = try varLayoutKey(alloc, layout.target_index, layout.key);
        try memory_list_by_key.put(k, layout);
    }

    const frame_capacity: usize = 32768;
    var memory_layout = MemoryLayout{
        .vars = memory_vars_slice,
        .lists = memory_lists_slice,
        .stage_var_base = stage_var_base,
        .stage_var_count = stage_slot_counter,
        .static_pool_base = static_pool.base,
        .static_pool_size = static_pool.byteLength(),
        .static_true_ptr = static_pool.lookup("true").?.ptr,
        .static_false_ptr = static_pool.lookup("false").?.ptr,
        .static_nan_ptr = static_pool.lookup("NaN").?.ptr,
        .static_inf_ptr = static_pool.lookup("Infinity").?.ptr,
        .static_neg_inf_ptr = static_pool.lookup("-Infinity").?.ptr,
        .ascii_table_base = ascii_table_base,
        .local_var_base = local_var_base,
        .target_local_var_bases = target_local_var_bases,
        .target_local_var_counts = target_local_var_counts,
        .list_count = memory_lists_slice.len,
        .list_header_base = 0,
        .rng_state_base = 0,
        .sprite_xy_base = 0,
        .frame_base = 0,
        .frame_capacity = frame_capacity,
        .frame_stride_slots = 0,
        .frame_stride_bytes = 0,
        .heap_base = 0,
        .initial_pages = 16,
    };

    const script_func_base: u32 = @as(u32, @intCast(HOST_IMPORTS.len)) + CORE_OPS_COUNT;
    const helper_base: u32 = script_func_base + @as(u32, @intCast(scripts.len));
    const helpers = HelperIndices{
        .random_f64 = helper_base + 0,
        .list_item_num = helper_base + 1,
        .list_replace_f64 = helper_base + 2,
        .list_add_f64 = helper_base + 3,
        .list_clear = helper_base + 4,
        .list_length = helper_base + 5,
        .sin_deg = helper_base + 6,
        .cos_deg = helper_base + 7,
        .exp_f64 = helper_base + 8,
        .ln_f64 = helper_base + 9,
        .fast_pen_down = helper_base + 10,
        .fast_pen_up = helper_base + 11,
        .fast_set_pen_color = helper_base + 12,
        .fast_change_xy = helper_base + 13,
    };

    const mir_json = obtainMirJson(alloc, options, mir_input_bytes);
    var mir_module_holder: ?*MirModuleT = null;
    if (options.use_mir) {
        if (obtainMirModule(alloc, options, mir_input_bytes)) |modval| {
            const holder = alloc.create(MirModuleT) catch null;
            if (holder) |h| {
                h.* = modval;
                mir_module_holder = h;
            }
        }
    }
    const has_mir = mir_json != null;

    var ctx = CompileCtx{
        .alloc = alloc,
        .project = &project,
        .stage_index = stage_index,
        .scripts = scripts,
        .memory_layout = &memory_layout,
        .memory_var_by_key = memory_var_by_key,
        .memory_list_by_key = memory_list_by_key,
        .helpers = helpers,
        .core = .{},
        .direct_proc_func_idx = std.AutoHashMap(usize, u32).init(alloc),
        .direct_proc_has_loop = std.AutoHashMap(usize, bool).init(alloc),
        .direct_proc_is_recursive = std.AutoHashMap(usize, bool).init(alloc),
        .project_non_numeric_vars = StringHashMap(void).init(alloc),
        .project_numeric_only_lists = StringHashMap(void).init(alloc),
        .project_numeric_vars = StringHashMap(void).init(alloc),
        .static_pool = &static_pool,
        .script_func_base = script_func_base,
        .constants = constants_ptr,
        .const_map = const_map,
        .const_handle_map = const_handle_map,
        .next_const_handle = next_const_handle,
        .proc_by_target_code = proc_by_target_code,
        .proc_by_code = proc_by_code,
    };
    _ = &const_map;
    _ = &const_handle_map;
    _ = &next_const_handle;

    // direct eligibility (needs ctx maps for resolveProcedure)
    const analysis = try analyzeDirectEligibility(alloc, &ctx, scripts, has_mir);
    ctx.direct_proc_has_loop = analysis.has_loop;
    ctx.direct_proc_is_recursive = analysis.is_recursive;
    var direct_proc_func_idx = analysis.func_idx;
    var direct_order = ArrayList(usize).empty;
    {
        var next_direct: u32 = helper_base + 14;
        for (scripts) |*script| {
            if (analysis.candidate.contains(script.index)) {
                try direct_proc_func_idx.put(script.index, next_direct);
                next_direct += 1;
                try direct_order.append(alloc, script.index);
            }
        }
    }
    ctx.direct_proc_func_idx = direct_proc_func_idx;

    ctx.project_non_numeric_vars = try computeProjectNonNumericVars(alloc, &project, memory_vars_slice, &memory_var_by_key, stage_index);
    const numeric_analysis = try computeProjectNumericOnlyLists(alloc, &project, memory_lists_slice, memory_vars_slice, stage_index);
    ctx.project_numeric_only_lists = numeric_analysis.lists;
    ctx.project_numeric_vars = numeric_analysis.vars;

    var builder: Builder = undefined;
    if (comptime @typeInfo(Builder) == .@"struct" and @hasDecl(Builder, "init")) {
        builder = Builder.init(alloc);
    } else {
        builder = ModuleBuilder.init(alloc);
    }
    const builder_ptr = &builder;
    for (HOST_IMPORTS) |def| {
        _ = try bAddImportFunc(builder_ptr, alloc, "env", def.name, def.params, def.results);
    }

    // compile script bodies (node building)
    const Body = struct { compiler: *Compiler, entry_pc: i32, script_index: usize };
    var bodies = ArrayList(Body).empty;
    for (scripts) |*script| {
        const target = &project.targets[script.target_index];
        const hat = target.blockById(script.block_id) orelse return error.MissingBlock;
        const compiler_ptr = try alloc.create(Compiler);
        compiler_ptr.* = Compiler.init(alloc, target, &ctx, script.args, script.target_index, script.index);
        const done_pc = try compiler_ptr.pushNode(.done);
        const root_id = hat.next;
        const entry_pc: i32 = if (root_id == null and !script.is_procedure) done_pc else try compiler_ptr.compileChain(root_id, done_pc);
        ctx.scripts[script.index].frame_ref_slots = try alloc.dupe(i32, compiler_ptr.frame_ref_slots.items);
        try bodies.append(alloc, .{ .compiler = compiler_ptr, .entry_pc = if (root_id == null) done_pc else entry_pc, .script_index = script.index });
    }

    var max_next_slot: i32 = 1;
    for (bodies.items) |body| {
        max_next_slot = @max(max_next_slot, body.compiler.frameSlotCount());
    }
    memory_layout.frame_stride_slots = @intCast(max_next_slot + 1);
    memory_layout.frame_stride_bytes = memory_layout.frame_stride_slots * 16;
    {
        var total_local: usize = 0;
        for (memory_layout.target_local_var_counts) |c| total_local += c;
        const frame_base = alignUp8(memory_layout.local_var_base + total_local * 8);
        memory_layout.frame_base = frame_base;
        const list_header_base = alignUp8(frame_base + memory_layout.frame_capacity * memory_layout.frame_stride_bytes);
        memory_layout.list_header_base = list_header_base;
        const rng_state_base = alignUp8(list_header_base + memory_layout.list_count * 16);
        memory_layout.rng_state_base = rng_state_base;
        const sprite_xy_base = alignUp8(rng_state_base + 16);
        memory_layout.sprite_xy_base = sprite_xy_base;
        const heap_base = alignUp8(sprite_xy_base + 40);
        memory_layout.heap_base = heap_base;
        memory_layout.initial_pages = @max(1, (heap_base + 65536 + 65535) / 65536);
    }

    try bAddMemory(builder_ptr, @intCast(memory_layout.initial_pages), null, "memory");
    try bAddDataSegment(builder_ptr, @intCast(memory_layout.static_pool_base), static_pool.bytes.items);
    {
        var table_data = try alloc.alloc(u8, 128 * 8);
        for (0..128) |c| {
            var buf: [1]u8 = .{@intCast(c)};
            const entry = static_pool.lookup(&buf).?;
            std.mem.writeInt(i64, table_data[c * 8 ..][0..8], entry.value, .little);
        }
        try bAddDataSegment(builder_ptr, @intCast(memory_layout.ascii_table_base), table_data);
    }

    // runtime core + ops + lists (25 functions, in order)
    if (try trySiblingCore(builder_ptr, alloc, memory_layout.heap_base, &static_pool)) |core_refs| {
        ctx.core = core_refs;
    } else {
        ctx.core = try emitFallbackCore(builder_ptr, alloc, memory_layout.heap_base);
    }
    if (!try trySiblingOps(builder_ptr, alloc, &ctx.core, memory_layout.ascii_table_base)) {
        try emitFallbackOps(builder_ptr, alloc, &ctx.core);
    }
    if (!try trySiblingLists(builder_ptr, alloc, &ctx.core)) {
        try emitFallbackLists(builder_ptr, alloc, &ctx.core);
    }

    // Top-level scripts: offer eligible scripts to MIR lowering first
    // (P1, `mir_lower.tryLowerScript`). Lowered bodies are frameless
    // () -> () functions emitted after the direct procedures; the
    // exported script_i wrapper below calls one and returns done (0).
    // Eligible scripts are yield-free and bounded (`scriptMirEligible`),
    // so a single call always completes; anything else stays on the
    // frame emitter. `mir_lowered_count` counts warp procedures only.
    const MirScriptFn = struct { script_index: usize, func_idx: u32, locals: []const ValType, body: []const u8 };
    var mir_script_fns = ArrayList(MirScriptFn).empty;
    if (options.use_mir and mir_module_holder != null) {
        var next_mir_script_idx: u32 = helper_base + 14 + @as(u32, @intCast(direct_order.items.len));
        for (scripts) |*script| {
            if (script.is_procedure) continue;
            if (!scriptMirEligible(alloc, &ctx, script)) continue;
            const emitted = tryMirLowerScript(alloc, &ctx, script, mir_module_holder) orelse continue;
            try mir_script_fns.append(alloc, .{ .script_index = script.index, .func_idx = next_mir_script_idx, .locals = emitted.locals, .body = emitted.body });
            next_mir_script_idx += 1;
        }
    }

    // script continuation functions
    var mir_script_cursor: usize = 0;
    for (bodies.items) |body| {
        const script = &ctx.scripts[body.script_index];
        const entry_node = body.compiler.nodes.items[@intCast(body.entry_pc)];
        script.empty_warp_spin = script.warp and script.is_procedure and entry_node == .yield_jump and entry_node.yield_jump.target == body.entry_pc;
        const mir_fn: ?MirScriptFn = blk: {
            if (mir_script_cursor < mir_script_fns.items.len and mir_script_fns.items[mir_script_cursor].script_index == body.script_index) {
                const mf = mir_script_fns.items[mir_script_cursor];
                mir_script_cursor += 1;
                break :blk @as(?MirScriptFn, mf);
            }
            break :blk null;
        };
        if (mir_fn) |mf| {
            var fn_body = ArrayList(u8).empty;
            defer fn_body.deinit(alloc);
            try eCall(&fn_body, alloc, mf.func_idx);
            try eI32Const(&fn_body, alloc, 0);
            _ = try bAddFunction(builder_ptr, alloc, null, &.{vt_i32}, &.{vt_i32}, &.{}, fn_body.items, script.export_name);
            continue;
        }
        var fn_body = ArrayList(u8).empty;
        defer fn_body.deinit(alloc);
        try emitFunction(body.compiler, &fn_body, script.warp, body.entry_pc, script.is_procedure);
        const locals = [_]ValType{ vt_i32, vt_i32, vt_i32, vt_i32, vt_i32, vt_f64, vt_f64, vt_f64, vt_f64, vt_i64, vt_i32 };
        _ = try bAddFunction(builder_ptr, alloc, null, &.{vt_i32}, &.{vt_i32}, &locals, fn_body.items, script.export_name);
    }

    // helpers 0..13
    _ = try emitHelperRandomF64(builder_ptr, alloc, memory_layout.rng_state_base);
    _ = try emitHelperListItemNum(builder_ptr, alloc, memory_layout.list_header_base);
    _ = try emitHelperListReplaceF64(builder_ptr, alloc, memory_layout.list_header_base);
    _ = try emitHelperListAddF64(builder_ptr, alloc, memory_layout.list_header_base);
    _ = try emitHelperListClear(builder_ptr, alloc, memory_layout.list_header_base);
    _ = try emitHelperListLength(builder_ptr, alloc, memory_layout.list_header_base);
    const sin_idx = try emitHelperSinDeg(builder_ptr, alloc);
    _ = try emitHelperCosDeg(builder_ptr, alloc, sin_idx);
    _ = try emitHelperExpF64(builder_ptr, alloc);
    _ = try emitHelperLnF64(builder_ptr, alloc);
    _ = try emitHelperFastPenDown(builder_ptr, alloc, memory_layout.sprite_xy_base);
    _ = try emitHelperFastPenUp(builder_ptr, alloc, memory_layout.sprite_xy_base);
    _ = try emitHelperFastSetPenColor(builder_ptr, alloc, memory_layout.sprite_xy_base);
    _ = try emitHelperFastChangeXY(builder_ptr, alloc, memory_layout.sprite_xy_base);

    // direct procedure functions (MIR first, then direct emitter)
    var mir_lowered_count: usize = 0;
    for (direct_order.items) |script_idx| {
        const script = &ctx.scripts[script_idx];
        const target = &project.targets[script.target_index];
        const hat = target.blockById(script.block_id) orelse return error.MissingBlock;
        var emitted: ?MirLowered = null;
        if (options.use_mir and script.warp and script.proc_code != null) {
            emitted = tryMirLowerDirect(alloc, &ctx, script, mir_json, options.mir_module_value, mir_module_holder);
            if (emitted != null) mir_lowered_count += 1;
        }
        const params = try alloc.alloc(ValType, script.args.len);
        @memset(params, vt_f64);
        if (emitted) |mir| {
            _ = try bAddFunction(builder_ptr, alloc, null, params, &.{}, mir.locals, mir.body, null);
        } else {
            const body_compiler = bodies.items[script_idx].compiler;
            var fn_body = ArrayList(u8).empty;
            defer fn_body.deinit(alloc);
            var fn_locals = ArrayList(ValType).empty;
            defer fn_locals.deinit(alloc);
            try emitDirectFunction(body_compiler, &fn_body, &fn_locals, hat.next);
            _ = try bAddFunction(builder_ptr, alloc, null, params, &.{}, fn_locals.items, fn_body.items, null);
        }
    }

    // MIR-lowered top-level script functions (frameless, no params).
    for (mir_script_fns.items) |mf| {
        _ = try bAddFunction(builder_ptr, alloc, null, &.{}, &.{}, mf.locals, mf.body, null);
    }

    const wasm_bytes = try bBuild(builder_ptr);

    var procedures = ArrayList(*const CompiledScript).empty;
    for (scripts) |*script| {
        if (script.is_procedure) try procedures.append(alloc, script);
    }
    _ = &next_const_handle;
    return .{
        .wasm_bytes = wasm_bytes,
        .project = project,
        .scripts = scripts,
        .procedures = try procedures.toOwnedSlice(alloc),
        .constants = try constants_ptr.toOwnedSlice(alloc),
        .memory_layout = memory_layout,
        .mir_lowered_count = mir_lowered_count,
        .arena = arena,
        .parent_allocator = parent_allocator,
    };
}

/// Compile `.sb3` zip bytes or raw `project.json` bytes to WASM.
/// The returned `CompiledProject` owns an arena; call `deinit` on it.
pub fn compileSb3(allocator: Allocator, input: []const u8, options: CompileOptions) CompileError!CompiledProject {
    const arena = try allocator.create(std.heap.ArenaAllocator);
    arena.* = std.heap.ArenaAllocator.init(allocator);
    errdefer {
        arena.deinit();
        allocator.destroy(arena);
    }
    const alloc = arena.allocator();
    const project = try parseSb3Project(alloc, input);
    return compileProjectInternal(alloc, arena, allocator, project, input, options);
}

/// Compile an already-parsed project. `project` strings are borrowed and
/// must outlive the returned `CompiledProject` (outputs use a fresh arena).
pub fn compileSb3Project(allocator: Allocator, project: Sb3Project, options: CompileOptions) CompileError!CompiledProject {
    const arena = try allocator.create(std.heap.ArenaAllocator);
    arena.* = std.heap.ArenaAllocator.init(allocator);
    errdefer {
        arena.deinit();
        allocator.destroy(arena);
    }
    const alloc = arena.allocator();
    return compileProjectInternal(alloc, arena, allocator, project, null, options);
}

/// TS `compileSb3Async` equivalent (the Zig pipeline is synchronous;
/// xyo-mir optimization runs inline when `xyo_mir` is linked).
pub fn compileSb3Async(allocator: Allocator, input: []const u8, options: CompileOptions) CompileError!CompiledProject {
    return compileSb3(allocator, input, options);
}

test "compileSb3 minimal green-flag script" {
    const json =
        \\{"targets":[{"isStage":true,"name":"Stage","variables":{"v1":["x",0]},"lists":{},"blocks":{
        \\ "hat":{"opcode":"event_whenflagclicked","next":"set1","parent":null,"inputs":{},"fields":{},"shadow":false,"topLevel":true},
        \\ "set1":{"opcode":"data_setvariableto","next":null,"parent":"hat","inputs":{"VALUE":[1,[4,"5"]]},"fields":{"VARIABLE":["x","v1"]},"shadow":false,"topLevel":false}
        \\},"costumes":[],"sounds":[]}],"monitors":[],"extensions":[]}
    ;
    var result = try compileSb3(std.testing.allocator, json, .{ .use_mir = false });
    defer result.deinit();
    try std.testing.expectEqual(@as(usize, 1), result.scripts.len);
    try std.testing.expectEqualSlices(u8, &.{ 0x00, 0x61, 0x73, 0x6d }, result.wasm_bytes[0..4]);
    try std.testing.expect(result.memory_layout.vars.len == 1);
    try std.testing.expect(result.memory_layout.stage_var_count == 1);
}

test "parseSb3ProjectJson normalization" {
    const json =
        \\{"targets":[{"isStage":true,"name":"Stage","variables":{},"lists":{},"blocks":{},"costumes":[],"sounds":[]}]}
    ;
    const alloc = std.testing.allocator;
    var arena = std.heap.ArenaAllocator.init(alloc);
    defer arena.deinit();
    const project = try parseSb3ProjectJson(arena.allocator(), json);
    try std.testing.expectEqual(@as(usize, 1), project.targets.len);
    try std.testing.expectEqualStrings("Stage", project.targets[0].name);
}

test "host import table shape" {
    try std.testing.expectEqual(@as(usize, 147), HOST_IMPORTS.len);
    try std.testing.expectEqual(@as(u32, 0), impIdx("constValue"));
    try std.testing.expectEqual(@as(u32, 31), impIdx("warpTick"));
}
