// xyo-cpp: native lowering — 比較（lt/gt/eq・cmp.f/.i/.guarded・int_exact_ok）。
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"
#if defined(__x86_64__) && !defined(_WIN32)
#include "native_ascii.hpp"
#endif

namespace xyo::native_detail {

// xyo.int_exact_ok の意味論（lower_llvm.cpp 3815 付近）をそのまま写した
// 入口ガード。Value bits が正確な整数（nonneg 時 0<=v<=2^30、それ以外
// |v|<=2^30、-0.0 除外）なら 1。数値文字列は numState==1 のときだけ通す。
XYO_JIT_HELPER_ABI int32_t intExactOk(uint64_t bits, int32_t nonNeg) {
    using namespace xyo;
    const bool isNum = static_cast<int64_t>(bits) <
                       static_cast<int64_t>(val::kNan);
    double f;
    if (isNum) {
        std::memcpy(&f, &bits, 8);
    } else {
        bool eligible = false;
        if ((bits >> 48) == (val::kTagStr >> 48)) {
            SStr* s = reinterpret_cast<SStr*>(bits & val::kPtrMask);
            if (s) {
                if (s->loadNumState() == 0)
                    (void)cast::parseNumberStringUncached(s);
                eligible = s->loadNumState() == 1;
            }
        }
        if (!eligible) return 0;
        f = xyo_to_num(bits);
    }
    if (std::isnan(f)) return 0;
    // -0.0 は i32 輸送で +0 になるため除外。
    uint64_t fbits;
    std::memcpy(&fbits, &f, 8);
    if (fbits == 0x8000000000000000ull) return 0;
    constexpr double kBound = 1073741824.0;
    if (nonNeg) {
        if (!(f >= 0.0 && f <= kBound)) return 0;
    } else {
        if (!(std::fabs(f) <= kBound)) return 0;
    }
    if (std::trunc(f) != f) return 0;
    return 1;
}

} // namespace xyo::native_detail

namespace xyo::native {

void Lowerer::emitNumericComparablePair(const mlir::Value& a,
                                                const mlir::Value& b,
                                                Emitter::Label slow,
                                                Emitter::Label done) {
    static const bool noCmpPairFast = [] {
        const char* e = std::getenv("XYO_NATIVE_NO_CMP_PAIRFAST");
        return e && e[0] == '1';
    }();
    auto emitSide = [&](const mlir::Value& v, Xmm dst,
                        Emitter::Label next) {
        if (!noCmpPairFast && comparisonNumericBitsGuaranteed(v)) {
            static const bool noZeroCmp2 = [] {
                const char* e = std::getenv("XYO_NATIVE_NO_ZERO_CMP");
                return e && e[0] == '1';
            }();
            if (!noZeroCmp2 && zeroComparisonConst(v)) {
                e().xorpdZero(dst);
                e().jmp(next);
                return;
            }
            ldBitsConstNumeric(v, Reg::r8);
            e().movqToXmm(dst, Reg::r8);
            e().jmp(next);
            return;
        }
        Emitter::Label strCheck = e().newLabel();
        Emitter::Label hit = e().newLabel();
        ldI(v, Reg::r8);
        e().movImm64(Reg::rcx, static_cast<int64_t>(kNumBitsLimit));
        e().cmpRR(Reg::r8, Reg::rcx);
        e().jcc(Cond::ge, strCheck); // signed: negative doubles are numeric
        e().movqToXmm(dst, Reg::r8);
        e().jmp(next);
        e().bind(strCheck);
        e().movRR(Reg::rax, Reg::r8);
        e().shrImm(Reg::rax, 48);
        e().cmpImm(Reg::rax, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movRR(Reg::rax, Reg::r8);
        e().shlImm(Reg::rax, 16);
        e().shrImm(Reg::rax, 16);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, slow);
        e().movMR32(Reg::rdx, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, numState)));
        e().cmpImm(Reg::rdx, 1);
        e().jcc(Cond::e, hit);
        e().cmpImm(Reg::rdx, 4);
        e().jcc(Cond::e, hit);
        e().testRR(Reg::rdx, Reg::rdx);
        e().jcc(Cond::ne, slow);
        emitSmallDigitString(Reg::rax, dst, slow, next);
        e().bind(hit);
        e().movsdLoad(dst, Reg::rax,
                      static_cast<int32_t>(offsetof(SStr, numCache)));
        e().jmp(next);
    };
    Emitter::Label second = e().newLabel();
    emitSide(a, Xmm::xmm0, second);
    e().bind(second);
    emitSide(b, Xmm::xmm1, done);
}

void Lowerer::emitEmptyStringCompare(const mlir::Value& a,
                                     const mlir::Value& b,
                                     int64_t pred, bool invCmp,
                                     Emitter::Label finished,
                                     Emitter::Label notEmpty) {
    if (pred != 0 && pred != 1 && pred != 4) {
        e().jmp(notEmpty);
        return;
    }
    Emitter::Label aEmpty = e().newLabel();
    Emitter::Label checkB = e().newLabel();
    Emitter::Label bothEmpty = e().newLabel();
    Emitter::Label leftEmpty = e().newLabel();
    Emitter::Label rightEmpty = e().newLabel();
    Emitter::Label finish = e().newLabel();
    auto isEmpty = [&](Reg r, Emitter::Label empty,
                       Emitter::Label nonEmpty) {
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kEmptyStr));
        e().cmpRR(r, Reg::rax);
        e().jcc(Cond::e, empty);
        e().movRR(Reg::rax, r);
        e().shrImm(Reg::rax, 48);
        e().cmpImm(Reg::rax, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, nonEmpty);
        e().movRR(Reg::rax, r);
        e().shlImm(Reg::rax, 16);
        e().shrImm(Reg::rax, 16);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::z, empty);
        e().movMR32(Reg::rax, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, empty);
        e().jmp(nonEmpty);
    };
    ldI(a, Reg::rdi);
    isEmpty(Reg::rdi, aEmpty, checkB);
    e().bind(checkB);
    ldI(b, Reg::rdi);
    isEmpty(Reg::rdi, rightEmpty, notEmpty);
    e().bind(aEmpty);
    ldI(b, Reg::rdi);
    isEmpty(Reg::rdi, bothEmpty, leftEmpty);
    e().bind(bothEmpty);
    e().movImm(Reg::rax, pred == 4 ? 1 : 0);
    e().jmp(finish);
    e().bind(leftEmpty);
    e().movImm(Reg::rax, pred == 0 ? 1 : 0);
    e().jmp(finish);
    e().bind(rightEmpty);
    e().movImm(Reg::rax, pred == 1 ? 1 : 0);
    e().bind(finish);
    if (invCmp) e().xorImm(Reg::rax, 1);
    e().jmp(finished);
}

// letterof(idx, str) == <1 文字定数> の fused 比較。lower_llvm.cpp の
// emitLetterEqFast と同じ判定（flat 文字列の char16 直接比較、端ケースは
// xyo_letter_eq(_i) helper）を native へ移植。
void Lowerer::emitLetterEqCompare(const CmpLetterEqFuse& f, bool invCmp,
                                  const mlir::Value& result) {
    const int32_t ch = f.ch & 0xFFFF;
#if defined(__x86_64__) && !defined(_WIN32)
    // A shared letterof has already produced a canonical ASCII leaf (also
    // on the helper path). Compare the tagged result, not the source string
    // and index again. Letters still need Unicode folding, e.g. Kelvin sign.
    if (!aotMode() && ((ch | 32) < 'a' || (ch | 32) > 'z')) {
        for (int side = 0; side < 2; ++side) {
            const auto& letter = result.op->operands[side];
            if (!letter.op || letter.op->name != "xyo.letterof" ||
                elidedOps.count(letter.op)) continue;
            ldI(letter, Reg::rax);
            const auto cached = xyo::Value::string(xyo_ascii_cache()[ch]);
            e().movImm64(Reg::rcx, static_cast<int64_t>(cached.bits));
            e().cmpRR(Reg::rax, Reg::rcx);
            e().setcc(invCmp ? Cond::ne : Cond::e, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
            storeResult(result);
            return;
        }
    }
#endif
    Emitter::Label slow = e().newLabel();
    Emitter::Label done = e().newLabel();
    if (f.idxI32) {
        // i32 添字: sext(idx) - 1（LLVM と同じ i64 減算）
        loadIntNorm(f.idx, Reg::r8);
        e().subImm(Reg::r8, 1);
    } else {
        // boxed 添字: toNumber → 0-based。NaN は helper へ（結果は
        // 範囲外と同じ 0 になるが意味論を helper に任せる）。
        ldI(f.idx, Reg::rax);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::p, slow);
        e().cvttsd2si(Reg::r8, Xmm::xmm0);
        e().subImm(Reg::r8, 1);
    }
    ldI(f.str, Reg::r9);
    // isStr: (bits >> 48) == 0x7FF9（kEmptyStr は 0x7FF8 系で除外）
    e().movRR(Reg::r10, Reg::r9);
    e().shrImm(Reg::r10, 48);
    e().cmpImm(Reg::r10, static_cast<int32_t>(val::kTagStr >> 48));
    e().jcc(Cond::ne, slow);
    // sp = bits & kPtrMask（null は helper へ）
    e().movImm64(Reg::r11, static_cast<int64_t>(val::kPtrMask));
    e().andRR(Reg::r9, Reg::r11);
    e().testRR(Reg::r9, Reg::r9);
    e().jcc(Cond::e, slow);
    e().movMR32(Reg::r10, Reg::r9, offsetof(SStr, len));
    e().cmpRR(Reg::r8, Reg::r10);
    e().jcc(Cond::ae, slow);
    e().movMR32(Reg::r11, Reg::r9, offsetof(SStr, flags));
    e().lea(Reg::r10, Reg::r9, sizeof(SStr));
    e().testImm(Reg::r11, SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag);
#if defined(__x86_64__) && !defined(_WIN32)
    // body is immutable once published. On x86 a plain aligned load has
    // acquire semantics. Never dereference the links of an unflattened rope.
    auto flat = e().newLabel();
    e().jcc(Cond::e, flat);
    e().movMR(Reg::r10, Reg::r9, offsetof(SStr, body));
    e().testRR(Reg::r10, Reg::r10);
    e().jcc(Cond::e, slow);
    e().bind(flat);
#else
    e().jcc(Cond::ne, slow);
#endif
    e().shlImm(Reg::r8, 1);
    e().addRR(Reg::r10, Reg::r8);
    e().movZX16MR(Reg::rcx, Reg::r10, 0);
    const int folded = ch | 32;
    if (folded >= 'a' && folded <= 'z') {
        e().cmpImm(Reg::rcx, 128);
        e().jcc(Cond::ae, slow); // e.g. Kelvin sign vs 'k'
        e().orImm(Reg::rcx, 32);
        e().cmpImm(Reg::rcx, folded);
    } else {
        e().cmpImm(Reg::rcx, ch);
    }
    e().setcc(Cond::e, Reg::rax);
    e().movzx8to64(Reg::rax, Reg::rax);
    e().jmp(done);
    e().bind(slow);
    if (f.idxI32)
        loadIntNorm(f.idx, Reg::rdi);
    else
        ldI(f.idx, Reg::rdi);
    ldI(f.str, Reg::rsi);
    e().movImm32signext(Reg::rdx, ch);
    callSym(f.idxI32 ? (void*)&xyo_letter_eq_i
                     : (void*)&xyo_letter_eq);
    e().movsxd(Reg::rax, Reg::rax);
    e().testRR(Reg::rax, Reg::rax);
    e().setcc(Cond::ne, Reg::rax);
    e().movzx8to64(Reg::rax, Reg::rax);
    e().bind(done);
    if (invCmp) e().xorImm(Reg::rax, 1);
    storeResult(result);
}

// a == b の inline 文字列比較 fast path（xyo_eq の slow 経路から呼ぶ）。
// 数値比較の fast path に乗らなかった値だけがここへ来る。xyo_eq helper の
// 非数値文字列ブランチ（numState==2 同士の case-insensitive 比較）と
// 空文字列比較だけを inline 化し、それ以外は helper へ戻す。
void Lowerer::emitStringEqFast(const mlir::Value& a, const mlir::Value& b,
                               bool invCmp, Emitter::Label helper,
                               Emitter::Label done) {
    constexpr uint32_t kCompMask =
        SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;
    Emitter::Label notEmptyA = e().newLabel();
    Emitter::Label bothTagged = e().newLabel();
    Emitter::Label emptyCheck = e().newLabel();
    Emitter::Label loop = e().newLabel();
    Emitter::Label keepA = e().newLabel();
    Emitter::Label keepB = e().newLabel();
    Emitter::Label equalRes = e().newLabel();
    Emitter::Label mismatch = e().newLabel();
    Emitter::Label stateCheck = e().newLabel();
    Emitter::Label fin = e().newLabel();
    // rdi/rsi は helper 呼出し用に保持し、作業は r8/r9 で行う。
    ldI(a, Reg::rdi);
    ldI(b, Reg::rsi);
    e().movRR(Reg::r8, Reg::rdi);
    e().movRR(Reg::r9, Reg::rsi);
    e().cmpRR(Reg::r8, Reg::r9);
    e().jcc(Cond::e, equalRes);
    // 空文字列（kEmptyStr）: 相手がタグ付き文字列なら len==0 かで決まる。
    e().movImm64(Reg::r10, static_cast<int64_t>(val::kEmptyStr));
    e().cmpRR(Reg::r8, Reg::r10);
    e().jcc(Cond::ne, notEmptyA);
    e().movRR(Reg::r8, Reg::r9); // emptyCheck は「相手」を r8 で見る
    e().jmp(emptyCheck);
    e().bind(notEmptyA);
    e().cmpRR(Reg::r9, Reg::r10);
    e().jcc(Cond::ne, bothTagged);
    // r8 が相手（a != empty）
    e().bind(emptyCheck);
    e().movRR(Reg::rcx, Reg::r8);
    e().shrImm(Reg::rcx, 48);
    e().cmpImm(Reg::rcx, static_cast<int32_t>(val::kTagStr >> 48));
    e().jcc(Cond::ne, helper);
    e().movImm64(Reg::r10, static_cast<int64_t>(val::kPtrMask));
    e().andRR(Reg::r8, Reg::r10);
    e().testRR(Reg::r8, Reg::r8);
    e().jcc(Cond::e, helper);
    e().movMR32(Reg::rcx, Reg::r8,
                static_cast<int32_t>(offsetof(SStr, len)));
    e().testRR(Reg::rcx, Reg::rcx);
    e().setcc(Cond::e, Reg::rax);
    e().movzx8to64(Reg::rax, Reg::rax);
    e().jmp(fin);

    e().bind(bothTagged);
    // 両方タグ付き文字列か
    e().movRR(Reg::r10, Reg::r8);
    e().shrImm(Reg::r10, 48);
    e().cmpImm(Reg::r10, static_cast<int32_t>(val::kTagStr >> 48));
    e().jcc(Cond::ne, helper);
    e().movRR(Reg::r10, Reg::r9);
    e().shrImm(Reg::r10, 48);
    e().cmpImm(Reg::r10, static_cast<int32_t>(val::kTagStr >> 48));
    e().jcc(Cond::ne, helper);
    e().movImm64(Reg::r10, static_cast<int64_t>(val::kPtrMask));
    e().andRR(Reg::r8, Reg::r10);
    e().andRR(Reg::r9, Reg::r10);
    e().testRR(Reg::r8, Reg::r8);
    e().jcc(Cond::e, helper);
    e().testRR(Reg::r9, Reg::r9);
    e().jcc(Cond::e, helper);
    // xyo_eq の numState ショートカット: 両方既知（非0）で異なり、
    // どちらも Infinity リテラル（state 4）でないなら内容は必ず異なる。
    e().movMR32(Reg::r10, Reg::r8,
                static_cast<int32_t>(offsetof(SStr, numState)));
    e().movMR32(Reg::r11, Reg::r9,
                static_cast<int32_t>(offsetof(SStr, numState)));
    e().testRR(Reg::r10, Reg::r10);
    e().jcc(Cond::e, stateCheck);
    e().testRR(Reg::r11, Reg::r11);
    e().jcc(Cond::e, stateCheck);
    e().cmpRR(Reg::r10, Reg::r11);
    e().jcc(Cond::e, stateCheck);
    e().cmpImm(Reg::r10, 4);
    e().jcc(Cond::e, stateCheck);
    e().cmpImm(Reg::r11, 4);
    e().jcc(Cond::e, stateCheck);
    e().jmp(mismatch);
    e().bind(stateCheck);
    // numState == 2（非数値）同士のみ（xyo_eq の directNonnumericEq と同条件）
    e().cmpImm(Reg::r10, 2);
    e().jcc(Cond::ne, helper);
    e().cmpImm(Reg::r11, 2);
    e().jcc(Cond::ne, helper);
    // flat のみ（composite/latin1 は helper）
    e().movMR32(Reg::r10, Reg::r8,
                static_cast<int32_t>(offsetof(SStr, flags)));
    e().andImm(Reg::r10, static_cast<int32_t>(kCompMask));
    e().jcc(Cond::ne, helper);
    e().movMR32(Reg::r10, Reg::r9,
                static_cast<int32_t>(offsetof(SStr, flags)));
    e().andImm(Reg::r10, static_cast<int32_t>(kCompMask));
    e().jcc(Cond::ne, helper);
    // 長さが同じときだけ（Unicode folding で長さが変わり得るため、
    // 長さ違いは helper に任せる）
    e().movMR32(Reg::r10, Reg::r8,
                static_cast<int32_t>(offsetof(SStr, len)));
    e().movMR32(Reg::r11, Reg::r9,
                static_cast<int32_t>(offsetof(SStr, len)));
    e().cmpRR(Reg::r10, Reg::r11);
    e().jcc(Cond::ne, helper);
    // 文字単位で ASCII case-fold 比較（非 ASCII は helper へ）
    e().xorRR(Reg::r11, Reg::r11);
    e().bind(loop);
    e().cmpRR(Reg::r11, Reg::r10);
    e().jcc(Cond::ae, equalRes);
    // A: rax = fold(u16 at r8 + sizeof(SStr) + i*2)
    e().movRR(Reg::rax, Reg::r11);
    e().shlImm(Reg::rax, 1);
    e().lea(Reg::rcx, Reg::r8, static_cast<int32_t>(sizeof(SStr)));
    e().addRR(Reg::rcx, Reg::rax);
    e().movZX16MR(Reg::rcx, Reg::rcx, 0);
    e().cmpImm(Reg::rcx, 0x80);
    e().jcc(Cond::ae, helper);
    e().movRR(Reg::rax, Reg::rcx);
    e().subImm(Reg::rcx, static_cast<int32_t>('A'));
    e().cmpImm(Reg::rcx, 25);
    e().jcc(Cond::a, keepA);
    e().addImm(Reg::rax, 32);
    e().bind(keepA);
    e().movRR(Reg::rdx, Reg::rax);
    // B
    e().movRR(Reg::rax, Reg::r11);
    e().shlImm(Reg::rax, 1);
    e().lea(Reg::rcx, Reg::r9, static_cast<int32_t>(sizeof(SStr)));
    e().addRR(Reg::rcx, Reg::rax);
    e().movZX16MR(Reg::rcx, Reg::rcx, 0);
    e().cmpImm(Reg::rcx, 0x80);
    e().jcc(Cond::ae, helper);
    e().movRR(Reg::rax, Reg::rcx);
    e().subImm(Reg::rcx, static_cast<int32_t>('A'));
    e().cmpImm(Reg::rcx, 25);
    e().jcc(Cond::a, keepB);
    e().addImm(Reg::rax, 32);
    e().bind(keepB);
    e().cmpRR(Reg::rax, Reg::rdx);
    e().jcc(Cond::ne, mismatch);
    e().addImm(Reg::r11, 1);
    e().jmp(loop);
    e().bind(equalRes);
    e().movImm32signext(Reg::rax, 1);
    e().jmp(fin);
    e().bind(mismatch);
    e().xorRR(Reg::rax, Reg::rax);
    e().bind(fin);
    if (invCmp) e().xorImm(Reg::rax, 1);
    e().jmp(done);
}

bool Lowerer::emitCmpOp(mlir::Op& op) {
    const mlir::OpName& n = op.name;
    if (n == "xyo.lt" || n == "xyo.gt" || n == "xyo.eq") {
        auto lfit = cmpLetterEqFuse.find(&op);
        if (lfit != cmpLetterEqFuse.end()) {
            emitLetterEqCompare(lfit->second, false, op.result(0));
            return true;
        }
#if defined(__x86_64__) && !defined(_WIN32)
        if (n == "xyo.eq" && !aotMode()) {
            for (int side = 0; side < 2; ++side) {
                const SStr* literal = ascii::literal(op.operands[side]);
                if (!literal || literal->len != 1) continue;
                const int ch = ascii::lower(literal->unitAt(0));
                if (ch < '!' || ch > '~' || (ch >= '0' && ch <= '9')) continue;
                // A nonnumeric character forces string comparison. Only
                // fold the case bit for letters; e.g. '[' and '{' differ.
                auto slow = e().newLabel(), done = e().newLabel();
                ldI(op.operands[1 - side], Reg::rax);
                ascii::loadUnit(e(), slow);
                if (ch >= 'a' && ch <= 'z') e().orImm(Reg::rax, 32);
                e().cmpImm(Reg::rax, ch);
                e().setcc(Cond::e, Reg::rax);
                e().movzx8to64(Reg::rax, Reg::rax);
                e().jmp(done);
                e().bind(slow);
                ldI(op.operands[0], Reg::rdi);
                ldI(op.operands[1], Reg::rsi);
                callSym((void*)&xyo_eq);
                e().movsxd(Reg::rax, Reg::rax);
                e().bind(done);
                storeResult(op.result(0));
                return true;
            }
        }
#endif
        void* sym = n == "xyo.lt" ? (void*)&xyo_lt
                  : n == "xyo.gt" ? (void*)&xyo_gt
                                  : (void*)&xyo_eq;
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        Emitter::Label helper = e().newLabel();
        Emitter::Label checkNum = e().newLabel();
        Emitter::Label numericDone = e().newLabel();
        static const bool noCmpGuardSkip = [] {
            const char* e = std::getenv("XYO_NATIVE_NO_CMP_GUARD_SKIP");
            return e && e[0] == '1';
        }();
        static const bool noZeroCmp = [] {
            const char* e = std::getenv("XYO_NATIVE_NO_ZERO_CMP");
            return e && e[0] == '1';
        }();
        const bool zero0 = !noZeroCmp && !noCmpGuardSkip &&
                           zeroComparisonConst(op.operands[0]);
        const bool zero1 = !noZeroCmp && !noCmpGuardSkip &&
                           zeroComparisonConst(op.operands[1]);
        if (!zero0) ldBitsConstNumeric(op.operands[0], Reg::r8);
        if (!zero1) ldBitsConstNumeric(op.operands[1], Reg::r9);
        const bool g0 =
            !noCmpGuardSkip && comparisonNumericBitsGuaranteed(op.operands[0]);
        const bool g1 =
            !noCmpGuardSkip && comparisonNumericBitsGuaranteed(op.operands[1]);
        if (!g0 || !g1) {
            e().movImm64(Reg::rcx, kNumBitsLimit);
            if (!g0) {
                e().cmpRR(Reg::r8, Reg::rcx);
                e().jcc(Cond::ae, checkNum);
            }
            if (!g1) {
                e().cmpRR(Reg::r9, Reg::rcx);
                e().jcc(Cond::ae, checkNum);
            }
        }
        // fast: ucomisd。素の double は生 NaN になり得ないので
        // unordered は起きず、フラグは ordered のみ。
        if (zero0) e().xorpdZero(Xmm::xmm0);
        else e().movqToXmm(Xmm::xmm0, Reg::r8);
        if (zero1) e().xorpdZero(Xmm::xmm1);
        else e().movqToXmm(Xmm::xmm1, Reg::r9);
        e().bind(numericDone);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        if (n == "xyo.lt") e().setcc(Cond::b, Reg::rax);
        else if (n == "xyo.gt") e().setcc(Cond::a, Reg::rax);
        else e().setcc(Cond::e, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        e().jmp(done);
        e().bind(checkNum);
        emitNumericComparablePair(op.operands[0], op.operands[1], slow,
                                  numericDone);
        e().bind(slow);
        {
            const int64_t pred = n == "xyo.lt" ? 0 : (n == "xyo.gt" ? 1 : 4);
            Emitter::Label notEmpty = e().newLabel();
            emitEmptyStringCompare(op.operands[0], op.operands[1], pred,
                                   false, done, notEmpty);
            e().bind(notEmpty);
        }
        if (n == "xyo.eq")
            emitStringEqFast(op.operands[0], op.operands[1], false,
                             helper, done);
        e().bind(helper);
        ldI(op.operands[0], Reg::rdi);
        ldI(op.operands[1], Reg::rsi);
        callSym(sym);
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        e().setcc(Cond::ne, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.cmp.f") {
        const int64_t pred = op.attrInt("pred");
        if (pred < 0 || pred >= 6) {
            failOp(op, "bad cmp.f predicate");
            return true;
        }
        loadF64Healed(op.operands[0], Xmm::xmm0);
        loadF64Healed(op.operands[1], Xmm::xmm1);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        if (pred == 5) {
            // ONE: ordered なら a!=b は ZF=0 だけでよい（heal 済みなので
            // unordered は起きない。ae&ne では a>b になってしまうバグを修正）。
            e().setcc(Cond::ne, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
        } else {
            static const Cond kC[5] = {Cond::b, Cond::a, Cond::be, Cond::ae,
                                       Cond::e};
            e().setcc(kC[pred], Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
        }
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.cmp.guarded") {
        const int64_t pred = op.attrInt("pred");
        const bool invCmp = invertedCmpOps.count(&op) != 0;
        auto negCond = [](Cond c) -> Cond {
            switch (c) {
                case Cond::e: return Cond::ne;
                case Cond::ne: return Cond::e;
                case Cond::l: return Cond::ge;
                case Cond::ge: return Cond::l;
                case Cond::le: return Cond::g;
                case Cond::g: return Cond::le;
                case Cond::b: return Cond::ae;
                case Cond::ae: return Cond::b;
                case Cond::be: return Cond::a;
                case Cond::a: return Cond::be;
                case Cond::s: return Cond::ns;
                case Cond::ns: return Cond::s;
                case Cond::p: return Cond::np;
                case Cond::np: return Cond::p;
                default: return c;
            }
        };
        if (pred < 0 || pred >= 6 || op.operands.size() < 4) {
            failOp(op, "bad cmp.guarded");
            return true;
        }
        // 両側ビットが素の double（signed < kNan）かを検査。影の ord
        // 検査は ucomisd の unordered 伝播が担保する（heal 済みの
        // ループ運搬影は常に非 NaN、ガードが責任を持つ範囲は LLVM と
        // 同じ bits 側の検査）。
        auto lfit = cmpLetterEqFuse.find(&op);
        if (lfit != cmpLetterEqFuse.end()) {
            emitLetterEqCompare(lfit->second, invCmp, op.result(0));
            return true;
        }
        auto ilit = cmpIntLenFuse.find(&op);
        if (ilit != cmpIntLenFuse.end()) {
            // from_int(i32) と list.length(u32) の比較は両方とも正確な
            // 整数 double なので、整数比較に特化する（to_num 影・box 化・
            // タグ検査を全部省略。list が null なら length=0）。
            const CmpIntLenFuse& f = ilit->second;
            constexpr int32_t kLenOff =
                static_cast<int32_t>(offsetof(xyo::SList, len));
            Emitter::Label haveLen = e().newLabel();
            loadListData(*f.listPtr, Reg::rsi);
            e().movImm(Reg::rdx, 0);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, haveLen);
            e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().bind(haveLen);
            loadIntNorm(*f.x, Reg::rax);
            if (f.fromLeft)
                e().cmpRR(Reg::rax, Reg::rdx);
            else
                e().cmpRR(Reg::rdx, Reg::rax);
            static const Cond kCI[7] = {Cond::l,  Cond::g,  Cond::le,
                                        Cond::ge, Cond::e,  Cond::ne,
                                        Cond::be};
            e().setcc(invCmp ? negCond(kCI[pred]) : kCI[pred], Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
            storeResult(op.result(0));
            return true;
        }
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        auto fit = cmpFromIntFuse.find(&op);
        if (fit != cmpFromIntFuse.end()) {
            const CmpFromIntFuse& f = fit->second;
            const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]);
            const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]);
            // fast: from_int 側は i32 から直接 cvtsi2sd（box/to_num 不要）。
            if (f.x0) {
                loadIntNorm(*f.x0, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            }
            if (f.x1) {
                loadIntNorm(*f.x1, Reg::rax);
                e().cvtsi2sd(Xmm::xmm1, Reg::rax);
            }
            if (!g0 || !g1) {
                e().movImm64(Reg::rcx, kNumBitsLimit);
                if (!g0 && !f.x0) {
                    ldBitsConstNumeric(op.operands[0], Reg::rax);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                }
                if (!g1 && !f.x1) {
                    ldBitsConstNumeric(op.operands[1], Reg::rax);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                }
            }
            // cmp.guarded の影は bits に対応する numeric shadow。box.f は
            // NaN を kNan タグへ分けるので、bits 側が plain-number fast
            // path に入った時点で影は非 NaN。再 heal は不要。
            if (!f.x0) {
                if (f.s0) {
                    ldBitsConstNumeric(op.operands[0], Reg::rax);
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                } else {
                    ldD(op.operands[2], Xmm::xmm0);
                }
            }
            if (!f.x1) {
                if (f.s1) {
                    ldBitsConstNumeric(op.operands[1], Reg::rax);
                    e().movqToXmm(Xmm::xmm1, Reg::rax);
                } else {
                    ldD(op.operands[3], Xmm::xmm1);
                }
            }
            e().ucomisd(Xmm::xmm0, Xmm::xmm1);
            {
                Cond cc;
                if (pred == 5) {
                    cc = Cond::ne;
                } else {
                    static const Cond kC[5] = {Cond::b, Cond::a, Cond::be,
                                               Cond::ae, Cond::e};
                    cc = kC[pred];
                }
                e().setcc(invCmp ? negCond(cc) : cc, Reg::rax);
            }
            e().movzx8to64(Reg::rax, Reg::rax);
            e().jmp(done);
            e().bind(slow);
            void* sym = pred == 0 ? (void*)&xyo_lt
                      : pred == 1 ? (void*)&xyo_gt
                                  : (void*)&xyo_eq;
            if (f.x0) {
                loadIntNorm(*f.x0, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdi, Xmm::xmm0);
            } else {
                ldI(op.operands[0], Reg::rdi);
            }
            if (f.x1) {
                loadIntNorm(*f.x1, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rsi, Xmm::xmm0);
            } else {
                ldI(op.operands[1], Reg::rsi);
            }
            callSym(sym);
            e().movsxd(Reg::rax, Reg::rax);
            e().testRR(Reg::rax, Reg::rax);
            e().setcc(invCmp ? Cond::e : Cond::ne, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
            e().bind(done);
            storeResult(op.result(0));
            return true;
        }
        {
        const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]);
        const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]);
        const bool fused = fusedShadowCmp.count(&op) != 0;
        Emitter::Label checkNum = e().newLabel();
        Emitter::Label numericDone = e().newLabel();
        // All boxed tags, including canonical NaN, are unordered doubles.
        // Test both tags with the compare itself, before using the flags.
        // A healed shadow alone cannot distinguish NaN and nonnumbers from 0.
        auto load = [&](unsigned i, Xmm dst, bool known) {
            const auto& bits = op.operands[i];
            if (known && !fused) {
                ldD(op.operands[i + 2], dst);
            } else if ((!bits.op || bits.op->name != "xyo.const") &&
                       !srcReadsFromReg(bits)) {
                e().movsdLoad(dst, Reg::rbp, slotOf(bits));
            } else {
                ldBitsConstNumeric(bits, Reg::rax);
                e().movqToXmm(dst, Reg::rax);
            }
        };
        load(0, Xmm::xmm0, g0);
        load(1, Xmm::xmm1, g1);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        if (!g0 || !g1) e().jcc(Cond::p, checkNum);
        Emitter::Label ordered = e().newLabel();
        e().bind(ordered);
        {
            Cond cc;
            if (pred == 5) {
                // ordered なら ONE は ne（ZF=0）だけでよい。
                cc = Cond::ne;
            } else {
                static const Cond kC[5] = {Cond::b, Cond::a, Cond::be,
                                           Cond::ae, Cond::e};
                cc = kC[pred];
            }
            e().setcc(invCmp ? negCond(cc) : cc, Reg::rax);
        }
        e().movzx8to64(Reg::rax, Reg::rax);
        e().jmp(done);
        // numeric strings / mixed plain numbers: use the cached numeric
        // value; non-numeric strings still fall through to the helper.
        e().bind(checkNum);
        emitNumericComparablePair(op.operands[0], op.operands[1], slow,
                                  numericDone);
        e().bind(numericDone);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jmp(ordered);
        // slow: bits どうしを helper へ（Scratch 比較の全意味論）。
        e().bind(slow);
        {
            Emitter::Label notEmpty = e().newLabel();
            emitEmptyStringCompare(op.operands[0], op.operands[1], pred,
                                   invCmp, done, notEmpty);
            e().bind(notEmpty);
        }
        void* sym = pred == 0 ? (void*)&xyo_lt
                  : pred == 1 ? (void*)&xyo_gt
                  : pred == 4 ? (void*)&xyo_eq
                              : nullptr;
        if (!sym) {
            // pred 2/3/5（le/ge/one）は文字列の字句比較を正確に合成
            // できない。生成されるのは 0/1/4 だけの前提なので、それ以外
            // はコンパイル自体を落として interp へ回す（間違った結果を
            // 出すよりは安全）。
            failOp(op, "cmp.guarded: unsupported predicate");
            return true;
        } else {
            Emitter::Label helper = e().newLabel();
            if (pred == 4)
                emitStringEqFast(op.operands[0], op.operands[1], invCmp,
                                 helper, done);
            e().bind(helper);
            ldI(op.operands[0], Reg::rdi);
            ldI(op.operands[1], Reg::rsi);
            callSym(sym);
            e().movsxd(Reg::rax, Reg::rax);
            e().testRR(Reg::rax, Reg::rax);
            e().setcc(invCmp ? Cond::e : Cond::ne, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
        }
        e().bind(done);
        storeResult(op.result(0));
        return true;
        }
    }
    if (n == "xyo.int_exact_ok") {
        if (op.operands.empty()) {
            failOp(op, "int_exact_ok needs 1 operand");
            return true;
        }
        // fast: 素の double が |f| <= 2^30 の有限整数（-0.0 は不可、
        // nonneg なら f>=0）なら helper を呼ばない。タグ付き/NaN 等は
        // helper へ（string numState の更新も helper に任せる）。
        const bool nonneg = op.attrInt("nonneg") != 0;
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        ldI(op.operands[0], Reg::rdi);
        e().movImm64(Reg::rcx, kNumBitsLimit);
        e().cmpRR(Reg::rdi, Reg::rcx);
        e().jcc(Cond::ge, slow);
        e().movRR(Reg::rax, Reg::rdi);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::p, slow);      // NaN
        // -0.0 除外
        e().movImm64(Reg::rcx,
                     static_cast<int64_t>(0x8000000000000000ull));
        e().cmpRR(Reg::rdi, Reg::rcx);
        e().jcc(Cond::e, slow);
        // |f| <= 1073741824.0
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().shlImm(Reg::rax, 1);
        e().shrImm(Reg::rax, 1);
        e().movqToXmm(Xmm::xmm1, Reg::rax);
        loadDConst(Xmm::xmm2, 1073741824.0);
        e().ucomisd(Xmm::xmm1, Xmm::xmm2);
        e().jcc(Cond::a, slow);
        if (nonneg) {
            e().xorpdZero(Xmm::xmm2);
            e().ucomisd(Xmm::xmm0, Xmm::xmm2);
            e().jcc(Cond::b, slow);  // f < 0
        }
        // trunc(f) == f
        e().roundsd(Xmm::xmm1, Xmm::xmm0, 3);
        e().ucomisd(Xmm::xmm1, Xmm::xmm0);
        e().jcc(Cond::p, slow);
        e().jcc(Cond::ne, slow);
        e().movImm(Reg::rax, 1);
        e().jmp(done);
        e().bind(slow);
        e().movImm32signext(Reg::rsi, nonneg ? 1 : 0);
        callSym((void*)&native_detail::intExactOk);
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        e().setcc(Cond::ne, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.cmp.i") {
        const int64_t pred = op.attrInt("pred");
        if (pred < 0 || pred >= 7) {
            failOp(op, "bad cmp.i predicate");
            return true;
        }
        const bool invCmp = invertedCmpOps.count(&op) != 0;
        auto negCond = [](Cond c) -> Cond {
            switch (c) {
                case Cond::e: return Cond::ne;
                case Cond::ne: return Cond::e;
                case Cond::l: return Cond::ge;
                case Cond::ge: return Cond::l;
                case Cond::le: return Cond::g;
                case Cond::g: return Cond::le;
                case Cond::b: return Cond::ae;
                case Cond::ae: return Cond::b;
                case Cond::be: return Cond::a;
                case Cond::a: return Cond::be;
                default: return c;
            }
        };
        static const Cond kC[7] = {Cond::l,  Cond::g,  Cond::le, Cond::ge,
                                   Cond::e,  Cond::ne, Cond::be};
        if (op.operands.size() >= 2 && op.operands[1].op &&
            op.operands[1].op->name == "xyo.const.i") {
            const int64_t v = op.operands[1].op->attrInt("v");
            if (v >= -2147483648LL && v <= 2147483647LL) {
                loadIntNorm(op.operands[0], Reg::rax);
                e().cmpImm(Reg::rax, static_cast<int32_t>(v));
                e().setcc(invCmp ? negCond(kC[pred]) : kC[pred], Reg::rax);
                e().movzx8to64(Reg::rax, Reg::rax);
                storeResult(op.result(0));
                return true;
            }
        }
        loadIntNorm(op.operands[0], Reg::rax);
        loadIntNorm(op.operands[1], Reg::rcx);
        e().cmpRR(Reg::rax, Reg::rcx);
        e().setcc(invCmp ? negCond(kC[pred]) : kC[pred], Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        storeResult(op.result(0));
        return true;
    }
    return false;
}

} // namespace xyo::native

