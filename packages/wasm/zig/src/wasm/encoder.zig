//! WASM binary encoder: LEB128 primitives, instruction helpers, and
//! `WasmModuleBuilder` (type/import/function/memory/global/export/code/data
//! sections, in that order).
//!
//! Port of `packages/wasm/src/wasm/encoder.ts`. The TypeScript source has
//! no table/element sections, no `FuncBodyBuilder`, and no SIMD opcodes, so
//! none are added here; the bulk-memory `memory.copy` / `memory.fill`
//! instructions (memory 0 only) are added because the emitted runtimes use
//! them for block copies. Instruction helpers return freshly allocated byte
//! slices (caller owns them); concatenating them into a function body is
//! done by the caller.

const std = @import("std");
const Allocator = std.mem.Allocator;

pub const Error = error{
    InvalidValType,
    InvalidMemoryLimits,
};

/// WASM value-type bytes. `void_` is the empty block type (`0x40`).
pub const ValType = struct {
    pub const @"i32": u8 = 0x7f;
    pub const @"i64": u8 = 0x7e;
    pub const @"f32": u8 = 0x7d;
    pub const @"f64": u8 = 0x7c;
    pub const void_: u8 = 0x40;
};

fn isValTypeByte(value: u8) bool {
    return value == ValType.i32 or value == ValType.i64 or value == ValType.f32 or value == ValType.f64 or value == ValType.void_;
}

fn assertValType(value: u8) Error!void {
    if (!isValTypeByte(value)) return error.InvalidValType;
}

/// WASM opcode bytes. Keyword-colliding names get a trailing underscore
/// (`if_`, `else_`, `return_`).
pub const Op = struct {
    pub const unreachable_: u8 = 0x00;
    pub const nop: u8 = 0x01;
    pub const block: u8 = 0x02;
    pub const loop: u8 = 0x03;
    pub const if_: u8 = 0x04;
    pub const else_: u8 = 0x05;
    pub const end: u8 = 0x0b;
    pub const br: u8 = 0x0c;
    pub const br_if: u8 = 0x0d;
    pub const br_table: u8 = 0x0e;
    pub const return_: u8 = 0x0f;
    pub const call: u8 = 0x10;
    pub const drop: u8 = 0x1a;
    pub const select: u8 = 0x1b;
    pub const localGet: u8 = 0x20;
    pub const localSet: u8 = 0x21;
    pub const localTee: u8 = 0x22;
    pub const globalGet: u8 = 0x23;
    pub const globalSet: u8 = 0x24;
    pub const i32Load: u8 = 0x28;
    pub const i64Load: u8 = 0x29;
    pub const f64Load: u8 = 0x2b;
    pub const i32Load8U: u8 = 0x2d;
    pub const i32Load16U: u8 = 0x2f;
    pub const i32Store: u8 = 0x36;
    pub const i64Store: u8 = 0x37;
    pub const f64Store: u8 = 0x39;
    pub const i32Store8: u8 = 0x3a;
    pub const i32Store16: u8 = 0x3b;
    pub const memorySize: u8 = 0x3f;
    pub const memoryGrow: u8 = 0x40;
    /// `0xFC`-prefixed bulk-memory opcodes: the prefix byte, then the
    /// sub-opcode ULEB128 (`memoryCopySub` for `memory.copy`,
    /// `memoryFillSub` for `memory.fill`), then memory index 0 operand(s).
    pub const memoryCopyPrefix: u8 = 0xfc;
    pub const memoryCopySub: u8 = 0x0a;
    pub const memoryFillSub: u8 = 0x0b;
    pub const i32Const: u8 = 0x41;
    pub const i64Const: u8 = 0x42;
    pub const f64Const: u8 = 0x44;
    pub const i32Eqz: u8 = 0x45;
    pub const i32Eq: u8 = 0x46;
    pub const i32Ne: u8 = 0x47;
    pub const i32LtS: u8 = 0x48;
    pub const i32LtU: u8 = 0x49;
    pub const i32GtS: u8 = 0x4a;
    pub const i32GtU: u8 = 0x4b;
    pub const i32LeS: u8 = 0x4c;
    pub const i32LeU: u8 = 0x4d;
    pub const i32GeS: u8 = 0x4e;
    pub const i32GeU: u8 = 0x4f;
    pub const i64Eqz: u8 = 0x50;
    pub const i64Eq: u8 = 0x51;
    pub const i64Ne: u8 = 0x52;
    pub const f64Eq: u8 = 0x61;
    pub const f64Ne: u8 = 0x62;
    pub const f64Lt: u8 = 0x63;
    pub const f64Gt: u8 = 0x64;
    pub const f64Le: u8 = 0x65;
    pub const f64Ge: u8 = 0x66;
    pub const i32Add: u8 = 0x6a;
    pub const i32Sub: u8 = 0x6b;
    pub const i32Mul: u8 = 0x6c;
    pub const i32DivS: u8 = 0x6d;
    pub const i32DivU: u8 = 0x6e;
    pub const i32RemS: u8 = 0x6f;
    pub const i32RemU: u8 = 0x70;
    pub const i32And: u8 = 0x71;
    pub const i32Or: u8 = 0x72;
    pub const i32Xor: u8 = 0x73;
    pub const i32Shl: u8 = 0x74;
    pub const i32ShrS: u8 = 0x75;
    pub const i32ShrU: u8 = 0x76;
    pub const i64Add: u8 = 0x7c;
    pub const i64Sub: u8 = 0x7d;
    pub const i64Mul: u8 = 0x7e;
    pub const i64And: u8 = 0x83;
    pub const i64Or: u8 = 0x84;
    pub const i64Xor: u8 = 0x85;
    pub const i64Shl: u8 = 0x86;
    pub const i64ShrS: u8 = 0x87;
    pub const i64ShrU: u8 = 0x88;
    pub const f64Abs: u8 = 0x99;
    pub const f64Neg: u8 = 0x9a;
    pub const f64Ceil: u8 = 0x9b;
    pub const f64Floor: u8 = 0x9c;
    pub const f64Trunc: u8 = 0x9d;
    pub const f64Nearest: u8 = 0x9e;
    pub const f64Sqrt: u8 = 0x9f;
    pub const f64Add: u8 = 0xa0;
    pub const f64Sub: u8 = 0xa1;
    pub const f64Mul: u8 = 0xa2;
    pub const f64Div: u8 = 0xa3;
    pub const i32WrapI64: u8 = 0xa7;
    pub const i32TruncF64S: u8 = 0xaa;
    pub const i64ExtendI32S: u8 = 0xac;
    pub const i64ExtendI32U: u8 = 0xad;
    pub const f64ConvertI32S: u8 = 0xb7;
    pub const f64ConvertI32U: u8 = 0xb8;
    pub const f64ConvertI64U: u8 = 0xba;
    pub const i64ReinterpretF64: u8 = 0xbd;
    pub const f64ReinterpretI64: u8 = 0xbf;
};

const section_id = struct {
    const type_: u8 = 1;
    const import_: u8 = 2;
    const function_: u8 = 3;
    const memory: u8 = 5;
    const global: u8 = 6;
    const export_: u8 = 7;
    const code: u8 = 10;
    const data: u8 = 11;
};

const export_kind = struct {
    const func: u8 = 0x00;
    const memory: u8 = 0x02;
    const global: u8 = 0x03;
};

fn appendU32(list: *std.ArrayList(u8), allocator: Allocator, value: u32) !void {
    var remaining = value;
    while (true) {
        var byte: u8 = @intCast(remaining & 0x7f);
        remaining >>= 7;
        if (remaining != 0) byte |= 0x80;
        try list.append(allocator, byte);
        if (remaining == 0) break;
    }
}

fn appendS32(list: *std.ArrayList(u8), allocator: Allocator, value: i32) !void {
    var remaining = value;
    while (true) {
        var byte: u8 = @intCast(remaining & 0x7f);
        remaining >>= 7;
        const sign_bit_set = (byte & 0x40) != 0;
        if ((remaining == 0 and !sign_bit_set) or (remaining == -1 and sign_bit_set)) {
            try list.append(allocator, byte);
            break;
        }
        byte |= 0x80;
        try list.append(allocator, byte);
    }
}

fn appendS64(list: *std.ArrayList(u8), allocator: Allocator, value: i64) !void {
    var remaining = value;
    while (true) {
        var byte: u8 = @intCast(remaining & 0x7f);
        remaining >>= 7;
        const sign_bit_set = (byte & 0x40) != 0;
        if ((remaining == 0 and !sign_bit_set) or (remaining == -1 and sign_bit_set)) {
            try list.append(allocator, byte);
            break;
        }
        byte |= 0x80;
        try list.append(allocator, byte);
    }
}

fn appendF64(list: *std.ArrayList(u8), allocator: Allocator, value: f64) !void {
    var buf: [8]u8 = undefined;
    std.mem.writeInt(u64, &buf, @bitCast(value), .little);
    try list.appendSlice(allocator, &buf);
}

fn appendString(list: *std.ArrayList(u8), allocator: Allocator, value: []const u8) !void {
    try appendU32(list, allocator, @intCast(value.len));
    try list.appendSlice(allocator, value);
}

fn appendSection(list: *std.ArrayList(u8), allocator: Allocator, id: u8, payload: []const u8) !void {
    try list.append(allocator, id);
    try appendU32(list, allocator, @intCast(payload.len));
    try list.appendSlice(allocator, payload);
}

pub fn encodeU32(allocator: Allocator, value: u32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendU32(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}

pub fn encodeS32(allocator: Allocator, value: i32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendS32(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}

pub fn encodeS64(allocator: Allocator, value: i64) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendS64(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}

pub fn encodeF64(value: f64) [8]u8 {
    var buf: [8]u8 = undefined;
    std.mem.writeInt(u64, &buf, @bitCast(value), .little);
    return buf;
}

pub fn encodeString(allocator: Allocator, value: []const u8) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendString(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}

/// Length-prefixed vector of byte-string items (the TS `encodeVec` form
/// taking `number[][]`).
pub fn encodeVec(allocator: Allocator, items: []const []const u8) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendU32(&list, allocator, @intCast(items.len));
    for (items) |item| try list.appendSlice(allocator, item);
    return list.toOwnedSlice(allocator);
}

/// Length-prefixed vector of single bytes (the TS `encodeVec` form taking
/// `number[]`, e.g. valtype lists).
pub fn encodeByteVec(allocator: Allocator, items: []const u8) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendU32(&list, allocator, @intCast(items.len));
    try list.appendSlice(allocator, items);
    return list.toOwnedSlice(allocator);
}

pub fn encodeSection(allocator: Allocator, id: u8, payload: []const u8) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try appendSection(&list, allocator, id, payload);
    return list.toOwnedSlice(allocator);
}

pub fn encodeBlockType(allocator: Allocator, block_type: i32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    if (block_type < 0) {
        try list.append(allocator, @intCast(block_type & 0xff));
    } else if (block_type <= std.math.maxInt(u8) and isValTypeByte(@intCast(block_type))) {
        try list.append(allocator, @intCast(block_type & 0xff));
    } else {
        try appendS32(&list, allocator, block_type);
    }
    return list.toOwnedSlice(allocator);
}

fn op0(allocator: Allocator, opcode: u8) ![]u8 {
    const out = try allocator.alloc(u8, 1);
    out[0] = opcode;
    return out;
}

fn opU32(allocator: Allocator, opcode: u8, operand: u32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, opcode);
    try appendU32(&list, allocator, operand);
    return list.toOwnedSlice(allocator);
}

pub fn unreachable_(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.unreachable_);
}
pub fn nop(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.nop);
}
pub fn block(allocator: Allocator, block_type: i32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.block);
    try appendBlockType(&list, allocator, block_type);
    return list.toOwnedSlice(allocator);
}
pub fn loop(allocator: Allocator, block_type: i32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.loop);
    try appendBlockType(&list, allocator, block_type);
    return list.toOwnedSlice(allocator);
}
pub fn if_(allocator: Allocator, block_type: i32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.if_);
    try appendBlockType(&list, allocator, block_type);
    return list.toOwnedSlice(allocator);
}
pub fn else_(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.else_);
}
pub fn end(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.end);
}
pub fn br(allocator: Allocator, depth: u32) ![]u8 {
    return opU32(allocator, Op.br, depth);
}
pub fn br_if(allocator: Allocator, depth: u32) ![]u8 {
    return opU32(allocator, Op.br_if, depth);
}
pub fn brTable(allocator: Allocator, targets: []const u32, default_target: u32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.br_table);
    try appendU32(&list, allocator, @intCast(targets.len));
    for (targets) |target| try appendU32(&list, allocator, target);
    try appendU32(&list, allocator, default_target);
    return list.toOwnedSlice(allocator);
}
pub fn return_(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.return_);
}
pub fn call(allocator: Allocator, func_idx: u32) ![]u8 {
    return opU32(allocator, Op.call, func_idx);
}
pub fn drop(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.drop);
}
pub fn select(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.select);
}

fn appendBlockType(list: *std.ArrayList(u8), allocator: Allocator, block_type: i32) !void {
    if (block_type < 0) {
        try list.append(allocator, @intCast(block_type & 0xff));
    } else if (block_type <= std.math.maxInt(u8) and isValTypeByte(@intCast(block_type))) {
        try list.append(allocator, @intCast(block_type & 0xff));
    } else {
        try appendS32(list, allocator, block_type);
    }
}

fn opMem(allocator: Allocator, opcode: u8, offset: u32, align_: u32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, opcode);
    try appendU32(&list, allocator, align_);
    try appendU32(&list, allocator, offset);
    return list.toOwnedSlice(allocator);
}

pub fn i32Load(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i32Load, offset, 2);
}
pub fn i64Load(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i64Load, offset, 3);
}
pub fn f64Load(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.f64Load, offset, 3);
}
pub fn i32Load8U(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i32Load8U, offset, 0);
}
pub fn i32Load16U(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i32Load16U, offset, 1);
}
pub fn i32Store(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i32Store, offset, 2);
}
pub fn i64Store(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i64Store, offset, 3);
}
pub fn f64Store(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.f64Store, offset, 3);
}
pub fn i32Store8(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i32Store8, offset, 0);
}
pub fn i32Store16(allocator: Allocator, offset: u32) ![]u8 {
    return opMem(allocator, Op.i32Store16, offset, 1);
}
pub fn memorySize(allocator: Allocator) ![]u8 {
    const out = try allocator.alloc(u8, 2);
    out[0] = Op.memorySize;
    out[1] = 0x00;
    return out;
}
pub fn memoryGrow(allocator: Allocator) ![]u8 {
    const out = try allocator.alloc(u8, 2);
    out[0] = Op.memoryGrow;
    out[1] = 0x00;
    return out;
}
/// `memory.copy` (dst_mem=0, src_mem=0): pops dest, src, len (all i32);
/// overlapping regions behave as if copied via a temporary (`memmove`).
pub fn memoryCopy(allocator: Allocator) ![]u8 {
    return allocator.dupe(u8, &.{ Op.memoryCopyPrefix, Op.memoryCopySub, 0x00, 0x00 });
}
/// `memory.fill` (mem=0): pops dest, byte value, len (all i32).
pub fn memoryFill(allocator: Allocator) ![]u8 {
    return allocator.dupe(u8, &.{ Op.memoryCopyPrefix, Op.memoryFillSub, 0x00 });
}
pub fn localGet(allocator: Allocator, idx: u32) ![]u8 {
    return opU32(allocator, Op.localGet, idx);
}
pub fn localSet(allocator: Allocator, idx: u32) ![]u8 {
    return opU32(allocator, Op.localSet, idx);
}
pub fn localTee(allocator: Allocator, idx: u32) ![]u8 {
    return opU32(allocator, Op.localTee, idx);
}
pub fn globalGet(allocator: Allocator, idx: u32) ![]u8 {
    return opU32(allocator, Op.globalGet, idx);
}
pub fn globalSet(allocator: Allocator, idx: u32) ![]u8 {
    return opU32(allocator, Op.globalSet, idx);
}
pub fn i32Const(allocator: Allocator, value: i32) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.i32Const);
    try appendS32(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}
pub fn i64Const(allocator: Allocator, value: i64) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.i64Const);
    try appendS64(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}
pub fn f64Const(allocator: Allocator, value: f64) ![]u8 {
    var list: std.ArrayList(u8) = .empty;
    errdefer list.deinit(allocator);
    try list.append(allocator, Op.f64Const);
    try appendF64(&list, allocator, value);
    return list.toOwnedSlice(allocator);
}

pub fn i32Eqz(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Eqz);
}
pub fn i32Eq(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Eq);
}
pub fn i32Ne(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Ne);
}
pub fn i32LtS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32LtS);
}
pub fn i32LtU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32LtU);
}
pub fn i32GtS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32GtS);
}
pub fn i32GtU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32GtU);
}
pub fn i32LeS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32LeS);
}
pub fn i32LeU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32LeU);
}
pub fn i32GeS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32GeS);
}
pub fn i32GeU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32GeU);
}
pub fn i64Eqz(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Eqz);
}
pub fn i64Eq(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Eq);
}
pub fn i64Ne(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Ne);
}
pub fn i32Add(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Add);
}
pub fn i32Sub(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Sub);
}
pub fn i32Mul(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Mul);
}
pub fn i32DivS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32DivS);
}
pub fn i32DivU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32DivU);
}
pub fn i32RemS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32RemS);
}
pub fn i32RemU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32RemU);
}
pub fn i32And(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32And);
}
pub fn i32Or(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Or);
}
pub fn i32Xor(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Xor);
}
pub fn i32Shl(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32Shl);
}
pub fn i32ShrS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32ShrS);
}
pub fn i32ShrU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32ShrU);
}
pub fn i64Add(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Add);
}
pub fn i64Sub(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Sub);
}
pub fn i64Mul(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Mul);
}
pub fn i64And(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64And);
}
pub fn i64Or(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Or);
}
pub fn i64Xor(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Xor);
}
pub fn i64Shl(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64Shl);
}
pub fn i64ShrS(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64ShrS);
}
pub fn i64ShrU(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64ShrU);
}
pub fn f64Eq(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Eq);
}
pub fn f64Ne(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Ne);
}
pub fn f64Lt(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Lt);
}
pub fn f64Gt(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Gt);
}
pub fn f64Le(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Le);
}
pub fn f64Ge(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Ge);
}
pub fn f64Add(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Add);
}
pub fn f64Sub(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Sub);
}
pub fn f64Mul(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Mul);
}
pub fn f64Div(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Div);
}
pub fn f64Abs(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Abs);
}
pub fn f64Neg(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Neg);
}
pub fn f64Ceil(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Ceil);
}
pub fn f64Floor(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Floor);
}
pub fn f64Trunc(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Trunc);
}
pub fn f64Nearest(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Nearest);
}
pub fn f64Sqrt(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64Sqrt);
}
pub fn i32WrapI64(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32WrapI64);
}
pub fn i32TruncF64S(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i32TruncF64S);
}
pub fn i64ExtendI32S(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64ExtendI32S);
}
pub fn i64ExtendI32U(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64ExtendI32U);
}
pub fn f64ConvertI32S(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64ConvertI32S);
}
pub fn f64ConvertI32U(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64ConvertI32U);
}
pub fn f64ConvertI64U(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64ConvertI64U);
}
pub fn i64ReinterpretF64(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.i64ReinterpretF64);
}
pub fn f64ReinterpretI64(allocator: Allocator) ![]u8 {
    return op0(allocator, Op.f64ReinterpretI64);
}

pub const FuncType = struct {
    params: []u8,
    results: []u8,
};

pub const FuncImport = struct {
    module: []const u8,
    name: []const u8,
    type_idx: u32,
};

pub const DefinedFunc = struct {
    type_idx: u32,
    locals: []u8,
    body: []u8,
};

pub const MemoryDef = struct {
    min_pages: u32,
    max_pages: ?u32,
};

pub const GlobalDef = struct {
    type_: u8,
    mutable: bool,
    init_expr: []u8,
};

pub const DataSegmentDef = struct {
    offset: u32,
    bytes: []u8,
};

pub const ExportDef = struct {
    name: []const u8,
    kind: u8,
    index: u32,
};

fn appendLocals(list: *std.ArrayList(u8), allocator: Allocator, locals: []const u8) !void {
    // Run-length compress consecutive equal types into (count, type) groups.
    var groups: std.ArrayList(struct { count: u32, type_: u8 }) = .empty;
    defer groups.deinit(allocator);
    for (locals) |local_type| {
        try assertValType(local_type);
        if (groups.items.len > 0 and groups.items[groups.items.len - 1].type_ == local_type) {
            groups.items[groups.items.len - 1].count += 1;
        } else {
            try groups.append(allocator, .{ .count = 1, .type_ = local_type });
        }
    }
    try appendU32(list, allocator, @intCast(groups.items.len));
    for (groups.items) |group| {
        try appendU32(list, allocator, group.count);
        try list.append(allocator, group.type_);
    }
}

pub const WasmModuleBuilder = struct {
    const Self = @This();

    allocator: Allocator,
    types: std.ArrayList(FuncType) = .empty,
    imports: std.ArrayList(FuncImport) = .empty,
    defined_funcs: std.ArrayList(DefinedFunc) = .empty,
    memories: std.ArrayList(MemoryDef) = .empty,
    globals: std.ArrayList(GlobalDef) = .empty,
    data_segments: std.ArrayList(DataSegmentDef) = .empty,
    exports: std.ArrayList(ExportDef) = .empty,
    next_func_idx: u32 = 0,

    pub fn init(allocator: Allocator) Self {
        return .{ .allocator = allocator };
    }

    pub fn deinit(self: *Self) void {
        const allocator = self.allocator;
        for (self.types.items) |t| {
            allocator.free(t.params);
            allocator.free(t.results);
        }
        self.types.deinit(allocator);
        for (self.imports.items) |imp| {
            allocator.free(imp.module);
            allocator.free(imp.name);
        }
        self.imports.deinit(allocator);
        for (self.defined_funcs.items) |func| {
            allocator.free(func.locals);
            allocator.free(func.body);
        }
        self.defined_funcs.deinit(allocator);
        self.memories.deinit(allocator);
        for (self.globals.items) |g| allocator.free(g.init_expr);
        self.globals.deinit(allocator);
        for (self.data_segments.items) |seg| allocator.free(seg.bytes);
        self.data_segments.deinit(allocator);
        for (self.exports.items) |exp| allocator.free(exp.name);
        self.exports.deinit(allocator);
    }

    pub fn addType(self: *Self, params: []const u8, results: []const u8) !u32 {
        for (params) |param| try assertValType(param);
        for (results) |result| try assertValType(result);
        for (self.types.items, 0..) |t, idx| {
            if (std.mem.eql(u8, t.params, params) and std.mem.eql(u8, t.results, results)) {
                return @intCast(idx);
            }
        }
        const type_idx: u32 = @intCast(self.types.items.len);
        const params_copy = try self.allocator.dupe(u8, params);
        errdefer self.allocator.free(params_copy);
        const results_copy = try self.allocator.dupe(u8, results);
        errdefer self.allocator.free(results_copy);
        try self.types.append(self.allocator, .{ .params = params_copy, .results = results_copy });
        return type_idx;
    }

    pub fn addImportFunc(self: *Self, module: []const u8, name: []const u8, params: []const u8, results: []const u8) !u32 {
        const type_idx = try self.addType(params, results);
        const func_idx = self.next_func_idx;
        self.next_func_idx += 1;
        const module_copy = try self.allocator.dupe(u8, module);
        errdefer self.allocator.free(module_copy);
        const name_copy = try self.allocator.dupe(u8, name);
        errdefer self.allocator.free(name_copy);
        try self.imports.append(self.allocator, .{ .module = module_copy, .name = name_copy, .type_idx = type_idx });
        return func_idx;
    }

    pub fn addMemory(self: *Self, min_pages: u32, max_pages: ?u32, export_name: ?[]const u8) !void {
        if (max_pages) |max| {
            if (max < min_pages) return error.InvalidMemoryLimits;
        }
        const index: u32 = @intCast(self.memories.items.len);
        try self.memories.append(self.allocator, .{ .min_pages = min_pages, .max_pages = max_pages });
        if (export_name) |name| {
            try self.pushExport(name, export_kind.memory, index);
        }
    }

    pub fn addGlobal(self: *Self, type_: u8, mutable: bool, init_expr: []const u8, export_name: ?[]const u8) !u32 {
        try assertValType(type_);
        const index: u32 = @intCast(self.globals.items.len);
        const init_copy = try self.allocator.dupe(u8, init_expr);
        errdefer self.allocator.free(init_copy);
        try self.globals.append(self.allocator, .{ .type_ = type_, .mutable = mutable, .init_expr = init_copy });
        if (export_name) |name| {
            try self.pushExport(name, export_kind.global, index);
        }
        return index;
    }

    pub fn addDataSegment(self: *Self, offset: u32, bytes: []const u8) !void {
        const copy = try self.allocator.dupe(u8, bytes);
        errdefer self.allocator.free(copy);
        try self.data_segments.append(self.allocator, .{ .offset = offset, .bytes = copy });
    }

    pub fn addFunction(self: *Self, name: ?[]const u8, params: []const u8, results: []const u8, locals: []const u8, body: []const u8, export_name: ?[]const u8) !u32 {
        const type_idx = try self.addType(params, results);
        const func_idx = self.next_func_idx;
        self.next_func_idx += 1;
        // Validate locals the same way code emission does.
        for (locals) |local_type| try assertValType(local_type);
        const locals_copy = try self.allocator.dupe(u8, locals);
        errdefer self.allocator.free(locals_copy);
        const body_copy = try self.allocator.dupe(u8, body);
        errdefer self.allocator.free(body_copy);
        try self.defined_funcs.append(self.allocator, .{ .type_idx = type_idx, .locals = locals_copy, .body = body_copy });
        const effective_export_name = export_name orelse name;
        if (effective_export_name) |exp_name| {
            try self.pushExport(exp_name, export_kind.func, func_idx);
        }
        return func_idx;
    }

    fn pushExport(self: *Self, name: []const u8, kind: u8, index: u32) !void {
        const copy = try self.allocator.dupe(u8, name);
        errdefer self.allocator.free(copy);
        try self.exports.append(self.allocator, .{ .name = copy, .kind = kind, .index = index });
    }

    pub fn build(self: *Self) ![]u8 {
        const allocator = self.allocator;
        var out: std.ArrayList(u8) = .empty;
        errdefer out.deinit(allocator);
        try out.appendSlice(allocator, &[_]u8{ 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 });

        if (self.types.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.types.items.len));
            for (self.types.items) |t| {
                try payload.append(allocator, 0x60);
                try appendU32(&payload, allocator, @intCast(t.params.len));
                try payload.appendSlice(allocator, t.params);
                try appendU32(&payload, allocator, @intCast(t.results.len));
                try payload.appendSlice(allocator, t.results);
            }
            try appendSection(&out, allocator, section_id.type_, payload.items);
        }

        if (self.imports.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.imports.items.len));
            for (self.imports.items) |imp| {
                try appendString(&payload, allocator, imp.module);
                try appendString(&payload, allocator, imp.name);
                try payload.append(allocator, export_kind.func);
                try appendU32(&payload, allocator, imp.type_idx);
            }
            try appendSection(&out, allocator, section_id.import_, payload.items);
        }

        if (self.defined_funcs.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.defined_funcs.items.len));
            for (self.defined_funcs.items) |func| {
                try appendU32(&payload, allocator, func.type_idx);
            }
            try appendSection(&out, allocator, section_id.function_, payload.items);
        }

        if (self.memories.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.memories.items.len));
            for (self.memories.items) |memory| {
                try payload.append(allocator, if (memory.max_pages == null) @as(u8, 0x00) else 0x01);
                try appendU32(&payload, allocator, memory.min_pages);
                if (memory.max_pages) |max_pages| try appendU32(&payload, allocator, max_pages);
            }
            try appendSection(&out, allocator, section_id.memory, payload.items);
        }

        if (self.globals.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.globals.items.len));
            for (self.globals.items) |g| {
                try payload.append(allocator, g.type_);
                try payload.append(allocator, if (g.mutable) @as(u8, 0x01) else 0x00);
                try payload.appendSlice(allocator, g.init_expr);
                try payload.append(allocator, Op.end);
            }
            try appendSection(&out, allocator, section_id.global, payload.items);
        }

        if (self.exports.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.exports.items.len));
            for (self.exports.items) |exp| {
                try appendString(&payload, allocator, exp.name);
                try payload.append(allocator, exp.kind);
                try appendU32(&payload, allocator, exp.index);
            }
            try appendSection(&out, allocator, section_id.export_, payload.items);
        }

        if (self.defined_funcs.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.defined_funcs.items.len));
            for (self.defined_funcs.items) |func| {
                var locals_bytes: std.ArrayList(u8) = .empty;
                defer locals_bytes.deinit(allocator);
                try appendLocals(&locals_bytes, allocator, func.locals);
                const body_len: u32 = @intCast(locals_bytes.items.len + func.body.len + 1);
                try appendU32(&payload, allocator, body_len);
                try payload.appendSlice(allocator, locals_bytes.items);
                try payload.appendSlice(allocator, func.body);
                try payload.append(allocator, Op.end);
            }
            try appendSection(&out, allocator, section_id.code, payload.items);
        }

        if (self.data_segments.items.len > 0) {
            var payload: std.ArrayList(u8) = .empty;
            defer payload.deinit(allocator);
            try appendU32(&payload, allocator, @intCast(self.data_segments.items.len));
            for (self.data_segments.items) |seg| {
                try payload.append(allocator, 0x00);
                try payload.append(allocator, Op.i32Const);
                try appendS32(&payload, allocator, @intCast(seg.offset));
                try payload.append(allocator, Op.end);
                try appendU32(&payload, allocator, @intCast(seg.bytes.len));
                try payload.appendSlice(allocator, seg.bytes);
            }
            try appendSection(&out, allocator, section_id.data, payload.items);
        }

        return out.toOwnedSlice(allocator);
    }
};

// ---------------------------------------------------------------------------
// Tests (ported from encoder.test.ts). The TS execution tests instantiate
// the modules with a real WASM runtime; Zig's native test runner has none,
// so those are ported as structural assertions (section order/ids, export
// names, instruction subsequences) over `build()` output.
// ---------------------------------------------------------------------------

const testing = std.testing;

fn expectBytes(allocator: Allocator, got: []u8, want: []const u8) !void {
    defer allocator.free(got);
    try testing.expectEqualSlices(u8, want, got);
}

fn appendInstr(allocator: Allocator, list: *std.ArrayList(u8), bytes: []u8) !void {
    defer allocator.free(bytes);
    try list.appendSlice(allocator, bytes);
}

fn containsSubslice(haystack: []const u8, needle: []const u8) bool {
    return std.mem.indexOf(u8, haystack, needle) != null;
}

fn sectionIds(bytes: []const u8, out: []u8) usize {
    var pos: usize = 8;
    var count: usize = 0;
    while (pos < bytes.len) {
        const id = bytes[pos];
        pos += 1;
        var size: u64 = 0;
        var shift: u6 = 0;
        while (true) {
            const byte = bytes[pos];
            pos += 1;
            size |= @as(u64, byte & 0x7f) << shift;
            if ((byte & 0x80) == 0) break;
            shift += 7;
        }
        out[count] = id;
        count += 1;
        pos += @intCast(size);
    }
    return count;
}

test "primitive encoders: ULEB128 and SLEB128" {
    const alloc = testing.allocator;
    try expectBytes(alloc, try encodeU32(alloc, 0), &[_]u8{0});
    try expectBytes(alloc, try encodeU32(alloc, 127), &[_]u8{0x7f});
    try expectBytes(alloc, try encodeU32(alloc, 300), &[_]u8{ 0xac, 0x02 });
    try expectBytes(alloc, try encodeU32(alloc, 0xffffffff), &[_]u8{ 0xff, 0xff, 0xff, 0xff, 0x0f });

    try expectBytes(alloc, try encodeS32(alloc, 0), &[_]u8{0});
    try expectBytes(alloc, try encodeS32(alloc, -1), &[_]u8{0x7f});
    try expectBytes(alloc, try encodeS32(alloc, 63), &[_]u8{0x3f});
    try expectBytes(alloc, try encodeS32(alloc, 64), &[_]u8{ 0xc0, 0x00 });
    try expectBytes(alloc, try encodeS32(alloc, -64), &[_]u8{0x40});
    try expectBytes(alloc, try encodeS32(alloc, -65), &[_]u8{ 0xbf, 0x7f });
    try expectBytes(alloc, try encodeS32(alloc, -2147483648), &[_]u8{ 0x80, 0x80, 0x80, 0x80, 0x78 });

    try expectBytes(alloc, try encodeS64(alloc, 0), &[_]u8{0});
    try expectBytes(alloc, try encodeS64(alloc, -1), &[_]u8{0x7f});
    try expectBytes(alloc, try encodeS64(alloc, 64), &[_]u8{ 0xc0, 0x00 });
    try expectBytes(alloc, try encodeS64(alloc, -65), &[_]u8{ 0xbf, 0x7f });
}

test "primitive encoders: f64, string, vec, section, op helpers" {
    const alloc = testing.allocator;
    try testing.expectEqualSlices(u8, &[_]u8{ 0, 0, 0, 0, 0, 0, 0xf0, 0x3f }, &encodeF64(1));
    try testing.expectEqual(@as(usize, 8), encodeF64(0).len);
    try expectBytes(alloc, try encodeString(alloc, "env"), &[_]u8{ 3, 0x65, 0x6e, 0x76 });
    try expectBytes(alloc, try encodeVec(alloc, &[_][]const u8{ &[_]u8{ 1, 2 }, &[_]u8{3} }), &[_]u8{ 2, 1, 2, 3 });
    try expectBytes(alloc, try encodeByteVec(alloc, &[_]u8{ ValType.i32, ValType.f64 }), &[_]u8{ 2, 0x7f, 0x7c });
    try expectBytes(alloc, try encodeSection(alloc, 1, &[_]u8{0}), &[_]u8{ 1, 1, 0 });
    try testing.expectEqual(@as(u8, 0xa0), Op.f64Add);
    try testing.expectEqual(@as(u8, 0xaa), Op.i32TruncF64S);
    try testing.expectEqual(@as(u8, 0xb7), Op.f64ConvertI32S);
    try expectBytes(alloc, try memoryCopy(alloc), &[_]u8{ 0xfc, 0x0a, 0x00, 0x00 });
    try expectBytes(alloc, try memoryFill(alloc), &[_]u8{ 0xfc, 0x0b, 0x00 });
    try expectBytes(alloc, try if_(alloc, ValType.void_), &[_]u8{ Op.if_, 0x40 });
    try expectBytes(alloc, try else_(alloc), &[_]u8{Op.else_});
    try expectBytes(alloc, try return_(alloc), &[_]u8{Op.return_});
    try expectBytes(alloc, try block(alloc, ValType.void_), &[_]u8{ Op.block, 0x40 });
    try expectBytes(alloc, try loop(alloc, ValType.void_), &[_]u8{ Op.loop, 0x40 });
    try expectBytes(alloc, try end(alloc), &[_]u8{Op.end});
}

test "addType deduplicates identical signatures" {
    const alloc = testing.allocator;
    var builder = WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    const first = try builder.addType(&[_]u8{ValType.f64}, &[_]u8{ValType.f64});
    const duplicate = try builder.addType(&[_]u8{ValType.f64}, &[_]u8{ValType.f64});
    const different = try builder.addType(&[_]u8{ValType.i32}, &[_]u8{ValType.f64});
    try testing.expectEqual(first, duplicate);
    try testing.expectEqual(first + 1, different);
    const bytes = try builder.build();
    defer alloc.free(bytes);
    var ids_buf: [16]u8 = undefined;
    const n = sectionIds(bytes, &ids_buf);
    try testing.expectEqualSlices(u8, &[_]u8{1}, ids_buf[0..n]);
    try testing.expectError(error.InvalidValType, builder.addType(&[_]u8{0x00}, &[_]u8{ValType.f64}));
}

test "WasmModuleBuilder: basic f64 arithmetic functions structure" {
    const alloc = testing.allocator;
    var builder = WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    try builder.addMemory(1, 1, "memory");

    var calc_body: std.ArrayList(u8) = .empty;
    defer calc_body.deinit(alloc);
    try appendInstr(alloc, &calc_body, try localGet(alloc, 0));
    try appendInstr(alloc, &calc_body, try localGet(alloc, 1));
    try appendInstr(alloc, &calc_body, try f64Add(alloc));
    try appendInstr(alloc, &calc_body, try localGet(alloc, 0));
    try appendInstr(alloc, &calc_body, try localGet(alloc, 1));
    try appendInstr(alloc, &calc_body, try f64Sub(alloc));
    try appendInstr(alloc, &calc_body, try f64Mul(alloc));
    try appendInstr(alloc, &calc_body, try f64Const(alloc, 2));
    try appendInstr(alloc, &calc_body, try f64Div(alloc));
    _ = try builder.addFunction("calc", &[_]u8{ ValType.f64, ValType.f64 }, &[_]u8{ValType.f64}, &[_]u8{}, calc_body.items, null);

    var hypot_body: std.ArrayList(u8) = .empty;
    defer hypot_body.deinit(alloc);
    try appendInstr(alloc, &hypot_body, try localGet(alloc, 0));
    try appendInstr(alloc, &hypot_body, try localGet(alloc, 0));
    try appendInstr(alloc, &hypot_body, try f64Mul(alloc));
    try appendInstr(alloc, &hypot_body, try localGet(alloc, 1));
    try appendInstr(alloc, &hypot_body, try localGet(alloc, 1));
    try appendInstr(alloc, &hypot_body, try f64Mul(alloc));
    try appendInstr(alloc, &hypot_body, try f64Add(alloc));
    try appendInstr(alloc, &hypot_body, try f64Sqrt(alloc));
    _ = try builder.addFunction("hypot", &[_]u8{ ValType.f64, ValType.f64 }, &[_]u8{ValType.f64}, &[_]u8{}, hypot_body.items, null);

    const bytes = try builder.build();
    defer alloc.free(bytes);
    try testing.expectEqualSlices(u8, &[_]u8{ 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 }, bytes[0..8]);
    var ids_buf: [16]u8 = undefined;
    const n = sectionIds(bytes, &ids_buf);
    try testing.expectEqualSlices(u8, &[_]u8{ 1, 3, 5, 7, 10 }, ids_buf[0..n]);
    try testing.expect(containsSubslice(bytes, "calc"));
    try testing.expect(containsSubslice(bytes, "hypot"));
    try testing.expect(containsSubslice(bytes, "memory"));
    // calc body subsequence: local.get 0, local.get 1, f64.add, ...
    try testing.expect(containsSubslice(bytes, &[_]u8{ Op.localGet, 0, Op.localGet, 1, Op.f64Add }));
    try testing.expect(containsSubslice(bytes, calc_body.items));
    try testing.expect(containsSubslice(bytes, hypot_body.items));
}

test "WasmModuleBuilder: imported host function structure" {
    const alloc = testing.allocator;
    var builder = WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    const host_add_idx = try builder.addImportFunc("env", "hostAdd", &[_]u8{ ValType.f64, ValType.f64 }, &[_]u8{ValType.f64});
    try testing.expectEqual(@as(u32, 0), host_add_idx);

    var body: std.ArrayList(u8) = .empty;
    defer body.deinit(alloc);
    try appendInstr(alloc, &body, try localGet(alloc, 0));
    try appendInstr(alloc, &body, try localGet(alloc, 1));
    try appendInstr(alloc, &body, try call(alloc, host_add_idx));
    try appendInstr(alloc, &body, try localGet(alloc, 1));
    try appendInstr(alloc, &body, try localGet(alloc, 1));
    try appendInstr(alloc, &body, try f64Mul(alloc));
    try appendInstr(alloc, &body, try f64Add(alloc));
    const wrapped_idx = try builder.addFunction("wrapped", &[_]u8{ ValType.f64, ValType.f64 }, &[_]u8{ValType.f64}, &[_]u8{}, body.items, null);
    try testing.expectEqual(@as(u32, 1), wrapped_idx);

    const bytes = try builder.build();
    defer alloc.free(bytes);
    var ids_buf: [16]u8 = undefined;
    const n = sectionIds(bytes, &ids_buf);
    try testing.expectEqualSlices(u8, &[_]u8{ 1, 2, 3, 7, 10 }, ids_buf[0..n]);
    try testing.expect(containsSubslice(bytes, "env"));
    try testing.expect(containsSubslice(bytes, "hostAdd"));
    try testing.expect(containsSubslice(bytes, "wrapped"));
    try testing.expect(containsSubslice(bytes, body.items));
}

test "WasmModuleBuilder: state machine using loop + block + br_table structure" {
    const alloc = testing.allocator;
    var builder = WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    var body: std.ArrayList(u8) = .empty;
    defer body.deinit(alloc);
    try appendInstr(alloc, &body, try i32Const(alloc, 0));
    try appendInstr(alloc, &body, try localSet(alloc, 1));
    try appendInstr(alloc, &body, try i32Const(alloc, 0));
    try appendInstr(alloc, &body, try localSet(alloc, 2));
    try appendInstr(alloc, &body, try i32Const(alloc, 0));
    try appendInstr(alloc, &body, try localSet(alloc, 3));
    try appendInstr(alloc, &body, try localGet(alloc, 0));
    try appendInstr(alloc, &body, try i32Eqz(alloc));
    try appendInstr(alloc, &body, try if_(alloc, ValType.void_));
    try appendInstr(alloc, &body, try i32Const(alloc, 3));
    try appendInstr(alloc, &body, try localSet(alloc, 1));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try block(alloc, ValType.void_));
    try appendInstr(alloc, &body, try loop(alloc, ValType.void_));
    try appendInstr(alloc, &body, try block(alloc, ValType.void_));
    try appendInstr(alloc, &body, try block(alloc, ValType.void_));
    try appendInstr(alloc, &body, try block(alloc, ValType.void_));
    try appendInstr(alloc, &body, try localGet(alloc, 1));
    try appendInstr(alloc, &body, try brTable(alloc, &[_]u32{ 0, 1, 2 }, 4));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try localGet(alloc, 2));
    try appendInstr(alloc, &body, try i32Const(alloc, 1));
    try appendInstr(alloc, &body, try i32Add(alloc));
    try appendInstr(alloc, &body, try localSet(alloc, 2));
    try appendInstr(alloc, &body, try i32Const(alloc, 1));
    try appendInstr(alloc, &body, try localSet(alloc, 1));
    try appendInstr(alloc, &body, try br(alloc, 2));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try localGet(alloc, 2));
    try appendInstr(alloc, &body, try i32Const(alloc, 10));
    try appendInstr(alloc, &body, try i32Add(alloc));
    try appendInstr(alloc, &body, try localSet(alloc, 2));
    try appendInstr(alloc, &body, try i32Const(alloc, 2));
    try appendInstr(alloc, &body, try localSet(alloc, 1));
    try appendInstr(alloc, &body, try br(alloc, 1));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try localGet(alloc, 2));
    try appendInstr(alloc, &body, try i32Const(alloc, 100));
    try appendInstr(alloc, &body, try i32Add(alloc));
    try appendInstr(alloc, &body, try localSet(alloc, 2));
    try appendInstr(alloc, &body, try localGet(alloc, 3));
    try appendInstr(alloc, &body, try i32Const(alloc, 1));
    try appendInstr(alloc, &body, try i32Add(alloc));
    try appendInstr(alloc, &body, try localSet(alloc, 3));
    try appendInstr(alloc, &body, try localGet(alloc, 3));
    try appendInstr(alloc, &body, try localGet(alloc, 0));
    try appendInstr(alloc, &body, try i32LtS(alloc));
    try appendInstr(alloc, &body, try if_(alloc, ValType.void_));
    try appendInstr(alloc, &body, try i32Const(alloc, 0));
    try appendInstr(alloc, &body, try localSet(alloc, 1));
    try appendInstr(alloc, &body, try else_(alloc));
    try appendInstr(alloc, &body, try i32Const(alloc, 3));
    try appendInstr(alloc, &body, try localSet(alloc, 1));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try br(alloc, 0));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try end(alloc));
    try appendInstr(alloc, &body, try localGet(alloc, 2));

    _ = try builder.addFunction("run", &[_]u8{ValType.i32}, &[_]u8{ValType.i32}, &[_]u8{ ValType.i32, ValType.i32, ValType.i32 }, body.items, null);

    const bytes = try builder.build();
    defer alloc.free(bytes);
    var ids_buf: [16]u8 = undefined;
    const n = sectionIds(bytes, &ids_buf);
    try testing.expectEqualSlices(u8, &[_]u8{ 1, 3, 7, 10 }, ids_buf[0..n]);
    try testing.expect(containsSubslice(bytes, "run"));
    try testing.expect(containsSubslice(bytes, &[_]u8{ Op.br_table, 3, 0, 1, 2, 4 }));
    // Locals RLE: one group of 3 i32.
    try testing.expect(containsSubslice(bytes, &[_]u8{ 1, 3, ValType.i32 }));
    try testing.expect(containsSubslice(bytes, body.items));
}

test "WasmModuleBuilder: globals, memory limits, data segments" {
    const alloc = testing.allocator;
    var builder = WasmModuleBuilder.init(alloc);
    defer builder.deinit();
    try builder.addMemory(1, null, "memory");
    try testing.expectError(error.InvalidMemoryLimits, builder.addMemory(2, 1, null));
    const init_expr = try i32Const(alloc, 7);
    defer alloc.free(init_expr);
    const global_idx = try builder.addGlobal(ValType.i32, true, init_expr, "g");
    try testing.expectEqual(@as(u32, 0), global_idx);
    try builder.addDataSegment(16, "hi");
    _ = try builder.addFunction("f", &[_]u8{}, &[_]u8{ValType.i32}, &[_]u8{}, init_expr, null);

    const bytes = try builder.build();
    defer alloc.free(bytes);
    var ids_buf: [16]u8 = undefined;
    const n = sectionIds(bytes, &ids_buf);
    try testing.expectEqualSlices(u8, &[_]u8{ 1, 3, 5, 6, 7, 10, 11 }, ids_buf[0..n]);
    try testing.expect(containsSubslice(bytes, "hi"));
    try testing.expect(containsSubslice(bytes, &[_]u8{ ValType.i32, 1, Op.i32Const, 7, Op.end }));
}
