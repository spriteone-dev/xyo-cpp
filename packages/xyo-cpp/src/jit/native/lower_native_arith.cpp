// xyo-cpp: native lowering — 算術（boxed/.f/.i fast path・mod・round・mathop）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native {

void Lowerer::loadFusedModX(const ModFloorDivMatch& m,
                            bool xIsElidedGetvar) {
    if (xIsElidedGetvar) {
        const uint32_t vidx = slotFor(
            std::string(m.x.op->attrStr("id")),
            std::string(m.x.op->attrStr("name")), false);
        static const bool noModXCache = [] {
            const char* e = std::getenv("XYO_NATIVE_NO_MOD_X_CACHE");
            return e && e[0] == '1';
        }();
        auto fwit = noModXCache ? varFw.end() : varFw.find(vidx);
        if (fwit != varFw.end() && fwit->second.valid() &&
            fwit->second.type == mlir::Type::value()) {
            ldBitsConst(fwit->second, Reg::rax);
        } else {
            loadVarPtr(vidx, Reg::r8);
            e().movMR(Reg::rax, Reg::r8,
                      static_cast<int32_t>(offsetof(Variable, value)));
            if (!noModXCache && m.x.valid() && m.x.op &&
                !m.x.op->resultTypes.empty()) {
                stI(m.x, Reg::rax);
                varFw[vidx] = m.x;
            }
        }
    } else {
        ldBitsConst(m.x, Reg::rax);
    }
}

bool Lowerer::emitArithOp(mlir::Op& op) {
    const mlir::OpName& n = op.name;
    if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
        n == "xyo.div" || n == "xyo.mod") {
        void* sym = n == "xyo.add" ? (void*)&xyo_add
                  : n == "xyo.sub" ? (void*)&xyo_sub
                  : n == "xyo.mul" ? (void*)&xyo_mul
                  : n == "xyo.div" ? (void*)&xyo_div
                                   : (void*)&xyo_mod;
        if (n != "xyo.mod") {
            double id0 = 0.0, id1 = 0.0;
            const bool isC0 = constNum(op.operands[0], &id0);
            const bool isC1 = constNum(op.operands[1], &id1);
            // 1.0 倍・1.0 除算は非 NaN 数値ならビット同一。
            if ((n == "xyo.mul" || n == "xyo.div") && isC1 &&
                id1 == 1.0 && strongNonNanProof(op.operands[0])) {
                ldI(op.operands[0], Reg::rax);
                storeResult(op.result(0));
                return true;
            }
            if (n == "xyo.mul" && isC0 && id0 == 1.0 &&
                strongNonNanProof(op.operands[1])) {
                ldI(op.operands[1], Reg::rax);
                storeResult(op.result(0));
                return true;
            }
            double cd0 = id0, cd1 = id1;
            if (isC0 && isC1) {
                double r = 0.0;
                if (n == "xyo.add") r = cd0 + cd1;
                else if (n == "xyo.sub") r = cd0 - cd1;
                else if (n == "xyo.mul") r = cd0 * cd1;
                else r = cd0 / cd1;
                if (!std::isnan(r)) {
                    uint64_t bits = 0;
                    std::memcpy(&bits, &r, 8);
                    e().movImm64(Reg::rax,
                                 static_cast<int64_t>(bits));
                    storeResult(op.result(0));
                    return true;
                }
            }
        }
        if (n == "xyo.mod") {
            // guarded 融合: mod(floor(div(x, K)), M) が K=2^k (k>=0),
            // M=2^m (1<=M<=2^52) のとき、0 < x < 2^52 の素の数値なら
            // (trunc(x) >> k) & (M-1) で bit-for-bit 同じ。ガード失敗時は
            // 既存の汎用 mod 経路へフォールバックする。
            Emitter::Label fusedDone = e().newLabel();
            bool fused = false;
            Lowerer::ModFloorDivMatch m;
            if (matchModFloorDiv(op, &m)) {
                fused = true;
                Emitter::Label generic = e().newLabel();
                // Accept finite doubles with |x| < 2^52 (including
                // negatives and ±0). Tags, NaN, Inf and huge values fall
                // back to the generic path.
                const bool xIsElidedGetvar =
                    m.x.valid() && m.x.op &&
                    m.x.op->name == "xyo.getvar" &&
                    elidedOps.count(m.x.op) != 0;
                loadFusedModX(m, xIsElidedGetvar);
                static const bool oldModGuard = [] {
                    const char* e = std::getenv("XYO_NATIVE_OLD_MOD_GUARD");
                    return e && e[0] == '1';
                }();
                if (oldModGuard) {
                    e().movRR(Reg::rdx, Reg::rax);
                    e().movImm64(Reg::rcx,
                                 static_cast<int64_t>(0x7fffffffffffffffull));
                    e().andRR(Reg::rdx, Reg::rcx);
                    e().testRR(Reg::rdx, Reg::rdx);
                    e().jcc(Cond::z, generic);
                    e().movImm64(Reg::rcx,
                                 static_cast<int64_t>(0x4330000000000000ull));
                    e().cmpRR(Reg::rdx, Reg::rcx);
                    e().jcc(Cond::ae, generic);
                } else {
                    // 指数部だけを見る: 0x433 未満なら |x| < 2^52。
                    // タグ (0x7ff8...) は指数 0x7ff なのでここで落ちる。
                    // ±0 は下の符号補正付き高速経路で正しく扱える。
                    e().movRR(Reg::rdx, Reg::rax);
                    e().shrImm(Reg::rdx, 52);
                    e().andImm(Reg::rdx, 0x7ff);
                    e().cmpImm(Reg::rdx, 0x433);
                    e().jcc(Cond::ae, generic);
                }
                e().movqToXmm(Xmm::xmm0, Reg::rax);
                // floor(x) first: truncation would differ for negative
                // non-integers (x=-0.5, K=2 => floor=-1, trunc=0).
                e().roundsd(Xmm::xmm0, Xmm::xmm0, 1);
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                if (m.shift > 0) e().sarImm(Reg::rax, m.shift);
                if (m.mask == 0) {
                    e().xorRR(Reg::rax, Reg::rax);
                } else if (m.mask <= 0x7fffffffULL) {
                    e().andImm(Reg::rax,
                               static_cast<int32_t>(m.mask));
                } else {
                    e().movImm64(Reg::rdx,
                                 static_cast<int64_t>(m.mask));
                    e().andRR(Reg::rax, Reg::rdx);
                }
                // Scratch mod returns -0 when a negative dividend is an
                // exact multiple of the (power-of-two) divisor.
                static const bool modZeroSlow = [] {
                    const char* e = std::getenv("XYO_NATIVE_MOD_ZEROSLOW");
                    return e && e[0] == '1';
                }();
                if (modZeroSlow) {
                    e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                    e().movqFromXmm(Reg::rax, Xmm::xmm0);
                    Emitter::Label nonZeroResult = e().newLabel();
                    e().testRR(Reg::rax, Reg::rax);
                    e().jcc(Cond::nz, nonZeroResult);
                    if (xIsElidedGetvar) {
                        const uint32_t vidx = slotFor(
                            std::string(m.x.op->attrStr("id")),
                            std::string(m.x.op->attrStr("name")), false);
                        loadVarPtr(vidx, Reg::r8);
                        e().movMR(Reg::rdx, Reg::r8,
                                  static_cast<int32_t>(
                                      offsetof(Variable, value)));
                        e().xorRR(Reg::rax, Reg::rax);
                    } else {
                        ldBitsConst(m.x, Reg::rdx);
                    }
                    e().testRR(Reg::rdx, Reg::rdx);
                    e().jcc(Cond::ns, nonZeroResult);
                    e().movImm64(Reg::rax,
                                 static_cast<int64_t>(
                                     0x8000000000000000ull));
                    e().bind(nonZeroResult);
                    storeResult(op.result(0));
                    e().jmp(fusedDone);
                } else {
                    static const bool noModPreTest = [] {
                        const char* e = std::getenv(
                            "XYO_NATIVE_NO_MOD_PRETEST");
                        return e && e[0] == '1';
                    }();
                    Emitter::Label zeroResult = e().newLabel();
                    Emitter::Label zeroSignDone = e().newLabel();
                    if (noModPreTest) {
                        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                        e().movqFromXmm(Reg::rax, Xmm::xmm0);
                    }
                    e().testRR(Reg::rax, Reg::rax);
                    e().jcc(Cond::z, zeroResult);
                    if (!noModPreTest) {
                        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                        e().movqFromXmm(Reg::rax, Xmm::xmm0);
                    }
                    storeResult(op.result(0));
                    e().jmp(fusedDone);
                    e().bind(zeroResult);
                    if (xIsElidedGetvar) {
                        const uint32_t vidx = slotFor(
                            std::string(m.x.op->attrStr("id")),
                            std::string(m.x.op->attrStr("name")), false);
                        loadVarPtr(vidx, Reg::r8);
                        e().movMR(Reg::rdx, Reg::r8,
                                  static_cast<int32_t>(
                                      offsetof(Variable, value)));
                        e().xorRR(Reg::rax, Reg::rax);
                    } else {
                        ldBitsConst(m.x, Reg::rdx);
                    }
                    e().testRR(Reg::rdx, Reg::rdx);
                    e().jcc(Cond::ns, zeroSignDone);
                    e().movImm64(Reg::rax,
                                 static_cast<int64_t>(
                                     0x8000000000000000ull));
                    e().bind(zeroSignDone);
                    storeResult(op.result(0));
                    e().jmp(fusedDone);
                }
                e().bind(generic);
                // div/floor が elide されている場合、冷たい generic 経路で
                // floor(div(x,K)) を helper により再構成して mod 汎用
                // コードへ渡す（x の型・符号・範囲は何でも正しく扱う）。
                if (m.mathOp && elidedOps.count(m.mathOp)) {
                    if (!xIsElidedGetvar) ldBitsConst(m.x, Reg::rax);
                    e().movRR(Reg::rdi, Reg::rax);
                    uint64_t kbits = 0;
                    std::memcpy(&kbits, &m.kd, 8);
                    e().movImm64(Reg::rsi,
                                 static_cast<int64_t>(kbits));
                    callSym((void*)&xyo_div);
                    e().movRR(Reg::rdi, Reg::rax);
                    callSym((void*)&xyo_to_num);
                    e().roundsd(Xmm::xmm0, Xmm::xmm0, 1);
                    e().movqFromXmm(Reg::rax, Xmm::xmm0);
                    e().movRM(Reg::rbp, slotOf(op.operands[0]), Reg::rax);
                }
            }
            double dc = 0.0;
            const bool hasConst = constNum(op.operands[1], &dc);
            bool constIntPath = false;
            if (hasConst) {
                const bool smallInt =
                    dc >= 1.0 && dc <= 2147483647.0 && std::floor(dc) == dc;
                // 2 冪定数（2^32 など）も emitModConstF64 の f64 正確経路
                // で idiv なしに畳める（sha256 の mod 連打）。
                const double ad = std::fabs(dc);
                const bool pow2 = std::isfinite(dc) && ad >= 1.0 &&
                                  isPow2Const(ad);
                constIntPath = smallInt || pow2;
            }
            // fast: 両辺が素の double → 整数インライン mod（定数小整数は
            // i32/and 版、それ以外は i64 srem 実行時版）。タグ付きまたは
            // 非整数/範囲外/ゼロ除数は helper（bits は r8/r9 で生存）。
            Emitter::Label helperBB = e().newLabel();
            Emitter::Label done = e().newLabel();
            double d0 = 0.0, d1 = 0.0;
            const bool c0 = constNum(op.operands[0], &d0);
            const bool c1 = constNum(op.operands[1], &d1);
            // ldBitsConst は数値文字列定数も数値 bits へ畳むので、その
            // 定数はタグ検査不要（sha256 の mod 連打で毎回 2 検査が消える）。
            const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]) || c0 ||
                            strongNonNanProof(op.operands[0]);
            const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]) || c1 ||
                            strongNonNanProof(op.operands[1]);
            ldBitsConst(op.operands[0], Reg::rax);
            ldBitsConst(op.operands[1], Reg::r9);
            // helper は元の被除数 bits を必要とする。タグ検査で helperBB へ
            // 分岐する前に必ず r8 へ退避する（inline mod は rax を壊す）。
            e().movRR(Reg::r8, Reg::rax);
            if (!g0 || !g1) {
                e().movImm64(Reg::rcx, kNumBitsLimit);
                if (!g0) {
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, helperBB);
                }
                if (!g1) {
                    e().cmpRR(Reg::r9, Reg::rcx);
                    e().jcc(Cond::ge, helperBB);
                }
            }
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            if (constIntPath) {
                bool intKnown = false;
                if (op.operands[0].op &&
                    op.operands[0].op->name == "xyo.mathop") {
                    const int64_t fn = op.operands[0].op->attrInt("op");
                    if ((fn == 1 || fn == 2) &&
                        strongNonNanProof(op.operands[0]))
                        intKnown = true;
                }
                emitModConstF64(dc, helperBB, intKnown);
            } else {
                e().movqToXmm(Xmm::xmm1, Reg::r9);
                emitModIntRuntime(helperBB);
            }
            boxResultToRax(op.result(0));
            e().jmp(done);
            e().bind(helperBB);
            {
                // Convert boxed operands inline (cached numeric strings hit
                // their numCache), then use the integer mod fast path before
                // falling back to fmod-based xyo_mod with converted bits.
                const int32_t tmpSlot = allocSlot();
                ldI(op.operands[0], Reg::rax);
                {
                    Emitter::Label cvDone = e().newLabel();
                    emitToNumFromBits(cvDone);
                    e().bind(cvDone);
                }
                healXmm(Xmm::xmm0);
                e().movsdStore(Reg::rbp, tmpSlot, Xmm::xmm0);
                ldI(op.operands[1], Reg::rax);
                {
                    Emitter::Label cvDone = e().newLabel();
                    emitToNumFromBits(cvDone);
                    e().bind(cvDone);
                }
                healXmm(Xmm::xmm0);
                e().movsdRR(Xmm::xmm1, Xmm::xmm0);
                e().movsdLoad(Xmm::xmm0, Reg::rbp, tmpSlot);
                Emitter::Label fmodSlow = e().newLabel();
                emitModIntRuntime(fmodSlow);
                boxResultToRax(op.result(0));
                e().jmp(done);
                e().bind(fmodSlow);
                e().movqFromXmm(Reg::rdi, Xmm::xmm0);
                e().movqFromXmm(Reg::rsi, Xmm::xmm1);
                callSym((void*)&xyo_mod);
                normalizeSlowRax(op.result(0));
            }
            e().bind(done);
            storeResult(op.result(0));
            if (fused) e().bind(fusedDone);
            return true;
        }
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        // オペランド bits を r8/r9 へ退避してからタグ検査。数値定数は
        // コンパイル時に畳んで素の double 即値へする（sha256 の文字列
        // 数値リテラルが slow 落ちしないように）。
        double d0 = 0.0, d1 = 0.0;
        const bool c0 = constNum(op.operands[0], &d0);
        const bool c1 = constNum(op.operands[1], &d1);
        // 第 1 オペランドは rax に置く。直前の boxed 算術の結果が rax に
        // 残っている場合、Emitter のシンボリック追跡でスロット load が
        // srem を省ける（p10 の div→floor→mod→mul→add 連鎖）。
        bool memConst1 = false;
        uint64_t memBits1 = 0;
#if defined(__x86_64__) && !defined(_WIN32)
        static const bool noMemConstArith = [] {
            const char* e = std::getenv("XYO_NATIVE_NO_MEMCONST_ARITH");
            return e && e[0] == '1';
        }();
        if (!noMemConstArith && !aotMode() && c1) {
            std::memcpy(&memBits1, &d1, 8);
            memConst1 = true;
        }
#endif
        ldBitsConst(op.operands[0], Reg::rax);
        if (!memConst1) ldBitsConst(op.operands[1], Reg::r9);
        // 数値文字列定数は ldBitsConst が既に数値 bits へ畳んでいるため
        // タグ検査不要。
        const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]) || c0 ||
                        strongNonNanProof(op.operands[0]);
        const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]) || c1 ||
                        strongNonNanProof(op.operands[1]);
        if (!g0 || !g1) {
            e().movImm64(Reg::rcx, kNumBitsLimit);
            if (!g0) {
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ge, slow);
            }
            if (!g1) {
                e().cmpRR(Reg::r9, Reg::rcx);
                e().jcc(Cond::ge, slow);
            }
        }
        // fast: xmm0/xmm1 に bitcast して SSE 演算。2 冪定数での除算は
        // 逆数（正確な 2 冪）の乗算と bit 単位で一致するので divsd の
        // 高レイテンシを避ける（sha256 の /256, /65536 等）。
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        bool pow2DivDone = false;
        if (n == "xyo.div" && c1) {
            const double ad = std::fabs(d1);
            const double inv = d1 != 0.0 ? 1.0 / d1 : 0.0;
            if (ad >= 1.0 && isPow2Const(ad) && std::isfinite(inv)) {
                loadDConst(Xmm::xmm1, inv);
                e().mulsd(Xmm::xmm0, Xmm::xmm1);
                pow2DivDone = true;
            }
        }
        if (!pow2DivDone) {
#if defined(__x86_64__) && !defined(_WIN32)
            if (memConst1) {
                const std::vector<uint64_t> words{memBits1};
                const uint8_t* cp = internConstWords(words);
                e().movImm64(Reg::r9,
                             reinterpret_cast<int64_t>(cp));
                if (n == "xyo.add")
                    e().addsdMem(Xmm::xmm0, Reg::r9, 0);
                else if (n == "xyo.sub")
                    e().subsdMem(Xmm::xmm0, Reg::r9, 0);
                else if (n == "xyo.mul")
                    e().mulsdMem(Xmm::xmm0, Reg::r9, 0);
                else
                    e().divsdMem(Xmm::xmm0, Reg::r9, 0);
            } else
#endif
            {
                e().movqToXmm(Xmm::xmm1, Reg::r9);
                if (n == "xyo.add") e().addsd(Xmm::xmm0, Xmm::xmm1);
                else if (n == "xyo.sub") e().subsd(Xmm::xmm0, Xmm::xmm1);
                else if (n == "xyo.mul") e().mulsd(Xmm::xmm0, Xmm::xmm1);
                else e().divsd(Xmm::xmm0, Xmm::xmm1);
            }
        }
        // 有限非零定数での除算は NaN を作らない（toNumber(NaN)=0 も
        // あり、分子が NaN/非数でも 0/const になる）。box の NaN 分岐を
        // 省いてビットをそのまま返す。
        const bool divConstNonNan = n == "xyo.div" && c1 &&
                                    std::isfinite(d1) && d1 != 0.0;
        // 非 NaN 数値と有限非零定数の mul/add/sub は NaN を作らない
        // （Inf±finite=Inf, Inf*finite=Inf）。box の NaN 正規化を省く。
        bool nonNanImmune = false;
        if (n == "xyo.mul" || n == "xyo.add" || n == "xyo.sub") {
            auto finiteNonzero = [&](const mlir::Value& v) {
                double d = 0.0;
                return constNum(v, &d) && std::isfinite(d) && d != 0.0;
            };
            if ((finiteNonzero(op.operands[0]) &&
                 strongNonNanProof(op.operands[1])) ||
                (finiteNonzero(op.operands[1]) &&
                 strongNonNanProof(op.operands[0])))
                nonNanImmune = true;
        }
        if (divConstNonNan || nonNanImmune)
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
        else
            boxResultToRax(op.result(0));
        e().jmp(done);
        e().bind(slow);
        // Generic boxed operands: inline toNumber (including the cached
        // numeric-string path) and the same SSE op instead of a helper call.
        // The intermediate is kept in a stack slot because the second
        // conversion may call xyo_to_num (clobbers caller-saved xmm regs).
        {
            const int32_t tmpSlot = allocSlot();
            ldI(op.operands[0], Reg::rax);
            {
                Emitter::Label cvDone = e().newLabel();
                emitToNumFromBits(cvDone);
                e().bind(cvDone);
            }
            healXmm(Xmm::xmm0);
            e().movsdStore(Reg::rbp, tmpSlot, Xmm::xmm0);
            ldI(op.operands[1], Reg::rax);
            {
                Emitter::Label cvDone = e().newLabel();
                emitToNumFromBits(cvDone);
                e().bind(cvDone);
            }
            healXmm(Xmm::xmm0);
            e().movsdRR(Xmm::xmm1, Xmm::xmm0);
            e().movsdLoad(Xmm::xmm0, Reg::rbp, tmpSlot);
            if (n == "xyo.add") e().addsd(Xmm::xmm0, Xmm::xmm1);
            else if (n == "xyo.sub") e().subsd(Xmm::xmm0, Xmm::xmm1);
            else if (n == "xyo.mul") e().mulsd(Xmm::xmm0, Xmm::xmm1);
            else e().divsd(Xmm::xmm0, Xmm::xmm1);
            boxResultToRax(op.result(0));
            e().jmp(done);
        }
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
        n == "xyo.div.f") {
        loadF64Healed(op.operands[0], Xmm::xmm0);
        double d1 = 0.0;
        const bool c1 = constNum(op.operands[1], &d1);
        const double ad = std::fabs(d1);
        const double inv = d1 != 0.0 ? 1.0 / d1 : 0.0;
        if (n == "xyo.div.f" && c1 && ad >= 1.0 && isPow2Const(ad) &&
            std::isfinite(inv)) {
            loadDConst(Xmm::xmm1, inv);
            e().mulsd(Xmm::xmm0, Xmm::xmm1);
            storeResult(op.result(0));
            return true;
        }
        loadF64Healed(op.operands[1], Xmm::xmm1);
        if (n == "xyo.add.f") e().addsd(Xmm::xmm0, Xmm::xmm1);
        else if (n == "xyo.sub.f") e().subsd(Xmm::xmm0, Xmm::xmm1);
        else if (n == "xyo.mul.f") e().mulsd(Xmm::xmm0, Xmm::xmm1);
        else e().divsd(Xmm::xmm0, Xmm::xmm1);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.mod.f") {
        {
            // fast: 定数除数が小整数/2 冪なら emitModConstF64（x - d*trunc
            // または整数 srem/and）で畳む。それ以外は実行時整数 mod。
            // 前提から外れた実行時入力は helper（canonical box → xyo_mod）。
            Emitter::Label helperBB = e().newLabel();
            Emitter::Label done = e().newLabel();
            double dc = 0.0;
            bool constFast = false;
            if (constNum(op.operands[1], &dc)) {
                const bool smallInt =
                    dc >= 1.0 && dc <= 2147483647.0 && std::floor(dc) == dc;
                const double ad = std::fabs(dc);
                const bool pow2 = std::isfinite(dc) && ad >= 1.0 &&
                                  isPow2Const(ad);
                constFast = smallInt || pow2;
            }
            // 非 NaN の値 × 有限非零定数は NaN を作らない（0×Inf が
            // 起き得ない）ので、その形は toNumber heal を省く。
            auto nonNanMulConst = [&](const mlir::Value& v) {
                if (!v.valid() || !v.op ||
                    (v.op->name != "xyo.mul.f" &&
                     v.op->name != "xyo.mul") ||
                    v.op->operands.size() != 2)
                    return false;
                double c = 0.0;
                if (constNum(v.op->operands[1], &c) &&
                    std::isfinite(c) && c != 0.0)
                    return f64IsNonNan(v.op->operands[0]);
                if (constNum(v.op->operands[0], &c) &&
                    std::isfinite(c) && c != 0.0)
                    return f64IsNonNan(v.op->operands[1]);
                return false;
            };
            if (f64IsNonNan(op.operands[0]) ||
                nonNanMulConst(op.operands[0])) {
                ldD(op.operands[0], Xmm::xmm0);
            } else {
                loadF64Healed(op.operands[0], Xmm::xmm0);
            }
            if (constFast) {
                const bool posIntNonPow2 =
                    dc >= 1.0 && dc <= 2147483647.0 &&
                    std::floor(dc) == dc &&
                    (static_cast<int64_t>(dc) &
                     (static_cast<int64_t>(dc) - 1)) != 0;
                if (posIntNonPow2) {
                    // 正の int32 整数 n の定数 mod。magic M=ceil(2^32/d)
                    // で q=(n*M)>>32 を求め、r=n-q*d が負なら +d。
                    // n<2^31 では誤差 <0.5 なので補正は高々 1 回。
                    // 入力が負/非整数/範囲外なら従来の汎用経路へ。
                    const uint64_t dm = static_cast<uint64_t>(dc);
                    const uint64_t M = ((uint64_t{1} << 32) + dm - 1) / dm;
                    Emitter::Label slowMod = e().newLabel();
                    Emitter::Label remOk = e().newLabel();
                    e().movqFromXmm(Reg::rax, Xmm::xmm0);
                    e().testRR(Reg::rax, Reg::rax);
                    e().jcc(Cond::s, slowMod);  // 負・-0・負 NaN
                    e().cvttsd2si32(Reg::rax, Xmm::xmm0);
                    e().cvtsi2sd32(Xmm::xmm1, Reg::rax);
                    e().ucomisd(Xmm::xmm1, Xmm::xmm0);
                    e().jcc(Cond::p, slowMod);  // NaN
                    e().jcc(Cond::ne, slowMod); // 非整数 or int32 範囲外
                    e().movRR(Reg::r10, Reg::rax);
                    e().movImm32signext(Reg::rcx,
                                        static_cast<int32_t>(M));
                    e().imulRR(Reg::rax, Reg::rcx);
                    e().shrImm(Reg::rax, 32);
                    e().movImm32signext(Reg::rcx,
                                        static_cast<int32_t>(dm));
                    e().imulRR(Reg::rax, Reg::rcx);
                    e().subRR(Reg::r10, Reg::rax);
                    e().jcc(Cond::ns, remOk);
                    e().addRR(Reg::r10, Reg::rcx);
                    e().bind(remOk);
                    e().cvtsi2sd32(Xmm::xmm0, Reg::r10);
                    e().jmp(done);
                    e().bind(slowMod);
                    emitModConstF64(dc, helperBB,
                                    f64IsIntegerValued(op.operands[0]));
                } else {
                    emitModConstF64(dc, helperBB,
                                    f64IsIntegerValued(op.operands[0]));
                }
            } else {
                loadF64Healed(op.operands[1], Xmm::xmm1);
                emitModIntRuntime(helperBB);
            }
            e().jmp(done);
            e().bind(helperBB);
            loadF64Healed(op.operands[0], Xmm::xmm0);
            boxXmm0ToRax();
            e().movRR(Reg::rdi, Reg::rax);
            loadF64Healed(op.operands[1], Xmm::xmm0);
            boxXmm0ToRax();
            e().movRR(Reg::rsi, Reg::rax);
            callSym((void*)&xyo_mod);
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            e().bind(done);
            storeResult(op.result(0));
            return true;
        }
        // 実行時整数 fast path が上位で必ず return するため、
        // ここには到達しない。
    }
    if (n == "xyo.round" || n == "xyo.round.f") {
        // Convert inline (cached strings / plain numbers) then expand jsRound
        // exactly: floor(x+0.5) with the small-value and ±0 edge cases.
        if (n == "xyo.round") {
            ldI(op.operands[0], Reg::rax);
            Emitter::Label cvDone = e().newLabel();
            emitToNumFromBits(cvDone);
            e().bind(cvDone);
            healXmm(Xmm::xmm0);
        } else {
            loadF64Healed(op.operands[0], Xmm::xmm0);
        }
        Emitter::Label done = e().newLabel();
        Emitter::Label pos = e().newLabel();
        Emitter::Label checkLarge = e().newLabel();
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::p, done);          // NaN (healed for value path)
        e().xorpdZero(Xmm::xmm1);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::e, done);          // ±0 preserve sign
        e().jcc(Cond::a, pos);           // x > 0
        // x < 0
        loadDConst(Xmm::xmm1, -0.5);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::b, checkLarge);    // x < -0.5
        loadDConst(Xmm::xmm0, -0.0);     // -0.5 <= x < 0 -> -0
        e().jmp(done);
        e().bind(pos);
        loadDConst(Xmm::xmm1, 0.5);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::ae, checkLarge);   // x >= 0.5
        e().xorpdZero(Xmm::xmm0);        // 0 < x < 0.5 -> +0
        e().jmp(done);
        e().bind(checkLarge);
        loadDConst(Xmm::xmm1, 4503599627370496.0);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::ae, done);         // >= 2^52 (incl +Inf)
        loadDConst(Xmm::xmm1, -4503599627370496.0);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::be, done);         // <= -2^52 (incl -Inf)
        loadDConst(Xmm::xmm1, 0.5);
        e().addsd(Xmm::xmm0, Xmm::xmm1);
        e().roundsd(Xmm::xmm0, Xmm::xmm0, 1);
        e().bind(done);
        if (n == "xyo.round") e().movqFromXmm(Reg::rax, Xmm::xmm0);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.mathop" || n == "xyo.mathop.f") {
        static void* const kSyms[14] = {
            (void*)&xyo_math_abs,  (void*)&xyo_math_floor,
            (void*)&xyo_math_ceil, (void*)&xyo_math_sqrt,
            (void*)&xyo_math_sin,  (void*)&xyo_math_cos,
            (void*)&xyo_math_tan,  (void*)&xyo_math_asin,
            (void*)&xyo_math_acos, (void*)&xyo_math_atan,
            (void*)&xyo_math_ln,   (void*)&xyo_math_log,
            (void*)&xyo_math_exp,  (void*)&xyo_math_pow10};
        const int64_t fn = op.attrInt("op");
        if (fn < 0 || fn >= 14) {
            failOp(op, "bad mathop index");
            return true;
        }
        // abs/floor/ceil/sqrt は IEEE 演算と厳密に一致するので SSE
        // インライン（lower_llvm.cpp が intrinsic に落とすのと同じ）。
        if (fn <= 3) {
            const bool inNonNan =
                strongNonNanProof(op.operands[0]);
            if (n == "xyo.mathop") {
                ldI(op.operands[0], Reg::rax);
                if (inNonNan) {
                    // 既に素の非 NaN 数値ビットと証明済み: tag 検査と
                    // to_num slow path を省略して bitcast だけ。
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                } else {
                    e().movImm64(Reg::rcx, kNumBitsLimit);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    Emitter::Label slowN = e().newLabel();
                    Emitter::Label haveX = e().newLabel();
                    e().jcc(Cond::ge, slowN);
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                    e().jmp(haveX);
                    e().bind(slowN);
                    e().movRR(Reg::rdi, Reg::rax);
                    callSym((void*)&xyo_to_num);
                    e().bind(haveX);
                }
            } else {
                loadF64Healed(op.operands[0], Xmm::xmm0);
            }
            if (fn == 0) {
                // fabs: 符号ビットを落とす（GPR 経由のビット操作）。
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
                e().shlImm(Reg::rax, 1);
                e().shrImm(Reg::rax, 1);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            } else if (fn == 1) {
                e().roundsd(Xmm::xmm0, Xmm::xmm0, 1); // floor
            } else if (fn == 2) {
                e().roundsd(Xmm::xmm0, Xmm::xmm0, 2); // ceil
            } else {
                e().sqrtsd(Xmm::xmm0, Xmm::xmm0);
            }
            if (n == "xyo.mathop") {
                // floor/ceil/abs は入力変換（tag slow の to_number は
                // NaN→0）後は必ず非 NaN 数値なので直接 bits 化できる。
                // sqrt は負数で NaN になり得るため box/normalize する。
                if (fn <= 2)
                    e().movqFromXmm(Reg::rax, Xmm::xmm0);
                else
                    boxResultToRax(op.result(0));
            }
            storeResult(op.result(0));
            return true;
        }
        if (n == "xyo.mathop") {
            ldI(op.operands[0], Reg::rdi);
            callSym((void*)&xyo_to_num);
        } else {
            loadF64Healed(op.operands[0], Xmm::xmm0);
        }
        static const bool logTableOn = [] {
            const char* v = std::getenv("XYO_JIT_LOG_TABLE");
            return !v || v[0] != '0';
        }();
        static const bool expTableOn = [] {
            const char* v = std::getenv("XYO_JIT_EXP_TABLE");
            return !v || v[0] != '0';
        }();
        static const bool pow10TableOn = [] {
            const char* v = std::getenv("XYO_JIT_POW10_TABLE");
            return !v || v[0] != '0';
        }();
        const bool tableFast = !aotMode() &&
            ((fn == 10 && logTableOn) || (fn == 12 && expTableOn) ||
             (fn == 13 && pow10TableOn));
        // xyo_math_*(ctx, double): Win64 では double が 2 番目の位置引数
        // なので xmm1 に入れる（SysV の xmm0 は shim が素通しする）。
        if (tableFast) {
            // rt.cpp の helper と同じ格子判定をインライン化し、hit 時は
            // helper call 自体を省く。table は runtime 初期化時に fallback
            // と同じ関数で作られるため bit 差は入らない。AOT では process
            // 内アドレスを埋め込めないので通常の helper call に残す。
            double lo = 0.0, hi = 0.0, scale = 1.0;
            const double* table = nullptr;
            if (fn == 10) {
                lo = 1.0; hi = 8192.0; scale = 1.0;
                table = xyo_math_ln_table_data();
            } else if (fn == 12) {
                lo = 0.0; hi = 5.0; scale = 10.0;
                table = xyo_math_exp_table_data();
            } else {
                lo = 0.0; hi = 2.5; scale = 20.0;
                table = xyo_math_pow10_table_data();
            }
            Emitter::Label fallback = e().newLabel();
            Emitter::Label haveResult = e().newLabel();
            loadDConst(Xmm::xmm1, lo);
            e().ucomisd(Xmm::xmm0, Xmm::xmm1);
            e().jcc(Cond::b, fallback); // x < lo（NaN もここ）
            loadDConst(Xmm::xmm1, hi);
            e().ucomisd(Xmm::xmm0, Xmm::xmm1);
            e().jcc(Cond::a, fallback); // x > hi
            e().movsdRR(Xmm::xmm1, Xmm::xmm0);
            if (scale != 1.0) {
                loadDConst(Xmm::xmm2, scale);
                e().mulsd(Xmm::xmm1, Xmm::xmm2);
            }
            // loadDConst は rax を使うので index は r8 に置く。
            e().cvttsd2si32(Reg::r8, Xmm::xmm1);
            e().cvtsi2sd32(Xmm::xmm1, Reg::r8);
            if (scale != 1.0) {
                loadDConst(Xmm::xmm2, scale);
                e().divsd(Xmm::xmm1, Xmm::xmm2);
            }
            e().ucomisd(Xmm::xmm0, Xmm::xmm1);
            e().jcc(Cond::ne, fallback);
            e().movImm64(Reg::rcx,
                         static_cast<int64_t>(reinterpret_cast<uintptr_t>(table)));
            e().movMRIdx(Reg::rax, Reg::rcx, Reg::r8, 0);
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            e().jmp(haveResult);
            e().bind(fallback);
            e().movRR(Reg::rdi, Reg::rbx);
            if (kWin64) e().movsdRR(Xmm::xmm1, Xmm::xmm0);
            callSym(kSyms[fn]);
            e().bind(haveResult);
        } else {
            e().movRR(Reg::rdi, Reg::rbx);
            if (kWin64) e().movsdRR(Xmm::xmm1, Xmm::xmm0);
            callSym(kSyms[fn]);
        }
        if (n == "xyo.mathop") {
            if (isNonNanNormalizedResult(op.result(0))) {
                Emitter::Label ok = e().newLabel();
                e().ucomisd(Xmm::xmm0, Xmm::xmm0);
                e().jcc(Cond::np, ok);
                e().xorpdZero(Xmm::xmm0);
                e().bind(ok);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            } else {
                callSym((void*)&xyo_num);
            }
        }
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.add.i" || n == "xyo.sub.i" || n == "xyo.mul.i") {
        // 右オペランドが int32 範囲の const.i なら即値で畳む（ループ
        // カウンタ j+1 等）。
        if ((n == "xyo.add.i" || n == "xyo.sub.i") &&
            op.operands.size() >= 2 && op.operands[1].op &&
            op.operands[1].op->name == "xyo.const.i") {
            const int64_t v = op.operands[1].op->attrInt("v");
            if (v >= -2147483648LL && v <= 2147483647LL) {
                loadIntNorm(op.operands[0], Reg::rax);
                if (n == "xyo.add.i") e().addImm(Reg::rax, static_cast<int32_t>(v));
                else e().subImm(Reg::rax, static_cast<int32_t>(v));
                storeResult(op.result(0));
                return true;
            }
        }
        loadIntNorm(op.operands[0], Reg::rax);
        loadIntNorm(op.operands[1], Reg::rcx);
        if (n == "xyo.add.i") e().addRR(Reg::rax, Reg::rcx);
        else if (n == "xyo.sub.i") e().subRR(Reg::rax, Reg::rcx);
        else e().imulRR(Reg::rax, Reg::rcx);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.div.i" || n == "xyo.mod.i") {
        // 定数除数 fast path: ホットループの mod.i が毎回 idiv を
        // 発行していた（life の内側ループで 2 本）。正の定数なら:
        //  - 1: mod は 0、div は恒等。
        //  - 2 冪: floor mod は二の補数の下位ビット（負数でも床剰余）を
        //    そのまま & で得る。
        //  - subk>=0: promoter が非負かつ x < (subk+1)*d を証明済みなので
        //    sub+cmov を subk 回（除算器なし）。
        //  - それ以外: 64bit 被除数は i32（|x|<=2^31）、除数 d<2^32 なら
        //    M=ceil(2^64/d) の mulhi が floor(|x|/d) に厳密一致する
        //    （誤差 < 2^-33、小数部の粒度 >= 2^-31）。負数は abs の剰余
        //    r>0 を d-r へ直す。
        const int64_t subkM = op.attrInt("subk", -1);
        // A/B 用: XYO_NATIVE_NOMODFAST=1 で定数除数の fast path を
        // 無効化し、従来の idiv 経路へ戻す。
        static const bool noModFast = [] {
            const char* e = std::getenv("XYO_NATIVE_NOMODFAST");
            return e && e[0] == '1';
        }();
        if (!noModFast && op.operands.size() >= 2 &&
            op.operands[1].valid() && op.operands[1].op &&
            op.operands[1].op->name == "xyo.const.i") {
            const int64_t cv = op.operands[1].op->attrInt("v");
            if (cv > 0 && cv <= 0x80000000LL) {
                if (n == "xyo.div.i" && cv == 1) {
                    loadIntNorm(op.operands[0], Reg::rax);
                    storeResult(op.result(0));
                    return true;
                }
                if (n == "xyo.mod.i") {
                    if (cv == 1) {
                        e().movImm(Reg::rax, 0);
                        storeResult(op.result(0));
                        return true;
                    }
                    if ((cv & (cv - 1)) == 0) {
                        loadIntNorm(op.operands[0], Reg::rax);
                        e().andImm(Reg::rax, static_cast<int32_t>(cv - 1));
                        storeResult(op.result(0));
                        return true;
                    }
                    if (subkM >= 0 && subkM <= 8) {
                        loadIntNorm(op.operands[0], Reg::rax);
                        for (int64_t k = 0; k < subkM; ++k) {
                            e().movRR(Reg::r10, Reg::rax);
                            e().subImm(Reg::r10,
                                       static_cast<int32_t>(cv));
                            e().cmpImm(Reg::rax,
                                       static_cast<int32_t>(cv));
                            e().cmovcc(Cond::ge, Reg::rax, Reg::r10);
                        }
                        storeResult(op.result(0));
                        return true;
                    }
                    const uint64_t dm = static_cast<uint64_t>(cv);
                    const uint64_t M = (uint64_t(-1) / dm) + 1u;
                    loadIntNorm(op.operands[0], Reg::rax);
                    if (subkM == -2) {
                        // 非負 x の unsigned 剰余（高々 31bit）。
                        e().movRR(Reg::r10, Reg::rax);
                        e().movImm64(Reg::rcx, static_cast<int64_t>(M));
                        e().mulReg(Reg::rcx);   // rdx = floor(x/d)
                        e().movImm32signext(Reg::rcx,
                                            static_cast<int32_t>(dm));
                        e().imulRR(Reg::rdx, Reg::rcx);
                        e().subRR(Reg::r10, Reg::rdx);
                        e().movRR(Reg::rax, Reg::r10);
                        storeResult(op.result(0));
                        return true;
                    }
                    // 符号付き floor mod（subk==-1 など）。
                    // a = |x|, rpos = a - floor(a/d)*d in [0,d)。
                    e().movRR(Reg::r11, Reg::rax);
                    e().sarImm(Reg::r11, 63);   // x<0 ? -1 : 0
                    e().xorRR(Reg::rax, Reg::r11);
                    e().subRR(Reg::rax, Reg::r11);
                    e().movRR(Reg::r10, Reg::rax);  // a
                    e().movImm64(Reg::rcx, static_cast<int64_t>(M));
                    e().mulReg(Reg::rcx);       // rdx = floor(a/d)
                    e().movImm32signext(Reg::rcx,
                                        static_cast<int32_t>(dm));
                    e().imulRR(Reg::rdx, Reg::rcx);
                    e().subRR(Reg::r10, Reg::rdx);  // rpos
                    e().movRR(Reg::rax, Reg::r10);
                    Emitter::Label done = e().newLabel();
                    e().testRR(Reg::r11, Reg::r11);
                    e().jcc(Cond::z, done);     // x>=0: rpos が答
                    e().testRR(Reg::rax, Reg::rax);
                    e().jcc(Cond::z, done);     // 負で割り切れる → 0
                    e().movImm32signext(Reg::rcx,
                                        static_cast<int32_t>(dm));
                    e().subRR(Reg::rcx, Reg::rax);
                    e().movRR(Reg::rax, Reg::rcx);
                    e().bind(done);
                    storeResult(op.result(0));
                    return true;
                }
            }
        }
        loadIntNorm(op.operands[0], Reg::rax);
        loadIntNorm(op.operands[1], Reg::r8);
        if (n == "xyo.mod.i" && op.attrInt("subk", -1) == -2) {
            // 非負 x の unsigned 剰余（負値は promoter が弾く）。
            // divReg は RDX:RAX / r8 → 商 RAX・剰余 RDX。
            e().xorRR(Reg::rdx, Reg::rdx);
            e().divReg(Reg::r8);
            e().movRR(Reg::rax, Reg::rdx);
            storeResult(op.result(0));
            return true;
        }
        e().cqo();
        e().idivReg(Reg::r8);
        if (n == "xyo.div.i") {
            storeResult(op.result(0));
        } else {
            // Scratch mod は床剰余: srem の負剰余へ除数を足す
            //（LLVM の generic 経路と同じ式）。
            e().movRR(Reg::rax, Reg::rdx);
            Emitter::Label done = e().newLabel();
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(Cond::ge, done);
            e().addRR(Reg::rax, Reg::r8);
            e().bind(done);
            storeResult(op.result(0));
        }
        return true;
    }
    return false;
}

} // namespace xyo::native

