#if defined(__arm__) && !defined(__EMSCRIPTEN__)
// xyo-cpp: AArch32 (armv7) machine-code emitter for the LLVM-free native
// backend.  See a32_emit.hpp and a32_runtime.cpp for the design.
#include "a32_emit.hpp"

#include <cassert>
#include <cstdint>
#include <cstring>

namespace xyo::native {

using a32::Helper;
using a32::kGprCount;
using a32::kSavedR10Off;
using a32::kVregBlockBytes;
using a32::kXmmBase;
using a32::kXmmOff;
using a32::kXmmStride;

namespace {
constexpr int kSp = 13;
constexpr int kLr = 14;
constexpr int kPc = 15;

bool armImm(uint32_t v, uint32_t& out) {
    for (uint32_t rot = 0; rot < 16; ++rot) {
        for (uint32_t imm8 = 0; imm8 < 256; ++imm8) {
            const uint32_t r = (rot == 0) ? imm8
                : ((imm8 >> (2 * rot)) | (imm8 << (32 - 2 * rot)));
            if (r == v) {
                out = (rot << 8) | imm8;
                return true;
            }
        }
    }
    return false;
}
} // namespace

void Emitter::u32(uint32_t w) {
    code_.push_back(static_cast<uint8_t>(w & 0xff));
    code_.push_back(static_cast<uint8_t>((w >> 8) & 0xff));
    code_.push_back(static_cast<uint8_t>((w >> 16) & 0xff));
    code_.push_back(static_cast<uint8_t>((w >> 24) & 0xff));
}
void Emitter::patchWord(size_t at, uint32_t w) {
    assert(at + 4 <= code_.size());
    code_[at] = static_cast<uint8_t>(w & 0xff);
    code_[at + 1] = static_cast<uint8_t>((w >> 8) & 0xff);
    code_[at + 2] = static_cast<uint8_t>((w >> 16) & 0xff);
    code_[at + 3] = static_cast<uint8_t>((w >> 24) & 0xff);
}
uint32_t Emitter::readWord(size_t at) const {
    assert(at + 4 <= code_.size());
    return uint32_t(code_[at]) | (uint32_t(code_[at + 1]) << 8) |
           (uint32_t(code_[at + 2]) << 16) |
           (uint32_t(code_[at + 3]) << 24);
}
Emitter::Label Emitter::newLabel() {
    Label l;
    l.pos = -1 - static_cast<int32_t>(labelPos_.size());
    labelPos_.push_back(-1);
    return l;
}
void Emitter::bind(Label label) {
    const int idx = labelIndex(label);
    assert(idx >= 0 && idx < static_cast<int>(labelPos_.size()));
    labelPos_[idx] = static_cast<int32_t>(code_.size());
}
void Emitter::resolve() {
    for (const Fixup& f : fixups_) {
        assert(f.labelIdx >= 0 && f.labelIdx < static_cast<int>(labelPos_.size()));
        const int32_t target = labelPos_[f.labelIdx];
        assert(target >= 0);
        if (f.kind == FixKind::Branch24) {
            const int32_t delta = target - (f.at + 8);
            assert((delta & 3) == 0);
            const uint32_t imm24 = static_cast<uint32_t>(delta >> 2) & 0xFFFFFFu;
            patchWord(f.at, (readWord(f.at) & 0xFF000000u) | imm24);
        } else {
            const int32_t delta = target - f.at;
            patchWord(f.at, static_cast<uint32_t>(delta));
        }
    }
    fixups_.clear();
    for (size_t at : frameSites_) {
        if (readWord(at) == 0) {
            // patchU32 was not called; keep the placeholder large enough.
        }
    }
}
void Emitter::clear() {
    code_.clear();
    labelPos_.clear();
    fixups_.clear();
    frameSites_.clear();
    hasImm64_ = false;
    lastImm64At_ = 0;
    frameStarted_ = false;
    frameReady_ = false;
}

void Emitter::insMovReg(int rd, int rm) {
    u32(0xE1A00000u | (uint32_t(rd) << 12) | uint32_t(rm));
}
void Emitter::insMovFromSp(int rd) { insMovReg(rd, kSp); }
void Emitter::insMovToSp(int rm) { insMovReg(kSp, rm); }
void Emitter::insAddImm12(int rd, int rn, uint32_t imm) {
    u32(0xE2800000u | (uint32_t(rn) << 16) | (uint32_t(rd) << 12) |
        (imm & 0xFFFu));
}
void Emitter::insSubImm12(int rd, int rn, uint32_t imm) {
    u32(0xE2400000u | (uint32_t(rn) << 16) | (uint32_t(rd) << 12) |
        (imm & 0xFFFu));
}
void Emitter::insAddReg(int rd, int rn, int rm) {
    u32(0xE0800000u | (uint32_t(rn) << 16) | (uint32_t(rd) << 12) |
        uint32_t(rm));
}
void Emitter::insSubReg(int rd, int rn, int rm) {
    u32(0xE0400000u | (uint32_t(rn) << 16) | (uint32_t(rd) << 12) |
        uint32_t(rm));
}
void Emitter::insLdr(int rt, int rn, uint32_t off) {
    assert(off <= 4095u);
    u32(0xE5900000u | (uint32_t(rn) << 16) | (uint32_t(rt) << 12) | off);
}
void Emitter::insStr(int rt, int rn, uint32_t off) {
    assert(off <= 4095u);
    u32(0xE5800000u | (uint32_t(rn) << 16) | (uint32_t(rt) << 12) | off);
}
void Emitter::insCmpImm(int rn, uint32_t imm) {
    if (imm <= 255u) {
        u32(0xE3500000u | (uint32_t(rn) << 16) | imm);
        return;
    }
    insMov32(12, imm);
    insCmpReg(rn, 12);
}
void Emitter::insCmpReg(int rn, int rm) {
    u32(0xE1500000u | (uint32_t(rn) << 16) | uint32_t(rm));
}
void Emitter::insMovW(int rd, uint16_t imm) {
    u32(0xE3000000u | ((uint32_t(imm >> 12) & 0xFu) << 16) |
        (uint32_t(rd) << 12) | (uint32_t(imm) & 0xFFFu));
}
void Emitter::insMovT(int rd, uint16_t imm) {
    u32(0xE3400000u | ((uint32_t(imm >> 12) & 0xFu) << 16) |
        (uint32_t(rd) << 12) | (uint32_t(imm) & 0xFFFu));
}
void Emitter::insMov32(int rd, uint32_t v, bool forcePair) {
    insMovW(rd, static_cast<uint16_t>(v & 0xFFFFu));
    if (forcePair || (v >> 16) != 0)
        insMovT(rd, static_cast<uint16_t>(v >> 16));
}
void Emitter::insVstrD0(int rn, uint32_t off) {
    // vstr d0, [rn, #off] (off must be a multiple of 4, <= 1020)
    assert((off & 3u) == 0 && off <= 1020u);
    u32(0xED800B00u | (uint32_t(rn) << 16) | (off >> 2));
}
void Emitter::emitAddRegImm32(int rd, int rn, uint32_t imm, bool sub) {
    if (imm == 0) {
        if (rd != rn) insMovReg(rd, rn);
        return;
    }
    uint32_t enc = 0;
    if (imm <= 255u || armImm(imm, enc)) {
        u32((sub ? 0xE2400000u : 0xE2800000u) |
            (uint32_t(rn) << 16) | (uint32_t(rd) << 12) |
            (imm <= 255u ? imm : enc));
        return;
    }
    int scratch = 12;
    if (rd == scratch || rn == scratch) {
        for (int cand : {0, 1, 2, 3}) {
            if (cand != rd && cand != rn) { scratch = cand; break; }
        }
    }
    insMov32(scratch, imm);
    if (sub) insSubReg(rd, rn, scratch);
    else insAddReg(rd, rn, scratch);
}
void Emitter::emitBranchFixup(uint32_t base, Label label, uint32_t cond) {
    const size_t at = code_.size();
    u32((base & 0x0FFFFFFFu) | ((cond & 0xFu) << 28));
    fixups_.push_back(Fixup{static_cast<int32_t>(at), labelIndex(label),
                            FixKind::Branch24});
}
void Emitter::updateRspSlot() {
    if (!frameReady_) return;
    insMovFromSp(2);
    insStr(2, 10, gprOff(Reg::rsp));
    insMov32(3, 0);
    insStr(3, 10, gprOff(Reg::rsp) + 4);
}
void Emitter::loadSlot64(int rdLo, int rdHi, uint32_t off) {
    insLdr(rdLo, 10, off);
    insLdr(rdHi, 10, off + 4);
}
void Emitter::storeSlot64(int rsLo, int rsHi, uint32_t off) {
    insStr(rsLo, 10, off);
    insStr(rsHi, 10, off + 4);
}
void Emitter::syncPhysicalForReg(Reg r) {
    if (!frameReady_) return;
    if (r == Reg::rsp) {
        insLdr(12, 10, gprOff(r));
        insMovToSp(12);
    } else if (r == Reg::rbp) {
        insLdr(12, 10, gprOff(r));
        insMovReg(11, 12);
    }
}

void Emitter::emitHelperCall(uint32_t helper, uint32_t a, uint32_t b,
                             uint32_t c) {
    insMovReg(0, 10);
    insMov32(1, a);
    insMov32(2, b);
    insMov32(3, c);
    insLdr(12, 8, helper * 4u);
    u32(0xE12FFF3Cu); // blx r12
}
void Emitter::emitHostDispatchImm(uint32_t target) {
    insMovReg(0, 10);
    insMovFromSp(1);
    insMov32(2, target);
    insMov32(3, 0);
    insLdr(12, 8, uint32_t(Helper::HostCall) * 4u);
    u32(0xE12FFF3Cu);
}
void Emitter::emitHostDispatchReg(Reg r) {
    insMovReg(0, 10);
    insMovFromSp(1);
    insLdr(2, 10, gprOff(r));
    insMov32(3, 0);
    insLdr(12, 8, uint32_t(Helper::HostCall) * 4u);
    u32(0xE12FFF3Cu);
}
void Emitter::emitFrameSetup() {
    // SP = SP - frameSize (patched later; includes kVregBlockBytes);
    // r0 holds the incoming caller vreg block pointer.
    const size_t ldrAt = code_.size();
    u32(0xE59FC000u); // ldr r12, [pc, #imm] (patched after layout)
    insSubReg(kSp, kSp, 12);
    insMovReg(10, kSp);
    insStr(0, 10, kSavedR10Off); // save incoming/caller vreg block pointer
    // zero flags
    insMovW(1, 0);
    insStr(1, 10, a32::kFlagsOff);
    // copy 384 bytes (16 GPR + 16 XMM slots) from r0 to r10.
    insMovW(1, 0);
    Label loop = newLabel();
    bind(loop);
    insAddReg(3, 0, 1);
    insLdr(2, 3, 0);
    insAddReg(3, 10, 1);
    insStr(2, 3, 0);
    emitAddRegImm32(1, 1, 4, false);
    insCmpImm(1, 384);
    emitBranchFixup(0x0A000000u, loop, 1); // bne loop
    // initialize virtual rbp/rsp slots to the new frame/current SP.
    insStr(11, 10, gprOff(Reg::rbp));
    insMovW(1, 0);
    insStr(1, 10, gprOff(Reg::rbp) + 4);
    insMovFromSp(1);
    insStr(1, 10, gprOff(Reg::rsp));
    insMovW(1, 0);
    insStr(1, 10, gprOff(Reg::rsp) + 4);
    // branch over the frame-size literal; literal is the last word before
    // subsequent code so lower's patchU32(offset()-4) updates it.
    const size_t brAt = code_.size();
    u32(0xEA000000u); // b next (skip literal)
    const size_t litAt = code_.size();
    u32(0); // patched by patchU32 with frame + kVregBlockBytes
    const int32_t ldrDelta = static_cast<int32_t>(litAt - (ldrAt + 8));
    assert(ldrDelta >= 0 && (ldrDelta & 3) == 0 && ldrDelta <= 4095);
    patchWord(ldrAt, 0xE59FC000u | static_cast<uint32_t>(ldrDelta));
    (void)brAt;
    frameSites_.push_back(litAt);
    frameReady_ = true;
    frameStarted_ = true;
}

void Emitter::movRR(Reg dst, Reg src) {
    if (dst == Reg::rbp && src == Reg::rsp) {
        insMovFromSp(11);
        if (!frameReady_) {
            insStr(kLr, 11, 8); // save LR at [rbp+8] = entry slot
        } else {
            insStr(11, 10, gprOff(dst));
            insMov32(1, 0);
            insStr(1, 10, gprOff(dst) + 4);
        }
        return;
    }
    if (!frameReady_) return;
    if (src == Reg::rsp) {
        // Lowering's coroutine save/restore copies the x86 local frame
        // starting at the frame bottom.  Our vreg block sits below that
        // frame, so expose physical SP + kVregBlockBytes for those copies.
        insLdr(12, 10, gprOff(src));
        emitAddRegImm32(12, 12, kVregBlockBytes, false);
        if (dst == Reg::rbp) {
            insMovReg(11, 12);
            insStr(12, 10, gprOff(dst));
            insMov32(1, 0);
            insStr(1, 10, gprOff(dst) + 4);
        } else {
            insStr(12, 10, gprOff(dst));
            insMov32(1, 0);
            insStr(1, 10, gprOff(dst) + 4);
        }
        return;
    }
    if (dst == Reg::rsp) {
        if (src != Reg::rsp) {
            insLdr(12, 10, gprOff(src));
            insMovToSp(12);
        }
        insMovFromSp(12);
        insStr(12, 10, gprOff(dst));
        insMov32(1, 0);
        insStr(1, 10, gprOff(dst) + 4);
        return;
    }
    if (dst == Reg::rbp) {
        insLdr(12, 10, gprOff(src));
        insMovReg(11, 12);
        insStr(12, 10, gprOff(dst));
        insMov32(1, 0);
        insStr(1, 10, gprOff(dst) + 4);
        return;
    }
    insLdr(0, 10, gprOff(src));
    insLdr(1, 10, gprOff(src) + 4);
    insStr(0, 10, gprOff(dst));
    insStr(1, 10, gprOff(dst) + 4);
}
void Emitter::movImm64(Reg dst, int64_t imm) {
    const uint32_t lo = static_cast<uint32_t>(static_cast<uint64_t>(imm));
    const uint32_t hi = static_cast<uint32_t>(static_cast<uint64_t>(imm) >> 32);
    if (!frameReady_ && dst == Reg::rbp) {
        insMov32(12, lo);
        insMovReg(11, 12);
        return;
    }
    lastImm64At_ = code_.size();
    hasImm64_ = true;
    // Fixed four-instruction immediate pair for AOT relocation patching.
    insMov32(2, lo, true);
    insMov32(3, hi, true);
    if (!frameReady_) return;
    insStr(2, 10, gprOff(dst));
    insStr(3, 10, gprOff(dst) + 4);
    syncPhysicalForReg(dst);
}
void Emitter::movImm(Reg dst, int64_t imm) {
    const uint32_t lo = static_cast<uint32_t>(static_cast<uint64_t>(imm));
    const uint32_t hi = static_cast<uint32_t>(static_cast<uint64_t>(imm) >> 32);
    if (dst == Reg::rsp) {
        insMov32(12, lo);
        insMovToSp(12);
        if (frameReady_) {
            insStr(12, 10, gprOff(dst));
            insMov32(1, 0);
            insStr(1, 10, gprOff(dst) + 4);
        }
        return;
    }
    if (!frameReady_) return;
    insMov32(2, lo);
    insMov32(3, hi);
    insStr(2, 10, gprOff(dst));
    insStr(3, 10, gprOff(dst) + 4);
    syncPhysicalForReg(dst);
}
void Emitter::movImm32signext(Reg dst, int32_t imm) {
    movImm(dst, static_cast<int64_t>(imm));
}
void Emitter::movMR(Reg dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::Load64), uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::movRM(Reg base, int32_t disp, Reg src) {
    emitHelperCall(uint32_t(Helper::Store64), uint32_t(src),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::movMRIdx(Reg dst, Reg base, Reg index, int32_t disp) {
    const uint32_t packed = uint32_t(base) | (uint32_t(index) << 8);
    emitHelperCall(uint32_t(Helper::Load64Idx), uint32_t(dst), packed,
                   static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::movRMIdx(Reg base, Reg index, int32_t disp, Reg src) {
    const uint32_t packed = uint32_t(base) | (uint32_t(index) << 8);
    emitHelperCall(uint32_t(Helper::Store64Idx), uint32_t(src), packed,
                   static_cast<uint32_t>(disp));
}
void Emitter::movMR32(Reg dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::Load32), uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::movRM32(Reg base, int32_t disp, Reg src) {
    emitHelperCall(uint32_t(Helper::Store32), uint32_t(src),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::movMR8(Reg dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::Load8), uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::movZX16MR(Reg dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::Load16ZX), uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::movRM8(Reg base, int32_t disp, Reg src) {
    emitHelperCall(uint32_t(Helper::Store8), uint32_t(src),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::lea(Reg dst, Reg base, int32_t disp) {
    if (dst == Reg::rsp) {
        if (!frameReady_) return;
        insLdr(12, 10, gprOff(base));
        emitAddRegImm32(12, 12, static_cast<uint32_t>(disp), false);
        insMovToSp(12);
        insStr(12, 10, gprOff(dst));
        insMov32(1, 0);
        insStr(1, 10, gprOff(dst) + 4);
        return;
    }
    emitHelperCall(uint32_t(Helper::Lea), uint32_t(dst), uint32_t(base),
                   static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::leaLabel(Reg dst, Label label) {
    const size_t at = code_.size();
    u32(0xE59F0004u); // ldr r0, [pc, #4] -> literal at at+12
    u32(0xE08F0000u); // add r0, pc, r0 (pc=at+12)
    u32(0xEA000000u); // b skip literal (pc=at+16 -> at+16)
    const size_t litAt = code_.size();
    u32(0);
    fixups_.push_back(Fixup{static_cast<int32_t>(litAt), labelIndex(label),
                            FixKind::LiteralDelta});
    (void)at;
    if (!frameReady_) return;
    insStr(0, 10, gprOff(dst));
    insMov32(1, 0);
    insStr(1, 10, gprOff(dst) + 4);
    syncPhysicalForReg(dst);
}

void Emitter::addRR(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::AddRR), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::subRR(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::SubRR), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::andRR(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::AndRR), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::orRR(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::OrRR), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::xorRR(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::XorRR), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::imulRR(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::ImulRR), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
static inline uint32_t immLo(int32_t imm) {
    return static_cast<uint32_t>(imm);
}
static inline uint32_t immHi(int32_t imm) {
    return imm < 0 ? 0xFFFFFFFFu : 0u;
}
void Emitter::addImm(Reg dst, int32_t imm) {
    if (dst == Reg::rsp) {
        if (!frameReady_) return;
        insMovFromSp(12);
        emitAddRegImm32(12, 12, static_cast<uint32_t>(imm), false);
        insMovToSp(12);
        insStr(12, 10, gprOff(dst));
        insMov32(1, 0);
        insStr(1, 10, gprOff(dst) + 4);
        return;
    }
    emitHelperCall(uint32_t(Helper::AddImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
    syncPhysicalForReg(dst);
}
void Emitter::subImm(Reg dst, int32_t imm) {
    if (dst == Reg::rsp && !frameReady_ && imm == 1024) {
        emitFrameSetup();
        return;
    }
    if (dst == Reg::rsp) {
        if (!frameReady_) return;
        insMovFromSp(12);
        emitAddRegImm32(12, 12, static_cast<uint32_t>(imm), true);
        insMovToSp(12);
        insStr(12, 10, gprOff(dst));
        insMov32(1, 0);
        insStr(1, 10, gprOff(dst) + 4);
        return;
    }
    emitHelperCall(uint32_t(Helper::SubImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
    syncPhysicalForReg(dst);
}
void Emitter::andImm(Reg dst, int32_t imm) {
    emitHelperCall(uint32_t(Helper::AndImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
    syncPhysicalForReg(dst);
}
void Emitter::orImm(Reg dst, int32_t imm) {
    emitHelperCall(uint32_t(Helper::OrImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
    syncPhysicalForReg(dst);
}
void Emitter::xorImm(Reg dst, int32_t imm) {
    emitHelperCall(uint32_t(Helper::XorImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
    syncPhysicalForReg(dst);
}
void Emitter::cmpImm(Reg dst, int32_t imm) {
    emitHelperCall(uint32_t(Helper::CmpImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
}
void Emitter::cmpRR(Reg a, Reg b) {
    emitHelperCall(uint32_t(Helper::CmpRR), uint32_t(a), uint32_t(b), 0);
}
void Emitter::testRR(Reg a, Reg b) {
    emitHelperCall(uint32_t(Helper::TestRR), uint32_t(a), uint32_t(b), 0);
}
void Emitter::testImm(Reg dst, int32_t imm) {
    emitHelperCall(uint32_t(Helper::TestImm), uint32_t(dst), immLo(imm),
                   immHi(imm));
}
void Emitter::neg(Reg r) {
    emitHelperCall(uint32_t(Helper::Neg), uint32_t(r), 0, 0);
    syncPhysicalForReg(r);
}
void Emitter::notReg(Reg r) {
    emitHelperCall(uint32_t(Helper::Not), uint32_t(r), 0, 0);
    syncPhysicalForReg(r);
}
void Emitter::shlImm(Reg r, uint8_t imm) {
    emitHelperCall(uint32_t(Helper::ShlImm), uint32_t(r), imm, 0);
    syncPhysicalForReg(r);
}
void Emitter::shrImm(Reg r, uint8_t imm) {
    emitHelperCall(uint32_t(Helper::ShrImm), uint32_t(r), imm, 0);
    syncPhysicalForReg(r);
}
void Emitter::sarImm(Reg r, uint8_t imm) {
    emitHelperCall(uint32_t(Helper::SarImm), uint32_t(r), imm, 0);
    syncPhysicalForReg(r);
}

void Emitter::push(Reg r) {
    if (r == Reg::rbp) {
        // A generated-function prologue always starts by pushing rbp; reset
        // per-function emitter state when a new function begins.
        frameReady_ = false;
        frameStarted_ = true;
        insSubImm12(kSp, kSp, 8);
        insStr(11, kSp, 0);
        return;
    }
    if (!frameReady_) {
        insSubImm12(kSp, kSp, 8);
        return;
    }
    insLdr(0, 10, gprOff(r));
    insLdr(1, 10, gprOff(r) + 4);
    insSubImm12(kSp, kSp, 8);
    insStr(0, kSp, 0);
    insStr(1, kSp, 4);
    updateRspSlot();
}
void Emitter::pop(Reg r) {
    insLdr(0, kSp, 0);
    insLdr(1, kSp, 4);
    insAddImm12(kSp, kSp, 8);
    if (frameReady_) {
        updateRspSlot();
        if (r == Reg::rbp) {
            insMovReg(11, 0);
            insStr(0, 10, gprOff(r));
            insStr(1, 10, gprOff(r) + 4);
        } else if (r == Reg::rsp) {
            insMovToSp(0);
        } else {
            insStr(0, 10, gprOff(r));
            insStr(1, 10, gprOff(r) + 4);
        }
    }
}
void Emitter::callRel32(Label label) {
    insMovReg(0, 10);
    insSubImm12(kSp, kSp, 8);
    emitBranchFixup(0x0B000000u, label, 14);
}
void Emitter::callAbs(const void* target) {
    emitHostDispatchImm(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(target)));
}
void Emitter::call(Reg r) { emitHostDispatchReg(r); }
void Emitter::ret() {
    // A32 keeps virtual registers in a per-function memory block.  Internal
    // generated-code calls pass args by copying the caller block into the
    // callee; on return propagate the SysV-style integer and double return
    // registers (virtual rax and xmm0) back into the caller block.
    insLdr(12, 10, kSavedR10Off);
    if (frameReady_) {
        insLdr(0, 10, 0);
        insLdr(1, 10, 4);
        insStr(0, 12, 0);
        insStr(1, 12, 4);
        insLdr(0, 10, kXmmOff(0));
        insLdr(1, 10, kXmmOff(0) + 4);
        insStr(0, 12, kXmmOff(0));
        insStr(1, 12, kXmmOff(0) + 4);
    }
    insLdr(kLr, kSp, 0);
    insAddImm12(kSp, kSp, 8);
    insMovReg(10, 12);
    u32(0xE12FFF1Eu); // bx lr
}
void Emitter::jmp(Label label) {
    // Leave the caller vreg block pointer in r0 for tail-jumps into a
    // generated function prologue (coroutine resume wrapper).  Generated
    // code never keeps live state in physical r0.
    insMovReg(0, 10);
    emitBranchFixup(0x0A000000u, label, 14);
}
void Emitter::jmpReg(Reg r) {
    if (frameReady_) insLdr(12, 10, gprOff(r));
    else { insMovReg(12, 11); }
    u32(0xE12FFF1Cu); // bx r12
}
void Emitter::jcc(Cond cc, Label label) {
    emitHelperCall(uint32_t(Helper::Cond), static_cast<uint32_t>(cc), 0, 0);
    insCmpImm(0, 0);
    emitBranchFixup(0x0A000000u, label, 1); // bne
}
void Emitter::repMovsq() {
    emitHelperCall(uint32_t(Helper::RepMovsq), 0, 0, 0);
}
void Emitter::clobberCoroResume() {}
void Emitter::setcc(Cond cc, Reg r) {
    emitHelperCall(uint32_t(Helper::SetCC), uint32_t(r),
                   static_cast<uint32_t>(cc), 0);
    syncPhysicalForReg(r);
}
void Emitter::movzx8to64(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::Movzx8), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::movsxd(Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::Movsxd), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::movsxdMR(Reg dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::MovsxdMR), uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
    syncPhysicalForReg(dst);
}
void Emitter::cmovcc(Cond cc, Reg dst, Reg src) {
    emitHelperCall(uint32_t(Helper::CmovCC), uint32_t(dst), uint32_t(src),
                   static_cast<uint32_t>(cc));
    syncPhysicalForReg(dst);
}
void Emitter::cqo() { emitHelperCall(uint32_t(Helper::Cqo), 0, 0, 0); }
void Emitter::idivReg(Reg r) {
    emitHelperCall(uint32_t(Helper::Idiv), uint32_t(r), 0, 0);
}
void Emitter::divReg(Reg r) {
    emitHelperCall(uint32_t(Helper::Div), uint32_t(r), 0, 0);
}
void Emitter::mulReg(Reg r) {
    emitHelperCall(uint32_t(Helper::Mul), uint32_t(r), 0, 0);
}
void Emitter::cvtsi2sd32(Xmm dst, Reg src) {
    emitHelperCall(uint32_t(Helper::Cvtsi2sd32), uint32_t(dst),
                   uint32_t(src), 0);
}
void Emitter::cvttsd2si32(Reg dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Cvttsd2si32), uint32_t(dst),
                   uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::movsdRR(Xmm dst, Xmm src) {
    if (!frameReady_) return;
    insLdr(0, 10, xmmOff(src));
    insLdr(1, 10, xmmOff(src) + 4);
    insStr(0, 10, xmmOff(dst));
    insStr(1, 10, xmmOff(dst) + 4);
    insMov32(0, 0);
    insStr(0, 10, xmmOff(dst) + 8);
    insStr(0, 10, xmmOff(dst) + 12);
}
void Emitter::movsdLoad(Xmm dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::Load64), 16u + uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::movsdStore(Reg base, int32_t disp, Xmm src) {
    emitHelperCall(uint32_t(Helper::Store64), 16u + uint32_t(src),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::addsd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Addsd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::subsd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Subsd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::mulsd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Mulsd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::divsd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Divsd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::xorpdZero(Xmm x) {
    if (!frameReady_) return;
    insMov32(0, 0);
    const uint32_t off = xmmOff(x);
    insStr(0, 10, off);
    insStr(0, 10, off + 4);
    insStr(0, 10, off + 8);
    insStr(0, 10, off + 12);
}
void Emitter::andpd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Andpd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::cmpordpd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Cmpordpd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::cmppd(Xmm dst, Xmm src, uint8_t imm) {
    emitHelperCall(uint32_t(Helper::Cmppd), uint32_t(dst), uint32_t(src), imm);
}
void Emitter::ucomisd(Xmm a, Xmm b) {
    emitHelperCall(uint32_t(Helper::Ucomisd), uint32_t(a), uint32_t(b), 0);
}
void Emitter::cvtsi2sd(Xmm dst, Reg src) {
    emitHelperCall(uint32_t(Helper::Cvtsi2sd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::cvttsd2si(Reg dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Cvttsd2si), uint32_t(dst), uint32_t(src), 0);
    syncPhysicalForReg(dst);
}
void Emitter::movqFromXmm(Reg dst, Xmm src) {
    if (!frameReady_) return;
    insLdr(0, 10, xmmOff(src));
    insLdr(1, 10, xmmOff(src) + 4);
    insStr(0, 10, gprOff(dst));
    insStr(1, 10, gprOff(dst) + 4);
    syncPhysicalForReg(dst);
}
void Emitter::movqToXmm(Xmm dst, Reg src) {
    if (!frameReady_) return;
    insLdr(0, 10, gprOff(src));
    insLdr(1, 10, gprOff(src) + 4);
    insStr(0, 10, xmmOff(dst));
    insStr(1, 10, xmmOff(dst) + 4);
    insMov32(0, 0);
    insStr(0, 10, xmmOff(dst) + 8);
    insStr(0, 10, xmmOff(dst) + 12);
}
void Emitter::sqrtsd(Xmm dst, Xmm src) {
    emitHelperCall(uint32_t(Helper::Sqrtsd), uint32_t(dst), uint32_t(src), 0);
}
void Emitter::roundsd(Xmm dst, Xmm src, uint8_t mode) {
    emitHelperCall(uint32_t(Helper::Roundsd), uint32_t(dst), uint32_t(src), mode);
}
void Emitter::movdquLoad(Xmm dst, Reg base, int32_t disp) {
    emitHelperCall(uint32_t(Helper::Load64), 16u + uint32_t(dst),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::movdquStore(Reg base, int32_t disp, Xmm src) {
    emitHelperCall(uint32_t(Helper::Store64), 16u + uint32_t(src),
                   uint32_t(base), static_cast<uint32_t>(disp));
}
void Emitter::ud2() { u32(0xE7F000F0u); }
void Emitter::patchU32(size_t at, uint32_t v) {
    for (size_t lit : frameSites_) {
        if (lit == at) {
            patchWord(at, v + kVregBlockBytes);
            return;
        }
    }
    patchWord(at, v);
}

// ---------------------------------------------------------------------------
// Host-facing adapters.  C ABI enters these; they build the initial virtual
// register block and call a generated body using the internal A32 convention.
// ---------------------------------------------------------------------------
namespace {
constexpr uint32_t kSaveArea = 40;
} // namespace

void Emitter::emitHostEntryAdapter(Label body) {
    // Save r4-r8, r10, r11 and lr (32 bytes, SP stays 8-byte aligned).
    insSubImm12(kSp, kSp, kSaveArea);
    insStr(4, kSp, 0); insStr(5, kSp, 4); insStr(6, kSp, 8);
    insStr(7, kSp, 12); insStr(8, kSp, 16); insStr(10, kSp, 20);
    insStr(11, kSp, 24); insStr(kLr, kSp, 28); insStr(9, kSp, 32);
    insMovReg(4, 0); // r4 = ctx
    insMovReg(5, 2); // r5 = second C arg low (AAPCS32 r2:r3 for int64)
    insMovReg(6, 3); // r6 = second C arg high
    insMov32(12, kVregBlockBytes);
    insSubReg(kSp, kSp, 12);
    insMovReg(10, kSp);
    // zero block and loop
    insMovW(1, 0);
    insMovW(2, 0);
    Label loop = newLabel();
    bind(loop);
    insAddReg(3, 10, 1);
    insStr(2, 3, 0);
    emitAddRegImm32(1, 1, 4, false);
    insCmpImm(1, kVregBlockBytes);
    emitBranchFixup(0x0A000000u, loop, 1);
    // virtual rdi = ctx; virtual rsi = second C argument (r2:r3);
    // virtual xmm0 = second C argument when it is double (d0).
    insStr(4, 10, gprOff(Reg::rdi));
    insStr(5, 10, gprOff(Reg::rsi));
    insStr(6, 10, gprOff(Reg::rsi) + 4);
    insVstrD0(10, kXmmOff(0));
    emitAotAddress(8, reinterpret_cast<const void*>(xyo_a32_helper_table));
    insMovReg(0, 10);
    insSubImm12(kSp, kSp, 8);
    emitBranchFixup(0x0B000000u, body, 14);
    emitAddRegImm32(kSp, kSp, kVregBlockBytes, false);
    insLdr(kLr, kSp, 28); insLdr(11, kSp, 24); insLdr(10, kSp, 20);
    insLdr(9, kSp, 32); insLdr(8, kSp, 16); insLdr(7, kSp, 12);
    insLdr(6, kSp, 8); insLdr(5, kSp, 4); insLdr(4, kSp, 0);
    insAddImm12(kSp, kSp, kSaveArea);
    u32(0xE12FFF1Eu); // bx lr
}

void Emitter::emitHostParforAdapter(Label body) {
    insSubImm12(kSp, kSp, kSaveArea);
    insStr(4, kSp, 0); insStr(5, kSp, 4); insStr(6, kSp, 8);
    insStr(7, kSp, 12); insStr(8, kSp, 16); insStr(10, kSp, 20);
    insStr(11, kSp, 24); insStr(kLr, kSp, 28); insStr(9, kSp, 32);
    insMovReg(4, 0); // ctx
    insMovReg(5, 2); // iter low
    insMovReg(6, 3); // iter high
    insMov32(12, kVregBlockBytes);
    insSubReg(kSp, kSp, 12);
    insMovReg(10, kSp);
    // original C stack args are at sp + kVregBlockBytes + kSaveArea
    constexpr uint32_t kArgOff = kVregBlockBytes + kSaveArea;
    insLdr(7, kSp, kArgOff + 0); // lists
    insLdr(8, kSp, kArgOff + 4); // bases
    insMovW(1, 0);
    insMovW(2, 0);
    Label loop = newLabel();
    bind(loop);
    insAddReg(3, 10, 1);
    insStr(2, 3, 0);
    emitAddRegImm32(1, 1, 4, false);
    insCmpImm(1, kVregBlockBytes);
    emitBranchFixup(0x0A000000u, loop, 1);
    insStr(4, 10, gprOff(Reg::rdi)); // ctx
    insStr(5, 10, gprOff(Reg::rsi));
    insStr(6, 10, gprOff(Reg::rsi) + 4); // iter
    insStr(7, 10, gprOff(Reg::rdx)); // lists
    insStr(8, 10, gprOff(Reg::rcx)); // bases
    insVstrD0(10, kXmmOff(0)); // ctr bits into xmm0
    emitAotAddress(8, reinterpret_cast<const void*>(xyo_a32_helper_table));
    insMovReg(0, 10);
    insSubImm12(kSp, kSp, 8);
    emitBranchFixup(0x0B000000u, body, 14);
    emitAddRegImm32(kSp, kSp, kVregBlockBytes, false);
    insLdr(kLr, kSp, 28); insLdr(11, kSp, 24); insLdr(10, kSp, 20);
    insLdr(9, kSp, 32); insLdr(8, kSp, 16); insLdr(7, kSp, 12);
    insLdr(6, kSp, 8); insLdr(5, kSp, 4); insLdr(4, kSp, 0);
    insAddImm12(kSp, kSp, kSaveArea);
    u32(0xE12FFF1Eu);
}

void Emitter::emitHostCoroResumeAdapter(Label rawResume) {
    insSubImm12(kSp, kSp, kSaveArea);
    insStr(4, kSp, 0); insStr(5, kSp, 4); insStr(6, kSp, 8);
    insStr(7, kSp, 12); insStr(8, kSp, 16); insStr(10, kSp, 20);
    insStr(11, kSp, 24); insStr(kLr, kSp, 28); insStr(9, kSp, 32);
    insMovReg(4, 0); // handle
    insMov32(12, kVregBlockBytes);
    insSubReg(kSp, kSp, 12);
    insMovReg(10, kSp);
    insMovW(1, 0);
    insMovW(2, 0);
    Label loop = newLabel();
    bind(loop);
    insAddReg(3, 10, 1);
    insStr(2, 3, 0);
    emitAddRegImm32(1, 1, 4, false);
    insCmpImm(1, kVregBlockBytes);
    emitBranchFixup(0x0A000000u, loop, 1);
    insStr(4, 10, gprOff(Reg::rdi)); // handle
    insMov32(1, 0);
    insStr(1, 10, gprOff(Reg::rdi) + 4);
    emitAotAddress(8, reinterpret_cast<const void*>(xyo_a32_helper_table));
    insMovReg(0, 10);
    insSubImm12(kSp, kSp, 8);
    emitBranchFixup(0x0B000000u, rawResume, 14);
    emitAddRegImm32(kSp, kSp, kVregBlockBytes, false);
    insLdr(kLr, kSp, 28); insLdr(11, kSp, 24); insLdr(10, kSp, 20);
    insLdr(9, kSp, 32); insLdr(8, kSp, 16); insLdr(7, kSp, 12);
    insLdr(6, kSp, 8); insLdr(5, kSp, 4); insLdr(4, kSp, 0);
    insAddImm12(kSp, kSp, kSaveArea);
    u32(0xE12FFF1Eu);
}

void Emitter::emitHostCoroDone(uint32_t doneOff) {
    // bool CoroDone(void* handle): return *(bool*)(handle + doneOff).
    // The frame stores an 8-byte value; C bool consumes the low 32 bits.
    insLdr(0, 0, doneOff);
    u32(0xE12FFF1Eu);
}

void Emitter::emitHostCoroDestroy(const void* fn) {
    // void CoroDestroy(void* handle): tail-call xyo_native_coro_destroy(handle).
    emitAotAddress(12, fn);
    u32(0xE12FFF1Cu); // bx r12 (tail call; handle already in r0)
}

void Emitter::emitAotAddress(int rd, const void* sym) {
    if (!aotRelocHook) {
        insMov32(rd, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sym)));
        return;
    }
    const size_t at = code_.size();
    // Fixed four-word placeholder patched by NativeAotObject: movw/movt r2
    // for the low 32 bits, movw/movt r3 for the high 32 bits.
    insMov32(2, 0, true);
    insMov32(3, 0, true);
    aotRelocHook(aotRelocCtx, static_cast<uint32_t>(at), sym, 0);
    if (rd != 2) insMovReg(rd, 2);
}

void Emitter::saveCallerLr() {
    // r9 is not used by generated code and is preserved by AAPCS32 helpers.
    u32(0xE1A0900Eu); // mov r9, lr
}
void Emitter::restoreCallerLr() {
    u32(0xE1A0E009u); // mov lr, r9
}

} // namespace xyo::native

#endif // __arm__ && !__EMSCRIPTEN__
