// xyo-cpp: AArch64 machine-code encoder implementing the same Emitter API
// as x86_emit.cpp for the LLVM-free native lowering.
//
// The lowering keeps using its x86-style register roles.  AArch64 physical
// mapping (AAPCS64):
//   rdi=x0 rsi=x1 rdx=x2 rcx=x3 r8=x4 r9=x5 (argument registers)
//   rax=x6 (result/scratch) r10=x7 r11=x8 (further argument/scratch)
//   r12-r15=x19-x22 rbx=x23 rbp=x29 (callee-saved)
//   rsp=sp, x9-x17 are emitter scratch (volatile), x30 is the link register.
// Xmm: xmm0..7 -> v0..v7 (argument/return FP regs), xmm8..15 -> v16..v23
// (caller-saved FP temps); v8..v15 are left unused (callee-saved).
//
// Generated functions follow x86 stack layout: entry SP points 8 bytes
// below the caller's aligned SP (a dummy return-address slot), pushes and
// frame adjustment subtract 8-byte slots and call sites are 16-aligned.
// The LR is saved at [rbp+8] when the lowering executes `mov rbp, rsp`
// and restored by ret(), which also pops the 8-byte slot.  C-callable
// entry points are wrapped by emitHostEntryAdapter, which provides that
// x86-style entry stack on top of the native AAPCS64 call.
#if defined(__aarch64__) || defined(_M_ARM64)

#include "jit/native/a64_emit.hpp"

#include <cassert>
#include <cstring>

namespace xyo::native {
namespace {

// AAPCS64 condition codes.
constexpr int A_EQ = 0, A_NE = 1, A_HS = 2, A_LO = 3, A_MI = 4, A_PL = 5,
              A_VS = 6, A_VC = 7, A_HI = 8, A_LS = 9, A_GE = 10, A_LT = 11,
              A_GT = 12, A_LE = 13;

constexpr int XP = 31;
constexpr int S0 = 9;   // emitter scratch GPRs (caller-saved on AAPCS64)
constexpr int S1 = 10;
constexpr int S2 = 11;
constexpr int S3 = 12;
constexpr int S4 = 13;
constexpr int S5 = 14;
constexpr int S6 = 15;
constexpr int S7 = 16;
constexpr int S8 = 17;

int xr(Reg r) {
    switch (r) {
    case Reg::rax: return 6;
    case Reg::rcx: return 3;
    case Reg::rdx: return 2;
    case Reg::rbx: return 23;
    case Reg::rsp: return 31;
    case Reg::rbp: return 29;
    case Reg::rsi: return 1;
    case Reg::rdi: return 0;
    case Reg::r8:  return 4;
    case Reg::r9:  return 5;
    case Reg::r10: return 7;
    case Reg::r11: return 8;
    case Reg::r12: return 19;
    case Reg::r13: return 20;
    case Reg::r14: return 21;
    case Reg::r15: return 22;
    }
    return 0;
}
int vreg(Xmm x) {
    const int i = static_cast<int>(x);
    return i < 8 ? i : 16 + (i - 8);
}

uint32_t movzW(int rd, int hw, uint16_t imm) {
    return 0xD2800000u | (uint32_t(hw) << 21) | (uint32_t(imm) << 5) |
           uint32_t(rd);
}
uint32_t movkW(int rd, int hw, uint16_t imm) {
    return 0xF2800000u | (uint32_t(hw) << 21) | (uint32_t(imm) << 5) |
           uint32_t(rd);
}
uint32_t movnW(int rd, int hw, uint16_t imm) {
    return 0x92800000u | (uint32_t(hw) << 21) | (uint32_t(imm) << 5) |
           uint32_t(rd);
}
uint32_t addSubRegW(bool sub, bool setFlags, int rd, int rn, int rm,
                    unsigned shift = 0) {
    uint32_t w = sub ? 0xCB000000u : 0x8B000000u;
    if (setFlags) w |= 0x20000000u;
    w |= (uint32_t(rm) << 16) | ((shift & 63u) << 10) |
         (uint32_t(rn) << 5) | uint32_t(rd);
    return w;
}
uint32_t addSubExtW(bool sub, bool setFlags, int rd, int rn, int rm) {
    uint32_t w = sub ? 0xCB200000u : 0x8B200000u;
    if (setFlags) w |= 0x20000000u;
    return w | (uint32_t(rm) << 16) | (3u << 13) | (uint32_t(rn) << 5) |
           uint32_t(rd);
}
uint32_t addSubImmW(bool sub, bool setFlags, int rd, int rn, unsigned imm12,
                    bool sh12 = false) {
    uint32_t w = sub ? 0xD1000000u : 0x91000000u;
    if (setFlags) w |= 0x20000000u;
    return w | (sh12 ? (1u << 22) : 0u) | ((imm12 & 0xFFFu) << 10) |
           (uint32_t(rn) << 5) | uint32_t(rd);
}
uint32_t logicRegW(uint32_t base, int rd, int rn, int rm) {
    return base | (uint32_t(rm) << 16) | (uint32_t(rn) << 5) | uint32_t(rd);
}
uint32_t movRegW(int rd, int rm) {
    return 0xAA0003E0u | (uint32_t(rm) << 16) | uint32_t(rd);
}
uint32_t movWRegW(int rd, int rm) {
    return 0x2A0003E0u | (uint32_t(rm) << 16) | uint32_t(rd);
}
uint32_t csetW(int wd, int cond) {
    return 0x1A800400u | (31u << 16) | (uint32_t(cond ^ 1) << 12) |
           (31u << 5) | uint32_t(wd);
}

} // namespace

// Helpers whose outgoing argument layout differs from x86 SysV.
extern "C" long xyo_matpow();
extern "C" long xyo_proc_push_ex();

void Emitter::clear() {
    code_.clear();
    labelPos_.clear();
    fixups_.clear();
    frameSites_.clear();
    hasImm64_ = false;
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::u32(uint32_t v) {
    code_.push_back(static_cast<uint8_t>(v & 0xFF));
    code_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    code_.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    code_.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}
uint32_t Emitter::readWord(size_t at) const {
    assert(at + 4 <= code_.size());
    return uint32_t(code_[at]) | (uint32_t(code_[at + 1]) << 8) |
           (uint32_t(code_[at + 2]) << 16) |
           (uint32_t(code_[at + 3]) << 24);
}
void Emitter::patchWord(size_t at, uint32_t w) {
    assert(at + 4 <= code_.size());
    code_[at] = static_cast<uint8_t>(w & 0xFF);
    code_[at + 1] = static_cast<uint8_t>((w >> 8) & 0xFF);
    code_[at + 2] = static_cast<uint8_t>((w >> 16) & 0xFF);
    code_[at + 3] = static_cast<uint8_t>((w >> 24) & 0xFF);
}

Emitter::Label Emitter::newLabel() {
    labelPos_.push_back(-1);
    return Label{-1 - static_cast<int32_t>(labelPos_.size() - 1)};
}
void Emitter::bind(Label label) {
    const int li = labelIndex(label);
    assert(li >= 0 && li < static_cast<int32_t>(labelPos_.size()));
    labelPos_[li] = static_cast<int32_t>(code_.size());
}
void Emitter::addFixup(FixKind kind, int32_t label) {
    fixups_.push_back(Fixup{static_cast<int32_t>(code_.size()), label, kind});
}
void Emitter::resolve() {
    for (const Fixup& f : fixups_) {
        const int32_t target = labelPos_[f.label];
        assert(target >= 0);
        if (f.kind == FixKind::B26) {
            const int64_t delta = int64_t(target) - f.at;
            assert((delta & 3) == 0);
            const int64_t imm26 = delta >> 2;
            assert(imm26 >= -(1 << 25) && imm26 < (1 << 25));
            const uint32_t old = readWord(size_t(f.at));
            patchWord(size_t(f.at),
                      (old & 0xFC000000u) |
                          (static_cast<uint32_t>(imm26) & 0x03FFFFFFu));
        } else {
            const int32_t pc = f.at;
            const int64_t pageDelta =
                (int64_t(target) >> 12) - (int64_t(pc) >> 12);
            const uint32_t rd = readWord(size_t(f.at)) & 31u;
            const uint32_t immlo = static_cast<uint32_t>(pageDelta) & 3u;
            const uint32_t immhi =
                (static_cast<uint32_t>(pageDelta) >> 2) & 0x7FFFFu;
            patchWord(size_t(f.at), 0x90000000u | (immlo << 29) |
                                       (immhi << 5) | rd);
            const uint32_t lo = static_cast<uint32_t>(target) & 0xFFFu;
            patchWord(size_t(f.at) + 4, 0x91000000u | (lo << 10) |
                                             (rd << 5) | rd);
        }
    }
    fixups_.clear();
    // Any frame allocation site not rewritten by patchU32 (should not
    // happen in the lowering) retains its placeholder 1024-byte size.
    for (const FrameSite& fs : frameSites_) {
        if (fs.second < 0) continue;
    }
}

void Emitter::emitMaterialize(int rd, uint64_t u) {
    if (u == 0) {
        u32(movzW(rd, 0, 0));
        return;
    }
    if (u == ~uint64_t(0)) {
        u32(movnW(rd, 0, 0));
        return;
    }
    // MOVZ 起点と MOVN 起点の両方の命令数を数えて短い方を使う。
    // x64 ホストのヒープ/実行メモリアドレスは上位 halfword が 0 に
    // なりやすく、負の型タグ/マスクは 0xffff 半語を含むため、常に
    // low MOVZ + 残り MOVNK とするとどちらかで 1〜2 命令無駄になる。
    const uint16_t h[4] = {uint16_t(u), uint16_t(u >> 16),
                           uint16_t(u >> 32), uint16_t(u >> 48)};
    int zCost = 0;
    for (int i = 0; i < 4; ++i)
        if (h[i] != 0) ++zCost;
    int nCost = 5;
    int nBase = 0;
    for (int base = 0; base < 4; ++base) {
        int cost = 1;
        for (int j = 0; j < 4; ++j)
            if (j != base && h[j] != 0xFFFF) ++cost;
        if (cost < nCost) {
            nCost = cost;
            nBase = base;
        }
    }
    if (zCost <= nCost) {
        bool first = true;
        for (int i = 0; i < 4; ++i) {
            if (h[i] == 0) continue;
            if (first) {
                u32(movzW(rd, i, h[i]));
                first = false;
            } else {
                u32(movkW(rd, i, h[i]));
            }
        }
        return;
    }
    u32(movnW(rd, nBase, static_cast<uint16_t>(~h[nBase])));
    for (int j = 0; j < 4; ++j)
        if (j != nBase && h[j] != 0xFFFF) u32(movkW(rd, j, h[j]));
}

void Emitter::movImm64(Reg dst, int64_t imm) {
    const int rd = xr(dst);
    if (rd == XP) {
        emitMaterialize(S0, static_cast<uint64_t>(imm));
        u32(addSubImmW(false, false, XP, S0, 0));
        return;
    }
    const uint64_t u = static_cast<uint64_t>(imm);
    lastImm64At_ = code_.size();
    hasImm64_ = true;
    if (u == 0) {
        // AOT relocation は movImm64(dst, 0) の直後に記録し、16 byte の
        // MOVZ+3xMOVK 列を patch する。プレースホルダだけ従来の固定列を
        // 残し、relocation を伴わない非ゼロ即値は短縮する。
        u32(movzW(rd, 0, 0));
        u32(movkW(rd, 1, 0));
        u32(movkW(rd, 2, 0));
        u32(movkW(rd, 3, 0));
        return;
    }
    emitMaterialize(rd, u);
}
void Emitter::movImm(Reg dst, int64_t imm) {
    const int rd = xr(dst);
    if (rd == XP) {
        emitMaterialize(S0, static_cast<uint64_t>(imm));
        u32(addSubImmW(false, false, XP, S0, 0));
        return;
    }
    emitMaterialize(rd, static_cast<uint64_t>(imm));
}
void Emitter::movImm32signext(Reg dst, int32_t imm) {
    movImm(dst, static_cast<int64_t>(imm));
}
void Emitter::movRR(Reg dst, Reg src) {
    const int rd = xr(dst), rs = xr(src);
    if (dst == src) return;
    auto emitMove = [&](int d, int s) {
        if (d == XP || s == XP)
            u32(addSubImmW(false, false, d, s, 0));
        else
            u32(movRegW(d, s));
    };
    if (dst == Reg::rbp && src == Reg::rsp) {
        emitMove(rd, rs);
        // Generated function prologue: save LR in the return-address slot
        // at [rbp+8] (entry SP).  See file header.
        u32(0xF9000000u | (1u << 10) | (uint32_t(rd) << 5) | 30u);
        return;
    }
    emitMove(rd, rs);
}
void Emitter::movMR(Reg dst, Reg base, int32_t disp) {
    emitMem(0xF9400000u, xr(dst), base, disp, 8);
}
void Emitter::movRM(Reg base, int32_t disp, Reg src) {
    emitMem(0xF9000000u, xr(src), base, disp, 8);
}
void Emitter::movMR32(Reg dst, Reg base, int32_t disp) {
    emitMem(0xB9400000u, xr(dst), base, disp, 4);
}
void Emitter::movRM32(Reg base, int32_t disp, Reg src) {
    emitMem(0xB9000000u, xr(src), base, disp, 4);
}
void Emitter::movMR8(Reg dst, Reg base, int32_t disp) {
    emitMem(0x39400000u, xr(dst), base, disp, 1);
}
void Emitter::movZX16MR(Reg dst, Reg base, int32_t disp) {
    emitMem(0x79400000u, xr(dst), base, disp, 2);
}
void Emitter::movRM8(Reg base, int32_t disp, Reg src) {
    emitMem(0x39000000u, xr(src), base, disp, 1);
}
void Emitter::movsxdMR(Reg dst, Reg base, int32_t disp) {
    emitMem(0xB9800000u, xr(dst), base, disp, 4);
}
void Emitter::movMRIdx(Reg dst, Reg base, Reg index, int32_t disp) {
    const int rb = xr(base), ri = xr(index);
    if (disp == 0 && ri != XP) {
        // LDR Xt, [Xn, Xm, LSL #3]。全ての呼出しは qword index で
        // disp=0 なので、アドレス計算の 3 命令を 1 命令へ畳む。
        u32(0xF8607800u | (uint32_t(ri) << 16) | (uint32_t(rb) << 5) |
            uint32_t(xr(dst)));
        return;
    }
    if (rb == XP) u32(addSubImmW(false, false, S0, XP, 0));
    else u32(movRegW(S0, rb));
    u32(addSubRegW(false, false, S0, S0, ri, 3));
    emitAddSubImmNf(S0, S0, disp);
    u32(0xF9400000u | (uint32_t(S0) << 5) | uint32_t(xr(dst)));
}
void Emitter::movRMIdx(Reg base, Reg index, int32_t disp, Reg src) {
    const int rb = xr(base), ri = xr(index);
    if (disp == 0 && ri != XP) {
        // STR Xt, [Xn, Xm, LSL #3]
        u32(0xF8207800u | (uint32_t(ri) << 16) | (uint32_t(rb) << 5) |
            uint32_t(xr(src)));
        return;
    }
    if (rb == XP) u32(addSubImmW(false, false, S0, XP, 0));
    else u32(movRegW(S0, rb));
    u32(addSubRegW(false, false, S0, S0, ri, 3));
    emitAddSubImmNf(S0, S0, disp);
    u32(0xF9000000u | (uint32_t(S0) << 5) | uint32_t(xr(src)));
}

void Emitter::emitAddSubImmNf(int rd, int rn, int64_t imm) {
    if (imm == 0) {
        if (rd != rn) {
            if (rd == XP || rn == XP)
                u32(addSubImmW(false, false, rd, rn, 0));
            else
                u32(movRegW(rd, rn));
        }
        return;
    }
    const bool sub = imm < 0;
    const uint64_t a = sub ? static_cast<uint64_t>(-(imm + 1)) + 1
                           : static_cast<uint64_t>(imm);
    if (a <= 0xFFFu) {
        u32(addSubImmW(sub, false, rd, rn, static_cast<unsigned>(a)));
        return;
    }
    if (a <= 0xFFFFFFu) {
        const unsigned hi = static_cast<unsigned>(a >> 12) & 0xFFFu;
        const unsigned lo = static_cast<unsigned>(a) & 0xFFFu;
        if (hi) {
            u32(addSubImmW(sub, false, rd, rn, hi, true));
            if (lo) u32(addSubImmW(sub, false, rd, rd, lo, false));
        } else {
            u32(addSubImmW(sub, false, rd, rn, lo, false));
        }
        return;
    }
    const int tmp = (rd == S1) ? S2 : S1;
    emitMaterialize(tmp, sub ? (uint64_t(0) - a) : a);
    if (rd == XP || rn == XP || tmp == XP)
        u32(addSubExtW(sub, false, rd, rn, tmp));
    else
        u32(addSubRegW(sub, false, rd, rn, tmp, 0));
}
void Emitter::emitAddSubRegNf(int rd, int rn, int rm, bool sub) {
    int rmv = rm;
    if (rmv == XP) {
        u32(addSubImmW(false, false, S0, XP, 0));
        rmv = S0;
    }
    if (rd == XP || rn == XP)
        u32(addSubExtW(sub, false, rd, rn, rmv));
    else
        u32(addSubRegW(sub, false, rd, rn, rmv, 0));
}
void Emitter::lea(Reg dst, Reg base, int32_t disp) {
    emitAddSubImmNf(xr(dst), xr(base), disp);
}
void Emitter::leaLabel(Reg dst, Label label) {
    const int rd = xr(dst);
    assert(rd != XP);
    u32(0x90000000u | uint32_t(rd));
    const size_t at = code_.size() - 4;
    fixups_.push_back(
        Fixup{static_cast<int32_t>(at), labelIndex(label), FixKind::AdrpAdd});
    u32(0x91000000u | (uint32_t(rd) << 5) | uint32_t(rd));
}

// Compute base+disp for the given access scale.  Uses S0 as address
// scratch when the displacement is not directly encodable.
void Emitter::emitMem(uint32_t baseOpcode, int rt, Reg base, int32_t disp,
                      int scale) {
    const int rb = xr(base);
    int rn = rb;
    unsigned imm12 = 0;
    if (rb != XP && disp >= 0 && (disp % scale) == 0 &&
        (disp / scale) <= 4095) {
        imm12 = static_cast<unsigned>(disp / scale);
    } else {
        emitAddSubImmNf(S0, rb, disp);
        rn = S0;
        imm12 = 0;
    }
    u32(baseOpcode | (imm12 << 10) | (uint32_t(rn) << 5) | uint32_t(rt));
}

// ---- integer arithmetic / logic ----
void Emitter::emitLogicFlags(int rd) {
    // TST Xrd, Xrd: N/Z from result, C=0, V=0; matches x86 AND/OR/XOR/TEST
    // for the conditions consumed by the lowering (CF is known zero).
    u32(0xEA000000u | (uint32_t(rd) << 16) | (uint32_t(rd) << 5) | 31u);
    flagStyle_ = FlagStyle::Logic;
}
void Emitter::addRR(Reg dst, Reg src) {
    const int rd = xr(dst), rs = xr(src);
    if (rd == XP || rs == XP) {
        emitAddSubRegNf(rd, rd, rs, false);
        flagStyle_ = FlagStyle::Add;
        return;
    }
    u32(addSubRegW(false, true, rd, rd, rs));
    flagStyle_ = FlagStyle::Add;
}
void Emitter::subRR(Reg dst, Reg src) {
    const int rd = xr(dst), rs = xr(src);
    if (rd == XP || rs == XP) {
        emitAddSubRegNf(rd, rd, rs, true);
        flagStyle_ = FlagStyle::Sub;
        return;
    }
    u32(addSubRegW(true, true, rd, rd, rs));
    flagStyle_ = FlagStyle::Sub;
}
void Emitter::andRR(Reg dst, Reg src) {
    int rd = xr(dst), rs = xr(src);
    int resultRd = rd;
    if (rs == XP) { u32(addSubImmW(false, false, S1, XP, 0)); rs = S1; }
    if (rd == XP) { u32(addSubImmW(false, false, S0, XP, 0)); rd = S0; resultRd = S0; }
    // ANDS は演算と flags 設定を 1 命令で行う（ORR/EOR には flags 設定
    // 形式が無いため、そちらは従来どおり TST を伴う）。
    u32(logicRegW(0xEA000000u, rd, rd, rs));
    if (xr(dst) == XP) u32(addSubImmW(false, false, XP, S0, 0));
    flagStyle_ = FlagStyle::Logic;
}
void Emitter::orRR(Reg dst, Reg src) {
    int rd = xr(dst), rs = xr(src);
    int resultRd = rd;
    if (rs == XP) { u32(addSubImmW(false, false, S1, XP, 0)); rs = S1; }
    if (rd == XP) { u32(addSubImmW(false, false, S0, XP, 0)); rd = S0; resultRd = S0; }
    u32(logicRegW(0xAA000000u, rd, rd, rs));
    if (xr(dst) == XP) u32(addSubImmW(false, false, XP, S0, 0));
    emitLogicFlags(resultRd);
}
void Emitter::xorRR(Reg dst, Reg src) {
    int rd = xr(dst), rs = xr(src);
    int resultRd = rd;
    if (rs == XP) { u32(addSubImmW(false, false, S1, XP, 0)); rs = S1; }
    if (rd == XP) { u32(addSubImmW(false, false, S0, XP, 0)); rd = S0; resultRd = S0; }
    u32(logicRegW(0xCA000000u, rd, rd, rs));
    if (xr(dst) == XP) u32(addSubImmW(false, false, XP, S0, 0));
    emitLogicFlags(resultRd);
}
void Emitter::imulRR(Reg dst, Reg src) {
    int rd = xr(dst), rs = xr(src);
    if (rd == XP) { u32(addSubImmW(false, false, S0, XP, 0)); rd = S0; }
    if (rs == XP) { u32(addSubImmW(false, false, S1, XP, 0)); rs = S1; }
    // MUL Xd, Xn, Xm (low 64); x86 IMUL only guarantees CF/OF, but the
    // lowering never branches on undefined flags after IMUL.  TST keeps
    // N/Z meaningful for defensive code.
    u32(0x9B007C00u | (uint32_t(rs) << 16) | (uint32_t(rd) << 5) |
        uint32_t(rd));
    if (xr(dst) == XP) u32(addSubImmW(false, false, XP, S0, 0));
    emitLogicFlags(rd);
}
void Emitter::addImm(Reg dst, int32_t imm) {
    const int rd = xr(dst);
    if (rd == XP) {
        emitAddSubImmNf(XP, XP, static_cast<int64_t>(imm));
        flagStyle_ = FlagStyle::Unknown;
        return;
    }
    if (imm == 0) {
        u32(addSubImmW(false, true, rd, rd, 0));
        flagStyle_ = FlagStyle::Add;
        return;
    }
    if (imm > 0 && (imm <= 0xFFF ||
                    ((imm & 0xFFF) == 0 && (imm >> 12) <= 0xFFF))) {
        const bool sh = imm > 0xFFF;
        u32(addSubImmW(false, true, rd, rd,
                       static_cast<unsigned>(sh ? (imm >> 12) : imm), sh));
        flagStyle_ = FlagStyle::Add;
        return;
    }
    emitMaterialize(S1, static_cast<uint64_t>(static_cast<int64_t>(imm)));
    u32(addSubRegW(false, true, rd, rd, S1));
    flagStyle_ = FlagStyle::Add;
}
void Emitter::subImm(Reg dst, int32_t imm) {
    const int rd = xr(dst);
    if (dst == Reg::rsp && imm == 1024) {
        // The lowering probes this instruction as the frame-size patch
        // site (`offset()-4`).  Emit two instructions whose words can be
        // rewritten to SUB sp,sp,#(hi<<12) + SUB sp,sp,#lo.
        const size_t first = code_.size();
        u32(addSubImmW(true, false, XP, XP, 0, true));
        u32(addSubImmW(true, false, XP, XP, 1024, false));
        frameSites_.push_back(
            FrameSite{static_cast<int32_t>(first),
                      static_cast<int32_t>(first + 4)});
        flagStyle_ = FlagStyle::Unknown;
        return;
    }
    if (rd == XP) {
        emitAddSubImmNf(XP, XP, -static_cast<int64_t>(imm));
        flagStyle_ = FlagStyle::Unknown;
        return;
    }
    if (imm == 0) {
        u32(addSubImmW(true, true, rd, rd, 0));
        flagStyle_ = FlagStyle::Sub;
        return;
    }
    if (imm > 0 && (imm <= 0xFFF ||
                    ((imm & 0xFFF) == 0 && (imm >> 12) <= 0xFFF))) {
        const bool sh = imm > 0xFFF;
        u32(addSubImmW(true, true, rd, rd,
                       static_cast<unsigned>(sh ? (imm >> 12) : imm), sh));
        flagStyle_ = FlagStyle::Sub;
        return;
    }
    emitMaterialize(S1, static_cast<uint64_t>(static_cast<int64_t>(imm)));
    u32(addSubRegW(true, true, rd, rd, S1));
    flagStyle_ = FlagStyle::Sub;
}
void Emitter::andImm(Reg dst, int32_t imm) {
    const int rd = xr(dst);
    auto mask = [&](int d) {
        emitMaterialize(S1, static_cast<uint64_t>(
                                static_cast<int64_t>(imm)));
        u32(logicRegW(0x8A000000u, d, d, S1));
        emitLogicFlags(d);
    };
    if (rd == XP) {
        u32(addSubImmW(false, false, S0, XP, 0));
        mask(S0);
        u32(addSubImmW(false, false, XP, S0, 0));
    } else {
        mask(rd);
    }
}
void Emitter::orImm(Reg dst, int32_t imm) {
    const int rd = xr(dst);
    auto op = [&](int d) {
        emitMaterialize(S1, static_cast<uint64_t>(
                                static_cast<int64_t>(imm)));
        u32(logicRegW(0xAA000000u, d, d, S1));
        emitLogicFlags(d);
    };
    if (rd == XP) {
        u32(addSubImmW(false, false, S0, XP, 0));
        op(S0);
        u32(addSubImmW(false, false, XP, S0, 0));
    } else {
        op(rd);
    }
}
void Emitter::xorImm(Reg dst, int32_t imm) {
    const int rd = xr(dst);
    auto op = [&](int d) {
        emitMaterialize(S1, static_cast<uint64_t>(
                                static_cast<int64_t>(imm)));
        u32(logicRegW(0xCA000000u, d, d, S1));
        emitLogicFlags(d);
    };
    if (rd == XP) {
        u32(addSubImmW(false, false, S0, XP, 0));
        op(S0);
        u32(addSubImmW(false, false, XP, S0, 0));
    } else {
        op(rd);
    }
}
void Emitter::cmpImm(Reg dst, int32_t imm) {
    int ra = xr(dst);
    if (ra == XP) { u32(addSubImmW(false, false, S0, XP, 0)); ra = S0; }
    auto encodablePos = [](int64_t v, unsigned* out, bool* sh) {
        if (v < 0) return false;
        if (v <= 0xFFF) {
            *out = static_cast<unsigned>(v);
            *sh = false;
            return true;
        }
        if ((v & 0xFFF) == 0 && (v >> 12) <= 0xFFF) {
            *out = static_cast<unsigned>(v >> 12);
            *sh = true;
            return true;
        }
        return false;
    };
    unsigned amount = 0;
    bool sh = false;
    if (encodablePos(imm, &amount, &sh)) {
        u32(addSubImmW(true, true, 31, ra, amount, sh));
        flagStyle_ = FlagStyle::Sub;
        return;
    }
    // cmp x,-k は adds(cmn) x,k と同じ modulo-2^64 flags を作る。
    if (imm != INT32_MIN && encodablePos(-static_cast<int64_t>(imm),
                                         &amount, &sh)) {
        u32(addSubImmW(false, true, 31, ra, amount, sh));
        flagStyle_ = FlagStyle::Sub;
        return;
    }
    emitMaterialize(S1, static_cast<uint64_t>(static_cast<int64_t>(imm)));
    u32(addSubRegW(true, true, 31, ra, S1));
    flagStyle_ = FlagStyle::Sub;
}
void Emitter::cmpRR(Reg a, Reg b) {
    int ra = xr(a), rb = xr(b);
    if (ra == XP) { u32(addSubImmW(false, false, S0, XP, 0)); ra = S0; }
    if (rb == XP) { u32(addSubImmW(false, false, S1, XP, 0)); rb = S1; }
    u32(addSubRegW(true, true, 31, ra, rb));
    flagStyle_ = FlagStyle::Sub;
}
void Emitter::testRR(Reg a, Reg b) {
    int ra = xr(a), rb = xr(b);
    if (ra == XP) { u32(addSubImmW(false, false, S0, XP, 0)); ra = S0; }
    if (rb == XP) { u32(addSubImmW(false, false, S1, XP, 0)); rb = S1; }
    u32(0xEA000000u | (uint32_t(rb) << 16) | (uint32_t(ra) << 5) | 31u);
    flagStyle_ = FlagStyle::Logic;
}
void Emitter::testImm(Reg dst, int32_t imm) {
    int ra = xr(dst);
    if (ra == XP) { u32(addSubImmW(false, false, S0, XP, 0)); ra = S0; }
    emitMaterialize(S1, static_cast<uint64_t>(static_cast<int64_t>(imm)));
    u32(0xEA000000u | (uint32_t(S1) << 16) | (uint32_t(ra) << 5) | 31u);
    flagStyle_ = FlagStyle::Logic;
}
void Emitter::neg(Reg r) {
    int rd = xr(r);
    if (rd == XP) { u32(addSubImmW(false, false, S0, XP, 0)); rd = S0; }
    u32(addSubRegW(true, true, rd, 31, rd));
    if (xr(r) == XP) u32(addSubImmW(false, false, XP, S0, 0));
    flagStyle_ = FlagStyle::Sub;
}
void Emitter::notReg(Reg r) {
    int rd = xr(r);
    if (rd == XP) { u32(addSubImmW(false, false, S0, XP, 0)); rd = S0; }
    u32(0xAA200000u | (uint32_t(rd) << 16) | (31u << 5) | uint32_t(rd));
    if (xr(r) == XP) u32(addSubImmW(false, false, XP, S0, 0));
}
void Emitter::shlImm(Reg r, uint8_t imm) {
    imm &= 63;
    if (imm == 0) return;
    const int rd = xr(r);
    if (rd == XP) return;
    if (imm == 1) {
        u32(addSubRegW(false, true, rd, rd, rd));
        flagStyle_ = FlagStyle::Add;
        return;
    }
    u32(0xD3400000u | (uint32_t(64 - imm) << 16) |
        (uint32_t(63 - imm) << 10) | (uint32_t(rd) << 5) | uint32_t(rd));
    emitLogicFlags(rd);
}
void Emitter::shrImm(Reg r, uint8_t imm) {
    imm &= 63;
    if (imm == 0) return;
    const int rd = xr(r);
    if (rd == XP) return;
    u32(0xD3400000u | (uint32_t(imm) << 16) | (63u << 10) |
        (uint32_t(rd) << 5) | uint32_t(rd));
    emitLogicFlags(rd);
}
void Emitter::sarImm(Reg r, uint8_t imm) {
    imm &= 63;
    const int rd = xr(r);
    if (rd == XP) return;
    if (imm == 0) {
        u32(0x93400000u | (63u << 10) | (uint32_t(rd) << 5) | uint32_t(rd));
    } else {
        u32(0x93400000u | (uint32_t(imm) << 16) | (63u << 10) |
            (uint32_t(rd) << 5) | uint32_t(rd));
    }
    emitLogicFlags(rd);
}
void Emitter::cqo() {
    // ASR x2, x6, #63
    u32(0x93400000u | (63u << 16) | (63u << 10) | (6u << 5) | 2u);
}
void Emitter::idivReg(Reg r) {
    const int rr = xr(r);
    // x10 = old rax; SDIV rax,rax,r; MSUB rdx,rax,r,old.
    u32(movRegW(S1, 6));
    u32(0x9AC00C00u | (uint32_t(rr) << 16) | (6u << 5) | 6u);
    u32(0x9B008000u | (uint32_t(rr) << 16) | (uint32_t(S1) << 10) |
        (6u << 5) | 2u);
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::divReg(Reg r) {
    const int rr = xr(r);
    u32(movRegW(S1, 6));
    u32(0x9AC00800u | (uint32_t(rr) << 16) | (6u << 5) | 6u);
    u32(0x9B008000u | (uint32_t(rr) << 16) | (uint32_t(S1) << 10) |
        (6u << 5) | 2u);
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::mulReg(Reg r) {
    const int rr = xr(r);
    // UMULH x2,x6,r; MUL x6,x6,r
    u32(0x9BC07C00u | (uint32_t(rr) << 16) | (6u << 5) | 2u);
    u32(0x9B007C00u | (uint32_t(rr) << 16) | (6u << 5) | 6u);
    flagStyle_ = FlagStyle::Unknown;
}

// ---- control flow and condition evaluation ----
bool Emitter::condSingle(Cond cc, int* out) {
    const bool fl = flagStyle_ == FlagStyle::Float;
    switch (cc) {
    case Cond::e: case Cond::z:
        if (fl) return false;
        *out = A_EQ; return true;
    case Cond::ne: case Cond::nz:
        if (fl) return false;
        *out = A_NE; return true;
    case Cond::l:  *out = A_LT; return true;
    case Cond::le: *out = A_LE; return true;
    case Cond::g:  *out = A_GT; return true;
    case Cond::ge: *out = A_GE; return true;
    case Cond::s:  *out = A_MI; return true;
    case Cond::ns: *out = A_PL; return true;
    case Cond::p:  *out = A_VS; return true;
    case Cond::np: *out = A_VC; return true;
    case Cond::b:
        if (fl) { *out = A_LT; return true; }
        if (flagStyle_ == FlagStyle::Add) { *out = A_HS; return true; }
        if (flagStyle_ == FlagStyle::Logic) return false;
        *out = A_LO; return true;
    case Cond::be:
        if (fl) { *out = A_LE; return true; }
        if (flagStyle_ == FlagStyle::Add ||
            flagStyle_ == FlagStyle::Logic)
            return false;
        *out = A_LS; return true;
    case Cond::a:
        if (fl) { *out = A_GT; return true; }
        if (flagStyle_ == FlagStyle::Add) return false;
        if (flagStyle_ == FlagStyle::Logic) { *out = A_NE; return true; }
        *out = A_HI; return true;
    case Cond::ae:
        if (fl) { *out = A_GE; return true; }
        if (flagStyle_ == FlagStyle::Add) { *out = A_LO; return true; }
        if (flagStyle_ == FlagStyle::Logic) return false;
        *out = A_HS; return true;
    }
    *out = A_EQ;
    return true;
}
void Emitter::emitCondBool(Cond cc) {
    int ac = A_EQ;
    if (condSingle(cc, &ac)) {
        u32(csetW(10, ac));
        return;
    }
    const bool fl = flagStyle_ == FlagStyle::Float;
    if (fl && (cc == Cond::e || cc == Cond::z)) {
        u32(csetW(10, A_EQ));
        u32(csetW(11, A_VS));
        u32(logicRegW(0x2A000000u, 10, 10, 11));
        return;
    }
    if (fl && (cc == Cond::ne || cc == Cond::nz)) {
        u32(csetW(10, A_NE));
        u32(csetW(11, A_VC));
        u32(logicRegW(0x0A000000u, 10, 10, 11));
        return;
    }
    if (!fl && flagStyle_ == FlagStyle::Add && cc == Cond::be) {
        u32(csetW(10, A_HS));
        u32(csetW(11, A_EQ));
        u32(logicRegW(0x2A000000u, 10, 10, 11));
        return;
    }
    if (!fl && flagStyle_ == FlagStyle::Add && cc == Cond::a) {
        u32(csetW(10, A_LO));
        u32(csetW(11, A_NE));
        u32(logicRegW(0x0A000000u, 10, 10, 11));
        return;
    }
    if (!fl && flagStyle_ == FlagStyle::Logic) {
        if (cc == Cond::b) { u32(movzW(10, 0, 0)); return; }
        if (cc == Cond::ae) { u32(movzW(10, 0, 1)); return; }
    }
    u32(csetW(10, A_EQ));
}
void Emitter::jcc(Cond cc, Label label) {
    int ac = A_EQ;
    if (condSingle(cc, &ac)) {
        // Inverted condition skips the following B over 8 bytes; the
        // unconditional B reaches the target without the +/-1MB B.cond
        // range limit.
        u32(0x54000000u | (2u << 5) | (uint32_t(ac ^ 1)));
        addFixup(FixKind::B26, labelIndex(label));
        u32(0x14000000u);
    } else {
        emitCondBool(cc);
        u32(0x34000000u | (2u << 5) | 10u); // CBZ w10, pc+8
        addFixup(FixKind::B26, labelIndex(label));
        u32(0x14000000u);
    }
}
void Emitter::jmp(Label label) {
    addFixup(FixKind::B26, labelIndex(label));
    u32(0x14000000u);
}
void Emitter::jmpReg(Reg r) {
    u32(0xD61F0000u | (uint32_t(xr(r)) << 5));
}
void Emitter::setcc(Cond cc, Reg r) {
    int ac = A_EQ;
    const int rd = xr(r);
    if (condSingle(cc, &ac)) u32(csetW(10, ac));
    else emitCondBool(cc);
    // BFI Xd, X10, #0, #8 preserves the upper bits like x86 SETcc r8.
    if (rd == XP) return;
    u32(0xB3401C00u | (10u << 5) | uint32_t(rd));
}
void Emitter::cmovcc(Cond cc, Reg dst, Reg src) {
    int ac = A_EQ;
    const int rd = xr(dst), rs = xr(src);
    if (condSingle(cc, &ac)) {
        u32(0x9A800000u | (uint32_t(rd) << 16) |
            (uint32_t(ac) << 12) | (uint32_t(rs) << 5) | uint32_t(rd));
        return;
    }
    emitCondBool(cc);
    u32(0x34000000u | (2u << 5) | 10u); // CBZ w10, skip
    if (rd == XP || rs == XP)
        u32(addSubImmW(false, false, rd, rs, 0));
    else
        u32(movRegW(rd, rs));
}
void Emitter::push(Reg r) {
    if (r != Reg::rsp) {
        // STR Xt, [sp, #-8]! — sub/mov/str の 3 命令と同じ結果。
        u32(0xF81F8FE0u | uint32_t(xr(r)));
        return;
    }
    u32(addSubImmW(true, false, XP, XP, 8));
    u32(addSubImmW(false, false, S0, XP, 0));
    u32(0xF9000000u | (uint32_t(S0) << 5) | uint32_t(xr(r)));
}
void Emitter::pop(Reg r) {
    if (r != Reg::rsp) {
        // LDR Xt, [sp], #8
        u32(0xF84087E0u | uint32_t(xr(r)));
        return;
    }
    u32(addSubImmW(false, false, S0, XP, 0));
    u32(0xF9400000u | (uint32_t(S0) << 5) | uint32_t(xr(r)));
    u32(addSubImmW(false, false, XP, XP, 8));
}
void Emitter::callRel32(Label label) {
    // Reserve the x86 return-address slot for stack-argument layout; the
    // callee's ret() adds 8 back before branching through the saved LR.
    u32(addSubImmW(true, false, XP, XP, 8));
    addFixup(FixKind::B26, labelIndex(label));
    u32(0x94000000u);
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::call(Reg r) {
    const int rr = xr(r);
    u32(movRegW(S7, rr)); // x16 = target
    u32(0xD63F0000u | (uint32_t(S7) << 5));
    u32(movRegW(6, 0));   // mapped rax = x0 return
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::callAbs(const void* target) {
    emitMaterialize(S7, reinterpret_cast<uintptr_t>(target));
    u32(0xD63F0000u | (uint32_t(S7) << 5));
    u32(movRegW(6, 0));
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::emitRetSequence() {
    // At this point SP points to the entry slot holding the saved LR.
    u32(addSubImmW(false, false, S0, XP, 0)); // x9 = sp
    u32(0xF9400000u | (uint32_t(S0) << 5) | 30u); // ldr x30,[x9]
    u32(addSubImmW(false, false, XP, XP, 8));     // pop return slot
    u32(0xD65F03C0u);                             // ret (br x30)
}
void Emitter::ret() {
    emitRetSequence();
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::repMovsq() {
    // [rdi..] <- [rsi..], rcx qwords, preserving NZCV (no flag-setting op).
    Label loop = newLabel();
    Label done = newLabel();
    bind(loop);
    // CBNZ x3, +8 (skip the B done and enter the body) else B done.
    u32(0xB5000000u | (2u << 5) | 3u);
    addFixup(FixKind::B26, labelIndex(done));
    u32(0x14000000u);
    // body:
    u32(0xF9400000u | (uint32_t(1) << 5) | uint32_t(S0)); // ldr x9,[x1]
    u32(0xF9000000u | (uint32_t(0) << 5) | uint32_t(S0)); // str x9,[x0]
    u32(addSubImmW(false, false, 1, 1, 8));
    u32(addSubImmW(false, false, 0, 0, 8));
    u32(addSubImmW(true, false, 3, 3, 1));
    addFixup(FixKind::B26, labelIndex(loop));
    u32(0x14000000u);
    bind(done);
}
void Emitter::movzx8to64(Reg dst, Reg src) {
    u32(0xD3400000u | (7u << 10) | (uint32_t(xr(src)) << 5) |
        uint32_t(xr(dst)));
}
void Emitter::movsxd(Reg dst, Reg src) {
    u32(0x93400000u | (31u << 10) | (uint32_t(xr(src)) << 5) |
        uint32_t(xr(dst)));
}
void Emitter::clobberCoroResume() {
    // No symbolic tracking; flags are undefined across resume as on x86
    // after a call/yield boundary.
    flagStyle_ = FlagStyle::Unknown;
}
void Emitter::ud2() {
    u32(0xD4200000u); // BRK #0
}
void Emitter::patchU32(size_t at, uint32_t v) {
    for (const FrameSite& fs : frameSites_) {
        if (static_cast<size_t>(fs.second) == at) {
            assert(v <= 0xFFFFFFu);
            const unsigned hi = (v >> 12) & 0xFFFu;
            const unsigned lo = v & 0xFFFu;
            patchWord(static_cast<size_t>(fs.first),
                      addSubImmW(true, false, XP, XP, hi, true));
            patchWord(static_cast<size_t>(fs.second),
                      addSubImmW(true, false, XP, XP, lo, false));
            return;
        }
    }
    assert(at + 4 <= code_.size());
    code_[at] = static_cast<uint8_t>(v & 0xFF);
    code_[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    code_[at + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    code_[at + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

// ---- floating point ----
void Emitter::movsdRR(Xmm dst, Xmm src) {
    u32(0x1E604000u | (uint32_t(vreg(src)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::movsdLoad(Xmm dst, Reg base, int32_t disp) {
    emitMem(0xFD400000u, vreg(dst), base, disp, 8);
}
void Emitter::movsdStore(Reg base, int32_t disp, Xmm src) {
    emitMem(0xFD000000u, vreg(src), base, disp, 8);
}
void Emitter::movdquLoad(Xmm dst, Reg base, int32_t disp) {
    emitMem(0x3DC00000u, vreg(dst), base, disp, 16);
}
void Emitter::movdquStore(Reg base, int32_t disp, Xmm src) {
    emitMem(0x3D800000u, vreg(src), base, disp, 16);
}
void Emitter::addsd(Xmm dst, Xmm src) {
    u32(0x1E602800u | (uint32_t(vreg(src)) << 16) |
        (uint32_t(vreg(dst)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::subsd(Xmm dst, Xmm src) {
    u32(0x1E603800u | (uint32_t(vreg(src)) << 16) |
        (uint32_t(vreg(dst)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::mulsd(Xmm dst, Xmm src) {
    u32(0x1E600800u | (uint32_t(vreg(src)) << 16) |
        (uint32_t(vreg(dst)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::divsd(Xmm dst, Xmm src) {
    u32(0x1E601800u | (uint32_t(vreg(src)) << 16) |
        (uint32_t(vreg(dst)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::sqrtsd(Xmm dst, Xmm src) {
    u32(0x1E61C000u | (uint32_t(vreg(src)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::xorpdZero(Xmm x) {
    // fmov dD, xzr
    u32(0x9E670000u | (31u << 5) | uint32_t(vreg(x)));
}
void Emitter::andpd(Xmm dst, Xmm src) {
    // AND Vd.16B, Vn.16B, Vm.16B: 0x4E201C00 | Rm<<16 | Rn<<5 | Rd.
    u32(0x4E201C00u | (uint32_t(vreg(src)) << 16) |
        (uint32_t(vreg(dst)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::cmpordpd(Xmm dst, Xmm src) {
    // Ordered mask 0xFFFFFFFFFFFFFFFF in the low lane; lowering does not
    // currently call this helper, keep a conservative scalar compare.
    (void)dst; (void)src;
}
void Emitter::cmppd(Xmm dst, Xmm src, uint8_t imm) {
    (void)dst; (void)src; (void)imm;
}
void Emitter::ucomisd(Xmm a, Xmm b) {
    u32(0x1E602000u | (uint32_t(vreg(b)) << 16) |
        (uint32_t(vreg(a)) << 5));
    flagStyle_ = FlagStyle::Float;
}
void Emitter::cvtsi2sd(Xmm dst, Reg src) {
    // SCVTF Dd, Xn (signed 64-bit integer -> double)
    u32(0x9E620000u | (uint32_t(xr(src)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::cvtsi2sd32(Xmm dst, Reg src) {
    // SXTW x10, Wn; SCVTF Dd, x10
    u32(0x93407C00u | (uint32_t(xr(src)) << 5) | uint32_t(S1));
    u32(0x9E620000u | (uint32_t(S1) << 5) | uint32_t(vreg(dst)));
}
void Emitter::cvttsd2si(Reg dst, Xmm src) {
    // FCVTZS Xd, Dn
    u32(0x9E780000u | (uint32_t(vreg(src)) << 5) | uint32_t(xr(dst)));
}
void Emitter::cvttsd2si32(Reg dst, Xmm src) {
    // FCVTZS Wd, Dn (W write zero-extends into X)
    u32(0x1E780000u | (uint32_t(vreg(src)) << 5) | uint32_t(xr(dst)));
}
void Emitter::movqFromXmm(Reg dst, Xmm src) {
    // FMOV Xd, Dn
    u32(0x9E660000u | (uint32_t(vreg(src)) << 5) | uint32_t(xr(dst)));
}
void Emitter::movqToXmm(Xmm dst, Reg src) {
    // FMOV Dd, Xn
    u32(0x9E670000u | (uint32_t(xr(src)) << 5) | uint32_t(vreg(dst)));
}
void Emitter::roundsd(Xmm dst, Xmm src, uint8_t mode) {
    uint32_t base = 0x1E644000u; // FRINTN
    switch (mode & 3) {
    case 1: base = 0x1E654000u; break; // FRINTM (floor)
    case 2: base = 0x1E64C000u; break; // FRINTP (ceil)
    case 3: base = 0x1E65C000u; break; // FRINTZ (truncate)
    default: break;
    }
    u32(base | (uint32_t(vreg(src)) << 5) | uint32_t(vreg(dst)));
}

// ---- host-call ABI bridge and C entry adapter ----
void Emitter::prepareHostCall(const void* sym) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(sym);
    if (a == reinterpret_cast<uintptr_t>(&xyo_matpow)) {
        // xyo_matpow: out/post become x6/x7; writ/flags/cond/cmp/diff
        // shift down to the first five stack slots.  x0..x5/v0 already
        // match AAPCS64.
        u32(addSubImmW(false, false, S8, XP, 0)); // x17 = sp
        auto ldr = [&](int rt, int off) {
            u32(0xF9400000u | (uint32_t(off / 8) << 10) |
                (uint32_t(S8) << 5) | uint32_t(rt));
        };
        auto str = [&](int rt, int off) {
            u32(0xF9000000u | (uint32_t(off / 8) << 10) |
                (uint32_t(S8) << 5) | uint32_t(rt));
        };
        ldr(S0, 16);   // writ
        ldr(S1, 24);   // flags
        ldr(S2, 32);   // condKind
        ldr(S3, 40);   // cmpKind
        ldr(S4, 48);   // diff
        ldr(S5, 0);    // out
        ldr(S6, 8);    // post
        str(S0, 0);    // A64 stack arg 1 = writ
        str(S1, 8);
        str(S2, 16);
        str(S3, 24);
        str(S4, 32);
        u32(movRegW(6, S5)); // x6 = out
        u32(movRegW(7, S6)); // x7 = post
        return;
    }
    if (a == reinterpret_cast<uintptr_t>(&xyo_proc_push_ex)) {
        // Two stack arguments (mayRecurse, deferYield) become x6/x7.
        u32(addSubImmW(false, false, S8, XP, 0));
        u32(0xF9400000u | (uint32_t(S8) << 5) | 6u);
        u32(0xF9400000u | (1u << 10) | (uint32_t(S8) << 5) | 7u);
        return;
    }
}
void Emitter::emitHostCoroDone(uint32_t doneOff) {
    // Host-facing CoroDone(handle): x0 = handle; return handle->done.
    u32(0xD503245Fu); // BTI c
    const uint32_t off = doneOff / 8u;
    if (doneOff % 8u == 0 && off <= 0xFFFu) {
        u32(0xF9400000u | (off << 10)); // ldr x0,[x0,#doneOff]
    } else {
        emitMaterialize(S1, doneOff);
        u32(addSubRegW(false, false, S0, 0, S1)); // x9 = x0 + doneOff
        u32(0xF9400000u | (uint32_t(S0) << 5)); // ldr x0,[x9]
    }
    u32(0xD65F03C0u);
}
void Emitter::emitHostCoroDestroy(const void* fn) {
    // Host-facing CoroDestroy(handle): x0 already holds handle.
    u32(0xD503245Fu); // BTI c
    u32(0xA9BF7BFDu); // stp x29,x30,[sp,#-16]!
    u32(addSubImmW(false, false, 29, XP, 0)); // mov x29,sp
    emitMaterialize(S7, reinterpret_cast<uintptr_t>(fn));
    u32(0xD63F0000u | (uint32_t(S7) << 5)); // blr x16
    u32(0xA8C17BFDu); // ldp x29,x30,[sp],#16
    u32(0xD65F03C0u);
}
void Emitter::emitHostEntryAdapter(Label body) {
    // BTI c (hint on non-BTI cores); stp x29,x30,[sp,#-16]! ; mov x29,sp ;
    // sub sp,#8 ; bl body ; ldp x29,x30,[sp],#16 ; ret.
    u32(0xD503245Fu); // BTI c
    u32(0xA9BF7BFDu);
    u32(addSubImmW(false, false, 29, XP, 0)); // mov x29, sp
    u32(addSubImmW(true, false, XP, XP, 8));
    addFixup(FixKind::B26, labelIndex(body));
    u32(0x94000000u);
    u32(0xA8C17BFDu);
    u32(0xD65F03C0u);
}

} // namespace xyo::native

#endif // __aarch64__ || _M_ARM64
