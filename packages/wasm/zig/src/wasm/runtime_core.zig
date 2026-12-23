//! WASM runtime core helpers (port of `packages/wasm/src/wasm/runtime-core.ts`).
//!
//! Emits, into a `WasmModuleBuilder`, the bump allocator, the Cons-rope
//! flattening helper, and the Scratch cast/compare helpers operating on the
//! NaN-boxed `Value` ABI (`value_abi.zig`): `numCanonical`, `parseStrToNum`,
//! `valToNumber`, `valToBool`, `intToStr`, `valToString`. Instruction bytes
//! are produced emission-for-emission identical to the TypeScript original
//! (including branch depths, local indices, the `0x7ff9` string-tag check,
//! num-cache state writes, and the short-decimal fast path in `valToString`).
//!
//! Sibling-module surface used (keep in sync with `encoder.zig` /
//! `value_abi.zig`):
//! - `encoder.ValType` with `.i32` / `.i64` / `.f64` members (enum or `u8`
//!   constants; only the member type matters here),
//! - `encoder.WasmModuleBuilder.addMemory(min: u32, max: ?u32, export_name: ?[]const u8) !void`,
//!   `.addGlobal(ty, mutable: bool, init_expr: []const u8, export_name: ?[]const u8) !u32`,
//!   `.addFunction(name, params, results, locals, body, export_name) !u32`
//!   (index may be `usize`; builder errors propagate via inferred error sets),
//! - `value_abi` tag/flag constants. Both Zig-style (`kTagBase`, `kValNan`,
//!   `kWstrFlagCons`, ...) and TypeScript-style (`TAG_BASE`, `VAL_NAN`,
//!   `WSTR_FLAG_CONS`, ...) names are accepted via the `abiU64`/`abiU32`
//!   comptime pickers below.
//!
//! Byte-level instruction emission (LEB128, memargs, blocktypes) is kept
//! local instead of routing through `encoder.Instr`, so this module only
//! depends on the builder surface above; the emitted bytes match
//! `encoder.ts` exactly.

const std = @import("std");
const abi = @import("value_abi.zig");
const enc = @import("encoder.zig");

const Allocator = std.mem.Allocator;
const ByteList = std.ArrayList(u8);
const EErr = Allocator.Error;

/// `encoder.ValType` element type, whether it is an enum or byte constants.
const Vt = @TypeOf(enc.ValType.i32);
pub const ValType = enc.ValType;

const vt_i32: Vt = enc.ValType.i32;
const vt_i64: Vt = enc.ValType.i64;
const vt_f64: Vt = enc.ValType.f64;

fn asU64(v: anytype) u64 {
    return switch (@TypeOf(v)) {
        i64 => @bitCast(v),
        else => v,
    };
}

fn asU32(v: anytype) u32 {
    return switch (@TypeOf(v)) {
        i32 => @bitCast(v),
        i64 => @bitCast(@as(i32, @truncate(v))),
        else => v,
    };
}

fn abiU64(comptime names: []const []const u8) u64 {
    inline for (names) |name| {
        if (@hasDecl(abi, name)) return asU64(@field(abi, name));
    }
    unreachable;
}

fn abiU32(comptime names: []const []const u8) u32 {
    inline for (names) |name| {
        if (@hasDecl(abi, name)) return asU32(@field(abi, name));
    }
    unreachable;
}

const tag_base: u64 = abiU64(&.{ "kTagBase", "TAG_BASE", "tag_base" });
const tag_str: u64 = abiU64(&.{ "kTagStr", "TAG_STR", "tag_str" });
const tag_color: u64 = abiU64(&.{ "kTagColor", "TAG_COLOR", "tag_color" });
const val_nan: u64 = abiU64(&.{ "kValNan", "VAL_NAN", "val_nan" });
const val_false: u64 = abiU64(&.{ "kValFalse", "VAL_FALSE", "val_false" });
const val_true: u64 = abiU64(&.{ "kValTrue", "VAL_TRUE", "val_true" });
const val_empty_str: u64 = abiU64(&.{ "kValEmptyStr", "VAL_EMPTY_STR", "val_empty_str" });
const val_undefined: u64 = abiU64(&.{ "kValUndefined", "VAL_UNDEFINED", "val_undefined" });

const wstr_header_bytes: u32 = abiU32(&.{ "kWstrHeaderBytes", "WSTR_HEADER_BYTES", "wstr_header_bytes" });
const wstr_flag_latin1: u32 = abiU32(&.{ "kWstrFlagLatin1", "WSTR_FLAG_LATIN1", "wstr_flag_latin1" });
const wstr_flag_num_cached: u32 = abiU32(&.{ "kWstrFlagNumCached", "WSTR_FLAG_NUM_CACHED", "wstr_flag_num_cached" });
const wstr_num_state_shift: u32 = abiU32(&.{ "kWstrNumStateShift", "WSTR_NUM_STATE_SHIFT", "wstr_num_state_shift" });
const wstr_num_state_mask: u32 = abiU32(&.{ "kWstrNumStateMask", "WSTR_NUM_STATE_MASK", "wstr_num_state_mask" });
const wstr_flag_cons: u32 = abiU32(&.{ "kWstrFlagCons", "WSTR_FLAG_CONS", "wstr_flag_cons" });
const wstr_num_uncached: u32 = abiU32(&.{ "kWstrNumUncached", "WSTR_NUM_UNCACHED", "wstr_num_uncached" });
const wstr_num_number: u32 = abiU32(&.{ "kWstrNumNumber", "WSTR_NUM_NUMBER", "wstr_num_number" });
const wstr_num_nan: u32 = abiU32(&.{ "kWstrNumNan", "WSTR_NUM_NAN", "wstr_num_nan" });
const wstr_num_whitespace_zero: u32 = abiU32(&.{ "kWstrNumWhitespaceZero", "WSTR_NUM_WHITESPACE_ZERO", "wstr_num_whitespace_zero" });

comptime {
    // Reference remaining ABI constants so the unified tag space stays
    // explicit (mirrors the `void ...` block at the end of runtime-core.ts).
    _ = tag_color;
    _ = wstr_header_bytes;
    _ = wstr_flag_latin1;
    _ = wstr_flag_num_cached;
    _ = wstr_num_state_shift;
    _ = wstr_num_state_mask;
    _ = wstr_flag_cons;
    _ = wstr_num_uncached;
    _ = wstr_num_number;
    _ = wstr_num_nan;
    _ = wstr_num_whitespace_zero;
}

fn i64Bits(u: u64) i64 {
    return @bitCast(u);
}

fn boxedStr(ptr: u32) i64 {
    return i64Bits(tag_str | @as(u64, ptr));
}

/// Box a WASM linear-memory pointer as a tagged string `Value`.
pub fn boxString(ptr: u32) u64 {
    return tag_str | @as(u64, ptr);
}

pub const RuntimeCore = struct {
    heap_ptr: u32,
    cur_target_var_base: u32,
    alloc: u32,
    str_flatten: u32,
    num_canonical: u32,
    parse_str_to_num: u32,
    val_to_number: u32,
    val_to_bool: u32,
    int_to_str: u32,
    val_to_string: u32,
};

pub const StaticStringPtrs = struct {
    true_ptr: u32 = 0,
    false_ptr: u32 = 0,
    nan_ptr: u32 = 0,
    inf_ptr: u32 = 0,
    neg_inf_ptr: u32 = 0,
};

pub const EmitRuntimeCoreOptions = struct {
    initial_heap_ptr: u32 = 1024,
    memory_min_pages: u32 = 1,
    emit_memory: bool = true,
    static_strings: ?StaticStringPtrs = null,
    format_f64_func_idx: ?u32 = null,
    small_int_table_base: ?u32 = null,
};

/// Byte emitter mirroring `encoder.ts` `Instr` (opcodes, LEB128, memargs).
const Emitter = struct {
    alloc: Allocator,
    out: *ByteList,

    const blk_void: u8 = 0x40;
    const blk_i32: u8 = 0x7f;
    const blk_i64: u8 = 0x7e;
    const blk_f64: u8 = 0x7c;

    fn byte(self: *Emitter, b: u8) EErr!void {
        try self.out.append(self.alloc, b);
    }

    fn bytes(self: *Emitter, bs: []const u8) EErr!void {
        try self.out.appendSlice(self.alloc, bs);
    }

    fn uleb(self: *Emitter, v_in: u32) EErr!void {
        var rem = v_in;
        while (true) {
            var b: u8 = @intCast(rem & 0x7f);
            rem >>= 7;
            if (rem != 0) b |= 0x80;
            try self.byte(b);
            if (rem == 0) break;
        }
    }

    fn sleb(self: *Emitter, v_in: i64) EErr!void {
        var rem = v_in;
        while (true) {
            var b: u8 = @intCast(rem & 0x7f);
            rem >>= 7;
            const sign_bit_set = (b & 0x40) != 0;
            if ((rem == 0 and !sign_bit_set) or (rem == -1 and sign_bit_set)) {
                try self.byte(b);
                break;
            }
            b |= 0x80;
            try self.byte(b);
        }
    }

    fn op0(self: *Emitter, opcode: u8) EErr!void {
        try self.byte(opcode);
    }

    fn opU32(self: *Emitter, opcode: u8, v: u32) EErr!void {
        try self.byte(opcode);
        try self.uleb(v);
    }

    fn mem(self: *Emitter, opcode: u8, align_log2: u32, offset: u32) EErr!void {
        try self.byte(opcode);
        try self.uleb(align_log2);
        try self.uleb(offset);
    }

    fn blockT(self: *Emitter, opcode: u8, block_type: u8) EErr!void {
        try self.byte(opcode);
        try self.byte(block_type);
    }

    // control
    fn block(self: *Emitter) EErr!void {
        try self.blockT(0x02, blk_void);
    }
    fn loop(self: *Emitter) EErr!void {
        try self.blockT(0x03, blk_void);
    }
    fn ifVoid(self: *Emitter) EErr!void {
        try self.blockT(0x04, blk_void);
    }
    fn ifI32(self: *Emitter) EErr!void {
        try self.blockT(0x04, blk_i32);
    }
    fn ifF64(self: *Emitter) EErr!void {
        try self.blockT(0x04, blk_f64);
    }
    fn else_(self: *Emitter) EErr!void {
        try self.op0(0x05);
    }
    fn end(self: *Emitter) EErr!void {
        try self.op0(0x0b);
    }
    fn br(self: *Emitter, depth: u32) EErr!void {
        try self.opU32(0x0c, depth);
    }
    fn brIf(self: *Emitter, depth: u32) EErr!void {
        try self.opU32(0x0d, depth);
    }
    fn ret(self: *Emitter) EErr!void {
        try self.op0(0x0f);
    }
    fn call(self: *Emitter, func_idx: u32) EErr!void {
        try self.opU32(0x10, func_idx);
    }
    fn select(self: *Emitter) EErr!void {
        try self.op0(0x1b);
    }
    fn trap(self: *Emitter) EErr!void {
        try self.op0(0x00);
    }

    // locals / globals
    fn localGet(self: *Emitter, idx: u32) EErr!void {
        try self.opU32(0x20, idx);
    }
    fn localSet(self: *Emitter, idx: u32) EErr!void {
        try self.opU32(0x21, idx);
    }
    fn localTee(self: *Emitter, idx: u32) EErr!void {
        try self.opU32(0x22, idx);
    }
    fn globalGet(self: *Emitter, idx: u32) EErr!void {
        try self.opU32(0x23, idx);
    }
    fn globalSet(self: *Emitter, idx: u32) EErr!void {
        try self.opU32(0x24, idx);
    }

    // memory
    fn i32Load(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x28, 2, offset);
    }
    fn f64Load(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x2b, 3, offset);
    }
    fn i32Load8U(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x2d, 0, offset);
    }
    fn i32Load16U(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x2f, 1, offset);
    }
    fn i32Store(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x36, 2, offset);
    }
    fn f64Store(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x39, 3, offset);
    }
    fn i32Store8(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x3a, 0, offset);
    }
    fn i32Store16(self: *Emitter, offset: u32) EErr!void {
        try self.mem(0x3b, 1, offset);
    }
    fn memorySize(self: *Emitter) EErr!void {
        try self.bytes(&.{ 0x3f, 0x00 });
    }
    fn memoryGrow(self: *Emitter) EErr!void {
        try self.bytes(&.{ 0x40, 0x00 });
    }

    // constants
    fn i32Const(self: *Emitter, v: i32) EErr!void {
        try self.byte(0x41);
        try self.sleb(v);
    }
    fn i64Const(self: *Emitter, v: i64) EErr!void {
        try self.byte(0x42);
        try self.sleb(v);
    }
    fn f64Const(self: *Emitter, v: f64) EErr!void {
        try self.byte(0x44);
        const bits: u64 = @bitCast(v);
        var i: u32 = 0;
        while (i < 8) : (i += 1) {
            try self.byte(@intCast((bits >> @intCast(i * 8)) & 0xff));
        }
    }

    // i32 ops
    fn i32Eqz(self: *Emitter) EErr!void {
        try self.op0(0x45);
    }
    fn i32Eq(self: *Emitter) EErr!void {
        try self.op0(0x46);
    }
    fn i32Ne(self: *Emitter) EErr!void {
        try self.op0(0x47);
    }
    fn i32LtS(self: *Emitter) EErr!void {
        try self.op0(0x48);
    }
    fn i32LtU(self: *Emitter) EErr!void {
        try self.op0(0x49);
    }
    fn i32GtS(self: *Emitter) EErr!void {
        try self.op0(0x4a);
    }
    fn i32GtU(self: *Emitter) EErr!void {
        try self.op0(0x4b);
    }
    fn i32LeS(self: *Emitter) EErr!void {
        try self.op0(0x4c);
    }
    fn i32LeU(self: *Emitter) EErr!void {
        try self.op0(0x4d);
    }
    fn i32GeS(self: *Emitter) EErr!void {
        try self.op0(0x4e);
    }
    fn i32GeU(self: *Emitter) EErr!void {
        try self.op0(0x4f);
    }
    fn i32Add(self: *Emitter) EErr!void {
        try self.op0(0x6a);
    }
    fn i32Sub(self: *Emitter) EErr!void {
        try self.op0(0x6b);
    }
    fn i32Mul(self: *Emitter) EErr!void {
        try self.op0(0x6c);
    }
    fn i32DivS(self: *Emitter) EErr!void {
        try self.op0(0x6d);
    }
    fn i32DivU(self: *Emitter) EErr!void {
        try self.op0(0x6e);
    }
    fn i32RemS(self: *Emitter) EErr!void {
        try self.op0(0x6f);
    }
    fn i32RemU(self: *Emitter) EErr!void {
        try self.op0(0x70);
    }
    fn i32And(self: *Emitter) EErr!void {
        try self.op0(0x71);
    }
    fn i32Or(self: *Emitter) EErr!void {
        try self.op0(0x72);
    }
    fn i32Shl(self: *Emitter) EErr!void {
        try self.op0(0x74);
    }
    fn i32ShrU(self: *Emitter) EErr!void {
        try self.op0(0x76);
    }

    // i64 ops
    fn i64Eq(self: *Emitter) EErr!void {
        try self.op0(0x51);
    }
    fn i64Ne(self: *Emitter) EErr!void {
        try self.op0(0x52);
    }
    fn i64And(self: *Emitter) EErr!void {
        try self.op0(0x83);
    }
    fn i64Or(self: *Emitter) EErr!void {
        try self.op0(0x84);
    }
    fn i64ShrU(self: *Emitter) EErr!void {
        try self.op0(0x88);
    }

    // f64 ops
    fn f64Eq(self: *Emitter) EErr!void {
        try self.op0(0x61);
    }
    fn f64Ne(self: *Emitter) EErr!void {
        try self.op0(0x62);
    }
    fn f64Lt(self: *Emitter) EErr!void {
        try self.op0(0x63);
    }
    fn f64Ge(self: *Emitter) EErr!void {
        try self.op0(0x66);
    }
    fn f64Le(self: *Emitter) EErr!void {
        try self.op0(0x65);
    }
    fn f64Abs(self: *Emitter) EErr!void {
        try self.op0(0x99);
    }
    fn f64Neg(self: *Emitter) EErr!void {
        try self.op0(0x9a);
    }
    fn f64Trunc(self: *Emitter) EErr!void {
        try self.op0(0x9d);
    }
    fn f64Add(self: *Emitter) EErr!void {
        try self.op0(0xa0);
    }
    fn f64Sub(self: *Emitter) EErr!void {
        try self.op0(0xa1);
    }
    fn f64Mul(self: *Emitter) EErr!void {
        try self.op0(0xa2);
    }
    fn f64Div(self: *Emitter) EErr!void {
        try self.op0(0xa3);
    }

    // conversions
    fn i32WrapI64(self: *Emitter) EErr!void {
        try self.op0(0xa7);
    }
    fn i32TruncF64S(self: *Emitter) EErr!void {
        try self.op0(0xaa);
    }
    fn i64ExtendI32U(self: *Emitter) EErr!void {
        try self.op0(0xad);
    }
    fn f64ConvertI32S(self: *Emitter) EErr!void {
        try self.op0(0xb7);
    }
    fn f64ConvertI32U(self: *Emitter) EErr!void {
        try self.op0(0xb8);
    }
    fn i64ReinterpretF64(self: *Emitter) EErr!void {
        try self.op0(0xbd);
    }
    fn f64ReinterpretI64(self: *Emitter) EErr!void {
        try self.op0(0xbf);
    }
};

/// Local-index set for loading one code unit of a flat WStr into `c`.
const CharCtx = struct {
    data: u32,
    latin: u32,
    addr: u32,
    c: u32,
};

fn emitLoadChar(e: *Emitter, cc: CharCtx, idx_local: u32) EErr!void {
    try e.localGet(cc.data);
    try e.localGet(idx_local);
    try e.localGet(idx_local);
    try e.i32Const(1);
    try e.i32Shl();
    try e.localGet(cc.latin);
    try e.select();
    try e.i32Add();
    try e.localSet(cc.addr);
    try e.localGet(cc.latin);
    try e.ifI32();
    try e.localGet(cc.addr);
    try e.i32Load8U(0);
    try e.else_();
    try e.localGet(cc.addr);
    try e.i32Load16U(0);
    try e.end();
    try e.localSet(cc.c);
}

fn emitIsWS(e: *Emitter, c: u32) EErr!void {
    try e.localGet(c);
    try e.i32Const(9);
    try e.i32Eq();
    try e.localGet(c);
    try e.i32Const(10);
    try e.i32Eq();
    try e.i32Or();
    try e.localGet(c);
    try e.i32Const(11);
    try e.i32Eq();
    try e.i32Or();
    try e.localGet(c);
    try e.i32Const(12);
    try e.i32Eq();
    try e.i32Or();
    try e.localGet(c);
    try e.i32Const(13);
    try e.i32Eq();
    try e.i32Or();
    try e.localGet(c);
    try e.i32Const(32);
    try e.i32Eq();
    try e.i32Or();
}

fn emitIsDigit(e: *Emitter, c: u32) EErr!void {
    try e.localGet(c);
    try e.i32Const(48);
    try e.i32GeU();
    try e.localGet(c);
    try e.i32Const(57);
    try e.i32LeU();
    try e.i32And();
}

/// Local indices used inside `$parseStrToNum` (param 0 is the WStr pointer).
const ParseCtx = struct {
    flags: u32 = 2,
    data: u32 = 3,
    latin: u32 = 4,
    start: u32 = 5,
    end: u32 = 6,
    i: u32 = 7,
    c: u32 = 8,
    sign: u32 = 9,
    addr: u32 = 10,
    has_dig: u32 = 11,
    frac: u32 = 12,
    exp_sign: u32 = 13,
    exp_val: u32 = 14,
    has_exp: u32 = 15,
    tmp: u32 = 16,
    digit: u32 = 17,
    res: u32 = 18,
    val: u32 = 19,
    pow: u32 = 21,

    fn charCtx(self: ParseCtx) CharCtx {
        return .{ .data = self.data, .latin = self.latin, .addr = self.addr, .c = self.c };
    }
};

/// Cache the f64 on the stack into the WStr header, then return it.
fn emitCacheAndReturn(e: *Emitter, pc: ParseCtx, state: u32) EErr!void {
    try e.localSet(pc.res);
    try e.localGet(0);
    try e.localGet(pc.flags);
    try e.i32Const(1);
    try e.i32And();
    try e.i32Const(2);
    try e.i32Or();
    try e.i32Const(@intCast(state));
    try e.i32Const(2);
    try e.i32Shl();
    try e.i32Or();
    try e.i32Store(4);
    try e.localGet(0);
    try e.localGet(pc.res);
    try e.f64Store(8);
    try e.localGet(pc.res);
    try e.ret();
}

const RadixKind = enum { hex, bin, oct };

fn emitHexParse(e: *Emitter, pc: ParseCtx, base: f64, kind: RadixKind) EErr!void {
    try e.f64Const(0);
    try e.localSet(pc.val);
    try e.localGet(pc.start);
    try e.i32Const(2);
    try e.i32Add();
    try e.localSet(pc.i);

    try e.block();
    try e.loop();
    try e.localGet(pc.i);
    try e.localGet(pc.end);
    try e.i32GeU();
    try e.brIf(1);
    try emitLoadChar(e, pc.charCtx(), pc.i);
    switch (kind) {
        .hex => {
            try e.i32Const(-1);
            try e.localSet(pc.digit);
            // '0'..'9'
            try e.localGet(pc.c);
            try e.i32Const(48);
            try e.i32GeU();
            try e.localGet(pc.c);
            try e.i32Const(57);
            try e.i32LeU();
            try e.i32And();
            try e.ifVoid();
            try e.localGet(pc.c);
            try e.i32Const(48);
            try e.i32Sub();
            try e.localSet(pc.digit);
            try e.end();
            // 'a'..'f'
            try e.localGet(pc.c);
            try e.i32Const(97);
            try e.i32GeU();
            try e.localGet(pc.c);
            try e.i32Const(102);
            try e.i32LeU();
            try e.i32And();
            try e.ifVoid();
            try e.localGet(pc.c);
            try e.i32Const(87);
            try e.i32Sub();
            try e.localSet(pc.digit);
            try e.end();
            // 'A'..'F'
            try e.localGet(pc.c);
            try e.i32Const(65);
            try e.i32GeU();
            try e.localGet(pc.c);
            try e.i32Const(70);
            try e.i32LeU();
            try e.i32And();
            try e.ifVoid();
            try e.localGet(pc.c);
            try e.i32Const(55);
            try e.i32Sub();
            try e.localSet(pc.digit);
            try e.end();
            try e.localGet(pc.digit);
            try e.i32Const(-1);
            try e.i32Eq();
            try e.ifVoid();
            try e.f64Const(std.math.nan(f64));
            try emitCacheAndReturn(e, pc, 2);
            try e.end();
        },
        .bin => {
            try e.localGet(pc.c);
            try e.i32Const(48);
            try e.i32Eq();
            try e.localGet(pc.c);
            try e.i32Const(49);
            try e.i32Eq();
            try e.i32Or();
            try e.i32Eqz();
            try e.ifVoid();
            try e.f64Const(std.math.nan(f64));
            try emitCacheAndReturn(e, pc, 2);
            try e.end();
            try e.localGet(pc.c);
            try e.i32Const(48);
            try e.i32Sub();
            try e.localSet(pc.digit);
        },
        .oct => {
            try e.localGet(pc.c);
            try e.i32Const(48);
            try e.i32GeU();
            try e.localGet(pc.c);
            try e.i32Const(55);
            try e.i32LeU();
            try e.i32And();
            try e.i32Eqz();
            try e.ifVoid();
            try e.f64Const(std.math.nan(f64));
            try emitCacheAndReturn(e, pc, 2);
            try e.end();
            try e.localGet(pc.c);
            try e.i32Const(48);
            try e.i32Sub();
            try e.localSet(pc.digit);
        },
    }
    // VAL = VAL*base + DIGIT
    try e.localGet(pc.val);
    try e.f64Const(base);
    try e.f64Mul();
    try e.localGet(pc.digit);
    try e.f64ConvertI32S();
    try e.f64Add();
    try e.localSet(pc.val);
    try e.localGet(pc.i);
    try e.i32Const(1);
    try e.i32Add();
    try e.localSet(pc.i);
    try e.br(0);
    try e.end();
    try e.end();
    // apply sign + return
    try e.localGet(pc.sign);
    try e.i32Const(0);
    try e.i32LtS();
    try e.ifVoid();
    try e.localGet(pc.val);
    try e.f64Neg();
    try e.localSet(pc.val);
    try e.end();
    try e.localGet(pc.val);
    try emitCacheAndReturn(e, pc, 1);
}

/// `$coreFlatten` stack-grow sequence. Locals: 9=cap, 19=newCap, 18=newBase,
/// 20=k, 7=stackBase.
fn emitFlattenGrow(e: *Emitter, alloc_fn: u32) EErr!void {
    try e.localGet(9);
    try e.i32Const(1);
    try e.i32Shl();
    try e.localSet(19);
    try e.localGet(19);
    try e.i32Const(2);
    try e.i32Shl();
    try e.call(alloc_fn);
    try e.localSet(18);
    try e.i32Const(0);
    try e.localSet(20);
    try e.block();
    try e.loop();
    try e.localGet(20);
    try e.localGet(9);
    try e.i32GeU();
    try e.brIf(1);
    try e.localGet(18);
    try e.localGet(20);
    try e.i32Const(2);
    try e.i32Shl();
    try e.i32Add();
    try e.localGet(7);
    try e.localGet(20);
    try e.i32Const(2);
    try e.i32Shl();
    try e.i32Add();
    try e.i32Load(0);
    try e.i32Store(0);
    try e.localGet(20);
    try e.i32Const(1);
    try e.i32Add();
    try e.localSet(20);
    try e.br(0);
    try e.end();
    try e.end();
    try e.localGet(18);
    try e.localSet(7);
    try e.localGet(19);
    try e.localSet(9);
}

fn addFunc(
    builder: *enc.WasmModuleBuilder,
    name: []const u8,
    params: []const Vt,
    results: []const Vt,
    locals: []const Vt,
    body: []const u8,
) !u32 {
    return @intCast(try builder.addFunction(name, params, results, locals, body, name));
}

fn addGlob(
    builder: *enc.WasmModuleBuilder,
    ty: Vt,
    mutable: bool,
    init_expr: []const u8,
    name: []const u8,
) !u32 {
    return @intCast(try builder.addGlobal(ty, mutable, init_expr, name));
}

pub fn emitRuntimeCore(
    allocator: Allocator,
    builder: *enc.WasmModuleBuilder,
    opts: EmitRuntimeCoreOptions,
) !RuntimeCore {
    var arena = std.heap.ArenaAllocator.init(allocator);
    defer arena.deinit();
    const aalloc = arena.allocator();

    if (opts.emit_memory) {
        try builder.addMemory(opts.memory_min_pages, null, "memory");
    }

    // $heapPtr / $curTargetVarBase globals
    var heap_init = ByteList.empty;
    {
        var e = Emitter{ .alloc = aalloc, .out = &heap_init };
        try e.i32Const(@bitCast(opts.initial_heap_ptr));
    }
    const heap_ptr = try addGlob(builder, vt_i32, true, heap_init.items, "$heapPtr");

    var base_init = ByteList.empty;
    {
        var e = Emitter{ .alloc = aalloc, .out = &base_init };
        try e.i32Const(0);
    }
    const cur_target_var_base = try addGlob(builder, vt_i32, true, base_init.items, "$curTargetVarBase");

    // ---- $alloc(bytes: i32) -> i32 ----
    // locals: 1=aligned, 2=old, 3=newEnd, 4=growRes
    const alloc_fn = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        try e.localGet(0);
        try e.i32Const(7);
        try e.i32Add();
        try e.i32Const(-8);
        try e.i32And();
        try e.localSet(1);
        try e.globalGet(heap_ptr);
        try e.localTee(2);
        try e.localGet(1);
        try e.i32Add();
        try e.localSet(3);
        // if (newEnd > memBytes) grow
        try e.localGet(3);
        try e.memorySize();
        try e.i32Const(16);
        try e.i32Shl();
        try e.i32GtU();
        try e.ifVoid();
        try e.localGet(3);
        try e.memorySize();
        try e.i32Const(16);
        try e.i32Shl();
        try e.i32Sub();
        try e.i32Const(65535);
        try e.i32Add();
        try e.i32Const(16);
        try e.i32ShrU();
        try e.memoryGrow();
        try e.localTee(4);
        try e.i32Const(-1);
        try e.i32Eq();
        try e.ifVoid();
        try e.trap();
        try e.end();
        try e.end();
        try e.localGet(3);
        try e.globalSet(heap_ptr);
        try e.localGet(2);
        const locals: [4]Vt = @splat(vt_i32);
        break :blk try addFunc(builder, "$alloc", &[_]Vt{vt_i32}, &[_]Vt{vt_i32}, &locals, body.items);
    };

    // ---- $coreFlatten(ptr: i32) -> i32 ----
    // Iterative Cons flatten with explicit linear-memory stack.
    // locals: 1=len 2=flags 3=isLatin 4=flatTmp 5=dst 6=destPos 7=stackBase
    // 8=sp 9=cap 10=cur 11=curFlags 12=left 13=right 14=leafLen 15=leafFlags
    // 16=i 17=c 18=newBase 19=newCap 20=k
    const str_flatten = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        try e.localGet(0);
        try e.i32Load(0);
        try e.localSet(1);
        try e.localGet(0);
        try e.i32Load(4);
        try e.localSet(2);
        try e.localGet(2);
        try e.i32Const(@intCast(wstr_flag_cons));
        try e.i32And();
        try e.i32Eqz();
        try e.ifVoid();
        try e.localGet(0);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i32Load(24);
        try e.localTee(4);
        try e.ifVoid();
        try e.localGet(4);
        try e.ret();
        try e.end();
        try e.localGet(2);
        try e.i32Const(1);
        try e.i32And();
        try e.localSet(3);
        try e.localGet(3);
        try e.ifI32();
        try e.localGet(1);
        try e.else_();
        try e.localGet(1);
        try e.i32Const(1);
        try e.i32Shl();
        try e.end();
        try e.i32Const(16);
        try e.i32Add();
        try e.call(alloc_fn);
        try e.localSet(5);
        try e.localGet(5);
        try e.localGet(1);
        try e.i32Store(0);
        try e.localGet(5);
        try e.localGet(3);
        try e.i32Store(4);
        try e.localGet(5);
        try e.f64Const(0);
        try e.f64Store(8);
        try e.i32Const(64);
        try e.localSet(9);
        try e.localGet(9);
        try e.i32Const(2);
        try e.i32Shl();
        try e.call(alloc_fn);
        try e.localSet(7);
        try e.i32Const(0);
        try e.localSet(8);
        try e.localGet(7);
        try e.localGet(0);
        try e.i32Store(0);
        try e.i32Const(1);
        try e.localSet(8);
        try e.i32Const(0);
        try e.localSet(6);
        try e.block();
        try e.loop();
        try e.localGet(8);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(8);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localTee(8);
        try e.i32Const(2);
        try e.i32Shl();
        try e.localGet(7);
        try e.i32Add();
        try e.i32Load(0);
        try e.localSet(10);
        try e.localGet(10);
        try e.i32Load(4);
        try e.localSet(11);
        try e.localGet(11);
        try e.i32Const(@intCast(wstr_flag_cons));
        try e.i32And();
        try e.i32Eqz();
        try e.ifVoid();
        // leaf copy
        try e.localGet(10);
        try e.i32Load(0);
        try e.localSet(14);
        try e.localGet(11);
        try e.localSet(15);
        try e.i32Const(0);
        try e.localSet(16);
        try e.block();
        try e.loop();
        try e.localGet(16);
        try e.localGet(14);
        try e.i32GeU();
        try e.brIf(1);
        try e.localGet(15);
        try e.i32Const(1);
        try e.i32And();
        try e.ifI32();
        try e.localGet(10);
        try e.localGet(16);
        try e.i32Add();
        try e.i32Const(16);
        try e.i32Add();
        try e.i32Load8U(0);
        try e.else_();
        try e.localGet(10);
        try e.localGet(16);
        try e.i32Const(1);
        try e.i32Shl();
        try e.i32Add();
        try e.i32Const(16);
        try e.i32Add();
        try e.i32Load16U(0);
        try e.end();
        try e.localSet(17);
        try e.localGet(3);
        try e.ifVoid();
        try e.localGet(5);
        try e.localGet(6);
        try e.i32Add();
        try e.i32Const(16);
        try e.i32Add();
        try e.localGet(17);
        try e.i32Store8(0);
        try e.else_();
        try e.localGet(5);
        try e.localGet(6);
        try e.i32Const(1);
        try e.i32Shl();
        try e.i32Add();
        try e.i32Const(16);
        try e.i32Add();
        try e.localGet(17);
        try e.i32Store16(0);
        try e.end();
        try e.localGet(16);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(16);
        try e.localGet(6);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(6);
        try e.br(0);
        try e.end();
        try e.end();
        try e.else_();
        try e.localGet(10);
        try e.i32Load(24);
        try e.localSet(4);
        try e.localGet(4);
        try e.ifVoid();
        try e.localGet(8);
        try e.localGet(9);
        try e.i32Eq();
        try e.ifVoid();
        try emitFlattenGrow(&e, alloc_fn);
        try e.end();
        try e.localGet(7);
        try e.localGet(8);
        try e.i32Const(2);
        try e.i32Shl();
        try e.i32Add();
        try e.localGet(4);
        try e.i32Store(0);
        try e.localGet(8);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(8);
        try e.else_();
        try e.localGet(10);
        try e.i32Load(16);
        try e.localSet(12);
        try e.localGet(10);
        try e.i32Load(20);
        try e.localSet(13);
        try e.localGet(8);
        try e.i32Const(2);
        try e.i32Add();
        try e.localGet(9);
        try e.i32GtU();
        try e.ifVoid();
        try emitFlattenGrow(&e, alloc_fn);
        try e.end();
        try e.localGet(7);
        try e.localGet(8);
        try e.i32Const(2);
        try e.i32Shl();
        try e.i32Add();
        try e.localGet(13);
        try e.i32Store(0);
        try e.localGet(8);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(8);
        try e.localGet(7);
        try e.localGet(8);
        try e.i32Const(2);
        try e.i32Shl();
        try e.i32Add();
        try e.localGet(12);
        try e.i32Store(0);
        try e.localGet(8);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(8);
        try e.end();
        try e.end();
        try e.br(0);
        try e.end();
        try e.end();
        try e.localGet(0);
        try e.localGet(5);
        try e.i32Store(24);
        try e.localGet(5);
        const locals: [20]Vt = @splat(vt_i32);
        break :blk try addFunc(builder, "$coreFlatten", &[_]Vt{vt_i32}, &[_]Vt{vt_i32}, &locals, body.items);
    };

    // ---- $numCanonical(x: f64) -> i64 ----
    const num_canonical = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        try e.localGet(0);
        try e.localGet(0);
        try e.f64Ne();
        try e.blockT(0x04, Emitter.blk_i64);
        try e.i64Const(i64Bits(val_nan));
        try e.else_();
        try e.localGet(0);
        try e.i64ReinterpretF64();
        try e.end();
        break :blk try addFunc(builder, "$numCanonical", &[_]Vt{vt_f64}, &[_]Vt{vt_i64}, &[_]Vt{}, body.items);
    };

    // ---- $parseStrToNum(ptr: i32) -> f64 ----
    // WStr: +0 len u32, +4 flags u32, +8 numCache f64, +16 data
    // locals: 1=len 2=flags 3=data 4=isLatin 5=start 6=end 7=i 8=c 9=sign
    // 10=addr 11=hasDigits 12=fracCount 13=expSign 14=expVal 15=hasExp
    // 16=tmp 17=digit, then f64: 18=res 19=val 20=tmpF 21=pow
    const pc = ParseCtx{};
    const parse_str_to_num = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        const cc = pc.charCtx();
        const len_local: u32 = 1;

        // Cons prologue: flatten rope to flat before parsing.
        try e.localGet(0);
        try e.i32Load(4);
        try e.i32Const(@intCast(wstr_flag_cons));
        try e.i32And();
        try e.ifVoid();
        try e.localGet(0);
        try e.call(str_flatten);
        try e.localSet(0);
        try e.end();

        // prologue
        try e.localGet(0);
        try e.i32Load(0);
        try e.localSet(len_local);
        try e.localGet(0);
        try e.i32Load(4);
        try e.localSet(pc.flags);
        try e.localGet(0);
        try e.i32Const(16);
        try e.i32Add();
        try e.localSet(pc.data);
        try e.localGet(pc.flags);
        try e.i32Const(1);
        try e.i32And();
        try e.localSet(pc.latin);

        // Fast path: short flat Latin-1 ASCII decimal integers.
        // Flat ((flags & CONS)==0), Latin-1, 1<=len<=16, first byte digit or '-'.
        // Any non-digit falls through to the slow path. Success caches state 1.
        try e.block();
        try e.localGet(pc.flags);
        try e.i32Const(@intCast(wstr_flag_cons));
        try e.i32And();
        try e.brIf(0);
        try e.localGet(pc.flags);
        try e.i32Const(1);
        try e.i32And();
        try e.i32Eqz();
        try e.brIf(0);
        try e.localGet(len_local);
        try e.i32Eqz();
        try e.brIf(0);
        try e.localGet(len_local);
        try e.i32Const(16);
        try e.i32GtU();
        try e.brIf(0);
        try e.localGet(pc.data);
        try e.i32Load8U(0);
        try e.localSet(pc.c);
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32GeU();
        try e.localGet(pc.c);
        try e.i32Const(57);
        try e.i32LeU();
        try e.i32And();
        try e.localGet(pc.c);
        try e.i32Const(45);
        try e.i32Eq();
        try e.i32Or();
        try e.i32Eqz();
        try e.brIf(0);
        try e.localGet(pc.c);
        try e.i32Const(45);
        try e.i32Eq();
        try e.ifVoid();
        try e.localGet(len_local);
        try e.i32Const(1);
        try e.i32Eq();
        try e.brIf(1);
        try e.i32Const(-1);
        try e.localSet(pc.sign);
        try e.i32Const(1);
        try e.localSet(pc.i);
        try e.f64Const(0);
        try e.localSet(pc.val);
        try e.else_();
        try e.localGet(len_local);
        try e.i32Const(15);
        try e.i32GtU();
        try e.brIf(1);
        try e.i32Const(1);
        try e.localSet(pc.sign);
        try e.i32Const(0);
        try e.localSet(pc.i);
        try e.f64Const(0);
        try e.localSet(pc.val);
        try e.end();
        try e.block();
        try e.loop();
        try e.localGet(pc.i);
        try e.localGet(len_local);
        try e.i32GeU();
        try e.brIf(1);
        try e.localGet(pc.data);
        try e.localGet(pc.i);
        try e.i32Add();
        try e.i32Load8U(0);
        try e.localSet(pc.c);
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32LtU();
        try e.localGet(pc.c);
        try e.i32Const(57);
        try e.i32GtU();
        try e.i32Or();
        try e.brIf(2);
        try e.localGet(pc.val);
        try e.f64Const(10);
        try e.f64Mul();
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32Sub();
        try e.f64ConvertI32U();
        try e.f64Add();
        try e.localSet(pc.val);
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.br(0);
        try e.end();
        try e.end();
        try e.localGet(pc.sign);
        try e.i32Const(0);
        try e.i32LtS();
        try e.ifVoid();
        try e.localGet(pc.val);
        try e.f64Neg();
        try e.localSet(pc.val);
        try e.end();
        try e.localGet(pc.val);
        try emitCacheAndReturn(&e, pc, 1);
        try e.end();

        // len==0 -> 0 state 3 (whitespace-zero)
        try e.localGet(len_local);
        try e.i32Eqz();
        try e.ifVoid();
        try e.f64Const(0);
        try emitCacheAndReturn(&e, pc, 3);
        try e.end();

        // start=0 end=len
        try e.i32Const(0);
        try e.localSet(pc.start);
        try e.localGet(len_local);
        try e.localSet(pc.end);

        // trim leading
        try e.block();
        try e.loop();
        try e.localGet(pc.start);
        try e.localGet(pc.end);
        try e.i32GeU();
        try e.brIf(1);
        try emitLoadChar(&e, cc, pc.start);
        try emitIsWS(&e, pc.c);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(pc.start);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.start);
        try e.br(0);
        try e.end();
        try e.end();

        // trim trailing
        try e.block();
        try e.loop();
        try e.localGet(pc.end);
        try e.localGet(pc.start);
        try e.i32LeU();
        try e.brIf(1);
        try e.localGet(pc.end);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(pc.tmp);
        try emitLoadChar(&e, cc, pc.tmp);
        try emitIsWS(&e, pc.c);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(pc.end);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(pc.end);
        try e.br(0);
        try e.end();
        try e.end();

        // empty after trim -> 0 state 3
        try e.localGet(pc.start);
        try e.localGet(pc.end);
        try e.i32Eq();
        try e.ifVoid();
        try e.f64Const(0);
        try emitCacheAndReturn(&e, pc, 3);
        try e.end();

        // sign
        try e.i32Const(1);
        try e.localSet(pc.sign);
        try emitLoadChar(&e, cc, pc.start);
        try e.localGet(pc.c);
        try e.i32Const(43);
        try e.i32Eq();
        try e.ifVoid();
        try e.localGet(pc.start);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.start);
        try e.else_();
        try e.localGet(pc.c);
        try e.i32Const(45);
        try e.i32Eq();
        try e.ifVoid();
        try e.i32Const(-1);
        try e.localSet(pc.sign);
        try e.localGet(pc.start);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.start);
        try e.end();
        try e.end();

        // lone sign -> NaN
        try e.localGet(pc.start);
        try e.localGet(pc.end);
        try e.i32Eq();
        try e.ifVoid();
        try e.f64Const(std.math.nan(f64));
        try emitCacheAndReturn(&e, pc, 2);
        try e.end();

        // Infinity: if len==8 and matches "Infinity"
        try e.localGet(pc.end);
        try e.localGet(pc.start);
        try e.i32Sub();
        try e.i32Const(8);
        try e.i32Eq();
        try e.ifVoid();
        {
            const word = [_]u8{ 73, 110, 102, 105, 110, 105, 116, 121 };
            for (word, 0..) |ch, k| {
                if (k == 0) {
                    try e.localGet(pc.start);
                    try e.localSet(pc.tmp);
                } else {
                    try e.localGet(pc.start);
                    try e.i32Const(@intCast(k));
                    try e.i32Add();
                    try e.localSet(pc.tmp);
                }
                try emitLoadChar(&e, cc, pc.tmp);
                try e.localGet(pc.c);
                try e.i32Const(ch);
                try e.i32Eq();
                if (k > 0) try e.i32And();
            }
        }
        try e.ifVoid();
        // return sign * Inf
        try e.localGet(pc.sign);
        try e.i32Const(0);
        try e.i32LtS();
        try e.ifF64();
        try e.f64Const(std.math.inf(f64));
        try e.f64Neg();
        try e.else_();
        try e.f64Const(std.math.inf(f64));
        try e.end();
        try emitCacheAndReturn(&e, pc, 1);
        try e.end();
        try e.end();

        // hex/bin/oct dispatcher
        try e.localGet(pc.end);
        try e.localGet(pc.start);
        try e.i32Sub();
        try e.i32Const(3);
        try e.i32GeU();
        try e.ifVoid();
        try emitLoadChar(&e, cc, pc.start);
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32Eq();
        try e.ifVoid();
        try e.localGet(pc.start);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.tmp);
        try emitLoadChar(&e, cc, pc.tmp);
        // x/X
        try e.localGet(pc.c);
        try e.i32Const(120);
        try e.i32Eq();
        try e.localGet(pc.c);
        try e.i32Const(88);
        try e.i32Eq();
        try e.i32Or();
        try e.ifVoid();
        try emitHexParse(&e, pc, 16, .hex);
        try e.end();
        // b/B
        try e.localGet(pc.c);
        try e.i32Const(98);
        try e.i32Eq();
        try e.localGet(pc.c);
        try e.i32Const(66);
        try e.i32Eq();
        try e.i32Or();
        try e.ifVoid();
        try emitHexParse(&e, pc, 2, .bin);
        try e.end();
        // o/O
        try e.localGet(pc.c);
        try e.i32Const(111);
        try e.i32Eq();
        try e.localGet(pc.c);
        try e.i32Const(79);
        try e.i32Eq();
        try e.i32Or();
        try e.ifVoid();
        try emitHexParse(&e, pc, 8, .oct);
        try e.end();
        try e.end();
        try e.end();

        // ---- decimal ----
        try e.f64Const(0);
        try e.localSet(pc.val);
        try e.i32Const(0);
        try e.localSet(pc.has_dig);
        try e.i32Const(0);
        try e.localSet(pc.frac);
        try e.i32Const(0);
        try e.localSet(pc.has_exp);
        try e.localGet(pc.start);
        try e.localSet(pc.i);
        // int digits
        try e.block();
        try e.loop();
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32GeU();
        try e.brIf(1);
        try emitLoadChar(&e, cc, pc.i);
        try emitIsDigit(&e, pc.c);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32Sub();
        try e.localSet(pc.digit);
        try e.localGet(pc.val);
        try e.f64Const(10);
        try e.f64Mul();
        try e.localGet(pc.digit);
        try e.f64ConvertI32S();
        try e.f64Add();
        try e.localSet(pc.val);
        try e.i32Const(1);
        try e.localSet(pc.has_dig);
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.br(0);
        try e.end();
        try e.end();
        // optional dot + frac digits
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32LtU();
        try e.ifVoid();
        try e.localGet(pc.i);
        try e.localSet(pc.tmp);
        try emitLoadChar(&e, cc, pc.tmp);
        try e.localGet(pc.c);
        try e.i32Const(46);
        try e.i32Eq();
        try e.ifVoid();
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.block();
        try e.loop();
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32GeU();
        try e.brIf(1);
        try emitLoadChar(&e, cc, pc.i);
        try emitIsDigit(&e, pc.c);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32Sub();
        try e.localSet(pc.digit);
        try e.localGet(pc.val);
        try e.f64Const(10);
        try e.f64Mul();
        try e.localGet(pc.digit);
        try e.f64ConvertI32S();
        try e.f64Add();
        try e.localSet(pc.val);
        try e.i32Const(1);
        try e.localSet(pc.has_dig);
        try e.localGet(pc.frac);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.frac);
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.br(0);
        try e.end();
        try e.end();
        try e.end();
        try e.end();
        // if !hasDigits -> NaN
        try e.localGet(pc.has_dig);
        try e.i32Eqz();
        try e.ifVoid();
        try e.f64Const(std.math.nan(f64));
        try emitCacheAndReturn(&e, pc, 2);
        try e.end();
        // optional exponent
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32LtU();
        try e.ifVoid();
        try e.localGet(pc.i);
        try e.localSet(pc.tmp);
        try emitLoadChar(&e, cc, pc.tmp);
        try e.localGet(pc.c);
        try e.i32Const(101);
        try e.i32Eq();
        try e.localGet(pc.c);
        try e.i32Const(69);
        try e.i32Eq();
        try e.i32Or();
        try e.ifVoid();
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.i32Const(1);
        try e.localSet(pc.exp_sign);
        try e.i32Const(0);
        try e.localSet(pc.exp_val);
        try e.i32Const(0);
        try e.localSet(pc.has_exp);
        // optional exponent sign
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32LtU();
        try e.ifVoid();
        try e.localGet(pc.i);
        try e.localSet(pc.tmp);
        try emitLoadChar(&e, cc, pc.tmp);
        try e.localGet(pc.c);
        try e.i32Const(43);
        try e.i32Eq();
        try e.localGet(pc.c);
        try e.i32Const(45);
        try e.i32Eq();
        try e.i32Or();
        try e.ifVoid();
        try e.localGet(pc.c);
        try e.i32Const(45);
        try e.i32Eq();
        try e.ifVoid();
        try e.i32Const(-1);
        try e.localSet(pc.exp_sign);
        try e.else_();
        try e.i32Const(1);
        try e.localSet(pc.exp_sign);
        try e.end();
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.end();
        try e.end();
        // exp digits loop
        try e.block();
        try e.loop();
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32GeU();
        try e.brIf(1);
        try emitLoadChar(&e, cc, pc.i);
        try emitIsDigit(&e, pc.c);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(pc.c);
        try e.i32Const(48);
        try e.i32Sub();
        try e.localSet(pc.digit);
        try e.localGet(pc.exp_val);
        try e.i32Const(10);
        try e.i32Mul();
        try e.localGet(pc.digit);
        try e.i32Add();
        try e.localSet(pc.exp_val);
        try e.i32Const(1);
        try e.localSet(pc.has_exp);
        try e.localGet(pc.i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.i);
        try e.br(0);
        try e.end();
        try e.end();
        // must have exp digits
        try e.localGet(pc.has_exp);
        try e.i32Eqz();
        try e.ifVoid();
        try e.f64Const(std.math.nan(f64));
        try emitCacheAndReturn(&e, pc, 2);
        try e.end();
        try e.end();
        try e.end();
        // trailing garbage?
        try e.localGet(pc.i);
        try e.localGet(pc.end);
        try e.i32Ne();
        try e.ifVoid();
        try e.f64Const(std.math.nan(f64));
        try emitCacheAndReturn(&e, pc, 2);
        try e.end();
        // apply frac divisor: VAL /= 10^FRAC
        try e.localGet(pc.frac);
        try e.i32Const(0);
        try e.i32GtS();
        try e.ifVoid();
        try e.f64Const(1);
        try e.localSet(pc.pow);
        try e.i32Const(0);
        try e.localSet(pc.tmp);
        try e.block();
        try e.loop();
        try e.localGet(pc.tmp);
        try e.localGet(pc.frac);
        try e.i32GeS();
        try e.brIf(1);
        try e.localGet(pc.pow);
        try e.f64Const(10);
        try e.f64Mul();
        try e.localSet(pc.pow);
        try e.localGet(pc.tmp);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.tmp);
        try e.br(0);
        try e.end();
        try e.end();
        try e.localGet(pc.val);
        try e.localGet(pc.pow);
        try e.f64Div();
        try e.localSet(pc.val);
        try e.end();
        // apply exponent if present
        try e.localGet(pc.has_exp);
        try e.ifVoid();
        try e.localGet(pc.exp_val);
        try e.i32Const(1000);
        try e.i32GtS();
        try e.ifVoid();
        // if VAL==0 -> signed zero else Inf/0
        try e.localGet(pc.val);
        try e.f64Const(0);
        try e.f64Eq();
        try e.ifVoid();
        try e.localGet(pc.sign);
        try e.i32Const(0);
        try e.i32LtS();
        try e.ifF64();
        try e.f64Const(0);
        try e.f64Neg();
        try e.else_();
        try e.f64Const(0);
        try e.end();
        try emitCacheAndReturn(&e, pc, 1);
        try e.else_();
        try e.localGet(pc.exp_sign);
        try e.i32Const(0);
        try e.i32GtS();
        try e.ifVoid();
        try e.localGet(pc.sign);
        try e.i32Const(0);
        try e.i32LtS();
        try e.ifF64();
        try e.f64Const(std.math.inf(f64));
        try e.f64Neg();
        try e.else_();
        try e.f64Const(std.math.inf(f64));
        try e.end();
        try emitCacheAndReturn(&e, pc, 1);
        try e.else_();
        try e.localGet(pc.sign);
        try e.i32Const(0);
        try e.i32LtS();
        try e.ifF64();
        try e.f64Const(0);
        try e.f64Neg();
        try e.else_();
        try e.f64Const(0);
        try e.end();
        try emitCacheAndReturn(&e, pc, 1);
        try e.end();
        try e.end();
        try e.end();
        // normal exponent loop
        try e.i32Const(0);
        try e.localSet(pc.tmp);
        try e.block();
        try e.loop();
        try e.localGet(pc.tmp);
        try e.localGet(pc.exp_val);
        try e.i32GeS();
        try e.brIf(1);
        try e.localGet(pc.exp_sign);
        try e.i32Const(0);
        try e.i32GtS();
        try e.ifVoid();
        try e.localGet(pc.val);
        try e.f64Const(10);
        try e.f64Mul();
        try e.localSet(pc.val);
        try e.else_();
        try e.localGet(pc.val);
        try e.f64Const(10);
        try e.f64Div();
        try e.localSet(pc.val);
        try e.end();
        try e.localGet(pc.tmp);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(pc.tmp);
        try e.br(0);
        try e.end();
        try e.end();
        try e.end();
        // apply sign
        try e.localGet(pc.sign);
        try e.i32Const(0);
        try e.i32LtS();
        try e.ifVoid();
        try e.localGet(pc.val);
        try e.f64Neg();
        try e.localSet(pc.val);
        try e.end();
        try e.localGet(pc.val);
        try emitCacheAndReturn(&e, pc, 1);

        var parse_locals: [21]Vt = @splat(vt_i32);
        parse_locals[17] = vt_f64;
        parse_locals[18] = vt_f64;
        parse_locals[19] = vt_f64;
        parse_locals[20] = vt_f64;
        break :blk try addFunc(builder, "$parseStrToNum", &[_]Vt{vt_i32}, &[_]Vt{vt_f64}, &parse_locals, body.items);
    };

    // ---- $valToNumber(v: i64) -> f64 ----
    // locals: 1=ptr i32, 2=flags i32, 3=tmpF f64
    const val_to_number = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        const singletons = [_]struct { bits: u64, val: f64 }{
            .{ .bits = val_true, .val = 1 },
            .{ .bits = val_false, .val = 0 },
            .{ .bits = val_empty_str, .val = 0 },
            .{ .bits = val_undefined, .val = 0 },
            .{ .bits = val_nan, .val = 0 },
        };
        for (singletons) |s| {
            try e.localGet(0);
            try e.i64Const(i64Bits(s.bits));
            try e.i64Eq();
            try e.ifVoid();
            try e.f64Const(s.val);
            try e.ret();
            try e.end();
        }
        // not boxed -> number
        try e.localGet(0);
        try e.i64Const(i64Bits(tag_base));
        try e.i64And();
        try e.i64Const(i64Bits(tag_base));
        try e.i64Ne();
        try e.ifVoid();
        try e.localGet(0);
        try e.f64ReinterpretI64();
        try e.localSet(3);
        try e.localGet(3);
        try e.localGet(3);
        try e.f64Ne();
        try e.ifVoid();
        try e.f64Const(0);
        try e.ret();
        try e.end();
        try e.localGet(3);
        try e.ret();
        try e.end();
        // boxed: must be string (top16 == 0x7ff9)
        try e.localGet(0);
        try e.i64Const(48);
        try e.i64ShrU();
        try e.i64Const(0x7ff9);
        try e.i64Ne();
        try e.ifVoid();
        try e.f64Const(0);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i32WrapI64();
        try e.localSet(1);
        try e.localGet(1);
        try e.i32Load(4);
        try e.localSet(2);
        // cached?
        try e.localGet(2);
        try e.i32Const(2);
        try e.i32And();
        try e.ifVoid();
        try e.localGet(1);
        try e.f64Load(8);
        try e.localSet(3);
        try e.localGet(3);
        try e.localGet(3);
        try e.f64Ne();
        try e.ifVoid();
        try e.f64Const(0);
        try e.ret();
        try e.end();
        try e.localGet(3);
        try e.ret();
        try e.end();
        // uncached: parse (parse caches itself)
        try e.localGet(1);
        try e.call(parse_str_to_num);
        try e.localSet(3);
        try e.localGet(3);
        try e.localGet(3);
        try e.f64Ne();
        try e.ifVoid();
        try e.f64Const(0);
        try e.ret();
        try e.end();
        try e.localGet(3);
        try e.ret();
        const locals = [_]Vt{ vt_i32, vt_i32, vt_f64 };
        break :blk try addFunc(builder, "$valToNumber", &[_]Vt{vt_i64}, &[_]Vt{vt_f64}, &locals, body.items);
    };

    // ---- $valToBool(v: i64) -> i32 ----
    // locals: 1=ptr 2=len 3=flags 4=data 5=isLatin 6=addr 7=c (i32), 8=tmpIdx (i32), 9=tmpF (f64)
    const val_to_bool = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        const vb_ptr: u32 = 1;
        const vb_len: u32 = 2;
        const vb_flags: u32 = 3;
        const vb_data: u32 = 4;
        const vb_latin: u32 = 5;
        const vb_tmp: u32 = 8;
        const cc = CharCtx{ .data = vb_data, .latin = vb_latin, .addr = 6, .c = 7 };

        try e.localGet(0);
        try e.i64Const(i64Bits(val_true));
        try e.i64Eq();
        try e.ifVoid();
        try e.i32Const(1);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_false));
        try e.i64Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_empty_str));
        try e.i64Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_undefined));
        try e.i64Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_nan));
        try e.i64Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        // number?
        try e.localGet(0);
        try e.i64Const(i64Bits(tag_base));
        try e.i64And();
        try e.i64Const(i64Bits(tag_base));
        try e.i64Ne();
        try e.ifVoid();
        try e.localGet(0);
        try e.f64ReinterpretI64();
        try e.localSet(9);
        try e.localGet(9);
        try e.localGet(9);
        try e.f64Ne();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.localGet(9);
        try e.f64Const(0);
        try e.f64Ne();
        try e.ret();
        try e.end();
        // must be string (top16 == 0x7ff9)
        try e.localGet(0);
        try e.i64Const(48);
        try e.i64ShrU();
        try e.i64Const(0x7ff9);
        try e.i64Ne();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i32WrapI64();
        try e.localSet(vb_ptr);
        try e.localGet(vb_ptr);
        try e.i32Load(0);
        try e.localSet(vb_len);
        try e.localGet(vb_ptr);
        try e.i32Load(4);
        try e.localSet(vb_flags);
        try e.localGet(vb_ptr);
        try e.i32Const(16);
        try e.i32Add();
        try e.localSet(vb_data);
        try e.localGet(vb_flags);
        try e.i32Const(1);
        try e.i32And();
        try e.localSet(vb_latin);
        // Cons rope: O(1) fast paths for len==0 / len>5, else flatten.
        try e.localGet(vb_flags);
        try e.i32Const(@intCast(wstr_flag_cons));
        try e.i32And();
        try e.ifVoid();
        try e.localGet(vb_len);
        try e.i32Eqz();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.localGet(vb_len);
        try e.i32Const(5);
        try e.i32GtU();
        try e.ifVoid();
        try e.i32Const(1);
        try e.ret();
        try e.end();
        try e.localGet(vb_ptr);
        try e.call(str_flatten);
        try e.localSet(vb_ptr);
        try e.localGet(vb_ptr);
        try e.i32Load(0);
        try e.localSet(vb_len);
        try e.localGet(vb_ptr);
        try e.i32Load(4);
        try e.localSet(vb_flags);
        try e.localGet(vb_ptr);
        try e.i32Const(16);
        try e.i32Add();
        try e.localSet(vb_data);
        try e.localGet(vb_flags);
        try e.i32Const(1);
        try e.i32And();
        try e.localSet(vb_latin);
        try e.end();
        try e.localGet(vb_len);
        try e.i32Eqz();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        // len==1 and '0'?
        try e.localGet(vb_len);
        try e.i32Const(1);
        try e.i32Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.localSet(vb_tmp);
        try emitLoadChar(&e, cc, vb_tmp);
        try e.localGet(cc.c);
        try e.i32Const(48);
        try e.i32Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.i32Const(1);
        try e.ret();
        try e.end();
        // len==5 and "false" case-insensitive?
        try e.localGet(vb_len);
        try e.i32Const(5);
        try e.i32Eq();
        try e.ifVoid();
        {
            const word = [_][2]u8{ .{ 102, 70 }, .{ 97, 65 }, .{ 108, 76 }, .{ 115, 83 }, .{ 101, 69 } };
            for (word, 0..) |pair, pos| {
                try e.i32Const(@intCast(pos));
                try e.localSet(vb_tmp);
                try emitLoadChar(&e, cc, vb_tmp);
                try e.localGet(cc.c);
                try e.i32Const(pair[0]);
                try e.i32Eq();
                try e.localGet(cc.c);
                try e.i32Const(pair[1]);
                try e.i32Eq();
                try e.i32Or();
                if (pos > 0) try e.i32And();
            }
        }
        try e.ifVoid();
        try e.i32Const(0);
        try e.ret();
        try e.end();
        try e.i32Const(1);
        try e.ret();
        try e.end();
        try e.i32Const(1);
        try e.ret();

        var locals: [9]Vt = @splat(vt_i32);
        locals[8] = vt_f64;
        break :blk try addFunc(builder, "$valToBool", &[_]Vt{vt_i64}, &[_]Vt{vt_i32}, &locals, body.items);
    };

    // ---- $intToStr(n: i32) -> i64 ----
    // locals: 1=orig 2=ptr 3=data 4=count 5=tmpN 6=digit 7=i 8=j 9=tmpC 10=neg
    const int_to_str = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };
        const is_orig: u32 = 1;
        const is_ptr: u32 = 2;
        const is_data: u32 = 3;
        const is_count: u32 = 4;
        const is_tmpn: u32 = 5;
        const is_dig: u32 = 6;
        const is_i: u32 = 7;
        const is_j: u32 = 8;
        const is_tmpc: u32 = 9;
        const is_neg: u32 = 10;

        if (opts.small_int_table_base) |table_base| {
            // Small-int static table fast path (-128..1023 -> 1152 entries).
            try e.localGet(0);
            try e.i32Const(128);
            try e.i32Add();
            try e.localTee(is_tmpn);
            try e.i32Const(1151);
            try e.i32LeU();
            try e.ifVoid();
            try e.i32Const(@bitCast(table_base));
            try e.localGet(is_tmpn);
            try e.i32Const(2);
            try e.i32Shl();
            try e.i32Add();
            try e.i32Load(0);
            try e.i64ExtendI32U();
            try e.i64Const(i64Bits(tag_str));
            try e.i64Or();
            try e.ret();
            try e.end();
        }

        try e.localGet(0);
        try e.localSet(is_orig);
        try e.localGet(0);
        try e.i32Const(0);
        try e.i32LtS();
        try e.localSet(is_neg);
        // ptr = alloc(27)
        try e.i32Const(27);
        try e.call(alloc_fn);
        try e.localSet(is_ptr);
        try e.localGet(is_ptr);
        try e.i32Const(16);
        try e.i32Add();
        try e.localSet(is_data);
        // n==0 fast path
        try e.localGet(0);
        try e.i32Eqz();
        try e.ifVoid();
        try e.localGet(is_data);
        try e.i32Const(48);
        try e.i32Store8(0);
        try e.localGet(is_ptr);
        try e.i32Const(1);
        try e.i32Store(0);
        try e.localGet(is_ptr);
        try e.i32Const(7);
        try e.i32Store(4);
        try e.localGet(is_ptr);
        try e.f64Const(0);
        try e.f64Store(8);
        try e.localGet(is_ptr);
        try e.i64ExtendI32U();
        try e.i64Const(i64Bits(tag_str));
        try e.i64Or();
        try e.ret();
        try e.end();
        // general path
        try e.i32Const(0);
        try e.localSet(is_count);
        try e.localGet(0);
        try e.localSet(is_tmpn);
        try e.block();
        try e.loop();
        try e.localGet(is_tmpn);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(is_neg);
        try e.ifVoid();
        try e.i32Const(0);
        try e.localGet(is_tmpn);
        try e.i32Const(10);
        try e.i32RemS();
        try e.i32Sub();
        try e.localSet(is_dig);
        try e.else_();
        try e.localGet(is_tmpn);
        try e.i32Const(10);
        try e.i32RemS();
        try e.localSet(is_dig);
        try e.end();
        try e.localGet(is_data);
        try e.localGet(is_count);
        try e.i32Add();
        try e.localGet(is_dig);
        try e.i32Const(48);
        try e.i32Add();
        try e.i32Store8(0);
        try e.localGet(is_count);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(is_count);
        try e.localGet(is_tmpn);
        try e.i32Const(10);
        try e.i32DivS();
        try e.localSet(is_tmpn);
        try e.br(0);
        try e.end();
        try e.end();
        // reverse [0, count)
        try e.i32Const(0);
        try e.localSet(is_i);
        try e.localGet(is_count);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(is_j);
        try e.block();
        try e.loop();
        try e.localGet(is_i);
        try e.localGet(is_j);
        try e.i32GeS();
        try e.brIf(1);
        try e.localGet(is_data);
        try e.localGet(is_i);
        try e.i32Add();
        try e.i32Load8U(0);
        try e.localSet(is_tmpc);
        try e.localGet(is_data);
        try e.localGet(is_i);
        try e.i32Add();
        try e.localGet(is_data);
        try e.localGet(is_j);
        try e.i32Add();
        try e.i32Load8U(0);
        try e.i32Store8(0);
        try e.localGet(is_data);
        try e.localGet(is_j);
        try e.i32Add();
        try e.localGet(is_tmpc);
        try e.i32Store8(0);
        try e.localGet(is_i);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(is_i);
        try e.localGet(is_j);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(is_j);
        try e.br(0);
        try e.end();
        try e.end();
        // if neg: shift right + '-'
        try e.localGet(is_neg);
        try e.ifVoid();
        try e.localGet(is_count);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(is_j);
        try e.block();
        try e.loop();
        try e.localGet(is_j);
        try e.i32Const(0);
        try e.i32LtS();
        try e.brIf(1);
        try e.localGet(is_data);
        try e.localGet(is_j);
        try e.i32Const(1);
        try e.i32Add();
        try e.i32Add();
        try e.localGet(is_data);
        try e.localGet(is_j);
        try e.i32Add();
        try e.i32Load8U(0);
        try e.i32Store8(0);
        try e.localGet(is_j);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(is_j);
        try e.br(0);
        try e.end();
        try e.end();
        try e.localGet(is_data);
        try e.i32Const(45);
        try e.i32Store8(0);
        try e.localGet(is_count);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(is_count);
        try e.end();
        // header
        try e.localGet(is_ptr);
        try e.localGet(is_count);
        try e.i32Store(0);
        try e.localGet(is_ptr);
        try e.i32Const(7);
        try e.i32Store(4);
        try e.localGet(is_ptr);
        try e.localGet(is_orig);
        try e.f64ConvertI32S();
        try e.f64Store(8);
        // return boxed
        try e.localGet(is_ptr);
        try e.i64ExtendI32U();
        try e.i64Const(i64Bits(tag_str));
        try e.i64Or();
        const locals: [10]Vt = @splat(vt_i32);
        break :blk try addFunc(builder, "$intToStr", &[_]Vt{vt_i32}, &[_]Vt{vt_i64}, &locals, body.items);
    };

    // ---- $valToString(v: i64) -> i64 ----
    // locals: 1=x 2=scaled 3=truncScaled (f64), 4=neg 5=u 6=intPart 7=fracPart
    // 8=fracDigits 9=len 10=ptr 11=data 12=pos 13=tmp 14=intLen 15=divisor (i32)
    const static_ptrs = opts.static_strings orelse StaticStringPtrs{};
    const val_to_string = blk: {
        var body = ByteList.empty;
        var e = Emitter{ .alloc = aalloc, .out = &body };

        // isString: (v>>48)==0x7ff9 -> return v
        try e.localGet(0);
        try e.i64Const(48);
        try e.i64ShrU();
        try e.i64Const(0x7ff9);
        try e.i64Eq();
        try e.ifVoid();
        try e.localGet(0);
        try e.ret();
        try e.end();
        // VAL_EMPTY_STR -> return v
        try e.localGet(0);
        try e.i64Const(i64Bits(val_empty_str));
        try e.i64Eq();
        try e.ifVoid();
        try e.localGet(0);
        try e.ret();
        try e.end();
        // singletons -> static strings
        try e.localGet(0);
        try e.i64Const(i64Bits(val_true));
        try e.i64Eq();
        try e.ifVoid();
        try e.i64Const(boxedStr(static_ptrs.true_ptr));
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_false));
        try e.i64Eq();
        try e.ifVoid();
        try e.i64Const(boxedStr(static_ptrs.false_ptr));
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_nan));
        try e.i64Eq();
        try e.ifVoid();
        try e.i64Const(boxedStr(static_ptrs.nan_ptr));
        try e.ret();
        try e.end();
        try e.localGet(0);
        try e.i64Const(i64Bits(val_undefined));
        try e.i64Eq();
        try e.ifVoid();
        try e.i64Const(i64Bits(val_empty_str));
        try e.ret();
        try e.end();
        // number path: x = reinterpret(v)
        try e.localGet(0);
        try e.f64ReinterpretI64();
        try e.localSet(1);
        // NaN (non-canonical payloads) -> "NaN"
        try e.localGet(1);
        try e.localGet(1);
        try e.f64Ne();
        try e.ifVoid();
        try e.i64Const(boxedStr(static_ptrs.nan_ptr));
        try e.ret();
        try e.end();
        // x == 0.0 (covers +0 and -0) -> "0"
        try e.localGet(1);
        try e.f64Const(0);
        try e.f64Eq();
        try e.ifVoid();
        try e.i32Const(0);
        try e.call(int_to_str);
        try e.ret();
        try e.end();
        // +Infinity
        try e.localGet(1);
        try e.f64Const(std.math.inf(f64));
        try e.f64Eq();
        try e.ifVoid();
        try e.i64Const(boxedStr(static_ptrs.inf_ptr));
        try e.ret();
        try e.end();
        // -Infinity
        try e.localGet(1);
        try e.f64Const(-std.math.inf(f64));
        try e.f64Eq();
        try e.ifVoid();
        try e.i64Const(boxedStr(static_ptrs.neg_inf_ptr));
        try e.ret();
        try e.end();
        // integer in i32 range? x == trunc(x) && -2147483648 <= x <= 2147483647
        try e.localGet(1);
        try e.localGet(1);
        try e.f64Trunc();
        try e.f64Eq();
        try e.ifVoid();
        try e.localGet(1);
        try e.f64Const(-2147483648);
        try e.f64Ge();
        try e.localGet(1);
        try e.f64Const(2147483647);
        try e.f64Le();
        try e.i32And();
        try e.ifVoid();
        try e.localGet(1);
        try e.i32TruncF64S();
        try e.call(int_to_str);
        try e.ret();
        try e.end();
        try e.end();

        // Pure-WASM short-decimal fast path: 1-4 decimal places, bit-exact vs String(x).
        // When |x| in [0.0001, 100000): scaled=x*10000 must be integral and round-trip.
        try e.block();
        // range: skip if |x| < 0.0001 or |x| >= 100000
        try e.localGet(1);
        try e.f64Abs();
        try e.f64Const(0.0001);
        try e.f64Lt();
        try e.brIf(0);
        try e.localGet(1);
        try e.f64Abs();
        try e.f64Const(100000);
        try e.f64Ge();
        try e.brIf(0);
        // scaled = x * 10000
        try e.localGet(1);
        try e.f64Const(10000);
        try e.f64Mul();
        try e.localSet(2);
        // truncScaled = trunc(scaled)
        try e.localGet(2);
        try e.f64Trunc();
        try e.localSet(3);
        // scaled == truncScaled?
        try e.localGet(2);
        try e.localGet(3);
        try e.f64Ne();
        try e.brIf(0);
        // truncScaled / 10000 == x?
        try e.localGet(3);
        try e.f64Const(10000);
        try e.f64Div();
        try e.localGet(1);
        try e.f64Ne();
        try e.brIf(0);
        // neg = x < 0
        try e.localGet(1);
        try e.f64Const(0);
        try e.f64Lt();
        try e.localSet(4);
        // u = trunc_s(abs(scaled))
        try e.localGet(2);
        try e.f64Abs();
        try e.i32TruncF64S();
        try e.localSet(5);
        // intPart = u / 10000, fracPart = u % 10000, fracDigits = 4
        try e.localGet(5);
        try e.i32Const(10000);
        try e.i32DivU();
        try e.localSet(6);
        try e.localGet(5);
        try e.i32Const(10000);
        try e.i32RemU();
        try e.localSet(7);
        try e.i32Const(4);
        try e.localSet(8);
        // strip trailing zeros
        try e.block();
        try e.loop();
        try e.localGet(8);
        try e.i32Const(1);
        try e.i32Eq();
        try e.brIf(1);
        try e.localGet(7);
        try e.i32Const(10);
        try e.i32RemU();
        try e.brIf(1);
        try e.localGet(7);
        try e.i32Const(10);
        try e.i32DivU();
        try e.localSet(7);
        try e.localGet(8);
        try e.i32Const(1);
        try e.i32Sub();
        try e.localSet(8);
        try e.br(0);
        try e.end();
        try e.end();
        // intLen: digits of intPart (1 if 0)
        try e.localGet(6);
        try e.i32Eqz();
        try e.ifVoid();
        try e.i32Const(1);
        try e.localSet(14);
        try e.else_();
        try e.i32Const(0);
        try e.localSet(14);
        try e.localGet(6);
        try e.localSet(13);
        try e.block();
        try e.loop();
        try e.localGet(13);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(14);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(14);
        try e.localGet(13);
        try e.i32Const(10);
        try e.i32DivU();
        try e.localSet(13);
        try e.br(0);
        try e.end();
        try e.end();
        try e.end();
        // len = intLen + fracDigits + 1 + neg
        try e.localGet(14);
        try e.localGet(8);
        try e.i32Add();
        try e.i32Const(1);
        try e.i32Add();
        try e.localGet(4);
        try e.i32Add();
        try e.localSet(9);
        // ptr = alloc(16 + len); data = ptr + 16; header; numCache = x
        try e.localGet(9);
        try e.i32Const(16);
        try e.i32Add();
        try e.call(alloc_fn);
        try e.localSet(10);
        try e.localGet(10);
        try e.i32Const(16);
        try e.i32Add();
        try e.localSet(11);
        try e.localGet(10);
        try e.localGet(9);
        try e.i32Store(0);
        try e.localGet(10);
        try e.i32Const(7);
        try e.i32Store(4);
        try e.localGet(10);
        try e.localGet(1);
        try e.f64Store(8);
        try e.i32Const(0);
        try e.localSet(12);
        // optional '-'
        try e.localGet(4);
        try e.ifVoid();
        try e.localGet(11);
        try e.localGet(12);
        try e.i32Add();
        try e.i32Const(45);
        try e.i32Store8(0);
        try e.localGet(12);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(12);
        try e.end();
        // divisor = 10^(intLen-1)
        try e.i32Const(1);
        try e.localSet(15);
        try e.i32Const(1);
        try e.localSet(13);
        try e.block();
        try e.loop();
        try e.localGet(13);
        try e.localGet(14);
        try e.i32GeU();
        try e.brIf(1);
        try e.localGet(15);
        try e.i32Const(10);
        try e.i32Mul();
        try e.localSet(15);
        try e.localGet(13);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(13);
        try e.br(0);
        try e.end();
        try e.end();
        // write int digits
        try e.block();
        try e.loop();
        try e.localGet(15);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(6);
        try e.localGet(15);
        try e.i32DivU();
        try e.localSet(13);
        try e.localGet(11);
        try e.localGet(12);
        try e.i32Add();
        try e.localGet(13);
        try e.i32Const(48);
        try e.i32Add();
        try e.i32Store8(0);
        try e.localGet(12);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(12);
        try e.localGet(6);
        try e.localGet(15);
        try e.i32RemU();
        try e.localSet(6);
        try e.localGet(15);
        try e.i32Const(10);
        try e.i32DivU();
        try e.localSet(15);
        try e.br(0);
        try e.end();
        try e.end();
        // '.'
        try e.localGet(11);
        try e.localGet(12);
        try e.i32Add();
        try e.i32Const(46);
        try e.i32Store8(0);
        try e.localGet(12);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(12);
        // frac divisor = 10^(fracDigits-1)
        try e.i32Const(1);
        try e.localSet(15);
        try e.i32Const(1);
        try e.localSet(13);
        try e.block();
        try e.loop();
        try e.localGet(13);
        try e.localGet(8);
        try e.i32GeU();
        try e.brIf(1);
        try e.localGet(15);
        try e.i32Const(10);
        try e.i32Mul();
        try e.localSet(15);
        try e.localGet(13);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(13);
        try e.br(0);
        try e.end();
        try e.end();
        // write frac digits (zero-padded)
        try e.block();
        try e.loop();
        try e.localGet(15);
        try e.i32Eqz();
        try e.brIf(1);
        try e.localGet(7);
        try e.localGet(15);
        try e.i32DivU();
        try e.localSet(13);
        try e.localGet(11);
        try e.localGet(12);
        try e.i32Add();
        try e.localGet(13);
        try e.i32Const(48);
        try e.i32Add();
        try e.i32Store8(0);
        try e.localGet(12);
        try e.i32Const(1);
        try e.i32Add();
        try e.localSet(12);
        try e.localGet(7);
        try e.localGet(15);
        try e.i32RemU();
        try e.localSet(7);
        try e.localGet(15);
        try e.i32Const(10);
        try e.i32DivU();
        try e.localSet(15);
        try e.br(0);
        try e.end();
        try e.end();
        // return boxed WStr
        try e.localGet(10);
        try e.i64ExtendI32U();
        try e.i64Const(i64Bits(tag_str));
        try e.i64Or();
        try e.ret();
        try e.end();

        // non-integer / out-of-range
        if (opts.format_f64_func_idx) |fidx| {
            try e.localGet(1);
            try e.call(fidx);
            try e.ret();
        } else {
            try e.localGet(1);
            try e.i32TruncF64S();
            try e.call(int_to_str);
        }

        var locals: [15]Vt = @splat(vt_i32);
        locals[0] = vt_f64;
        locals[1] = vt_f64;
        locals[2] = vt_f64;
        break :blk try addFunc(builder, "$valToString", &[_]Vt{vt_i64}, &[_]Vt{vt_i64}, &locals, body.items);
    };

    return .{
        .heap_ptr = heap_ptr,
        .cur_target_var_base = cur_target_var_base,
        .alloc = alloc_fn,
        .str_flatten = str_flatten,
        .num_canonical = num_canonical,
        .parse_str_to_num = parse_str_to_num,
        .val_to_number = val_to_number,
        .val_to_bool = val_to_bool,
        .int_to_str = int_to_str,
        .val_to_string = val_to_string,
    };
}

test "boxString uses TAG_STR" {
    try std.testing.expectEqual(@as(u64, 0x7FF9_0000_0000_0000) | 0x1234, boxString(0x1234));
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0000), tag_base);
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0000), val_nan);
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0001), val_false);
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0002), val_true);
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0003), val_empty_str);
    try std.testing.expectEqual(@as(u64, 0x7FF8_0000_0000_0004), val_undefined);
}

test "emitter LEB128 and memarg bytes" {
    const alloc = std.testing.allocator;
    var list = ByteList.empty;
    defer list.deinit(alloc);
    var e = Emitter{ .alloc = alloc, .out = &list };
    try e.i32Const(-8);
    try std.testing.expectEqualSlices(u8, &.{ 0x41, 0x78 }, list.items);
    list.clearRetainingCapacity();
    try e.i32Const(65535);
    try std.testing.expectEqualSlices(u8, &.{ 0x41, 0xff, 0xff, 0x03 }, list.items);
    list.clearRetainingCapacity();
    try e.i64Const(-1);
    try std.testing.expectEqualSlices(u8, &.{ 0x42, 0x7f }, list.items);
    list.clearRetainingCapacity();
    try e.f64Const(1.0);
    try std.testing.expectEqualSlices(u8, &.{ 0x44, 0, 0, 0, 0, 0, 0, 0xf0, 0x3f }, list.items);
    list.clearRetainingCapacity();
    try e.i32Load(24);
    try std.testing.expectEqualSlices(u8, &.{ 0x28, 0x02, 24 }, list.items);
    list.clearRetainingCapacity();
    try e.localGet(300);
    try std.testing.expectEqualSlices(u8, &.{ 0x20, 0xac, 0x02 }, list.items);
}
