// xyo-cpp: native lowering — 文字列 op（join/letterof/strlen/strcontains）と時計系.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"
#include "../../rt/runtime_helpers.hpp"
#if defined(__x86_64__) && !defined(_WIN32)
#include "native_ascii.hpp"
#endif

namespace xyo::native {

bool Lowerer::emitStringOp(mlir::Op& op) {
    const mlir::OpName& n = op.name;
    if (n == "xyo.days2000" || n == "xyo.days2000.f64") {
        const bool wantF64 = n == "xyo.days2000.f64";
        // 高速路 0: ウォッチドッグが 1ms 毎にサンプルした days の NaN-box
        // 済み bits を JitCtx::sampledUnixDaysBits 経由で読む。watchdog は
        // wall-clock サンプルが有効な間だけポインタを差す（無効時は null）。
        // これが最速経路（1 ロード）で、無ければ下の TSC ゲート経路へ。
        Emitter::Label tsClock = e().newLabel();
        Emitter::Label done = e().newLabel();
        e().movMR(Reg::rax, Reg::rbx,
                  static_cast<int32_t>(offsetof(JitCtx, sampledUnixDaysBits)));
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, tsClock);
        // atomic relaxed load = 通常の 64bit ロード（x86 で acquire 不要）
        e().movMR(Reg::rax, Reg::rax, 0);
        if (wantF64) e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().jmp(done);
        e().bind(tsClock);
#if (defined(__x86_64__) || defined(__i386__)) && !defined(XYO_NATIVE_NO_RDTSC)
        // AOT ではグローバルの絶対アドレスがロード時に再配置され得る
        // ため、シンボル機構を通らない movImm64 直書きは使えない。
        // （callSym は aotSymForAddr でシンボル化するが、データ参照には
        // その経路が無い。）AOT は従来の helper 呼出しへ落とす。
        if (!aotMode()) {
            // daysSince2000 の TSC ゲートを生成コードへインライン化する。
            // ゲートヒット（~50µs 毎にしか実時計を読まない）では helper も
            // xyo_num も呼ばず、キャッシュした f64 bits をそのまま Value 化
            // する（days は常に有限なので numCanonical は恒等）。ミス時は
            // xyo_sns_dayssince2000_f64（= rt::daysSince2000 全処理）へ落ちる。
            Emitter::Label slow = e().newLabel();
            Emitter::Label box = e().newLabel();
            // rdtsc → rdx = tsc（eax=lo, edx=hi をゼロ拡張で結合）
            e().rdtsc();
            e().shlImm(Reg::rdx, 32);
            e().orRR(Reg::rdx, Reg::rax);
            e().movRR(Reg::rax, Reg::rdx);          // rax = tsc
            // gateCycles == 0（未校正）なら slow へ
            e().movImm64(Reg::r10,
                         reinterpret_cast<int64_t>(&rt::g_daysGateCycles));
            e().movMR(Reg::r10, Reg::r10, 0);
            e().testRR(Reg::r10, Reg::r10);
            e().jcc(Cond::e, slow);
            // t - lastTsc < gate ?
            e().movImm64(Reg::r11,
                         reinterpret_cast<int64_t>(&rt::g_daysLastTsc));
            e().movMR(Reg::r11, Reg::r11, 0);      // r11 = lastTsc
            e().subRR(Reg::rax, Reg::r11);         // rax = t - last
            e().cmpRR(Reg::rax, Reg::r10);
            e().jcc(Cond::ae, slow);               // t-last >= gate → 実時計
            // ヒット: cachedBits を f64 として取り出す（0 は未キャッシュ）
            e().movImm64(Reg::r10,
                         reinterpret_cast<int64_t>(&rt::g_daysCachedBits));
            e().movMR(Reg::r10, Reg::r10, 0);      // r10 = f64 bits
            e().testRR(Reg::r10, Reg::r10);
            e().jcc(Cond::e, slow);
            e().movqToXmm(Xmm::xmm0, Reg::r10);
            e().jmp(box);
            e().bind(slow);
            e().movRR(Reg::rdi, Reg::rbx);         // ctx
            callSym((void*)&xyo_sns_dayssince2000_f64); // xmm0 = f64
            e().bind(box);
            // Value::num は f64 bits の bitcast（有限なので canonicalize 不要）
            if (!wantF64) e().movqFromXmm(Reg::rax, Xmm::xmm0);
            e().jmp(done);
        } else
#endif
        {
            e().movRR(Reg::rdi, Reg::rbx);
            callSym((void*)&xyo_sns_dayssince2000_f64);
            if (!wantF64) callSym((void*)&xyo_num);
        }
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.timer") {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_timer);
        callSym((void*)&xyo_num);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.letterof") {
        // Flat UTF-16 or Latin-1: for an in-range numeric index and ASCII
        // result, return the shared one-character string without allocating.
        Emitter::Label slow = e().newLabel();
        Emitter::Label join = e().newLabel();
        // Positive numeric indices are below kNan in unsigned bit order.
        // Negative, nonnumeric and NaN indices take the helper path.
        ldI(op.operands[0], Reg::rax);
        e().movImm64(Reg::rcx, static_cast<int64_t>(val::kNan));
        e().cmpRR(Reg::rax, Reg::rcx);
        e().jcc(Cond::ae, slow);
        // str is non-empty tagged string
        ldI(op.operands[1], Reg::r9);
        e().movRR(Reg::r10, Reg::r9);
        e().shrImm(Reg::r10, 48);
        e().cmpImm(Reg::r10, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r11, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::r9, Reg::r11);  // SStr*
        e().testRR(Reg::r9, Reg::r9);
        e().jcc(Cond::e, slow);
        // Flat UTF-16 and Latin-1 both have an inline payload. Composite
        // representations and non-ASCII results need the usual helper.
        e().movMR32(Reg::r10, Reg::r9, static_cast<int32_t>(offsetof(SStr, flags)));
        e().testImm(Reg::r10, SStr::kConsFlag | SStr::kAppendFlag);
        e().jcc(Cond::ne, slow);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().cvttsd2si(Reg::r8, Xmm::xmm0);
        e().subImm(Reg::r8, 1);        // 0-based
        e().movMR32(Reg::rdx, Reg::r9,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().cmpRR(Reg::r8, Reg::rdx);
        e().jcc(Cond::ae, slow);
        auto latin = e().newLabel(), loaded = e().newLabel();
        e().testImm(Reg::r10, SStr::kLatin1Flag);
        e().jcc(Cond::ne, latin);
        e().shlImm(Reg::r8, 1);
        e().addRR(Reg::r9, Reg::r8);
        e().movZX16MR(Reg::rcx, Reg::r9, sizeof(SStr));
        e().jmp(loaded);
        e().bind(latin);
        e().addRR(Reg::r9, Reg::r8);
        e().movMR8(Reg::rcx, Reg::r9, sizeof(SStr));
        e().bind(loaded);
        e().cmpImm(Reg::rcx, 128);
        e().jcc(Cond::ae, slow);
#if defined(__x86_64__) && !defined(_WIN32)
        if (!aotMode()) {
            // Stable GC-rooted table of one-character strings. Load using
            // the current code unit; no per-character helper or spill.
            e().movImm64(Reg::rax, reinterpret_cast<int64_t>(xyo_ascii_cache()));
            e().movMRIdx(Reg::rcx, Reg::rax, Reg::rcx, 0);
        } else
#endif
        {
            // rcx is caller-saved. Preserve the index, not the return value.
            const int32_t cacheSlot = allocSlot();
            e().movRM(Reg::rbp, cacheSlot, Reg::rcx);
            callSym((void*)&xyo_ascii_cache);
            e().movMR(Reg::rcx, Reg::rbp, cacheSlot);
            e().shlImm(Reg::rcx, kNativePtrBytes == 4 ? 2 : 3);
            e().addRR(Reg::rax, Reg::rcx);
            nloadPtr(e(), Reg::rcx, Reg::rax, 0);
        }
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kTagStr));
        e().orRR(Reg::rcx, Reg::rax);
        e().movRR(Reg::rax, Reg::rcx);
        e().jmp(join);
        e().bind(slow);
        ldI(op.operands[0], Reg::rdi);
        ldI(op.operands[1], Reg::rsi);
        callSym((void*)&xyo_letterof);
        e().bind(join);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.strcontains") {
#if defined(__x86_64__) && !defined(_WIN32)
        if (const auto r = ascii::singleRange(op.operands[0]); r && !aotMode()) {
            auto slow = e().newLabel(), done = e().newLabel();
            ldI(op.operands[1], Reg::rax);
            ascii::loadUnit(e(), slow);
            e().subImm(Reg::rax, r->first);
            e().cmpImm(Reg::rax, r->last - r->first);
            e().movImm64(Reg::rax, static_cast<int64_t>(val::kFalse));
            e().movImm64(Reg::r9, static_cast<int64_t>(val::kTrue));
            e().cmovcc(Cond::be, Reg::rax, Reg::r9);
            e().jmp(done);
            e().bind(slow);
            ldI(op.operands[0], Reg::rdi);
            ldI(op.operands[1], Reg::rsi);
            callSym((void*)&xyo_strcontains);
            e().bind(done);
            storeResult(op.result(0));
            return true;
        }
#endif
        // Fast path for contains(flat_ascii_haystack, one-char_flat_needle),
        // which dominates string decoding loops. Non-ASCII, multi-char,
        // composite/latin1 or non-string operands fall back to the helper.
        Emitter::Label slow = e().newLabel();
        Emitter::Label join = e().newLabel();
        Emitter::Label loop = e().newLabel();
        Emitter::Label notFound = e().newLabel();
        Emitter::Label found = e().newLabel();
        const uint32_t compMask =
            SStr::kConsFlag | SStr::kAppendFlag | SStr::kLatin1Flag;

        ldI(op.operands[0], Reg::rax);
        e().movRR(Reg::r8, Reg::rax);
        e().shrImm(Reg::r8, 48);
        e().cmpImm(Reg::r8, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r9, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::rax, Reg::r9);  // hay ptr in rax
        e().movMR32(Reg::r8, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, flags)));
        e().andImm(Reg::r8, compMask);
        e().jcc(Cond::ne, slow);
        e().movMR32(Reg::r9, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().movRR(Reg::r10, Reg::rax); // r10 = hay ptr, r9 = hay len

        ldI(op.operands[1], Reg::rax);
        e().movRR(Reg::r8, Reg::rax);
        e().shrImm(Reg::r8, 48);
        e().cmpImm(Reg::r8, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r11, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::rax, Reg::r11); // needle ptr in rax
        e().movMR32(Reg::r8, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, flags)));
        e().andImm(Reg::r8, compMask);
        e().jcc(Cond::ne, slow);
        e().movMR32(Reg::rdx, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().cmpImm(Reg::rdx, 1);
        e().jcc(Cond::ne, slow);
        e().lea(Reg::rax, Reg::rax, static_cast<int32_t>(sizeof(SStr)));
        e().movZX16MR(Reg::rdx, Reg::rax, 0); // needle char in rdx
        e().cmpImm(Reg::rdx, 128);
        e().jcc(Cond::ae, slow);
        // fold needle A-Z -> a-z
        Emitter::Label nSkip = e().newLabel();
        e().cmpImm(Reg::rdx, 'A');
        e().jcc(Cond::b, nSkip);
        e().cmpImm(Reg::rdx, 'Z');
        e().jcc(Cond::a, nSkip);
        e().addImm(Reg::rdx, 32);
        e().bind(nSkip);

        e().xorRR(Reg::r8, Reg::r8); // i = 0
        e().bind(loop);
        e().cmpRR(Reg::r8, Reg::r9);
        e().jcc(Cond::ae, notFound);
        e().lea(Reg::r11, Reg::r10, static_cast<int32_t>(sizeof(SStr)));
        e().movRR(Reg::rcx, Reg::r8);
        e().shlImm(Reg::rcx, 1);
        e().addRR(Reg::r11, Reg::rcx);
        e().movZX16MR(Reg::rcx, Reg::r11, 0);
        e().cmpImm(Reg::rcx, 128);
        e().jcc(Cond::ae, slow);
        Emitter::Label cSkip = e().newLabel();
        e().cmpImm(Reg::rcx, 'A');
        e().jcc(Cond::b, cSkip);
        e().cmpImm(Reg::rcx, 'Z');
        e().jcc(Cond::a, cSkip);
        e().addImm(Reg::rcx, 32);
        e().bind(cSkip);
        e().cmpRR(Reg::rcx, Reg::rdx);
        e().jcc(Cond::e, found);
        e().addImm(Reg::r8, 1);
        e().jmp(loop);
        e().bind(found);
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kTrue));
        e().jmp(join);
        e().bind(notFound);
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kFalse));
        e().jmp(join);
        e().bind(slow);
        ldI(op.operands[0], Reg::rdi);
        ldI(op.operands[1], Reg::rsi);
        callSym((void*)&xyo_strcontains);
        e().bind(join);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.join") {
        const mlir::Value& rhs = op.operands[1];
        const bool rhsLiteral =
            rhs.op && rhs.op->name == "xyo.const" &&
            (static_cast<uint64_t>(rhs.op->attrInt("bits")) >> 48) ==
                (static_cast<uint64_t>(val::kTagStr) >> 48);
        ldI(op.operands[0], Reg::rdi);
        if (op.operands.size() > 1)
            ldI(op.operands[1], Reg::rsi);
        callSym(rhsLiteral ? (void*)&xyo_join_suffix : (void*)&xyo_join);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.strlen") {
        // flat 文字列なら SStr::len を直接 boxed 数値へ（lower_llvm.cpp の
        // inline fast path と同じ）。非文字列・composite/latin1・empty は
        // xyo_strlen helper へ。
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        ldI(op.operands[0], Reg::rax);
        e().movRR(Reg::r8, Reg::rax);
        e().shrImm(Reg::r8, 48);
        e().cmpImm(Reg::r8, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movImm64(Reg::r9, static_cast<int64_t>(val::kPtrMask));
        e().andRR(Reg::rax, Reg::r9);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, slow);
        e().movMR32(Reg::r8, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, flags)));
        e().andImm(Reg::r8, SStr::kConsFlag | SStr::kAppendFlag |
                               SStr::kLatin1Flag);
        e().jcc(Cond::ne, slow);
        e().movMR32(Reg::r8, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, len)));
        e().cvtsi2sd(Xmm::xmm0, Reg::r8);
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().jmp(done);
        e().bind(slow);
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_strlen);
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    return false;
}

} // namespace xyo::native

