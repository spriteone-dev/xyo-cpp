// xyo-cpp: native lowering — ループメタ最適化（pin/xmm/gpr/LSA 割付解析）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include <cstdlib>
#include "lower_native_internal.hpp"

namespace xyo::native {

// ループ phi の pin 優先度: i32（ループカウンタ/索引）> value（boxed
// bits、参照は全て ldI）> f64（GPR でビット保持のみ、演算ごとに movq
// 転送が要るので優先度は低い）。
int pinPriority(mlir::Type t) {
    if (t == mlir::Type::i32() || t == mlir::Type::i64()) return 0;
    if (t == mlir::Type::boolean()) return 1;
    if (t == mlir::Type::value()) return 1;
    return 2; // f64 / ptr / その他
}

// ブロック内に（region を再帰的に見て）ループ系 op があるか。
// pin は限られたレジスタを最内ループに集中させたいので、入れ子の
// ループを含む外側ループは pin しない。
bool regionHasLoop(mlir::Block* blk, int depth) {
    if (!blk || depth > 16) return false;
    for (mlir::Op* op : blk->ops) {
        if (op->name == "xyo.while" || op->name == "xyo.repeat" ||
            op->name == "xyo.forever" || op->name == "xyo.for_each")
            return true;
        for (auto& r : op->regions)
            if (r && r->entry() && regionHasLoop(r->entry(), depth + 1))
                return true;
    }
    return false;
}

// ---- f64 ループローカル値の xmm 静的割付（線形スキャンの限定版） ----
// 対象: 最内ループの本体/条件ブロックのトップレベルで定義され、使用が
// そのループ内部に閉じる !xyo.f64 値 + ループ運搬 phi。値は write-through
// でメモリにも書くので、ここで割り付ける xmm は「常に正しい読みコピー」。
// 使用数（ループ内 / ループ外）を関数全体から数える。
static void countUsesIn(mlir::Block& blk, KeyMap<int>& counts,
                        int depth, const Shared* sh = nullptr,
                        int inlineDepth = 0) {
    if (depth > 32) return;
    for (mlir::Op* op : blk.ops) {
        for (const mlir::Value& v : op->operands) {
            if (!v.valid()) continue;
            counts[keyOf(v)]++;
        }
        for (auto& r : op->regions)
            if (r)
                for (auto& b : r->blocks)
                    countUsesIn(*b, counts, depth + 1, sh,
                                inlineDepth);
        // emit でインライン展開される call は、callee 本体の使用も
        // この位置にあるものとして数える。
        // emit 側と一致しないと「ループ内完結」の判定が歪む。
        if (callWillInline(*op, sh, inlineDepth) && sh->mod) {
            mlir::Module::Function* cf =
                sh->mod->function(std::string(op->attrStr("callee")));
            if (cf && cf->body)
                countUsesIn(*cf->body, counts, depth + 1, sh,
                            inlineDepth + 1);
        }
    }
}

void Lowerer::AllocUses::prepare(mlir::Module::Function& f, mlir::Op& op,
                                 const Shared* sh) {
    if (fn != &f) {
        fn = &f;
        loop = nullptr;
        all.clear();
        countUsesIn(*f.body, all, 0, sh);
    }
    if (loop == &op) return;
    loop = &op;
    local.clear();
    for (auto& r : op.regions)
        if (r)
            for (auto& b : r->blocks) countUsesIn(*b, local, 0, sh);
}

// ループ本体のトップレベルに「hot パスで helper/proc call を emit する
// op」があるか。xmm 割付は call ごとに全数 reload が要るので、hot な
// call があるループでは reload が本体コストを上回り逆効果になる。
// （boxed 演算・比較・リスト fast path の slow 側 call は cold ラベルの
// 中にあるので hot パスを汚さない — ここでは数えない。）
static bool opHasHotCall(const mlir::Op& op) {
    const mlir::OpName& n = op.name;
    // xyo.loop_yield / xyo.warp_yield は hot パスではカウンタ検査だけ
    // （call は 1/64 または譲るときだけの cold パスに出る）なので、
    // boxed 演算の slow 側 call と同じく hot 扱いしない。
    return n == "xyo.call" || n == "xyo.compat.call" ||
           n == "xyo.compat.get" ||
           n == "xyo.wait" ||
           n == "xyo.bcastwait" || n == "xyo.empty_repeat" ||
           // xyo.days2000 は共有サンプル時 1 ロードだが、実測では days2000 を
           // hot call 扱いから外して xa（xmm 割付）を有効にすると repeat が
           // 7.4B → 8.9B と悪化した（write-through の store/reload 増が
           // 上回る）。A/B 済みのため hot call のまま残す。
           n == "xyo.days2000" || n == "xyo.days2000.f64" ||
           n == "xyo.timer" ||
           n == "xyo.join" || n == "xyo.letterof" || n == "xyo.strlen" ||
           n == "xyo.strcontains" || n == "xyo.truthy" ||
           n == "xyo.round" || n == "xyo.list.itemnum" ||
           n == "xyo.list.contains" || n == "xyo.list.contents" ||
           n == "xyo.list.deleteall" || n == "xyo.list.insert" ||
           // list.length / list.delete は inline fast path を持ち、helper
           // 呼出しは cold 分岐（list null / 非末尾 delete）だけなので
           // hot call に数えない。
           n == "xyo.int_exact_ok" || n == "xyo.direct" ||
           n == "xyo.direct.get" || n == "xyo.mathop" ||
           // 型付き mathop.f でも transcendental (sin/cos/ln/exp 系) は
           // 無条件に helper を呼ぶ。abs/floor/ceil/sqrt は SSE inline
           // なので hot call に数えない。
           (n == "xyo.mathop.f" && op.attrInt("op") >= 4) ||
           n == "xyo.parfor.try" || n == "xyo.matpow.try";
}
// ブロック列（inline 展開を透過して）hot call を含むか。適格 call は
// 本物の call を生まないので本体へ潜り、非適格の call は hot と数える。
static bool blockHasHotCall(mlir::Block& blk, const Shared* sh,
                            int inlineDepth) {
    for (mlir::Op* op : blk.ops) {
        if (op->name == "xyo.call" &&
            callWillInline(*op, sh, inlineDepth) && sh && sh->mod) {
            mlir::Module::Function* cf =
                sh->mod->function(std::string(op->attrStr("callee")));
            if (cf && cf->body &&
                blockHasHotCall(*cf->body, sh, inlineDepth + 1))
                return true;
            continue;
        }
        if (opHasHotCall(*op)) return true;
    }
    return false;
}
static bool loopHasHotCall(mlir::Op& loopOp, const Shared* sh = nullptr) {
    for (auto& r : loopOp.regions)
        if (r)
            for (auto& b : r->blocks)
                if (blockHasHotCall(*b, sh, 0)) return true;
    return false;
}
bool xyoLoopHasHotCall(mlir::Op& loopOp, const Shared* sh) {
    return loopHasHotCall(loopOp, sh);
}

int loopHotUseCount(mlir::Op& loopOp, const mlir::Value& v,
                    const Shared* sh) {
    if (!v.valid()) return 0;
    const Key k = keyOf(v);
    int count = 0;
    std::function<void(mlir::Block&, int)> walk = [&](mlir::Block& b,
                                                      int depth) {
        if (depth > 32) return;
        for (mlir::Op* op : b.ops) {
            // pass-through だけの phi を pin しても実計算の load は
            // 減らず、スロット共有が外れてコピーが増え得る。一方で
            // 完全に未使用の phi はレジスタの無駄なので pin を避ける。
            // ここでは全 operand（warp_yield/yield/condition を含む）を
            // 数え、0 回のときだけ「死んだ phi」と判定する。
            for (const mlir::Value& ov : op->operands) {
                if (!ov.valid()) continue;
                const Key ok = keyOf(ov);
                if (ok.owner == k.owner && ok.index == k.index &&
                    ok.blockArg == k.blockArg)
                    ++count;
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walk(*rb, depth + 1);
            if (op->name == "xyo.call" && sh && sh->mod &&
                callWillInline(*op, sh, 0)) {
                const std::string callee(op->attrStr("callee"));
                mlir::Module::Function* cf = sh->mod->function(callee);
                // インライン本体の xyo.arg は実引数を読む。call の
                // operand 自体は上で数えているので、本体での phi の
                // 直接使用は無い（actuals 経由）。ここでは入れない。
                (void)cf;
            }
        }
    };
    for (auto& r : loopOp.regions)
        if (r)
            for (auto& b : r->blocks) walk(*b, 0);
    return count;
}

// ループ op（xyo.repeat/while/forever）の xmm 割付を計算する。
// defs は「ループ内トップレベルで定義される SSA 値」、phis は block
// argument。最大 12 個（xmm4-xmm15）を使用数の多い順に割り当てる。
static bool xmmAllocOff() {
    static const bool off = [] {
        const char* v = std::getenv("XYO_NATIVE_NOXMM");
        return v && v[0] == '1';
    }();
    return off;
}
static bool gprAllocOff() {
    static const bool off = [] {
        const char* v = std::getenv("XYO_NATIVE_NOGPR");
        return v && v[0] == '1';
    }();
    return off;
}

void computeXmmAlloc(mlir::Module::Function* mf, mlir::Op& loopOp,
                            const std::vector<mlir::Value>& phis,
                            const std::vector<mlir::Value>& defs,
                            std::map<Key, Xmm>* out,
                            const Shared* sh,
                            const Lowerer* lowerer) {
    if (!mf || !mf->body) return;
    if (xmmAllocOff()) return;
    const bool xaDbg = std::getenv("XYO_NATIVE_XADEBUG") != nullptr;
    if (loopHasHotCall(loopOp, sh)) {
        if (xaDbg)
            std::fprintf(stderr, "[xa] %s: hotcall skip\n", mf->name.c_str());
        return;
    }
    Lowerer::AllocUses fallback;
    auto& uses = lowerer ? lowerer->allocUses : fallback;
    uses.prepare(*mf, loopOp, sh);
    // ループ op 自身の operands は入口（外側）の使用。countUsesIn の
    // 全体走査では operands が allU 側に入っているので正しく外側。
    std::vector<std::pair<Key, int>> cands;
    auto consider = [&](const mlir::Value& v, bool isPhi) {
        if (!v.valid() || v.type != mlir::Type::f64()) return;
        Key k = keyOf(v);
        const auto lit = uses.local.find(k);
        const int inside = lit == uses.local.end() ? 0 : lit->second;
        const auto ait = uses.all.find(k);
        const int total = ait == uses.all.end() ? 0 : ait->second;
        const int outside = total - inside;
        if (outside != 0) return;
        // write-through xmm は def 側の reg-reg copy が確実に増える一方、
        // use 側も多くは xmm0/xmm1 への copy が要るため、メモリロードとの
        // 差は小さい。2〜3 回程度の使用では store forwarding 済みのメモリ
        // 経由より逆に遅いため、十分に読まれる値だけを候補にする。
        if (inside < 4) return;
        cands.push_back({k, inside});
    };
    for (const mlir::Value& v : phis) consider(v, true);
    for (const mlir::Value& v : defs) consider(v, false);
    std::stable_sort(cands.begin(), cands.end(),
                     [](const std::pair<Key, int>& a,
                        const std::pair<Key, int>& b) {
                         return a.second > b.second;
                     });
    static const Xmm kPool[12] = {
        Xmm::xmm4, Xmm::xmm5, Xmm::xmm6, Xmm::xmm7, Xmm::xmm8, Xmm::xmm9,
        Xmm::xmm10, Xmm::xmm11, Xmm::xmm12, Xmm::xmm13, Xmm::xmm14,
        Xmm::xmm15};
    size_t n = cands.size() < 12 ? cands.size() : 12;
    for (size_t i = 0; i < n; ++i) {
        if (out->count(cands[i].first)) continue;
        // LSA（reg 常駐）に既に割り付いたキー/レジスタは使わない。
        if (lowerer && lowerer->lsaXmm.count(cands[i].first)) continue;
        if (lowerer && lowerer->lsaGpr.count(cands[i].first)) continue;
        bool regTaken = false;
        if (lowerer)
            for (const auto& lk : lowerer->lsaXmm)
                if (lk.second == kPool[i]) regTaken = true;
        if (regTaken) continue;
        (*out)[cands[i].first] = kPool[i];
    }
    if (xaDbg) {
        std::fprintf(stderr, "[xa] %s: alloc %zu of %zu cands\n",
                     mf->name.c_str(), n, cands.size());
        for (size_t i = 0; i < cands.size(); ++i) {
            Key k = cands[i].first;
            std::fprintf(stderr, "[xa]   cand uses=%d %s\n", cands[i].second,
                         k.blockArg ? "phi" : "def");
        }
    }
}

// ブロックのトップレベル op の f64 結果を defs へ集める。
void collectTopLevelDefs(mlir::Block& blk,
                                std::vector<mlir::Value>* defs,
                                const Shared* sh,
                                int inlineDepth) {
    for (mlir::Op* op : blk.ops) {
        if (op->name == "xyo.yield" || op->name == "xyo.condition") continue;
        for (uint32_t i = 0; i < op->resultTypes.size(); ++i) {
            const mlir::Value v = op->result(i);
            if (v.valid() && v.type == mlir::Type::f64()) defs->push_back(v);
        }
        // インライン展開される call の結果は使われない（call の result
        // 自体が消費者のまま残る）が、本体で定義される f64 値は hot
        // パスに出るので割付対象に入れる。
        if (callWillInline(*op, sh, inlineDepth) && sh && sh->mod) {
            mlir::Module::Function* cf =
                sh->mod->function(std::string(op->attrStr("callee")));
            if (cf && cf->body)
                collectTopLevelDefs(*cf->body, defs, sh, inlineDepth + 1);
        }
    }
}

// ブロックのトップレベル op の整数/bool/value 結果（phi は含まない
// — phi は既存の pin 機構が r12-r14 を使う。pin と異なり割付対象は
// ループ内で再定義されない SSA 値だけなので、edge copy 後の復元も
// call 後の復元も要らない）。
void collectTopLevelDefsI(mlir::Block& blk,
                                 std::vector<mlir::Value>* defs,
                                 const Shared* sh,
                                 int inlineDepth) {
    for (mlir::Op* op : blk.ops) {
        if (op->name == "xyo.yield" || op->name == "xyo.condition") continue;
        for (uint32_t i = 0; i < op->resultTypes.size(); ++i) {
            const mlir::Value v = op->result(i);
            if (!v.valid()) continue;
            if (v.type == mlir::Type::i32() || v.type == mlir::Type::i64() ||
                v.type == mlir::Type::boolean() || v.type == mlir::Type::value())
                defs->push_back(v);
        }
        if (callWillInline(*op, sh, inlineDepth) && sh && sh->mod) {
            mlir::Module::Function* cf =
                sh->mod->function(std::string(op->attrStr("callee")));
            if (cf && cf->body)
                collectTopLevelDefsI(*cf->body, defs, sh, inlineDepth + 1);
        }
    }
}

// GPR 版の割付計算。callee-saved r12-r14 のうち pin で使われていない
// ものだけ使う。使用数の多い順。
void computeGprAlloc(mlir::Module::Function* mf, mlir::Op& loopOp,
                            const std::vector<mlir::Value>& defs,
                            const Lowerer& lowerer,
                            std::map<Key, Reg>* out,
                            const Shared* sh) {
    if (!mf || !mf->body) return;
    if (gprAllocOff()) return;
    auto& uses = lowerer.allocUses;
    uses.prepare(*mf, loopOp, sh);
    std::vector<std::pair<Key, int>> cands;
    for (const mlir::Value& v : defs) {
        if (!v.valid()) continue;
        Key k = keyOf(v);
        const auto lit = uses.local.find(k);
        const int inside = lit == uses.local.end() ? 0 : lit->second;
        const auto ait = uses.all.find(k);
        const int total = ait == uses.all.end() ? 0 : ait->second;
        if (total - inside != 0) continue;
        if (inside < 1) continue;
        cands.push_back({k, inside});
    }
    std::stable_sort(cands.begin(), cands.end(),
                     [](const std::pair<Key, int>& a,
                        const std::pair<Key, int>& b) {
                         return a.second > b.second;
                     });
    static const Reg kPool[3] = {Reg::r12, Reg::r13, Reg::r14};
    size_t used = 0;
    for (size_t pi = 0; pi < 3 && used < cands.size(); ++pi) {
        if (lowerer.pinRegInUse(kPool[pi])) continue;
        // LSA に占有された物理レジスタは使わない。
        bool lsaTaken = false;
        for (const auto& lk : lowerer.lsaGpr)
            if (lk.second == kPool[pi]) lsaTaken = true;
        if (lsaTaken) continue;
        // 既に xmm/gpr/LSA 割付済みのキーはスキップ。
        while (used < cands.size() &&
               (out->count(cands[used].first) ||
                lowerer.lsaGpr.count(cands[used].first) ||
                lowerer.lsaXmm.count(cands[used].first)))
            ++used;
        if (used >= cands.size()) break;
        (*out)[cands[used].first] = kPool[pi];
        ++used;
    }
}

// ---- レジスタ常駐割付（linear scan、スロットなし）の解析 ----
//
// 対象は最内ループの region ブロック（while の cond/body、repeat の
// body）をフラット化した直線 op 列。inline 展開される xyo.call は
// emit と同じ形で本体へ潜る。fence（call を emit し得る op や
// region 実行）の前後を跨ぐ値は callee-saved/caller-saved の区別なく
// 破壊されるため候補外にする。

static bool lsaOff() {
    static const bool off = [] {
        const char* v = std::getenv("XYO_NATIVE_NOLSA");
        return v && v[0] == '1';
    }();
    return off;
}
// A/B: XYO_NATIVE_LSA_NOIF=1 で if region への LSA 拡張を無効化する。
static bool lsaIfOff() {
    static const bool off = [] {
        const char* v = std::getenv("XYO_NATIVE_LSA_NOIF");
        return v && v[0] == '1';
    }();
    return off;
}

// LSA 候補の live interval に置いて、caller-saved プール
// {rsi,rdi,r8,r9} を壊し得る GPR のビットマスク（bit0=rsi,1=rdi,2=r8,
// 3=r9）。デフォルトは全破壊（0xF、保守的）。emit がこれらの
// レジスタを一切触らないと確認できる op だけ 0 以下を返す。
static unsigned lsaCallerClobberMask(const mlir::Op& op) {
    const mlir::OpName& n = op.name;
    if (n == "xyo.const" || n == "xyo.const.f64" || n == "xyo.const.i" ||
        n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
        n == "xyo.div.f" || n == "xyo.add.i" || n == "xyo.sub.i" ||
        n == "xyo.mul.i" || n == "xyo.box.f" || n == "xyo.from_num" ||
        n == "xyo.from_int" || n == "xyo.list.ptr" || n == "xyo.arg" ||
        n == "xyo.boolval" || n == "xyo.and" || n == "xyo.or" ||
        n == "xyo.not" || n == "xyo.bnot" || n == "xyo.band" ||
        n == "xyo.bor" || n == "xyo.select")
        return 0;
    // div.i / mod.i: 非定数経路が除数を r8 に置く。
    if (n == "xyo.div.i" || n == "xyo.mod.i") return 0x4u;
    // getvar / setvar: loadVarPtr が r8 を使う。
    if (n == "xyo.getvar" || n == "xyo.setvar") return 0x4u;
    // to_int(f64) は heal + cvttsd2si の SSE のみ。
    if (n == "xyo.to_int" && !op.operands.empty() &&
        op.operands[0].valid() &&
        op.operands[0].type == mlir::Type::f64())
        return 0;
    return 0xFu;
}

// op が emit 時に（任意の経路で）call を発行し得るか。発行しないものは
// fence ではない。xmm/gpr どちらの割付でも同じ破壊なので共通。
static bool opLsaFence(const mlir::Op& op, const Shared* sh,
                       int inlineDepth) {
    const mlir::OpName& n = op.name;
    // 構造化制御フローは内部に何を含むか分からないので fence。
    if (!op.regions.empty()) return true;
    // inline 展開される call は本体へ潜った op 列だけを見る（本体は
    // 純粋な計算だけなので展開後は call を含まない）。
    if (n == "xyo.call" && callWillInline(op, sh, inlineDepth)) return false;
    // ---- 非 fence（call を絶対に emit しないもの）----
    if (n == "xyo.const" || n == "xyo.const.f64" || n == "xyo.const.i" ||
        n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
        n == "xyo.div.f" || n == "xyo.cmp.f" ||
        n == "xyo.cmp.i" || n == "xyo.add.i" || n == "xyo.sub.i" ||
        n == "xyo.mul.i" || n == "xyo.div.i" || n == "xyo.mod.i" ||
        n == "xyo.boolval" || n == "xyo.select" ||
        n == "xyo.and" || n == "xyo.or" || n == "xyo.band" ||
        n == "xyo.bor" || n == "xyo.bnot" || n == "xyo.not" ||
        n == "xyo.box.f" || n == "xyo.from_num" || n == "xyo.from_int" ||
        n == "xyo.select.f64" ||
        n == "xyo.getvar" || n == "xyo.setvar" ||
        n == "xyo.arg" || n == "xyo.list.ptr" ||
        n == "xyo.yield" || n == "xyo.condition" ||
        n == "xyo.procret" || n == "func.return")
        return false;
    // to_int(f64) は heal + cvttsd2si の SSE インラインのみ（helper call
    // 経路が無い）。f64 入力を静的型で確認できるときだけ非 fence 扱い。
    if (n == "xyo.to_int" && !op.operands.empty() &&
        op.operands[0].valid() && op.operands[0].type == mlir::Type::f64())
        return false;
    // それ以外は全て fence（slow パスに helper call を持つものが多い）。
    return true;
}

// fence op が「SSA オペランドの読み出しを全て clobber の前に行う」か。
// live range の端にだけ効く緩和: interval の内部に fence がある場合は
// 無条件に不適格だが、端の use 位置が fence でも読みが先なら値を
// reg から正しく読める。
static bool opLsaReadSafe(const mlir::Op& op, const Shared* sh,
                          int inlineDepth) {
    const mlir::OpName& n = op.name;
    if (!op.regions.empty()) {
        // 制御フロー op 自身のオペランド（if の条件、repeat の回数、
        // while の入口）は region 実行の前に読む。
        if (n == "xyo.if" || n == "xyo.while" || n == "xyo.repeat" ||
            n == "xyo.forever")
            return true;
        return false;
    }
    if (n == "xyo.call" && callWillInline(op, sh, inlineDepth)) return true;
    // compat はオペランドを setarg の反復で読み直すので unsafe。
    // call（非 inline）の framed 経路は push_ex の後で引数を読むので
    // unsafe。direct/list/文字列系は全入力を先に読んでから call する。
    if (n == "xyo.compat.call" || n == "xyo.compat.get") return false;
    if (n == "xyo.call") return op.attrInt("rec") == 0;
    return true;
}

struct LsaScan {
    // フラット化した op 列（pos → op）。terminator (yield/condition) も
    // 含める。region 内部は潜らない（region op 自身は fence として置く）。
    std::vector<mlir::Op*> ops;
    // pos → その位置で読まれる SSA 値（emit の読み順は op 内固定なので
    // 位置精度で十分）。inline 展開中の xyo.arg は実引数をその op の
    // 位置で読む（emit と同じ）— 展開末尾近似は interval を過小評価
    // して fence 跨ぎを見逃すため禁止。
    std::vector<std::vector<Key>> uses;
    KeyMap<int> defPos;      // 値 → 定義 op の位置
    KeyMap<int> dupDef;      // 複数 def（多重 inline 展開）検出
    // 疑似使用（inline 実引数・変換前のリスト添字）と call operand としての使用の
    // キー別カウント。countUsesIn との帳尻合わせに使う。
    KeyMap<int> pseudo;
    KeyMap<int> callUse;
    // inline 展開の本体先頭 op の位置集合。emit では xyo.call 自身への
    // invalidateVarFw が展開に先立って走るため、ストア転送模倣では
    // この位置で転送キャッシュをクリアする。
    std::vector<char> inlineStart;
};

// ブロック列を LSA 用にフラット化する。nested region には潜らない
// （region op は fence として op 列に載る）。pos は決定論的に採番。
// actuals は inline 展開中の実引数（xyo.arg の index で引く）。
static void lsaFlatten(mlir::Block& blk, const Shared* sh, LsaScan* sc,
                       int inlineDepth,
                       const std::vector<mlir::Value>* actuals = nullptr) {
    for (mlir::Op* op : blk.ops) {
        if (op->name == "xyo.call" &&
            callWillInline(*op, sh, inlineDepth) && sh && sh->mod) {
            mlir::Module::Function* cf =
                sh->mod->function(std::string(op->attrStr("callee")));
            if (cf && cf->body) {
                for (const mlir::Value& v : op->operands) {
                    if (!v.valid()) continue;
                    sc->callUse[keyOf(v)]++;
                }
                // 展開先頭を記録（emit の invalidateVarFw に対応する
                // 転送クリア点）。本体が空なら記録不要。
                if (!cf->body->ops.empty()) {
                    const size_t mark = sc->ops.size();
                    if (sc->inlineStart.size() <= mark)
                        sc->inlineStart.resize(mark + 1, 0);
                    sc->inlineStart[mark] = 1;
                }
                lsaFlatten(*cf->body, sh, sc, inlineDepth + 1,
                           &op->operands);
                continue;
            }
        }
        const size_t pos = sc->ops.size();
        sc->ops.push_back(op);
        sc->uses.emplace_back();
        // SSA operand の使用（emit の ldI/ldD に対応）。
        for (const mlir::Value& v : op->operands) {
            if (!v.valid()) continue;
            sc->uses[pos].push_back(keyOf(v));
        }
        // xyo.arg: emit ではこの op の位置で実引数（呼出し側 SSA）を
        // 読む。IR 上の operand ではないので明示的に記録する。
        if (op->name == "xyo.arg" && actuals) {
            const uint32_t ai = static_cast<uint32_t>(op->attrInt("index"));
            if (ai < actuals->size() && (*actuals)[ai].valid()) {
                const Key ak = keyOf((*actuals)[ai]);
                sc->uses[pos].push_back(ak);
                sc->pseudo[ak]++;
            }
        }
        // 結果の定義位置。複数回 def されるキー（多重 inline 展開で
        // 同じ callee 内部値が複数回出る）は候補から外す。
        for (uint32_t i = 0; i < op->resultTypes.size(); ++i) {
            const mlir::Value v = op->result(i);
            if (!v.valid()) continue;
            const Key k = keyOf(v);
            if (sc->defPos.count(k)) sc->dupDef[k] = 1;
            else sc->defPos[k] = static_cast<int>(pos);
        }
        // xyo.if の then/else region も emit 順（then→else）でフラット化
        // する。branch 内で定義・使用が完結する純粋値（分岐内の i32
        // 索引計算など）が LSA の対象になる。region op 自身は fence と
        // して残るので、その境界を跨ぐ値は従来どおり不適格。
        if (op->name == "xyo.if" && !lsaIfOff()) {
            for (auto& r : op->regions)
                if (r)
                    for (auto& b : r->blocks)
                        lsaFlatten(*b, sh, sc, inlineDepth, actuals);
        }
    }
}

// ループ op（while/repeat/forever）の LSA 割付を計算する。
// gprPool/xmmPool は他機構（pin/write-through）と共有の物理レジスタ群
// で、既使用分は呼出し側で除いて渡す。
void computeLsaAlloc(mlir::Module::Function* mf, mlir::Op& loopOp,
                            Lowerer* lowerer,
                            std::map<Key, Reg>* gprOut,
                            std::map<Key, Xmm>* xmmOut,
                            const Shared* sh) {
    if (!mf || !mf->body || lsaOff()) return;
    // ---- ループ region ブロックをフラット化 ----
    LsaScan sc;
    for (auto& r : loopOp.regions)
        if (r)
            for (auto& b : r->blocks) lsaFlatten(*b, sh, &sc, 0);
    if (sc.ops.empty()) return;
    const int npos = static_cast<int>(sc.ops.size());
    // fence / readSafe / phi-copy-use / def-eligible を pos ごとに分類。
    std::vector<char> fence(npos, 0), readSafe(npos, 0), memUse(npos, 0);
    std::vector<char> defOk(npos, 1);
    for (int p = 0; p < npos; ++p) {
        mlir::Op* op = sc.ops[p];
        const bool f = opLsaFence(*op, sh, 0);
        fence[p] = f ? 1 : 0;
        readSafe[p] = opLsaReadSafe(*op, sh, 0) ? 1 : 0;
        const mlir::OpName& n = op->name;
        // list lowering は box.f / from_int を飛ばして変換前の添字を
        // 再読する。RHS の評価中にそのレジスタを再利用しないよう、
        // IR の使用数は変えず、リスト op まで生存区間を延ばす。
        if (lowerer && op->operands.size() >= 2 &&
            (n == "xyo.list.replace" || n == "xyo.list.item" ||
             n == "xyo.list.item.i" || n == "xyo.list.item.num" ||
             n == "xyo.list.item.num.i")) {
            const auto plan = lowerer->planListIndex(op->operands[1]);
            if (const auto* src = plan.f64v ? plan.f64v : plan.intv) {
                const Key k = keyOf(*src);
                sc.uses[p].push_back(k);
                ++sc.pseudo[k];
            }
        }
        // edge copy / pass-through など、メモリ経由でしか operand を
        // 読まない op。これらの operand は reg 常駐にできない。
        // xyo.yield / xyo.condition も同じ: ループのバックエッジ/出口の
        // phi コピー（edgeCopyPhis）は emit 時に src のスロットを直接
        // 読むため、reg 常駐値は読めない。
        if (!op->regions.empty() || n == "xyo.warp_yield" ||
            n == "xyo.yield" || n == "xyo.condition")
            memUse[p] = 1;
        // 結果を stI/stD 以外（並行コピー/pass-through コピー）で作る op
        // は reg 常駐にできない。
        if (!op->regions.empty() || n == "xyo.warp_yield")
            defOk[p] = 0;
        // framed な xyo.call（rec != 0）は proc_pop を挟む関係で結果を
        // 一度スロットへ直書きし、読み戻してから stI する。途中の直書き
        // はスロットが存在しない reg 常駐値では破壊的なので不適格。
        if (n == "xyo.call" && op->attrInt("rec") != 0)
            defOk[p] = 0;
    }
    // ---- 使用数の突き合わせ ----
    // countUsesIn と同じ数え方（inline 展開を潜るが call operand は
    // call op の位置で 1 回）で all/loop 内を集計し、stream 内の使用数
    // （flatten 使用 + inline 疑似使用）と一致するものだけ候補にする。
    // 一致しなければループ外や入れ子 region に使用がある。
    Lowerer::AllocUses fallback;
    auto& uses = lowerer ? lowerer->allocUses : fallback;
    uses.prepare(*mf, loopOp, sh);
    // 値ごとの第一/最終使用位置と使用数（flatten stream 基準）。
    struct UseInfo {
        int first = -1;
        int last = -1;
        int count = 0;
        bool atMemUse = false;
        bool atFence = false;
        bool atUnsafeFence = false;
    };
    KeyMap<UseInfo> ui;
    for (int p = 0; p < npos; ++p) {
        for (const Key& k : sc.uses[p]) {
            UseInfo& u = ui[k];
            if (u.first < 0) u.first = p;
            u.last = p;
            u.count++;
            if (memUse[p]) u.atMemUse = true;
            if (fence[p]) u.atFence = true;
            if (fence[p] && !readSafe[p]) u.atUnsafeFence = true;
        }
    }
    // condTreePlan 等で emit が省かれる op の operand は実際には後続の
    // 分岐位置で読まれるため、位置ベースの interval では追えない。
    // それらの op 結果は候補外、operand は unsafe 扱いにして保守的に
    // 除外する（誤割付防止）。
    if (lowerer) {
        for (int p = 0; p < npos; ++p) {
            if (!lowerer->elidedOps.count(sc.ops[p])) continue;
            for (const Key& uk : sc.uses[p]) {
                auto uit = ui.find(uk);
                if (uit != ui.end()) uit->second.atUnsafeFence = true;
            }
        }
    }
    // ---- ストア転送（varFw）の模倣 ----
    // emitVarOp は直線区間内で setvar x=v 直後の getvar x を v へ転送
    // する。この読みは IR operand に現れないため flatten では拾えず、
    // 転送元 SSA 値の interval が過小評価されてレジスタ再利用に
    // 踏み潰されていた（fence 接点不具合の gpr 側根因）。emit と同じ
    // 規則（emitOp 冒頭の invalidateVarFw + inline 展開先頭での
    // クリア）で直線模倣し、転送読みを「interval だけ延ばす疑似使用」
    // として記録する（countUsesIn との個数突き合わせを壊さないよう
    // count には数えない）。emit 側の転送判定は実行時状態に依存せず
    // IR のみで決まるため 2 pass で一致する。
    {
        // 変数キー（id+name+isList=false は slotFor と同じ構成）。
        auto varKeyOf = [](const mlir::Op& op) {
            // 属性の文字列は op が持つので、この解析の間は view で足りる。
            return std::pair(op.attrStr("id"), op.attrStr("name"));
        };
        std::map<std::pair<std::string_view, std::string_view>, Key> fw;  // varFw 相当（SSA キーで保持）
        std::vector<std::pair<Key, int>> fwdReads;
        for (int p = 0; p < npos; ++p) {
            mlir::Op* op = sc.ops[p];
            const mlir::OpName& n = op->name;
            // inline 展開の先頭: emit では xyo.call 自身への
            // invalidateVarFw（call は全クリア）が先に走る。
            if (p < static_cast<int>(sc.inlineStart.size()) &&
                sc.inlineStart[p] && !vfwKeepInlineCalls()) {
                fw.clear();
            }
            // invalidateVarFw の模倣（emitOp 冒頭で op の処理より先）。
            if (n != "xyo.getvar" && n != "xyo.setvar") {
                if (!op->regions.empty() || n == "xyo.call" ||
                    n == "xyo.compat.call" || n == "xyo.compat.get" ||
                    n == "xyo.direct" || n == "xyo.direct.get" ||
                    n == "xyo.wait" || n == "xyo.wait_until" ||
                    n == "xyo.bcastwait" || n == "xyo.stop" ||
                    n == "xyo.loop_yield" || n == "xyo.warp_yield" ||
                    n == "xyo.empty_repeat" || n == "xyo.parfor.try" ||
                    n == "xyo.matpow.try" || n == "xyo.procret") {
                    fw.clear();
                } else if (n.compare(0, 9, "xyo.list.") == 0) {
                    // emit 側と同じ規則。読み取り専用リスト op は
                    // 転送を維持する（A/B は XYO_NATIVE_VFW_KEEP_READS）。
                    if (!(vfwKeepListReads() && listReadPreservesVarFw(n)))
                        fw.clear();
                }
            }
            if (n == "xyo.getvar") {
                const auto vk = varKeyOf(*op);
                auto it = fw.find(vk);
                // emit 側は「forward 値の型が value」のときだけ転送
                // する。ここで保持しているのは Key なので型は後で
                // defPos/resultTypes から引く必要があるが、非 value の
                // キーは LSA 転送でも読まれないだけなので、保守的に
                // 型を問わず延長対象に入れてよい（転送が起きなくても
                // interval を延ばすだけで誤りにはならない）。
                if (it != fw.end())
                    fwdReads.push_back({it->second, p});
                // 読んだ値も転送ソースになる。
                for (uint32_t i = 0; i < op->resultTypes.size(); ++i) {
                    const mlir::Value v = op->result(i);
                    if (v.valid()) fw[vk] = keyOf(v);
                    break;
                }
            } else if (n == "xyo.setvar") {
                const auto vk = varKeyOf(*op);
                if (!op->operands.empty() &&
                    op->operands[0].valid() &&
                    op->operands[0].type == mlir::Type::value()) {
                    fw[vk] = keyOf(op->operands[0]);
                } else {
                    fw.erase(vk);
                }
            }
        }
        static const bool noFwdExt = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_NOVFWEXT");
            return v && v[0] == '1';
        }();
        if (noFwdExt) fwdReads.clear();
        for (const auto& fr : fwdReads) {
            UseInfo& u = ui[fr.first];
            // count は countUsesIn 突き合わせ用なので増やさない。
            // last のみ延長する（first は使わない）。
            if (fr.second > u.last) u.last = fr.second;
            if (u.first < 0) u.first = fr.second;
        }
    }
    const bool lsaDbg = std::getenv("XYO_NATIVE_LSADEBUG") != nullptr;
    int nCand = 0, nAlloc = 0;
    // ---- 候補収集 ----
    struct Cand {
        Key key;
        int def = 0;
        int last = 0;
        bool xmm = false;
        int weight = 0;
        bool fenceTouched = false;
        unsigned clobMask = 0;   // caller-saved pool の破壊マスク
    };
    std::vector<Cand> cands;
    // phi（block argument）は op の結果ではないのでここには現れない
    // （pin/メモリに任せる）。
    for (int d = 0; d < npos; ++d)
    for (uint32_t ri = 0; ri < sc.ops[d]->resultTypes.size(); ++ri) {
        if (!defOk[d]) continue;
        const mlir::Value dv = sc.ops[d]->result(ri);
        if (!dv.valid()) continue;
        const Key k = keyOf(dv);
        if (sc.dupDef.count(k)) continue;
        mlir::Op* defOp = sc.ops[d];
        if (lowerer && lowerer->elidedOps.count(defOp)) continue;
        // 結果 index に応じた型を得る（result は index 保持）。
        if (k.index >= defOp->resultTypes.size()) continue;
        const mlir::Type ty = defOp->resultTypes[k.index];
        const bool isXmm = ty == mlir::Type::f64();
        static const bool noBoxed = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_NOBOXED");
            return v && v[0] == '1';
        }();
        const bool isGpr = ty == mlir::Type::i32() ||
                           ty == mlir::Type::i64() ||
                           ty == mlir::Type::boolean() ||
                           (ty == mlir::Type::value() && !noBoxed);
        if (!isXmm && !isGpr) continue;
        auto uit = ui.find(k);
        if (uit == ui.end()) continue;          // 使用なし: 割付不要
        const UseInfo& u = uit->second;
        // ループ外の使用があれば不適格。countUsesIn の loopU は flatten
        // 疑似使用を含まないので、stream カウントは疑似使用を差し引いて
        // 比較する。疑似使用数は uses ベクトルに含めてあるので、loopU
        // との差分ではなく「外側使用が 0」だけを見る。
        const auto lit = uses.local.find(k);
        const int inside = lit == uses.local.end() ? 0 : lit->second;
        const auto ait = uses.all.find(k);
        const int total = ait == uses.all.end() ? 0 : ait->second;
        if (total - inside != 0) continue;
        if (inside < 1) continue;
        // stream 内の実使用（疑似使用を除く）が loopU と一致しなければ
        // 入れ子 region に使用がある（flatten ではカウントされない）。
        // 疑似使用数: xyo.arg での実引数読みは countUsesIn では call
        // operand として 1 回だけ数えられるので、両者を差し引いて
        // 突き合わせる。
        const auto pseudoIt = sc.pseudo.find(k);
        const int pseudo = pseudoIt == sc.pseudo.end() ? 0 : pseudoIt->second;
        const auto callUseIt = sc.callUse.find(k);
        const int callUse = callUseIt == sc.callUse.end() ? 0 : callUseIt->second;
        if (u.count - pseudo != inside - callUse) continue;
        if (u.atMemUse) continue;
        if (u.atUnsafeFence) continue;
        // fence の跨ぎ検査: def より後で最終使用以前に fence があると
        // 値が clobber される。
        bool spansFence = false;
        for (int p = d + 1; p < u.last; ++p)
            if (fence[p]) { spansFence = true; break; }
        // 最終使用位置が fence で readSafe でないものは上で弾いた。
        // 最終使用が fence なら値はその fence の実行で破壊される直前に
        // 読まれるので OK（readSafe 確認済み）。
        if (spansFence) continue;
        // 既定では「def も全 use も fence でない」純粋チェーンだけを
        // 割り付ける。fence に接する値（readSafe 位置での最終使用や
        // fence op の結果）は機械語レイアウト上のブランチ（slow パスが
        // fast パスの後ろに配置される）と位置ベース interval の組合せで
        // まだ誤コンパイルの疑いが残るため、検証が済むまで opt-in
        // （XYO_NATIVE_LSA_FENCE=1）に留める。XYO_NATIVE_LSA_PUREONLY=0
        // で既定でも接点込みに戻せるデバッグ口を残す。
        static const bool pureOnly = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_PUREONLY");
            if (v) return v[0] == '1';
            const char* f = std::getenv("XYO_NATIVE_LSA_FENCE");
            // Default: fence-contact candidates are allowed. The round-7
            // miscompile was caused by boxed ops reading an f64 LSA value's
            // stale slot (ldI) and by warp_yield/edge-copy slot copies; both
            // are fixed. XYO_NATIVE_LSA_FENCE=0 or LSA_PUREONLY=1 restores
            // the old pure-only behavior.
            return f && f[0] == '0';
        }();
        const bool fenceTouched = fence[d] || u.atFence;
        if (pureOnly && fenceTouched) continue;
        static const bool noDefFence = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_NODEF");
            return v && v[0] == '1';
        }();
        if (noDefFence && fence[d]) continue;
        // デバッグ: fence 位置での def を特定 op 名だけに絞る。
        static const std::string allowDefFence = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_DEFOPS");
            return v ? std::string(v) : std::string();
        }();
        if (!allowDefFence.empty() && fence[d] &&
            allowDefFence.find(defOp->name) == std::string::npos)
            continue;
        static const bool noUseFence = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_NOUSE");
            return v && v[0] == '1';
        }();
        if (noUseFence && u.atFence) continue;
        // デバッグ: fence 使用を特定 op 名だけに絞る許可リスト。
        static const std::string allowUseFence = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_USEOPS");
            return v ? std::string(v) : std::string();
        }();
        if (!allowUseFence.empty()) {
            bool uf = false;
            for (int p = 0; p < npos && !uf; ++p)
                for (const Key& uk : sc.uses[p])
                    if (uk.owner == k.owner && uk.index == k.index &&
                        uk.blockArg == k.blockArg && fence[p] &&
                        allowUseFence.find(sc.ops[p]->name) ==
                            std::string::npos)
                        uf = true;
            if (uf) continue;
        }
        // fence に接する候補のフラグ。round-7 の切り分けで「fence 接点の
        // 値はレジスタ再利用（1 reg 多値）と組み合わさると誤コンパイル
        // する」ことが分かっている（fast/slow ブランチを持つ fence op の
        // 機械語レイアウトと位置ベース interval の対応が、再利用を許すと
        // 破綻する — 純粋チェーン同士の再利用は正しい）。再利用を完全に
        // やめると割付数が激減するので、fence に触れる候補だけ「virgin
        // レジスタ専有」（再利用も被再利用もしない）に制限する。
        // x86-64 では xmm は全て caller-saved。fence op の fast/slow 内部
        // ブランチは merge 位置でしか結果が確定しない op があり、位置
        // ベースの interval では「fence 位置での def」として扱えない
        // 経路が残る（round-7 で list.item.num の xmm def が単独でも
        // 誤コンパイルを起こすことを確認 — 原因未特定のため当該 op 種は
        // xmm 割付から外す。gpr 側の list.item（boxed）は問題ない）。
        static const bool allowItemnumXmm = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_ITEMNUM_XMM");
            return !(v && v[0] == '0');
        }();
        if (!allowItemnumXmm && isXmm && fence[d] &&
            (defOp->name == "xyo.list.item.num" ||
             defOp->name == "xyo.list.item.num.i"))
            continue;
        Cand c;
        c.key = k;
        c.def = d;
        c.last = u.last;
        c.xmm = isXmm;
        c.weight = u.count + 1;  // store 1 + load n のメモリ削減量
        c.fenceTouched = fenceTouched;
        {
            unsigned m = 0;
            for (int p = d; p <= u.last && p < npos; ++p)
                m |= lsaCallerClobberMask(*sc.ops[p]);
            c.clobMask = m;
        }
        cands.push_back(c);
        ++nCand;
        if (lsaDbg && std::getenv("XYO_NATIVE_LSADEBUG2")) {
            std::fprintf(stderr, "  cand %s@%d..%d uses at",
                         sc.ops[d]->name.c_str(), d, u.last);
            for (int p = 0; p < npos; ++p)
                for (const Key& uk : sc.uses[p])
                    if (uk.owner == k.owner && uk.index == k.index &&
                        uk.blockArg == k.blockArg)
                        std::fprintf(stderr, " %d%s", p,
                                     fence[p] ? (readSafe[p] ? "F" : "f") : "");
            std::fprintf(stderr, " (deffence=%d)\n", fence[d] ? 1 : 0);
        }
    }
    // ---- linear scan: 定義位置順に、干渉しない物理レジスタを割る ----
    // 区間の終了位置の早い順（earliest-finish）に割り付ける。開始順だと
    // 長い寿命の値（例: mod.i→add.i まで跨ぐ mul.i）が 1 本のレジスタを
    // 塞いだまま短い連鎖を全部弾き、同じレジスタを再利用できる短区間が
    // 大量に落ちる。終了順なら 1 レジスタでも最大数の非重複区間を取れる。
    static const bool lsaDefOrder = [] {
        const char* v = std::getenv("XYO_NATIVE_LSA_DEFORDER");
        return v && v[0] == '1';
    }();
    std::stable_sort(
        cands.begin(), cands.end(), [](const Cand& a,
                                                  const Cand& b) {
            if (lsaDefOrder) {
                if (a.def != b.def) return a.def < b.def;
                return a.weight > b.weight;
            }
            if (a.last != b.last) return a.last < b.last;
            if (a.weight != b.weight) return a.weight > b.weight;
            return a.def < b.def;
        });
    static const Xmm kXmmPool[12] = {
        Xmm::xmm4, Xmm::xmm5, Xmm::xmm6, Xmm::xmm7, Xmm::xmm8, Xmm::xmm9,
        Xmm::xmm10, Xmm::xmm11, Xmm::xmm12, Xmm::xmm13, Xmm::xmm14,
        Xmm::xmm15};
    // callee-saved 3 本（pin が使っていないもの）に加え、caller-saved の
    // {rsi,rdi,r8,r9} も「interval 内の全 op が触らない」候補に限って
    // 使う。pureOnly の候補は fence（call を含み得る op）を跨がないため、
    // 区間内の破壊マスクだけを見れば安全。call 後ではなく interval 内で
    // 生きている値を置くので、callee-saved のような復元は要らない。
    static const bool noCaller = [] {
        const char* v = std::getenv("XYO_NATIVE_LSA_NOCALLER");
        return v && v[0] == '1';
    }();
    static const Reg kGprPool[7] = {Reg::r12, Reg::r13, Reg::r14,
                                    Reg::rsi, Reg::rdi, Reg::r8, Reg::r9};
    const int kNGpr = noCaller ? 3 : 7;
    // 物理レジスタごとに「確保済み interval の最終使用位置」を保持し、
    // 新しい interval の def がそれ以降なら再利用できる。
    int xmmBusyUntil[12];
    int gprBusyUntil[7];
    for (int i = 0; i < 12; ++i) xmmBusyUntil[i] = -1;
    for (int i = 0; i < 7; ++i) gprBusyUntil[i] = -1;
    bool xmmAvail[12], gprAvail[7];
    for (int i = 0; i < 12; ++i) xmmAvail[i] = true;
    for (int i = 0; i < 7; ++i) {
        if (i < 3)
            gprAvail[i] = !lowerer->pinRegInUse(kGprPool[i]);
        else
            gprAvail[i] = true;
    }
    for (const Cand& c : cands) {
        // fence 接点の候補は virgin レジスタ専有: 他の値が先に使った
        // レジスタは取らず、自分の死後も再利用させない（上のフラグ参照）。
        // デバッグ用の NOREUSE スイッチは全候補に同じ制限を掛ける。
        static const bool noReuseAll = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_NOREUSE");
            return v && v[0] == '1';
        }();
        const bool virginOnly = c.fenceTouched || noReuseAll;
        if (c.xmm) {
            static const bool xmmOff = [] {
                const char* v = std::getenv("XYO_NATIVE_NOLSA_XMM");
                return v && v[0] == '1';
            }();
            if (xmmOff) continue;
            int chosen = -1;
            for (int i = 0; i < 12; ++i) {
                if (!xmmAvail[i]) continue;
                if (xmmBusyUntil[i] > c.def) continue;  // まだ生きている
                if (virginOnly && xmmBusyUntil[i] >= 0) continue; // 再利用不可
                chosen = i;
                break;
            }
            if (chosen < 0) continue;
            (*xmmOut)[c.key] = kXmmPool[chosen];
            xmmBusyUntil[chosen] = virginOnly ? (npos + 1) : c.last;
            ++nAlloc;
        } else {
            static const bool gprOff = [] {
                const char* v = std::getenv("XYO_NATIVE_NOLSA_GPR");
                return v && v[0] == '1';
            }();
            if (gprOff) continue;
            int chosen = -1;
            for (int i = 0; i < kNGpr; ++i) {
                if (!gprAvail[i]) continue;
                // caller-saved は interval 内で壊されないことを要求。
                if (i >= 3 && (c.clobMask & (1u << (i - 3)))) continue;
                if (gprBusyUntil[i] > c.def) continue;
                if (virginOnly && gprBusyUntil[i] >= 0) continue;
                chosen = i;
                break;
            }
            if (chosen < 0) continue;
            (*gprOut)[c.key] = kGprPool[chosen];
            gprBusyUntil[chosen] = virginOnly ? (npos + 1) : c.last;
            ++nAlloc;
        }
    }
    if (lsaDbg) {
        std::fprintf(stderr, "[lsa] %s: cands=%d alloc=%d\n",
                     mf->name.c_str(), nCand, nAlloc);
        if (std::getenv("XYO_NATIVE_LSADEBUG2")) {
            for (int p = 0; p < npos; ++p)
                std::fprintf(stderr, "  pos %d: %s%s\n", p,
                             sc.ops[p]->name.c_str(),
                             fence[p] ? (readSafe[p] ? " [F]" : " [f]") : "");
            for (const auto& kv : *xmmOut) {
                mlir::Op* dop = sc.ops[sc.defPos[kv.first]];
                std::fprintf(stderr, "  xmm%d <- %s (def %d)\n",
                             static_cast<int>(kv.second), dop->name.c_str(),
                             sc.defPos[kv.first]);
            }
            for (const auto& kv : *gprOut) {
                mlir::Op* dop = sc.ops[sc.defPos[kv.first]];
                std::fprintf(stderr, "  r%d <- %s (def %d)\n",
                             static_cast<int>(kv.second), dop->name.c_str(),
                             sc.defPos[kv.first]);
            }
        }
    }
}


} // namespace xyo::native

