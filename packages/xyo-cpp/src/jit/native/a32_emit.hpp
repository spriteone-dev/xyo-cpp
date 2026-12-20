// xyo-cpp: AArch32 (armv7) machine-code emitter for the LLVM-free native
// backend.  Same register-semantic API as x86_emit.hpp/a64_emit.hpp; the
// generated code keeps the x86-role virtual registers in a per-function
// memory block and calls C helpers for 64-bit/FP operations and x86 flags.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "a32_abi.hpp"

namespace xyo::native {

enum class Reg : uint8_t {
    rax = 0, rcx, rdx, rbx, rsp, rbp, rsi, rdi,
    r8, r9, r10, r11, r12, r13, r14, r15
};
enum class Xmm : uint8_t {
    xmm0 = 0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7,
    xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15
};
enum class Cond : uint8_t {
    e, ne, l, le, g, ge, b, be, a, ae, z, nz, s, ns, p, np
};

class Emitter {
public:
    struct Label { int32_t pos = -1; };

    Label newLabel();
    void bind(Label label);
    void resolve();

    // ---- integer moves ----
    void movRR(Reg dst, Reg src);
    void movImm(Reg dst, int64_t imm);
    void movImm64(Reg dst, int64_t imm);
    void movImm32signext(Reg dst, int32_t imm);
    void movMR(Reg dst, Reg base, int32_t disp);
    void movRM(Reg base, int32_t disp, Reg src);
    void movMRIdx(Reg dst, Reg base, Reg index, int32_t disp);
    void movRMIdx(Reg base, Reg index, int32_t disp, Reg src);
    void movMR32(Reg dst, Reg base, int32_t disp);
    void movRM32(Reg base, int32_t disp, Reg src);
    void movMR8(Reg dst, Reg base, int32_t disp);
    void movZX16MR(Reg dst, Reg base, int32_t disp);
    void movRM8(Reg base, int32_t disp, Reg src);
    void lea(Reg dst, Reg base, int32_t disp);
    void leaLabel(Reg dst, Label label);

    // ---- integer arithmetic / logic ----
    void addRR(Reg dst, Reg src);
    void subRR(Reg dst, Reg src);
    void andRR(Reg dst, Reg src);
    void orRR(Reg dst, Reg src);
    void xorRR(Reg dst, Reg src);
    void imulRR(Reg dst, Reg src);
    void addImm(Reg dst, int32_t imm);
    void subImm(Reg dst, int32_t imm);
    void andImm(Reg dst, int32_t imm);
    void orImm(Reg dst, int32_t imm);
    void xorImm(Reg dst, int32_t imm);
    void cmpImm(Reg dst, int32_t imm);
    void cmpRR(Reg a, Reg b);
    void testRR(Reg a, Reg b);
    void testImm(Reg dst, int32_t imm);
    void neg(Reg r);
    void notReg(Reg r);
    void shlImm(Reg r, uint8_t imm);
    void shrImm(Reg r, uint8_t imm);
    void sarImm(Reg r, uint8_t imm);

    // ---- control flow ----
    void push(Reg r);
    void pop(Reg r);
    void call(Reg r);
    void callRel32(Label label);
    void callAbs(const void* target);
    void ret();
    void jmp(Label label);
    void jmpReg(Reg r);
    void jcc(Cond cc, Label label);
    void repMovsq();
    void clobberCoroResume();
    void setcc(Cond cc, Reg r);
    void movzx8to64(Reg dst, Reg src);
    void movsxd(Reg dst, Reg src);
    void movsxdMR(Reg dst, Reg base, int32_t disp);
    void cmovcc(Cond cc, Reg dst, Reg src);
    void cqo();
    void idivReg(Reg r);
    void divReg(Reg r);
    void mulReg(Reg r);
    void cvtsi2sd32(Xmm dst, Reg src);
    void cvttsd2si32(Reg dst, Xmm src);

    // ---- floating point ----
    void movsdRR(Xmm dst, Xmm src);
    void movsdLoad(Xmm dst, Reg base, int32_t disp);
    void movsdStore(Reg base, int32_t disp, Xmm src);
    void addsd(Xmm dst, Xmm src);
    void subsd(Xmm dst, Xmm src);
    void mulsd(Xmm dst, Xmm src);
    void divsd(Xmm dst, Xmm src);
    void xorpdZero(Xmm x);
    void andpd(Xmm dst, Xmm src);
    void cmpordpd(Xmm dst, Xmm src);
    void cmppd(Xmm dst, Xmm src, uint8_t imm);
    void ucomisd(Xmm a, Xmm b);
    void cvtsi2sd(Xmm dst, Reg src);
    void cvttsd2si(Reg dst, Xmm src);
    void movqFromXmm(Reg dst, Xmm src);
    void movqToXmm(Xmm dst, Reg src);
    void sqrtsd(Xmm dst, Xmm src);
    void roundsd(Xmm dst, Xmm src, uint8_t mode);
    void movdquLoad(Xmm dst, Reg base, int32_t disp);
    void movdquStore(Reg base, int32_t disp, Xmm src);

    // ---- misc ----
    void ud2();
    void patchU32(size_t at, uint32_t v);
    const std::vector<uint8_t>& code() const { return code_; }
    size_t offset() const { return code_.size(); }
    void clear();
    int64_t lastImm64At() const { return hasImm64_ ? int64_t(lastImm64At_) : -1; }
    void clearImm64Mark() { hasImm64_ = false; }

    // AArch32 host-facing entry points.
    void emitHostEntryAdapter(Label body);
    void emitHostParforAdapter(Label body);
    void emitHostCoroResumeAdapter(Label rawResume);
    void emitHostCoroDone(uint32_t doneOff);
    void emitHostCoroDestroy(const void* fn);
    void emitAotAddress(int rd, const void* sym);
    // Preserve the caller return address across helper calls in a raw
    // coroutine resume wrapper (helpers use BLX and clobber LR).
    void saveCallerLr();
    void restoreCallerLr();

    void (*gprWriteHook)(Reg) = nullptr;
    void (*xmmWriteHook)(Xmm) = nullptr;
    // AOT relocation hook for raw adapter immediates.  `codeOff` is the
    // offset of a fixed four-word AArch32 movImm64 sequence (r2 low, r3
    // high) within the script code blob.
    void (*aotRelocHook)(void* ctx, uint32_t codeOff, const void* sym,
                         int64_t addend) = nullptr;
    void* aotRelocCtx = nullptr;

private:
    enum class FixKind : uint8_t { Branch24, LiteralDelta };
    struct Fixup { int32_t at; int32_t labelIdx; FixKind kind; };

    std::vector<uint8_t> code_;
    std::vector<int32_t> labelPos_;
    std::vector<Fixup> fixups_;
    std::vector<size_t> frameSites_;
    size_t lastImm64At_ = 0;
    bool hasImm64_ = false;
    bool frameStarted_ = false;
    bool frameReady_ = false;

    void u32(uint32_t w);
    void patchWord(size_t at, uint32_t w);
    uint32_t readWord(size_t at) const;
    static int labelIndex(Label l) { return -1 - l.pos; }

    void insMovReg(int rd, int rm);
    void insMovFromSp(int rd);
    void insMovToSp(int rm);
    void insAddImm12(int rd, int rn, uint32_t imm);
    void insSubImm12(int rd, int rn, uint32_t imm);
    void insAddReg(int rd, int rn, int rm);
    void insSubReg(int rd, int rn, int rm);
    void insLdr(int rt, int rn, uint32_t off);
    void insStr(int rt, int rn, uint32_t off);
    void insCmpImm(int rn, uint32_t imm);
    void insCmpReg(int rn, int rm);
    void insMovW(int rd, uint16_t imm);
    void insMovT(int rd, uint16_t imm);
    void insMov32(int rd, uint32_t v, bool forcePair = false);
    void insVstrD0(int rn, uint32_t off);
    void emitAddRegImm32(int rd, int rn, uint32_t imm, bool sub);
    void emitBranchFixup(uint32_t base, Label label, uint32_t cond = 14);
    void emitHelperCall(uint32_t helper, uint32_t a, uint32_t b, uint32_t c);
    void emitHostDispatchImm(uint32_t target);
    void emitHostDispatchReg(Reg r);
    void emitFrameSetup();
    void updateRspSlot();
    void loadSlot64(int rdLo, int rdHi, uint32_t off);
    void storeSlot64(int rsLo, int rsHi, uint32_t off);
    uint32_t gprOff(Reg r) const { return uint32_t(r) * 8u; }
    uint32_t xmmOff(Xmm x) const { return 128u + uint32_t(x) * 16u; }
    void syncPhysicalForReg(Reg r);
};

} // namespace xyo::native
