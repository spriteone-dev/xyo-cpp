// xyo-cpp: native lowering — リスト op（fast path を含む）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"
#include "lower_native_list_hoist.hpp"

namespace xyo::native {

namespace {
// 非定数索引の CSE キー: SSA 値の同一性（op ポインタ / block引数）を
// 文字列化する。同一基本ブロック内では SSA 値は不変なので、リスト書込み
// が無い限り同じ index の再読は同じ結果になる。
std::string listIndexSsaKey(const mlir::Value& v) {
    if (v.op) {
        return "o" + std::to_string(
                         reinterpret_cast<uintptr_t>(v.op));
    }
    if (v.isBlockArg()) {
        return "b" + std::to_string(
                         reinterpret_cast<uintptr_t>(v.block)) +
               ":" + std::to_string(v.argIndex);
    }
    return "?";
}
}  // namespace

// ---------------- リスト ----------------

// 整数値 f64 添字式を i64 で評価して rax へ（±2^53 証明済み）。
// 使用レジスタ: rax/rcx/rdx/r10/r11。rdi/rsi/r8/r9 は保存する。
void Lowerer::emitIntIndexTree(const IntIndexExprPlan& plan) {
    std::function<void(int)> emit;
    emit = [&](int idx) {
        const IntIndexExprPlan::Node& n = plan.nodes[static_cast<size_t>(idx)];
        switch (n.kind) {
        case IntIndexExprPlan::Node::LeafI32:
            loadIntNorm(n.leaf, Reg::rax);
            return;
        case IntIndexExprPlan::Node::ConstI64:
            e().movImm64(Reg::rax, n.c);
            return;
        case IntIndexExprPlan::Node::Add:
        case IntIndexExprPlan::Node::Sub:
        case IntIndexExprPlan::Node::Mul: {
            emit(n.left);
            e().movRM(Reg::rbp, n.tmpSlot, Reg::rax);
            emit(n.right);
            e().movRR(Reg::rcx, Reg::rax);
            e().movMR(Reg::rax, Reg::rbp, n.tmpSlot);
            if (n.kind == IntIndexExprPlan::Node::Add)
                e().addRR(Reg::rax, Reg::rcx);
            else if (n.kind == IntIndexExprPlan::Node::Sub)
                e().subRR(Reg::rax, Reg::rcx);
            else
                e().imulRR(Reg::rax, Reg::rcx);
            return;
        }
        case IntIndexExprPlan::Node::ModConst: {
            emit(n.left);
            const int64_t d = n.c < 0 ? -n.c : n.c;
            if (d == 1) {
                e().xorRR(Reg::rax, Reg::rax);
                return;
            }
            // rax = x。結果は符号が x に従い絶対値が |x| mod |d|。
            // (-0.0 は数値としては 0 なので無視する — 添字用途のみ)。
            e().movRR(Reg::r10, Reg::rax);
            e().movImm32signext(Reg::r11, 0);
            Emitter::Label nonneg = e().newLabel();
            e().testRR(Reg::r10, Reg::r10);
            e().jcc(Cond::ns, nonneg);
            e().neg(Reg::r10);
            e().movImm32signext(Reg::r11, 1);
            e().bind(nonneg);
            // q = high64(|x| * M), M = ceil(2^64 / d)
            const uint64_t M =
                (static_cast<uint64_t>(-1) / static_cast<uint64_t>(d)) + 1;
            e().movImm64(Reg::rcx, static_cast<int64_t>(M));
            e().movRR(Reg::rax, Reg::r10);
            e().mulReg(Reg::rcx); // rdx:rax = rax * rcx
            e().movImm64(Reg::rcx, d);
            e().imulRR(Reg::rdx, Reg::rcx);
            e().subRR(Reg::r10, Reg::rdx);
            Emitter::Label fix = e().newLabel();
            e().testRR(Reg::r10, Reg::r10);
            e().jcc(Cond::ns, fix);
            e().addRR(Reg::r10, Reg::rcx);
            e().bind(fix);
            e().movRR(Reg::rax, Reg::r10);
            Emitter::Label keep = e().newLabel();
            e().testRR(Reg::r11, Reg::r11);
            e().jcc(Cond::e, keep);
            e().neg(Reg::rax);
            e().bind(keep);
            return;
        }
        }
    };
    emit(plan.root);
}

// boxedNumericBitsGuaranteed() は lower_native_internal.hpp の共有ヘルパ。

// rax の boxed bits を toNumber 意味論で xmm0 へ（done へ合流）。
// 素の double は bitcast、タグ付き数値文字列は SStr の numCache を
// 直接読む（xyo_to_num の hot path をインライン化）。キャッシュ
// 未計算や非文字列タグは xyo_to_num へフォールバックする。
// `slow` は不要（ヘルパ呼出しはこの中で完結）。rax/rcx/rdx/rdi を破壊。
void Lowerer::emitListOp(mlir::Op& op) {
    const mlir::OpName& n = op.name;
    // xyo.list.ptr: Variable* をスロット index 経由で引く。
    // 結果は ptr 型だが 8 バイトスロットにそのまま置く。
    if (n == "xyo.list.ptr") {
        // consumer が loadListPtr で直接 Variable* を読む形なら、この
        // op 自体は何も emit しない（use なしも含む）。prologue の
        // 走査で IR から決まる決定論的な判定。
        if (directListPtr.count(&op)) return;
        const uint32_t idx = slotFor(std::string(op.attrStr("id")),
                                     std::string(op.attrStr("name")), true);
        loadVarPtr(idx, Reg::rax);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (op.operands.empty()) {
        failOp(op, "list op without ptr operand");
        return;
    }
    auto callList = [&](void* sym, int nArgs, int32_t eraseIndex = -1) {
        // nArgs は bits 引数の個数（ptr を除く）。ctx は rdi、ptr は rsi。
        // i32 索引は helper の受け取る boxed 表現へ変換が要る: helper は
        // index を toNumber して解釈するので、素の double のビット
        // （cvtsi2sd 結果）に直す。生の i32 ビットを渡すと巨大な
        // 正の double/負タグとして解釈されて範囲外扱いになる。
        std::vector<const mlir::Value*> vals;
        for (size_t i = 1; i <= static_cast<size_t>(nArgs) &&
             i < op.operands.size(); ++i)
            vals.push_back(&op.operands[i]);
        std::vector<int32_t> tmps(vals.size());
        for (size_t i = 0; i < vals.size(); ++i) {
            tmps[i] = allocSlot();
            if (vals[i]->type == mlir::Type::i32() ||
                vals[i]->type == mlir::Type::i64()) {
                // 整数 SSA → boxed double bits。
                loadIntNorm(*vals[i], Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            } else {
                loadAsBits(*vals[i]);
            }
            e().movRM(Reg::rbp, tmps[i], Reg::rax);
        }
        static const Reg argRegs[6] = {Reg::rdi, Reg::rsi, Reg::rdx,
                                       Reg::rcx, Reg::r8, Reg::r9};
        e().movRR(Reg::rdi, Reg::rbx);
        loadListPtr(op.operands[0], Reg::rsi);
        for (size_t i = 0; i < vals.size(); ++i)
            e().movMR(argRegs[2 + i], Reg::rbp, tmps[i]);
        if (eraseIndex >= 0) e().movImm64(Reg::r8, eraseIndex);
        callSym(sym);
    };

    // xyo.list.fill: 等差 index への定数 fill（analyzeListFill が生成）。
    // operands: [listPtr, startIdx, count, stride, valueBits]。
    // helper: xyo_list_fill(ctx, Variable*, startIdx, count, stride, valueBits)
    // — callList が operands[1..4] を rdx/rcx/r8/r9 へ boxed bits で渡す。
    if (n == "xyo.list.fill" && op.operands.size() >= 5) {
        callList((void*)&xyo_list_fill, 4);
        return;
    }

    // xyo.list.header: list の items ポインタと len を値として返す
    // （結果 [i64 items, i64 len]）。.item.h/.replace.h が slot load を
    // 省いて header を register から読むための供給 op。null list は
    // items=0,len=0。operands: [ptr]。
    // 注意: warp loop の preheader へ hoist する配置は yield 無効化で
    // 不正（batch 毎 reload が必要）。yield-free loop または batch 毎
    // 再配置でのみ有効。現状 emit する pass は無い（dormant）。
    if (n == "xyo.list.header" && op.operands.size() >= 1 &&
        op.resultTypes.size() >= 2) {
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        loadListData(op.operands[0], Reg::rsi);   // SList* → rsi
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        e().movMR(Reg::rax, Reg::rsi, kItemsOff);  // items ptr → rax
        stI(op.result(0), Reg::rax);
        e().movMR32(Reg::rax, Reg::rsi, kLenOff);  // len u32→u64 → rax
        stI(op.result(1), Reg::rax);
        e().jmp(done);
        e().bind(slow);
        e().movImm64(Reg::rax, 0);
        stI(op.result(0), Reg::rax);
        stI(op.result(1), Reg::rax);
        e().bind(done);
        return;
    }

    // ---- i32 索引の読み書き inline fast path（lower_llvm.cpp と同型）----
    // fast: list!=null && extra==null && (uint)(idx-1)<len → items[idx-1] 直接。
    // slow では索引を boxed double 化して helper へ（helper が toNumber で
    // 解釈する意味論を保つ）。SList::numericOnly は書き込み値が数値と
    // 証明できるときだけ更新を省略し、それ以外は read+AND+write する。
    const bool typedIdx =
        op.operands.size() >= 2 &&
        (op.operands[1].type == mlir::Type::i32() ||
         op.operands[1].type == mlir::Type::i64());
    // xyo.list.item.h: header (items,len) を operand から読む boxed 読み
    // fast path。operands: [ptr, idx, items(i64), len(i64)]。ptr は slow
    // path（helper）用。header operand が register 常駐なら itemsSlot/
    // lenSlot の slot load を省く。
    // 注意: header を loop preheader の SSA 値として hoist する配置は
    // warp loop では不正 — warp_yield(64反復毎)の handoff で他スレッドが
    // 共有 list を変更し得るため、funcListHdr 同様に batch 毎 reload が
    // 必要。正しい配置は yield-aware（register 予約+reloadFuncListHdr 拡張）
    // で、現状この op を emit する pass は無い（dormant）。
    if (n == "xyo.list.item.h" && op.operands.size() >= 4 && typedIdx) {
        loadIntNorm(op.operands[1], Reg::rax);   // idx → rax
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        // (uint32)(idx-1) < len（idx<=0 は巨大 unsigned → 範囲外）
        e().movRR(Reg::rcx, Reg::rax);
        e().subImm(Reg::rcx, 1);
        ldI(op.operands[3], Reg::rdx);           // len → rdx
        e().cmpRR(Reg::rcx, Reg::rdx);
        e().jcc(Cond::ae, slow);
        ldI(op.operands[2], Reg::rdx);           // items ptr → rdx
        e().movMRIdx(Reg::rax, Reg::rdx, Reg::rcx, 0);  // items[idx-1] → rax
        e().jmp(done);
        e().bind(slow);
        {
            // helper 経路: .item.i と同じ（boxed bits を返す）。
            loadIntNorm(op.operands[1], Reg::rcx);
            e().cvtsi2sd(Xmm::xmm0, Reg::rcx);
            e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
            // rax = boxed bits
        }
        e().bind(done);
        stI(op.result(0), Reg::rax);
        return;
    }
    if ((n == "xyo.list.item.num.i" || n == "xyo.list.item.i") && typedIdx) {
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        // rax: idx(sign-extended) rsi: list rcx: items rdx: bits
        const bool numVariant = n == "xyo.list.item.num.i";
        const ListHdrSlots* hdr = listHdrFor(op.operands[0]);
        // 同一基本ブロック内の同じ SSA 索引による再読を CSE する
        // （projection の pr_ea/pr_eb を 2 回読む等）。
        std::string cacheKey;
        if (!listReadCseOff() && !listReadIdxCseOff() &&
            op.operands[0].valid() && op.operands[0].op &&
            op.operands[0].op->name == "xyo.list.ptr" &&
            op.resultTypes.size() == 1) {
            const mlir::Op& lp = *op.operands[0].op;
            cacheKey = std::string(lp.attrStr("id"));
            cacheKey += '\x1f';
            cacheKey += std::string(lp.attrStr("name"));
            cacheKey += '\x1e';
            cacheKey += n;
            cacheKey += '\x1e';
            const mlir::Value& iv0 = op.operands[1];
            if (iv0.op && iv0.op->name == "xyo.const.i") {
                cacheKey += 'k';
                cacheKey += std::to_string(iv0.op->attrInt("v"));
            } else {
                cacheKey += 's';
                cacheKey += listIndexSsaKey(iv0);
            }
            auto cit = listReadCache.find(cacheKey);
            if (cit != listReadCache.end()) {
                if (numVariant)
                    ldD(cit->second, Xmm::xmm0);
                else
                    ldI(cit->second, Reg::rax);
                storeResult(op.result(0));
                return;
            }
            auto sit = listReadSpill.find(cacheKey);
            if (sit != listReadSpill.end()) {
                if (numVariant)
                    e().movsdLoad(Xmm::xmm0, Reg::rbp, sit->second);
                else
                    e().movMR(Reg::rax, Reg::rbp, sit->second);
                storeResult(op.result(0));
                return;
            }
        }
        loadIntNorm(op.operands[1], Reg::rax);
        Emitter::Label slow = e().newLabel();
        Emitter::Label oob = e().newLabel();
        Emitter::Label done = e().newLabel();
        const bool pinned = loopHeaderFor(op.operands[0]);
        if (!pinned && hdr) {
            // numVariant は範囲外を oob に落とすため、header 無効を
            // ここで slow に分ける（非 num は bounds 失敗が slow なので
            // lenSlot=0 だけで足りる）。
            if (numVariant) {
                e().movMR(Reg::rcx, Reg::rbp, hdr->okSlot);
                e().testRR(Reg::rcx, Reg::rcx);
                e().jcc(Cond::z, slow);
            }
        } else if (!pinned) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, oob);
            // extra == null（非 contiguous は slow）
            nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        // (uint32)(idx-1) < len（両端範囲検査の畳み込み。idx は負でも
        // zero-extended な 32bit として扱われる = 常に範囲外）
        e().movRR(Reg::rcx, Reg::rax);
        e().subImm(Reg::rcx, 1);
        if (pinned) {
            e().cmpRR(Reg::rcx, loopLen);
            e().jcc(Cond::ae, oob);
            e().movMRIdx(Reg::rax, loopItems, Reg::rcx, 0);
        } else {
            if (hdr) e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rcx, Reg::rdx);
            e().jcc(Cond::ae, oob);
            if (hdr) e().movMR(Reg::rdx, Reg::rbp, hdr->itemsSlot);
            else nloadPtr(e(), Reg::rdx, Reg::rsi, kItemsOff);
            e().movMRIdx(Reg::rax, Reg::rdx, Reg::rcx, 0);
        }
        if (numVariant) {
            // 素の double は bitcast、数値文字列は numCache を直読み。
            // タグ付き非数値は slow（list null/範囲外の再解決）と混ぜず
            // ここで to_num 変換を完結させる（item 再読を省く）。
            emitToNumFromBits(done);
        } else {
            // .i は boxed bits をそのまま結果へ（タグでも boxed のまま）。
            e().jmp(done);
        }
        e().bind(oob);
        if (numVariant) {
            // 範囲外は 0.0（to_num("") と同値）。
            e().xorpdZero(Xmm::xmm0);
            e().jmp(done);
        } else {
            e().movImm64(Reg::rax, static_cast<int64_t>(xyo::val::kEmptyStr));
            e().jmp(done);
        }
        e().bind(slow);
        {
            // helper 経路: idx を boxed double へ変換して xyo_list_item。
            loadIntNorm(op.operands[1], Reg::rcx);
            e().cvtsi2sd(Xmm::xmm0, Reg::rcx);
            e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
            if (numVariant) {
                // bits → to_num 意味論は helper 側（xyo_list_item は boxed
                // を返す）。.num はタグ検査せず double として読むので
                // LLVM と同じく xyo_to_num 相当の解釈が要る。
                // LLVM は slow の xyo_list_item 結果を xyo_to_num に通す。
                e().movRR(Reg::rdi, Reg::rax);
                callSym((void*)&xyo_to_num);
                // xmm0 = f64
            } else {
                // rax = boxed bits
            }
        }
        e().bind(done);
        if (numVariant)
            stD(op.result(0), Xmm::xmm0);
        else
            stI(op.result(0), Reg::rax);
        if (!cacheKey.empty()) {
            if (slotWritableValue(op.result(0))) {
                listReadCache[cacheKey] = op.result(0);
            } else {
                const int32_t tmp = allocSlot();
                if (numVariant)
                    e().movsdStore(Reg::rbp, tmp, Xmm::xmm0);
                else
                    e().movRM(Reg::rbp, tmp, Reg::rax);
                listReadSpill[cacheKey] = tmp;
            }
        }
        return;
    }
    if (n == "xyo.list.replace.i" && typedIdx && op.operands.size() >= 3) {
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        constexpr int32_t kNumOnlyOff =
            static_cast<int32_t>(offsetof(xyo::SList, numericOnly));
        // 値の bits は r9 に保持（スロット退避をやめた。helper 呼出しは
        // slow 経路でしか起きないので r9 は fast path 上で保存される）。
        uint32_t hdrVar = 0;
        const ListHdrSlots* hdr = listHdrFor(op.operands[0], &hdrVar);
        if (!loadBitsConstRaw(op.operands[2], Reg::r9)) {
            loadAsBits(op.operands[2]);
            e().movRR(Reg::r9, Reg::rax);
        }
        loadIntNorm(op.operands[1], Reg::rax);
        e().subImm(Reg::rax, 1);
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        const bool pinned = loopHeaderFor(op.operands[0]);
        if (pinned) {
            e().cmpRR(Reg::rax, loopLen);
            e().jcc(Cond::ae, slow);
            e().movRMIdx(loopItems, Reg::rax, 0, Reg::r9);
        } else {
            if (!hdr) {
                loadListData(op.operands[0], Reg::rsi);
                e().testRR(Reg::rsi, Reg::rsi);
                e().jcc(Cond::z, slow);
                nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
                e().testRR(Reg::rcx, Reg::rcx);
                e().jcc(Cond::nz, slow);
            }
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            // Index < 1 or > len: Scratch listReplace is a no-op for a numeric
            // index, so skip the helper call entirely (out-of-range writes are
            // common when a list is capped by --list-limit).
            e().jcc(Cond::ae, done);
            // fast store
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            e().movRMIdx(Reg::rcx, Reg::rax, 0, Reg::r9);
        }
        // numericOnly = numericOnly && (bits signed < kNumBitsLimit)。
        // 数値書き込みが hot なので、false にする cold ブロックへ分岐する。
        if (!boxedNumericBitsGuaranteed(op.operands[2])) {
            if (pinned) {
                loadListData(op.operands[0], Reg::rsi);
            } else if (hdr) {
                auto dit = listDataSlots.find(hdrVar);
                if (dit != listDataSlots.end())
                    e().movMR(Reg::rsi, Reg::rbp, dit->second);
            }
            if (op.operands[2].valid() && op.operands[2].op &&
                op.operands[2].op->name == "xyo.const") {
                // 数値でない定数（文字列/ブール）: numericOnly は必ず false。
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            } else {
                Emitter::Label clearNum = e().newLabel();
                e().movImm64(Reg::rdx, static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::r9, Reg::rdx);
                e().jcc(Cond::ge, clearNum);
                e().jmp(done);
                e().bind(clearNum);
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            }
        }
        e().jmp(done);
        e().bind(slow);
        {
            loadIntNorm(op.operands[1], Reg::rax);
            e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            e().movRR(Reg::rcx, Reg::r9);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_replace);
        }
        e().bind(done);
        return;
    }
    // ---- 書き込み系（返り値なし）----
    if (n == "xyo.list.add") {
        // lower_llvm.cpp の inline fast path 移植: list!=null &&
        // extra==null && len<cap && 上限内 → items[len] 直書き+len++。
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kCapOff =
            static_cast<int32_t>(offsetof(xyo::SList, cap));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        constexpr int32_t kNumOnlyOff =
            static_cast<int32_t>(offsetof(xyo::SList, numericOnly));
        // 書き込み値の bits は r9 に保持（スロット退避不要）。
        if (!loadBitsConstRaw(op.operands[1], Reg::r9)) {
            loadAsBits(op.operands[1]);
            e().movRR(Reg::r9, Reg::rax);
        }
        loadListData(op.operands[0], Reg::rsi);
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::nz, slow);
        // len < cap かつ（limit==0 または len < limit）。
        e().movMR32(Reg::rcx, Reg::rsi, kLenOff);   // rcx = len (zext)
        e().movMR32(Reg::rdx, Reg::rsi, kCapOff);   // rdx = cap
        e().cmpRR(Reg::rcx, Reg::rdx);
        e().jcc(Cond::ae, slow);
        {
            static const void* kLimitAddr = (const void*)&xyo::xyo_list_limit;
            if (aotMode()) {
                const uint32_t limSym = aotSymForAddr(kLimitAddr);
                if (limSym == UINT32_MAX) {
                    failOp(op, "aot: xyo_list_limit not registered");
                    return;
                }
                emitAotPtr(Reg::rax, limSym);
            } else {
                e().movImm64(Reg::rax, reinterpret_cast<int64_t>(kLimitAddr));
            }
            e().movMR32(Reg::rax, Reg::rax, 0);
            e().testRR(Reg::rax, Reg::rax);
            Emitter::Label noLimit = e().newLabel();
            e().jcc(Cond::e, noLimit);
            e().cmpRR(Reg::rcx, Reg::rax); // len < limit ?
            e().jcc(Cond::ae, slow);
            e().bind(noLimit);
        }
        // fast: items[len] = bits; len += 1; numericOnly &= isNum(bits)
        nloadPtr(e(), Reg::rdx, Reg::rsi, kItemsOff);   // rdx = items
        e().movRMIdx(Reg::rdx, Reg::rcx, 0, Reg::r9);
        e().addImm(Reg::rcx, 1);
        e().movRM32(Reg::rsi, kLenOff, Reg::rcx);
        // numericOnly &= (bits signed< kNumBitsLimit)
        if (!boxedNumericBitsGuaranteed(op.operands[1])) {
            if (op.operands[1].valid() && op.operands[1].op &&
                op.operands[1].op->name == "xyo.const") {
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            } else {
                Emitter::Label clearNum = e().newLabel();
                e().movImm64(Reg::rdx, static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::r9, Reg::rdx);
                e().jcc(Cond::ge, clearNum);
                e().jmp(done);
                e().bind(clearNum);
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            }
        }
        e().jmp(done);
        e().bind(slow);
        {
            e().movRR(Reg::rdx, Reg::r9);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_add);
        }
        e().bind(done);
        return;
    }
    if (n == "xyo.list.delete" && op.operands.size() >= 2) {
        // fast: list!=null && extra==null && 索引が素の double で
        // floor(index)==len（典型的な pop-back）なら len-- と
        // monitorDirty だけで完結。それ以外は helper（全意味論）。
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kMonitorDirtyOff =
            static_cast<int32_t>(offsetof(xyo::SList, monitorDirty));
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        loadListData(op.operands[0], Reg::rsi);
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::nz, slow);
        loadAsBits(op.operands[1]);
        emitIndexBitsToXmm(slow);
        e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::e, slow);
        e().cvtsi2sd(Xmm::xmm1, Reg::rcx);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::p, slow);
        e().jcc(Cond::ne, slow);
        e().subImm(Reg::rcx, 1);
        e().movRM32(Reg::rsi, kLenOff, Reg::rcx);
        e().movImm(Reg::rdx, 1);
        e().movRM8(Reg::rsi, kMonitorDirtyOff, Reg::rdx);
        e().jmp(done);
        e().bind(slow);
        {
            loadAsBits(op.operands[1]);
            e().movRR(Reg::rdx, Reg::rax);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_delete);
        }
        e().bind(done);
        return;
    }
    if (n == "xyo.list.delete") {
        callList((void*)&xyo_list_delete, 1);
        return;
    }
    if (n == "xyo.list.deleteall") {
        // Common case: flat storage (extra == nullptr) and no content-epoch
        // auditing. clear() then only sets len = 0 and monitorDirty = true.
        // Do it inline and keep the helper for adaptive/extra storage.
        static const bool noInline = [] {
            const char* v = std::getenv("XYO_NATIVE_NO_DELETEALL_INLINE");
            return v && v[0] == '1';
        }();
        if (!noInline && xyo_list_storage_mode != 7 &&
            !ir::listContentEpochEnabled()) {
            Emitter::Label slow = e().newLabel();
            Emitter::Label done = e().newLabel();
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, done);
            e().movMR(Reg::rcx, Reg::rsi,
                      static_cast<int32_t>(offsetof(SList, extra)));
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
            e().xorRR(Reg::rdx, Reg::rdx);
            e().movRM32(Reg::rsi,
                        static_cast<int32_t>(offsetof(SList, len)), Reg::rdx);
            e().movImm(Reg::rdx, 1);
            e().movRM8(Reg::rsi,
                       static_cast<int32_t>(offsetof(SList, monitorDirty)),
                       Reg::rdx);
            e().jmp(done);
            e().bind(slow);
            callList((void*)&xyo_list_deleteall, 0);
            e().bind(done);
        } else {
            callList((void*)&xyo_list_deleteall, 0);
        }
        return;
    }
    if (n == "xyo.list.insert") {
        auto it = insertEraseIndex.find(&op);
        if (it != insertEraseIndex.end())
            callList((void*)&xyo_list_insert_delete, 2, int32_t(it->second));
        else
            callList((void*)&xyo_list_insert, 2);
        return;
    }
    if (n == "xyo.list.replace" && op.operands.size() >= 3) {
        // lower_llvm.cpp の inline fast path 移植: trunc(idx)-1 が [0,len)
        // なら items[i] を直接書く。索引が xyo.const / xyo.box.f なら
        // タグ検査をコンパイル時に省く。タグ付き索引・範囲外・extra!=null
        // は helper へ（全意味論）。
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        constexpr int32_t kNumOnlyOff =
            static_cast<int32_t>(offsetof(xyo::SList, numericOnly));
        uint32_t hdrVar = 0;
        const ListHdrSlots* hdr = listHdrFor(op.operands[0], &hdrVar);
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        // item bits を r8 に退避（以降の index 変換で rax を使う）。
        if (!loadBitsConstRaw(op.operands[2], Reg::r8)) {
            loadAsBits(op.operands[2]);
            e().movRR(Reg::r8, Reg::rax);
        }
        const bool typedIdx = op.operands[1].type == mlir::Type::i32() ||
                              op.operands[1].type == mlir::Type::i64();
        const IntIndexExprPlan* ipPlan = nullptr;
        {
            auto pit = intIndexPlans.find(&op);
            if (pit != intIndexPlans.end()) ipPlan = &pit->second;
        }
        ListIndexPlan ip;
        if (typedIdx) {
            loadIntNorm(op.operands[1], Reg::rax);
            e().subImm(Reg::rax, 1);
        } else {
            ip = planListIndex(op.operands[1]);
            if (ipPlan) {
                emitIntIndexTree(*ipPlan);
                e().subImm(Reg::rax, 1);
            } else if (ip.kind == ListIndexPlan::Const) {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
            } else if (ip.kind == ListIndexPlan::BoxF) {
                ldD(*ip.f64v, Xmm::xmm0);
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            } else if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().subImm(Reg::rax, 1);
            } else {
                loadAsBits(op.operands[1]);
                emitIndexBitsToXmm(slow);
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            }
        }
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        const bool constIdx = ip.kind == ListIndexPlan::Const && !typedIdx;
        if (constIdx) {
            if (hdr)
                e().movMR32(Reg::rcx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
            if (ip.uoff <= 0x7fffffffULL) {
                e().cmpImm(Reg::rcx, static_cast<int32_t>(ip.uoff));
                // Numeric index out of range: listReplace does nothing.
                e().jcc(Cond::be, done);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ae, done);
            }
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            const uint64_t byteOff = ip.uoff * 8;
            if (byteOff <= 0x7fffffffULL) {
                e().movRM(Reg::rcx, static_cast<int32_t>(byteOff), Reg::r8);
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(ip.uoff));
                e().shlImm(Reg::rdx, 3);
                e().addRR(Reg::rcx, Reg::rdx);
                e().movRM(Reg::rcx, 0, Reg::r8);
            }
        } else {
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            // All index paths reaching here are numeric (tagged strings and
            // NaN went to slow above); out-of-range is a no-op.
            e().jcc(Cond::ae, done);
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            e().movRMIdx(Reg::rcx, Reg::rax, 0, Reg::r8);
        }
        if (!boxedNumericBitsGuaranteed(op.operands[2])) {
            if (hdr) {
                auto dit = listDataSlots.find(hdrVar);
                if (dit != listDataSlots.end())
                    e().movMR(Reg::rsi, Reg::rbp, dit->second);
            }
            if (op.operands[2].valid() && op.operands[2].op &&
                op.operands[2].op->name == "xyo.const") {
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            } else {
                Emitter::Label clearNum = e().newLabel();
                e().movImm64(Reg::rdx, static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::r8, Reg::rdx);
                e().jcc(Cond::ge, clearNum);
                e().jmp(done);
                e().bind(clearNum);
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            }
        }
        e().jmp(done);
        e().bind(slow);
        {
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else if (ipPlan) {
                emitIntIndexTree(*ipPlan);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else {
                loadAsBits(op.operands[1]);
                e().movRR(Reg::rdx, Reg::rax);
            }
            loadAsBits(op.operands[2]);
            e().movRR(Reg::rcx, Reg::rax);
            callSym((void*)&xyo_list_replace);
        }
        e().bind(done);
        return;
    }
    if (n == "xyo.list.replace" || n == "xyo.list.replace.i") {
        callList((void*)&xyo_list_replace, 2);
        return;
    }
    // ---- 読み出し系 ----
    if (n == "xyo.list.item" || n == "xyo.list.item.i") {
        // fast: list!=null && extra==null かつ索引が [1,len] なら
        // items[trunc(idx)-1] 直読み。索引が xyo.const ならタグ検査と
        // 変換をコンパイル時に畳み（LLVM indexF と同じ）、xyo.box.f なら
        // 数値影 f64 を直接使って箱化→タグ検査の往復を省く。
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        const ListHdrSlots* hdr = listHdrFor(op.operands[0]);
        const bool hasIdx = op.operands.size() > 1;
        const ListIndexPlan ip =
            hasIdx ? planListIndex(op.operands[1]) : ListIndexPlan{};
        const ModIndexPlan* modIdxPlan = nullptr;
        if (n == "xyo.list.item") {
            auto mipit = modIndexPlans.find(&op);
            if (mipit != modIndexPlans.end())
                modIdxPlan = &mipit->second;
        }
        const IntIndexExprPlan* ipPlan = nullptr;
        {
            auto pit = intIndexPlans.find(&op);
            if (pit != intIndexPlans.end()) ipPlan = &pit->second;
        }
        Emitter::Label slow = e().newLabel();
        Emitter::Label oob = e().newLabel();
        Emitter::Label done = e().newLabel();
        // 同一ブロック内の定数索引 list.item は CSE する（inline 展開
        // された rotr32 が同じ pow2 参照を 2 回読む等）。
        std::string cacheKey;
        if (!listReadCseOff() &&
            (n == "xyo.list.item" || n == "xyo.list.item.i") && hasIdx &&
            op.operands[0].valid() && op.operands[0].op &&
            op.operands[0].op->name == "xyo.list.ptr" &&
            op.resultTypes.size() == 1 &&
            (ip.kind == ListIndexPlan::Const ||
             !listReadIdxCseOff())) {
            const mlir::Op& lp = *op.operands[0].op;
            cacheKey = std::string(lp.attrStr("id"));
            cacheKey += '\x1f';
            cacheKey += std::string(lp.attrStr("name"));
            cacheKey += '\x1e';
            cacheKey += n;
            cacheKey += '\x1e';
            if (ip.kind == ListIndexPlan::Const) {
                cacheKey += 'c';
                cacheKey += std::to_string(ip.uoff);
            } else {
                cacheKey += 's';
                cacheKey += listIndexSsaKey(op.operands[1]);
            }
            auto cit = listReadCache.find(cacheKey);
            if (cit != listReadCache.end()) {
                ldI(cit->second, Reg::rax);
                storeResult(op.result(0));
                return;
            }
            auto sit = listReadSpill.find(cacheKey);
            if (sit != listReadSpill.end()) {
                e().movMR(Reg::rax, Reg::rbp, sit->second);
                storeResult(op.result(0));
                return;
            }
        }
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        // hdr ありの場合 ok=0 は lenSlot=0 なので、下の bounds 検査が
        // 必ず slow へ落ちる（header ok の per-read 検査を省略）。
        if (ip.kind == ListIndexPlan::Const) {
            if (hdr)
                e().movMR32(Reg::rcx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
            if (ip.uoff <= 0x7fffffffULL) {
                e().cmpImm(Reg::rcx, static_cast<int32_t>(ip.uoff));
                e().jcc(Cond::be, oob);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ae, oob);
            }
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            const uint64_t byteOff = ip.uoff * 8;
            if (byteOff <= 0x7fffffffULL) {
                e().movMR(Reg::rax, Reg::rcx,
                          static_cast<int32_t>(byteOff));
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(ip.uoff));
                e().shlImm(Reg::rdx, 3);
                e().addRR(Reg::rcx, Reg::rdx);
                e().movMR(Reg::rax, Reg::rcx, 0);
            }
        } else {
            Emitter::Label idxReady = e().newLabel();
            if (modIdxPlan) {
                const ModFloorDivMatch& m = modIdxPlan->m;
                const bool xIsElidedGetvar =
                    m.x.valid() && m.x.op &&
                    m.x.op->name == "xyo.getvar" &&
                    elidedOps.count(m.x.op) != 0;
                Emitter::Label fallback = e().newLabel();
                loadFusedModX(m, xIsElidedGetvar);
                e().movRR(Reg::rdx, Reg::rax);
                e().shrImm(Reg::rdx, 52);
                e().andImm(Reg::rdx, 0x7ff);
                e().cmpImm(Reg::rdx, 0x433);
                e().jcc(Cond::ae, fallback);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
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
                if (modIdxPlan->offset != 0) {
                    const int64_t off = modIdxPlan->offset;
                    if (off >= -2147483648LL && off <= 2147483647LL)
                        e().addImm(Reg::rax, static_cast<int32_t>(off));
                    else {
                        e().movImm64(Reg::rcx, off);
                        e().addRR(Reg::rax, Reg::rcx);
                    }
                }
                e().subImm(Reg::rax, 1);
                e().jmp(idxReady);
                e().bind(fallback);
                if (xIsElidedGetvar) {
                    const uint32_t vidx = slotFor(
                        std::string(m.x.op->attrStr("id")),
                        std::string(m.x.op->attrStr("name")), false);
                    loadVarPtr(vidx, Reg::r8);
                    e().movMR(Reg::rax, Reg::r8,
                              static_cast<int32_t>(
                                  offsetof(Variable, value)));
                } else {
                    ldBitsConst(m.x, Reg::rax);
                }
                e().movRR(Reg::rdi, Reg::rax);
                uint64_t kbits = 0;
                std::memcpy(&kbits, &m.kd, 8);
                e().movImm64(Reg::rsi, static_cast<int64_t>(kbits));
                callSym((void*)&xyo_div);
                e().movRR(Reg::rdi, Reg::rax);
                callSym((void*)&xyo_to_num);
                e().roundsd(Xmm::xmm0, Xmm::xmm0, 1);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
                e().movRR(Reg::rdi, Reg::rax);
                ldBitsConst(modIdxPlan->modOp->operands[1], Reg::rsi);
                callSym((void*)&xyo_mod);
                if (modIdxPlan->offset != 0) {
                    e().movRR(Reg::rdi, Reg::rax);
                    const double cd =
                        static_cast<double>(modIdxPlan->offset);
                    uint64_t cbits = 0;
                    std::memcpy(&cbits, &cd, 8);
                    e().movImm64(Reg::rsi,
                                 static_cast<int64_t>(cbits));
                    callSym((void*)&xyo_add);
                }
                const int32_t tIdx = allocSlot();
                e().movRM(Reg::rbp, tIdx, Reg::rax);
                e().movRR(Reg::rdi, Reg::rbx);
                loadListPtr(op.operands[0], Reg::rsi);
                e().movMR(Reg::rdx, Reg::rbp, tIdx);
                callSym((void*)&xyo_list_item);
                e().jmp(done);
            } else {
                if (ipPlan) {
                    emitIntIndexTree(*ipPlan);
                    e().subImm(Reg::rax, 1);
                } else if (ip.kind == ListIndexPlan::BoxF) {
                    ldD(*ip.f64v, Xmm::xmm0);
                } else if (ip.kind == ListIndexPlan::FromInt) {
                    loadIntNorm(*ip.intv, Reg::rax);
                    e().subImm(Reg::rax, 1);
                } else if (hasIdx) {
                    loadAsBits(op.operands[1]);
                    if (!strongNonNanProof(op.operands[1])) {
                        emitIndexBitsToXmm(slow);
                    } else {
                        e().movqToXmm(Xmm::xmm0, Reg::rax);
                    }
                } else {
                    e().movImm64(Reg::rax,
                                 static_cast<int64_t>(val::kNan));
                    e().movImm64(Reg::rcx,
                                 static_cast<int64_t>(kNumBitsLimit));
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                }
                if (ip.kind != ListIndexPlan::FromInt && !ipPlan) {
                    e().cvttsd2si(Reg::rax, Xmm::xmm0);
                    e().subImm(Reg::rax, 1);
                }
            }
            e().bind(idxReady);
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            e().jcc(Cond::ae, oob);
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            e().movMRIdx(Reg::rax, Reg::rcx, Reg::rax, 0);
        }
        e().jmp(done);
        e().bind(oob);
        e().movImm64(Reg::rax, static_cast<int64_t>(xyo::val::kEmptyStr));
        e().jmp(done);
        e().bind(slow);
        {
            if (ip.kind == ListIndexPlan::FromInt) {
                // from_int は elide されているので i32 から索引 bits を作る。
                loadIntNorm(*ip.intv, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else if (hasIdx) {
                if (ipPlan) {
                    emitIntIndexTree(*ipPlan);
                    e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                    boxXmm0ToRax();
                } else if (ip.kind == ListIndexPlan::BoxF) {
                    // box.f は fast path 用に elide 済み。helper へは
                    // 元の f64 から boxed bits を再構成して渡す。
                    ldD(*ip.f64v, Xmm::xmm0);
                    boxXmm0ToRax();
                } else {
                    loadAsBits(op.operands[1]);
                }
                e().movRR(Reg::rdx, Reg::rax);
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(val::kNan));
            }
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
        }
        e().bind(done);
        stI(op.result(0), Reg::rax);
        if (!cacheKey.empty()) {
            if (slotWritableValue(op.result(0))) {
                listReadCache[cacheKey] = op.result(0);
            } else {
                const int32_t tmp = allocSlot();
                e().movRM(Reg::rbp, tmp, Reg::rax);
                listReadSpill[cacheKey] = tmp;
            }
        }
        return;
    }
    if (n == "xyo.list.itemnum") {
        callList((void*)&xyo_list_itemnum, 1);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.length") {
        // fast: list!=null なら len を u32→u64→double bitcast（NaN 不可能）。
        // helper は boxed 数値を返すので意味論は同一。
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        loadListData(op.operands[0], Reg::rsi);
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        e().movMR32(Reg::rax, Reg::rsi, kLenOff);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().jmp(done);
        e().bind(slow);
        e().movRR(Reg::rdi, Reg::rbx);
        loadListPtr(op.operands[0], Reg::rsi);
        callSym((void*)&xyo_list_length);
        e().bind(done);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.contains") {
        callList((void*)&xyo_list_contains, 1);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.contents") {
        callList((void*)&xyo_list_contents, 0);
        stI(op.result(0), Reg::rax);
        return;
    }
    // ---- 数値読み（to_num 融合済み）: helper → to_num で f64 ----
    if (n == "xyo.list.item.num" || n == "xyo.list.item.num.i") {
        // fast: list!=null && extra==null かつ索引が [1,len] なら
        // items[trunc(idx)-1] 直読み → 結果が plain なら bitcast。
        // 索引が xyo.const / xyo.box.f ならタグ検査をコンパイル時に省く。
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        const ListHdrSlots* hdr = listHdrFor(op.operands[0]);
        const bool hasIdx = op.operands.size() > 1;
        const ListIndexPlan ip =
            hasIdx ? planListIndex(op.operands[1]) : ListIndexPlan{};
        const IntIndexExprPlan* ipPlan = nullptr;
        {
            auto pit = intIndexPlans.find(&op);
            if (pit != intIndexPlans.end()) ipPlan = &pit->second;
        }
        Emitter::Label slow = e().newLabel();
        Emitter::Label oob = e().newLabel();
        Emitter::Label done = e().newLabel();
        std::string cacheKey;
        if (!listReadCseOff() &&
            (n == "xyo.list.item.num" || n == "xyo.list.item.num.i") &&
            hasIdx && op.operands[0].valid() && op.operands[0].op &&
            op.operands[0].op->name == "xyo.list.ptr" &&
            op.resultTypes.size() == 1 &&
            (ip.kind == ListIndexPlan::Const ||
             !listReadIdxCseOff())) {
            const mlir::Op& lp = *op.operands[0].op;
            cacheKey = std::string(lp.attrStr("id"));
            cacheKey += '\x1f';
            cacheKey += std::string(lp.attrStr("name"));
            cacheKey += '\x1e';
            cacheKey += n;
            cacheKey += '\x1e';
            if (ip.kind == ListIndexPlan::Const) {
                cacheKey += 'c';
                cacheKey += std::to_string(ip.uoff);
            } else {
                cacheKey += 's';
                cacheKey += listIndexSsaKey(op.operands[1]);
            }
            auto cit = listReadCache.find(cacheKey);
            if (cit != listReadCache.end()) {
                ldD(cit->second, Xmm::xmm0);
                storeResult(op.result(0));
                return;
            }
            auto sit = listReadSpill.find(cacheKey);
            if (sit != listReadSpill.end()) {
                e().movsdLoad(Xmm::xmm0, Reg::rbp, sit->second);
                storeResult(op.result(0));
                return;
            }
        }
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            nloadPtr(e(), Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        // hdr ありの場合 ok=0 は lenSlot=0 なので bounds 失敗 → slow。
        if (ip.kind == ListIndexPlan::Const) {
            if (hdr)
                e().movMR32(Reg::rcx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
            if (ip.uoff <= 0x7fffffffULL) {
                e().cmpImm(Reg::rcx, static_cast<int32_t>(ip.uoff));
                e().jcc(Cond::be, oob);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ae, oob);
            }
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            const uint64_t byteOff = ip.uoff * 8;
            if (byteOff <= 0x7fffffffULL) {
                e().movMR(Reg::rax, Reg::rcx,
                          static_cast<int32_t>(byteOff));
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(ip.uoff));
                e().shlImm(Reg::rdx, 3);
                e().addRR(Reg::rcx, Reg::rdx);
                e().movMR(Reg::rax, Reg::rcx, 0);
            }
        } else {
            if (ipPlan) {
                emitIntIndexTree(*ipPlan);
                e().subImm(Reg::rax, 1);
            } else if (ip.kind == ListIndexPlan::BoxF) {
                ldD(*ip.f64v, Xmm::xmm0);
            } else if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().subImm(Reg::rax, 1);
            } else if (hasIdx) {
                loadAsBits(op.operands[1]);
                if (!strongNonNanProof(op.operands[1])) {
                    emitIndexBitsToXmm(slow);
                } else {
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                }
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(val::kNan));
                e().movImm64(Reg::rcx,
                             static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ge, slow);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            }
            if (ip.kind != ListIndexPlan::FromInt && !ipPlan) {
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            }
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            e().jcc(Cond::ae, oob);
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                nloadPtr(e(), Reg::rcx, Reg::rsi, kItemsOff);
            e().movMRIdx(Reg::rax, Reg::rcx, Reg::rax, 0);
        }
        // 結果 bits を toNumber 意味論で xmm0 へ（数値文字列は
        // numCache 直読み、未キャッシュは xyo_to_num へ）。
        emitToNumFromBits(done);
        e().bind(oob);
        e().xorpdZero(Xmm::xmm0);
        e().jmp(done);
        e().bind(slow);
        {
            if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else if (hasIdx) {
                if (ipPlan) {
                    emitIntIndexTree(*ipPlan);
                    e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                    boxXmm0ToRax();
                } else if (ip.kind == ListIndexPlan::BoxF) {
                    // box.f は fast path 用に elide 済み。helper へは
                    // 元の f64 から boxed bits を再構成して渡す。
                    ldD(*ip.f64v, Xmm::xmm0);
                    boxXmm0ToRax();
                } else {
                    loadAsBits(op.operands[1]);
                }
                e().movRR(Reg::rdx, Reg::rax);
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(val::kNan));
            }
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
            e().movRR(Reg::rdi, Reg::rax);
            callSym((void*)&xyo_to_num);
        }
        e().bind(done);
        stD(op.result(0), Xmm::xmm0);
        if (!cacheKey.empty()) {
            if (slotWritableValue(op.result(0))) {
                listReadCache[cacheKey] = op.result(0);
            } else {
                const int32_t tmp = allocSlot();
                e().movsdStore(Reg::rbp, tmp, Xmm::xmm0);
                listReadSpill[cacheKey] = tmp;
            }
        }
        return;
    }
    failOp(op, "unsupported list op");
}


// ---------------- ループ不変リスト検索の巻き上げ ----------------
namespace {
struct ListHoistEntry {
    Lowerer* owner = nullptr;
    mlir::Op* op = nullptr;
};

std::vector<ListHoistEntry>& listHoistStack() {
    static thread_local std::vector<ListHoistEntry> stack;
    return stack;
}

bool listHoistUnsafeOp(const std::string& n) {
    static const std::unordered_set<std::string> kUnsafe = {
        // リストの内容・構造を変更し得る op。
        "xyo.list.add", "xyo.list.replace", "xyo.list.replace.i",
        "xyo.list.insert", "xyo.list.delete", "xyo.list.deleteall",
        "xyo.list.fill",
        // 任意のリスト変更・yield を伴い得る境界。
        "xyo.call", "xyo.compat.call", "xyo.compat.get", "xyo.direct",
        "xyo.direct.get", "xyo.wait", "xyo.wait_until", "xyo.bcastwait",
        "xyo.stop", "xyo.empty_repeat", "xyo.parfor.try", "xyo.matpow.try",
    };
    return kUnsafe.count(n) != 0;
}
}  // namespace

void collectListHoistOps(Lowerer& l, const std::vector<mlir::Block*>& roots,
                         std::vector<mlir::Op*>* out) {
    out->clear();
    // 1. ループ本体（nested region 含む）全体に unsafe op が無いか検査。
    std::vector<mlir::Op*> all;
    std::function<void(mlir::Block&)> walkAll = [&](mlir::Block& b) {
        for (mlir::Op* op : b.ops) {
            all.push_back(op);
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walkAll(*rb);
        }
    };
    for (mlir::Block* b : roots)
        if (b) walkAll(*b);
    for (mlir::Op* op : all)
        if (listHoistUnsafeOp(op->name)) return;

    // 2. nested loop を含む領域全体から候補を集める。外側ループにも
    //    リスト変更が無ければ、内側ループ内の不変検索も外側の前置まで
    //    巻き上げられる（list_search の contains のように）。
    std::unordered_set<const mlir::Op*> inLoop(all.begin(), all.end());
    std::unordered_set<const mlir::Op*> seen;
    for (mlir::Op* op : all) {
        const mlir::OpName& n = op->name;
        if (n != "xyo.list.contains" && n != "xyo.list.itemnum") continue;
        if (op->operands.size() < 2 || op->resultTypes.empty()) continue;
        if (l.loopHoistedOps.count(op) || l.hoistedOps.count(op) ||
            l.elidedOps.count(op) || l.chunkSkipOps.count(op))
            continue;
        const mlir::Value& ptr = op->operands[0];
        if (!ptr.valid() || !ptr.op || ptr.op->name != "xyo.list.ptr")
            continue;
        // 前置で helper を呼ぶとき Variable* を直接引ける list.ptr のみ。
        // 非直結（別 consumer がいる）はリスト SSA スロットが未初期化に
        // なり得るので対象外。
        if (!l.directListPtr.count(ptr.op)) continue;
        const mlir::Value& needle = op->operands[1];
        if (!needle.valid() || !needle.op) continue;
        const mlir::OpName& nn = needle.op->name;
        if (inLoop.count(needle.op) && nn != "xyo.const" &&
            nn != "xyo.const.f64" && nn != "xyo.const.i")
            continue;
        if (!seen.insert(op).second) continue;
        out->push_back(op);
    }
}

void eraseLoopHoistedAllocs(Lowerer& l,
                            const std::vector<mlir::Block*>& blocks) {
    std::function<void(mlir::Block&)> walk = [&](mlir::Block& blk) {
        for (mlir::Op* op : blk.ops) {
            if (l.loopHoistedOps.count(op)) {
                for (uint32_t ri = 0; ri < op->resultTypes.size(); ++ri) {
                    const mlir::Value hv = op->result(ri);
                    if (!hv.valid()) continue;
                    const Key hk = keyOf(hv);
                    l.xmmAlloc.erase(hk);
                    l.gprAlloc.erase(hk);
                    l.lsaGpr.erase(hk);
                    l.lsaXmm.erase(hk);
                }
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walk(*rb);
        }
    };
    for (mlir::Block* blk : blocks)
        if (blk) walk(*blk);
}

void pushListHoistOps(Lowerer& l, const std::vector<mlir::Op*>& ops) {
    auto& stack = listHoistStack();
    for (mlir::Op* op : ops)
        stack.push_back(ListHoistEntry{&l, op});
}

void popListHoistOps(Lowerer& l, size_t count) {
    auto& stack = listHoistStack();
    while (count-- > 0 && !stack.empty()) {
        if (stack.back().owner != &l) break;
        stack.pop_back();
    }
}

void recomputeListHoistOps(Lowerer& l) {
    auto& stack = listHoistStack();
    for (const ListHoistEntry& ent : stack) {
        if (ent.owner != &l || !ent.op) continue;
        mlir::Op& op = *ent.op;
        const mlir::OpName& n = op.name;
        if (n != "xyo.list.contains" && n != "xyo.list.itemnum") continue;
        if (op.operands.size() < 2 || op.resultTypes.empty()) continue;
        const mlir::Value& item = op.operands[1];
        const int32_t tmp = l.allocSlot();
        if (item.type == mlir::Type::i32() || item.type == mlir::Type::i64()) {
            l.loadIntNorm(item, Reg::rax);
            l.e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            l.e().movqFromXmm(Reg::rax, Xmm::xmm0);
        } else {
            l.loadAsBits(item);
        }
        l.e().movRM(Reg::rbp, tmp, Reg::rax);
        l.e().movRR(Reg::rdi, Reg::rbx);
        l.loadListPtr(op.operands[0], Reg::rsi);
        l.e().movMR(Reg::rdx, Reg::rbp, tmp);
        l.callSym(n == "xyo.list.contains" ? (void*)&xyo_list_contains
                                           : (void*)&xyo_list_itemnum);
        l.stI(op.result(0), Reg::rax);
    }
}

} // namespace xyo::native
