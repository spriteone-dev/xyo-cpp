// xyo-cpp: AArch64 machine-code encoder for the LLVM-free native backend.
// Same register-semantic API as x86_emit.hpp: Reg values keep their x86
// SysV roles (rdi..r9 are integer arguments, rax result, callee-saved
// rbp/rbx/r12-r15) and are mapped to AArch64 physical registers in
// a64_emit.cpp.  The lowering itself stays architecture-neutral.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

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
    struct Label {
        int32_t pos = -1; // -1 = unbound; otherwise encoded label index
    };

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

    // AArch64-only lowering support (x86 lowering calls these under
    // #if XYO_NATIVE_A64).  prepareHostCall rearranges the SysV-style
    // outgoing argument registers/stack into the AAPCS64 layout where the
    // two conventions differ (matpow has >6 integer args, proc_push_ex
    // has 8 integer args).  emitHostEntryAdapter makes a C-callable
    // function pointer that enters generated code with the x86-style
    // stack convention used by the lowering.
    void prepareHostCall(const void* sym);
    void emitHostEntryAdapter(Label body);
    void emitHostCoroDone(uint32_t doneOff);
    void emitHostCoroDestroy(const void* fn);

    void (*gprWriteHook)(Reg) = nullptr;
    void (*xmmWriteHook)(Xmm) = nullptr;

private:
    enum class FixKind : uint8_t { B26, AdrpAdd };
    struct Fixup {
        int32_t at;
        int32_t label;
        FixKind kind;
    };

    std::vector<uint8_t> code_;
    std::vector<int32_t> labelPos_;
    std::vector<Fixup> fixups_;
    struct FrameSite { int32_t first; int32_t second; };
    std::vector<FrameSite> frameSites_;
    size_t lastImm64At_ = 0;
    bool hasImm64_ = false;

    // x86 condition code provenance of the last flag-setting instruction.
    enum class FlagStyle : uint8_t { Sub, Add, Logic, Float, Unknown };
    FlagStyle flagStyle_ = FlagStyle::Unknown;

    void u32(uint32_t v);
    void patchWord(size_t at, uint32_t w);
    uint32_t readWord(size_t at) const;
    void addFixup(FixKind kind, int32_t label);
    static int labelIndex(Label l) { return -1 - l.pos; }

    void emitMaterialize(int rd, uint64_t u);
    void emitAddSubImmNf(int rd, int rn, int64_t imm);
    void emitAddSubRegNf(int rd, int rn, int rm, bool sub);
    void emitMem(uint32_t baseOpcode, int rt, Reg base, int32_t disp,
                 int scale);
    void emitLogicFlags(int rd);
    // Returns true when cc maps to one AArch64 condition code in *out;
    // otherwise emitCondBool computes the boolean in W10.
    bool condSingle(Cond cc, int* out);
    void emitCondBool(Cond cc);
    void emitRetSequence();
};

} // namespace xyo::native
