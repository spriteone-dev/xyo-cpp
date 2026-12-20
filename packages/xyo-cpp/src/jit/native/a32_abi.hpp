// xyo-cpp: shared ABI constants between the AArch32 JIT emitter and its
// runtime helper table.  All addresses are 32-bit on armv7.
#pragma once

#include <cstdint>

namespace xyo::native::a32 {

// Virtual-register block layout (one block per generated function).
//   0..127     : 16 x 64-bit virtual GPRs (x86 register roles)
//   128..383   : 16 x 16-byte virtual XMM slots (low 64 bits used for f64)
//   384..387   : saved caller r10 (the caller's virtual-register block)
//   388..391   : x86-style EFLAGS bits
// The block is allocated below the function's lowering frame; r10 points at
// its base.
constexpr uint32_t kGprCount = 16;
constexpr uint32_t kXmmBase = 128;
constexpr uint32_t kXmmStride = 16;
constexpr uint32_t kSavedR10Off = 384;
constexpr uint32_t kFlagsOff = 388;
constexpr uint32_t kVregBlockBytes = 400;

constexpr uint32_t kGprOff(uint32_t r) { return r * 8u; }
constexpr uint32_t kXmmOff(uint32_t x) { return kXmmBase + x * kXmmStride; }

// x86 EFLAGS bits used by the condition helpers.
constexpr uint32_t kFlagCF = 0x0001u;
constexpr uint32_t kFlagPF = 0x0004u;
constexpr uint32_t kFlagZF = 0x0040u;
constexpr uint32_t kFlagSF = 0x0080u;
constexpr uint32_t kFlagOF = 0x0800u;

// Keep this order in sync with the table in a32_runtime.cpp.
enum class Helper : uint32_t {
    AddRR = 0, SubRR, AndRR, OrRR, XorRR, ImulRR,
    AddImm, SubImm, AndImm, OrImm, XorImm, CmpImm, TestImm,
    CmpRR, TestRR, Neg, Not,
    ShlImm, ShrImm, SarImm,
    Cond, SetCC, CmovCC,
    Movzx8, Movsxd, MovsxdMR,
    Cqo, Idiv, Div, Mul,
    Cvtsi2sd32, Cvttsd2si32, Cvtsi2sd, Cvttsd2si,
    Addsd, Subsd, Mulsd, Divsd, Sqrtsd, Roundsd,
    Ucomisd, Andpd, Cmpordpd, Cmppd,
    Load64, Store64, Load64Idx, Store64Idx,
    Load32, Store32, Load8, Store8, Load16ZX, Load32Sign,
    Lea, RepMovsq,
    HostCall,
    Count
};

constexpr uint32_t kHelperCount = static_cast<uint32_t>(Helper::Count);

// A single uniform helper signature keeps generated indirect calls simple.
using HelperFn = uint64_t (*)(uint64_t*, uint32_t, uint32_t, uint32_t);

} // namespace xyo::native::a32

extern "C" const uintptr_t xyo_a32_helper_table[];
