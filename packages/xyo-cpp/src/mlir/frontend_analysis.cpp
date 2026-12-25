// xyo-cpp: MLIR フロントエンドの静的解析（整数/数値型の適格性推論）。
//
// frontend.cpp から切り出した LLVM 非依存部分。LLVM 無しビルド
// （XYO_JIT_BACKEND=native）でもコンパイルされ、backend_native.cpp の
// computeIntEligibilityForBackend/computeNumericTypesForBackend を提供する。
#include "frontend.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <atomic>
#include <cstdarg>
#include <mutex>

#include "../engine/mega_preset.hpp"
#include "../engine/runtime.hpp"
#include "../jit/jit.hpp"
#include "../core/cast.hpp"
#include "../core/slist.hpp"
#include "../core/sstr.hpp"
#include "../model/blocks.hpp"
#include "ir.hpp"

namespace xyo::mlir {

#if defined(XYO_JIT)
// 実行時ヘルパ（src/jit/rt.cpp / rt_blocks.cpp）。旧 passes.cpp の
// 定数畳み込みが直接呼んでいたものと同一関数にフックすることで、
// fold 結果と実行結果を bit 一致させる。
extern "C" {
XYO_JIT_HELPER_ABI uint64_t xyo_add(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_sub(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_mul(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_div(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI uint64_t xyo_mod(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_lt(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_gt(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_eq(uint64_t, uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_truthy(uint64_t);
XYO_JIT_HELPER_ABI double xyo_to_num(uint64_t);
XYO_JIT_HELPER_ABI int32_t xyo_int_exact_ok(uint64_t, int32_t);
XYO_JIT_HELPER_ABI uint64_t xyo_num(double);
XYO_JIT_HELPER_ABI double xyo_round(double);
XYO_JIT_HELPER_ABI uint64_t xyo_join(uint64_t, uint64_t);}
#endif

namespace {

// 旧 ir.cpp の intLiteralBits（SStr を読む版）をそのままフック化したもの。
// xyo-mir の純粋既定実装はヒープ文字列を読めないため、ホスト側で
// 実ランタイムの文字列表現により正準形まで判定する。
bool runtimeIntLiteralBits(uint64_t bits, int64_t* out) {
    if (!out) return false;
    const xyo::Value v{bits};
    if (v.isString()) {
        // 空文字列は asStrPtr() が null を返す。数値 0 だが文字列読みが
        // 変わる (""/"0") ため対象外。
        const xyo::SStr* s = v.asStrPtr();
        if (!s) return false;
        double d = xyo::cast::toNumberOrNaN(v);
        if (d != d || d < -2147483648.0 || d > 2147483647.0) return false;
        if (std::trunc(d) != d) return false;
        // 正準形のみ（印字して戻るもの）。"1" は可、"1.0" は不可。
        if (xyo::jsnum::toString16(d) != std::u16string(s->view()))
            return false;
        *out = static_cast<int64_t>(d);
        return true;
    }
    double d;
    std::memcpy(&d, &bits, sizeof(d));
    // 素の double（タグ域 < kNan）。NaN・非有限・非整数・範囲外を弾く。
    if (bits >= static_cast<uint64_t>(xyo::val::kNan)) {
        // kNan そのもの（NaN）は不可。kNan より大きいタグ値は非数値。
        return false;
    }
    if (d != d || d < -2147483648.0 || d > 2147483647.0) return false;
    if (std::trunc(d) != d) return false;
    *out = static_cast<int64_t>(d);
    return true;
}

} // namespace

// Windows x64 native backend では xyo_* helper は sysv_abi でコンパイル
// されている（XYO_JIT_HELPER_ABI。生成コードとの境界規約）。EvalHooks の
// 関数ポインタ型はプレーン（ms_abi）なので、sysv 関数のアドレスを直接
// 登録すると呼出し側が ms_abi で marshaling して ABI 不一致になる
// （実害: コンパイル時畳み込みの join 等がゴミ値を埋め込む）。
// mir 側を backend 依存にしたくないので、ここで ms_abi の転送 thunk を
// 噛ませる。Linux 等ではマクロが空で thunk も素通しなので無影響。
#if defined(XYO_JIT)
static uint64_t hookAdd(uint64_t a, uint64_t b) { return xyo_add(a, b); }
static uint64_t hookSub(uint64_t a, uint64_t b) { return xyo_sub(a, b); }
static uint64_t hookMul(uint64_t a, uint64_t b) { return xyo_mul(a, b); }
static uint64_t hookDiv(uint64_t a, uint64_t b) { return xyo_div(a, b); }
static uint64_t hookMod(uint64_t a, uint64_t b) { return xyo_mod(a, b); }
static int32_t hookLt(uint64_t a, uint64_t b) { return xyo_lt(a, b); }
static int32_t hookGt(uint64_t a, uint64_t b) { return xyo_gt(a, b); }
static int32_t hookEq(uint64_t a, uint64_t b) { return xyo_eq(a, b); }
static int32_t hookTruthy(uint64_t a) { return xyo_truthy(a); }
static double hookToNum(uint64_t a) { return xyo_to_num(a); }
static int32_t hookIntExactOk(uint64_t a, int32_t nn) {
    return xyo_int_exact_ok(a, nn);
}
static uint64_t hookNum(double d) { return xyo_num(d); }
static double hookRound(double d) { return xyo_round(d); }
static uint64_t hookJoin(uint64_t a, uint64_t b) { return xyo_join(a, b); }
#endif

void ensureRuntimeEvalHooks() {
    static std::once_flag once;
    std::call_once(once, [] {
#if defined(XYO_JIT)
        xyo::mir::dialect::EvalHooks hooks;
        hooks.add = &hookAdd;
        hooks.sub = &hookSub;
        hooks.mul = &hookMul;
        hooks.div = &hookDiv;
        hooks.mod = &hookMod;
        hooks.lt = &hookLt;
        hooks.gt = &hookGt;
        hooks.eq = &hookEq;
        hooks.truthy = &hookTruthy;
        hooks.to_num = &hookToNum;
        hooks.int_exact_ok = &hookIntExactOk;
        hooks.num = &hookNum;
        hooks.round = &hookRound;
        hooks.join = &hookJoin;
        hooks.int_literal_bits = &runtimeIntLiteralBits;
        xyo::mir::dialect::setEvalHooks(hooks);
#ifdef XYO_JIT_BACKEND_NATIVE
        // native lowering は kinds='p'（bits+i32 対）を実装する。
        xyo::mir::dialect::setPairKindsSupported(true);
#endif
#else
        // JIT 無しビルドでは純粋既定フックを保ち、文字列対応の
        // int_literal_bits だけ差し替える（xyo_* は存在しない）。
        xyo::mir::dialect::EvalHooks hooks =
            xyo::mir::dialect::getEvalHooks();
        hooks.int_literal_bits = &runtimeIntLiteralBits;
        xyo::mir::dialect::setEvalHooks(hooks);
#ifdef XYO_JIT_BACKEND_NATIVE
        xyo::mir::dialect::setPairKindsSupported(true);
#endif
#endif
    });
}

namespace {
const xyo::Block* resolveInputBlock(const Blocks& blocks,
                                    const xyo::Block& parent, const char* name) {
    const BlockInput* in = parent.inputs.find(name);
    if (!in) return nullptr;
    const std::string& id = !in->block.empty() ? in->block : in->shadow;
    if (id.empty()) return nullptr;
    return blocks.getBlock(id);
}

bool blockIntLiteral(const xyo::Block* b) {
    if (!b) return false;
    const std::string& op = b->opcode;
    if (op != "math_number" && op != "math_integer" &&
        op != "math_whole_number" && op != "math_positive_number" &&
        op != "math_angle")
        return false;
    auto it = b->fields.find("NUM");
    if (it == b->fields.end()) return false;
    // fractch/TW 形式では NUM が文字列（"0"）で来る。共有ヘルパーで
    // 数値解釈＋正準形まで判定する（整数プロモーションと同一基準）。
    int64_t c = 0;
    return intLiteralBits(it->second.value.bits, &c);
}
} // namespace

// ---------------------------------------------------------------------------
// プロジェクト全体の静的事実表
//
// 整数/数値の適格性は「全ターゲットの到達可能な書き込み」を見て決まるが、
// ブロック木から得られる部分（到達性・書き込み式の依存先・リテラル値）は
// ソース編集まで不変である。スクリプト 1 本のコンパイルごとに全ブロックを
// 文字列ハッシュで歩き直すと、大きなプロジェクトではコンパイル時間の
// ほとんどがここで消える（実測で 1 本 800ms 超）。そこで静的部分を
// 整数添字の表へ一度だけ落とし、`Blocks::revision()` の列をキーに再利用
// する（revision はプロセス全体で一意なので、Runtime や Blocks のアドレス
// が再利用されても誤ヒットしない）。
//
// 変数の現在値・リスト要素・slider 監視・clone の数は実行中に変わるため
// 表には入れず、コンパイルごとに読む。
// ---------------------------------------------------------------------------
namespace {

constexpr uint32_t kNoId = UINT32_MAX;

struct ProjectFacts {
    /// 式が整数になる条件: possible かつ vars が全て clean、lists が全て
    /// 整数リスト。blockIntExpr は連言しか作らないのでこれで表し切れる。
    struct IntExpr {
        bool possible = false;
        std::vector<uint32_t> vars;
        std::vector<uint32_t> lists;
    };
    /// 式の storage type が数値になる条件。
    enum class Num : uint8_t { Never, Always, IfVar, IfList };
    enum class Kind : uint8_t { Set, Change, ForEach, ListStore };
    struct Write {
        Kind kind = Kind::Set;
        Num num = Num::Never;
        bool literal = false;      // ListStore: 値が整数リテラル
        uint32_t blocks = 0;       // blockSets の添字
        uint32_t id = kNoId;       // 書き込み先の変数/リスト
        uint32_t numId = kNoId;    // num が IfVar/IfList のときの依存先
        /// 到達元ルート。利用側は「空か」「自分だけか」しか見ないので
        /// 異なる 2 件まで覚えれば十分（2 件 = 2 つ以上）。
        uint32_t roots[2] = {kNoId, kNoId};
        int64_t lit = 0;
        IntExpr expr;
    };
    /// トップレベルスタック（実行ルートまたは手続き定義）。
    struct Node {
        bool isRoot = false;
        uint32_t roots[2] = {kNoId, kNoId};
        std::vector<uint32_t> callees;
        std::vector<uint32_t> lists;   // 本体が参照するリスト
    };
    struct BlockSet {
        uint64_t revision = 0;
        std::unordered_map<std::string, uint32_t> nodeByTop;
        std::vector<Node> nodes;
    };

    std::vector<uint64_t> key;          // 一意な Blocks の revision（出現順）
    std::vector<BlockSet> blockSets;    // key と同じ並び
    std::vector<std::string> names;     // 添字 → id 文字列
    std::unordered_map<std::string, uint32_t> index;
    std::vector<Write> writes;
    std::vector<uint8_t> listInIntExpr; // 書き込み式の整数条件に現れるリスト

    uint32_t intern(const std::string& s) {
        const auto [it, fresh] =
            index.emplace(s, static_cast<uint32_t>(names.size()));
        if (fresh) names.push_back(s);
        return it->second;
    }
    uint32_t find(const std::string& s) const {
        auto it = index.find(s);
        return it == index.end() ? kNoId : it->second;
    }

    /// `topId` のスクリプト（推移的に呼ぶ手続きを含む）が参照するリストへ
    /// 印を付ける。スクリプトが特定できなければ false（全リスト扱い）。
    bool markScriptLists(uint64_t revision, const std::string& topId,
                         std::vector<uint8_t>& mark) const {
        if (topId.empty()) return false;
        for (const BlockSet& bs : blockSets) {
            if (bs.revision != revision) continue;
            auto it = bs.nodeByTop.find(topId);
            if (it == bs.nodeByTop.end()) return false;
            std::vector<uint8_t> seen(bs.nodes.size(), 0);
            std::vector<uint32_t> work{it->second};
            seen[it->second] = 1;
            while (!work.empty()) {
                const Node& n = bs.nodes[work.back()];
                work.pop_back();
                for (uint32_t l : n.lists) mark[l] = 1;
                for (uint32_t c : n.callees)
                    if (!seen[c]) {
                        seen[c] = 1;
                        work.push_back(c);
                    }
            }
            return true;
        }
        return false;
    }
};

/// roots の集合和（異なる 2 件で飽和）。変化したら true。
bool mergeRoots(uint32_t (&dst)[2], const uint32_t (&src)[2]) {
    bool changed = false;
    for (uint32_t r : src) {
        if (r == kNoId || r == dst[0] || r == dst[1]) continue;
        if (dst[0] == kNoId) dst[0] = r;
        else if (dst[1] == kNoId) dst[1] = r;
        else break;
        changed = true;
    }
    return changed;
}

const std::string* fieldId(const xyo::Block& b, const char* name) {
    auto it = b.fields.find(name);
    return it == b.fields.end() || it->second.id.empty() ? nullptr
                                                         : &it->second.id;
}

/// 整数値を作る式か（ブロック木の再帰）。リテラル整数・四則・mod・
/// round と clean 集合に入った変数読み・clean リストの要素読みを認める
/// （除算・文字列は不可）。依存先を out に集め、clean 集合は利用側の
/// fixpoint が育てる。
bool collectIntExpr(const Blocks& tb, const xyo::Block* b, ProjectFacts& pf,
                    ProjectFacts::IntExpr& out, int depth = 0) {
    if (!b || depth > 8) return false;
    const std::string& op = b->opcode;
    if (op == "math_number" || op == "math_integer" ||
        op == "math_whole_number" || op == "math_positive_number" ||
        op == "math_angle")
        return blockIntLiteral(b);
    if (op == "operator_round") {
        const xyo::Block* num = resolveInputBlock(tb, *b, "NUM");
        // round(div(X, 非零定数)) は有限値の丸めなので整数になる
        // （div 自体は整数でなくてよい）。k_acc += round(k_i/7) 典型形。
        if (num && num->opcode == "operator_divide") {
            const xyo::Block* den = resolveInputBlock(tb, *num, "NUM2");
            const xyo::Block* dvd = resolveInputBlock(tb, *num, "NUM1");
            if (den && dvd && blockIntLiteral(den)) {
                int64_t kk = 0;
                auto itf = den->fields.find("NUM");
                if (itf != den->fields.end() &&
                    intLiteralBits(itf->second.value.bits, &kk) && kk != 0)
                    return collectIntExpr(tb, dvd, pf, out, depth + 1);
            }
        }
        return collectIntExpr(tb, num, pf, out, depth + 1);
    }
    // 除算は整数値ではない。Scratch の x/m は実数（例: 5/2 = 2.5）で、
    // 整数表現（floor）に落とすと後で実数として使う箇所が変わる。
    // 「正の定数除数なら floor でよい」は floor をそのまま使う文脈
    // （リスト索引の切り捨て等）でしか成り立たず、変数/リストへの
    // 書き込みや mathop 入力には使えないので昇格対象から外す。
    if (op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply" || op == "operator_mod")
        return collectIntExpr(tb, resolveInputBlock(tb, *b, "NUM1"), pf, out,
                              depth + 1) &&
               collectIntExpr(tb, resolveInputBlock(tb, *b, "NUM2"), pf, out,
                              depth + 1);
    if (op == "data_variable") {
        const std::string* id = fieldId(*b, "VARIABLE");
        if (!id) return false;
        out.vars.push_back(pf.intern(*id));
        return true;
    }
    if (op == "data_itemoflist") {
        const std::string* id = fieldId(*b, "LIST");
        if (!id) return false;
        out.lists.push_back(pf.intern(*id));
        return true;
    }
    return false;
}

/// 常に数値（素の double）を生成する式か。算術/比較系の演算子は Scratch
/// では常に数値（NaN 含む）を返すので、オペランドの型は問わない。変数・
/// リスト要素の読みは、読み元が数値候補に残っている間だけ数値。
ProjectFacts::Num classifyNumericExpr(const xyo::Block* b, ProjectFacts& pf,
                                      uint32_t* dep) {
    using Num = ProjectFacts::Num;
    if (!b) return Num::Never;
    const std::string& op = b->opcode;
    if (op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply" || op == "operator_divide" ||
        op == "operator_mod" || op == "operator_round" ||
        op == "operator_mathop" || op == "operator_length" ||
        op == "data_lengthoflist" || op == "data_itemnumoflist")
        return Num::Always;
    if (op == "math_number" || op == "math_integer" ||
        op == "math_whole_number" || op == "math_positive_number" ||
        op == "math_angle") {
        auto it = b->fields.find("NUM");
        // data_setvariableto は shadow の生の Value を保存する。project.json
        // 由来の NUM="1" は数値に読めても文字列 "1" なので、set の結果を
        // 数値専用変数の証明には使えない（算術 op 側は常に数値を返すため
        // ここで文字列 literal を数値式へ扱う必要はない）。
        return it != b->fields.end() && it->second.value.isNumber()
                   ? Num::Always : Num::Never;
    }
    if (op == "data_variable") {
        const std::string* id = fieldId(*b, "VARIABLE");
        if (!id) return Num::Never;
        *dep = pf.intern(*id);
        return Num::IfVar;
    }
    if (op == "data_itemoflist") {
        // swap パターン（tmp = item(L); replace(L, tmp)）のような循環は
        // 不動点反復で収束する。ホストが実行の合間に非数値を挿入しても
        // lowering 側の実行時ガード（item.num のタグ検査・数値キャッシュ・
        // slow helper、numberShadow の分岐）が正しさを保つ。混合リストは
        // 書き込み側の判定で従来通り候補から外れるため、文字列比較の
        // lexical 性は保たれる。
        // XYO_MLIR_NONUMITEM=1 で従来（常に非数値）に戻せる。
        static const bool noNumItem = [] {
            const char* e = std::getenv("XYO_MLIR_NONUMITEM");
            return e && e[0] == '1';
        }();
        const std::string* id = noNumItem ? nullptr : fieldId(*b, "LIST");
        if (!id) return Num::Never;
        *dep = pf.intern(*id);
        return Num::IfList;
    }
    return Num::Never;
}

/// 書き込みブロックなら事実を 1 件作る（ルートは呼出し側が埋める）。
bool describeWrite(const Blocks& tb, const xyo::Block& blk, ProjectFacts& pf,
                   ProjectFacts::Write& w) {
    using Kind = ProjectFacts::Kind;
    const std::string& op = blk.opcode;
    if (op == "data_setvariableto") w.kind = Kind::Set;
    else if (op == "data_changevariableby") w.kind = Kind::Change;
    else if (op == "control_for_each") w.kind = Kind::ForEach;
    else if (op == "data_addtolist" || op == "data_insertatlist" ||
             op == "data_replaceitemoflist") w.kind = Kind::ListStore;
    else return false;
    const bool isList = w.kind == Kind::ListStore;
    const std::string* id = fieldId(blk, isList ? "LIST" : "VARIABLE");
    if (!id) return false;
    w.id = pf.intern(*id);
    if (w.kind == Kind::ForEach) return true;
    const xyo::Block* vin =
        resolveInputBlock(tb, blk, isList ? "ITEM" : "VALUE");
    w.expr.possible = collectIntExpr(tb, vin, pf, w.expr);
    // change は x = x + delta に展開されるため、書き込み先自身も
    // clean でなければならない。
    if (w.kind == Kind::Change) w.expr.vars.push_back(w.id);
    w.num = classifyNumericExpr(vin, pf, &w.numId);
    if (isList && blockIntLiteral(vin))
        w.literal = intLiteralBits(
            vin->fields.find("NUM")->second.value.bits, &w.lit);
    return true;
}

/// 1 つの Blocks について、手続き呼び出しグラフを辿って到達可能な書き込み
/// を集める。手続き定義を独立したルートとして扱うと、実行されない手続きの
/// 非整数書き込みが他のループの i32 昇格を妨げてしまうため、（推移的な）
/// 呼び出し元ルートへ帰属させる（健全性: 手続きは呼び出し元スレッド上で
/// 実行され、どのルートからも呼ばれない手続きは実行されない）。
void collectBlocks(Blocks& tb, ProjectFacts& pf) {
    const uint32_t setIndex = static_cast<uint32_t>(pf.blockSets.size());
    ProjectFacts::BlockSet& bs = pf.blockSets.emplace_back();
    bs.revision = tb.revision();
    std::vector<const xyo::Block*> starts;
    for (const auto& [bid, blk] : tb.allBlocks()) {
        (void)bid;
        if (!blk.topLevel) continue;
        const auto [it, fresh] = bs.nodeByTop.emplace(
            blk.id, static_cast<uint32_t>(bs.nodes.size()));
        (void)it;
        if (!fresh) continue;
        ProjectFacts::Node& n = bs.nodes.emplace_back();
        if (blk.opcode == "procedures_definition") {
            // 手続き本体は custom_block プロトタイプではなく next に続く。
            starts.push_back(blk.next.empty() ? nullptr
                                              : tb.getBlock(blk.next));
        } else {
            n.isRoot = true;
            n.roots[0] = pf.intern(blk.id);
            starts.push_back(tb.getBlock(blk.id));
        }
    }
    // 各スタックの本体を歩き、呼び出し辺・参照リスト・書き込みを集める。
    // 呼び先の本体へは降りない。
    const size_t firstWrite = pf.writes.size();
    std::vector<std::vector<uint32_t>> writeNodes;
    std::unordered_map<const xyo::Block*, uint32_t> writeOf;
    std::unordered_set<const xyo::Block*> seen;
    std::vector<const xyo::Block*> stack;
    for (uint32_t ni = 0; ni < bs.nodes.size(); ++ni) {
        ProjectFacts::Node& n = bs.nodes[ni];
        seen.clear();
        stack.assign(1, starts[ni]);
        while (!stack.empty()) {
            const xyo::Block* b = stack.back();
            stack.pop_back();
            if (!b || !seen.insert(b).second) continue;
            if (b->opcode == "procedures_call" && b->mutation) {
                const std::string defId =
                    tb.getProcedureDefinition(b->mutation->attr("proccode"));
                auto it = bs.nodeByTop.find(defId);
                if (!defId.empty() && it != bs.nodeByTop.end())
                    n.callees.push_back(it->second);
            }
            if (const std::string* lid = fieldId(*b, "LIST"))
                n.lists.push_back(pf.intern(*lid));
            const auto known = writeOf.find(b);
            if (known != writeOf.end()) {
                writeNodes[known->second].push_back(ni);
            } else {
                ProjectFacts::Write w;
                if (describeWrite(tb, *b, pf, w)) {
                    w.blocks = setIndex;
                    writeOf.emplace(
                        b, static_cast<uint32_t>(writeNodes.size()));
                    writeNodes.push_back({ni});
                    pf.writes.push_back(std::move(w));
                }
            }
            for (const auto& [name, in] : b->inputs.items) {
                (void)name;
                if (!in.block.empty()) stack.push_back(tb.getBlock(in.block));
                if (!in.shadow.empty() && in.shadow != in.block)
                    stack.push_back(tb.getBlock(in.shadow));
            }
            if (!b->next.empty()) stack.push_back(tb.getBlock(b->next));
        }
        auto dedupe = [](std::vector<uint32_t>& v) {
            std::sort(v.begin(), v.end());
            v.erase(std::unique(v.begin(), v.end()), v.end());
        };
        dedupe(n.callees);
        dedupe(n.lists);
    }
    // 呼び出しグラフの不動点: 呼び出し元の実行ルート集合を呼び先へ。
    std::vector<uint32_t> work;
    for (uint32_t ni = 0; ni < bs.nodes.size(); ++ni)
        if (bs.nodes[ni].isRoot) work.push_back(ni);
    while (!work.empty()) {
        const uint32_t ni = work.back();
        work.pop_back();
        for (uint32_t c : bs.nodes[ni].callees)
            if (mergeRoots(bs.nodes[c].roots, bs.nodes[ni].roots))
                work.push_back(c);
    }
    // 到達しない手続きの書き込みは実行されないので捨てる。
    size_t kept = firstWrite;
    for (size_t i = 0; i < writeNodes.size(); ++i) {
        ProjectFacts::Write& w = pf.writes[firstWrite + i];
        for (uint32_t ni : writeNodes[i])
            mergeRoots(w.roots, bs.nodes[ni].roots);
        if (w.roots[0] == kNoId) continue;
        if (kept != firstWrite + i) pf.writes[kept] = std::move(w);
        ++kept;
    }
    pf.writes.resize(kept);
}

/// 現在の全ターゲットに対する事実表と、Blocks ごとの共有ターゲット数。
struct FactsView {
    std::shared_ptr<const ProjectFacts> facts;
    std::vector<int> sharers;
};

FactsView projectFacts(Runtime& runtime) {
    static std::mutex mutex;
    static std::shared_ptr<const ProjectFacts> cached;

    FactsView view;
    std::vector<uint64_t> key;
    std::vector<Blocks*> unique;
    std::unordered_map<const Blocks*, size_t> slot;
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        const auto [it, fresh] = slot.emplace(t->blocks, unique.size());
        if (fresh) {
            // clone は sprite の Blocks を共有する。
            unique.push_back(t->blocks);
            key.push_back(t->blocks->revision());
            view.sharers.push_back(0);
        }
        ++view.sharers[it->second];
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (!cached || cached->key != key) {
        auto pf = std::make_shared<ProjectFacts>();
        pf->key = std::move(key);
        pf->blockSets.reserve(unique.size());
        for (Blocks* tb : unique) collectBlocks(*tb, *pf);
        pf->listInIntExpr.assign(pf->names.size(), 0);
        for (const auto& w : pf->writes)
            if (w.expr.possible)
                for (uint32_t l : w.expr.lists) pf->listInIntExpr[l] = 1;
        cached = std::move(pf);
    }
    view.facts = cached;
    return view;
}

/// 全要素が素の数値か。
bool isNumericList(const SList& list) {
    // numericOnly は「一度も非数値が書かれていない」単調フラグで、全ての
    // 書き込み経路が維持する。真なら走査は要らない。偽でも非数値が既に
    // 消えていることがあるので、そのときだけ要素を見る。
    if (list.numericOnly) return true;
    for (uint32_t i = 0; i < list.len; ++i)
        if (!list.get0(i).isNumber()) return false;
    return true;
}

/// 全要素が正準整数か。真なら [lo,hi]（空リストは [0,0]）を返す。
/// 数千万要素のリストでもコンパイルを止めないよう、素の double は塊ごとに
/// 分岐なしで判定し、文字列等が混ざる塊だけ intLiteralBits で見直す。
bool scanIntList(const SList& list, int64_t* lo, int64_t* hi) {
    *lo = *hi = 0;
    if (list.len == 0) return true;
    int64_t c = 0;
    // 混合リストは末尾を先に見ると早く棄却できることが多い。
    if (!intLiteralBits(list.get0(list.len - 1).bits, &c)) return false;
    *lo = *hi = c;
    const bool flat = list.isContiguous();
    double dlo = static_cast<double>(c), dhi = dlo;
    constexpr uint32_t kChunk = 512;
    for (uint32_t base = 0; base < list.len; base += kChunk) {
        const uint32_t end = std::min(list.len - base, kChunk) + base;
        if (flat) {
            const xyo::Value* items = list.items;
            double clo = dlo, chi = dhi;
            unsigned bad = 0;
            for (uint32_t i = base; i < end; ++i) {
                double d;
                std::memcpy(&d, &items[i].bits, sizeof d);
                // intLiteralBits と同じく符号ビット付き（負数と -0.0）は
                // 受理しない。-0.0 を整数にすると符号が失われる。タグ値は
                // ビット表現が NaN なので範囲比較で落ちる。
                const bool inRange =
                    (static_cast<int64_t>(items[i].bits) >= 0) &
                    (d <= 2147483647.0);
                const double safe = inRange ? d : 0.5;
                bad |= static_cast<double>(static_cast<int32_t>(safe)) != safe;
                clo = safe < clo ? safe : clo;
                chi = safe > chi ? safe : chi;
            }
            if (!bad) {
                dlo = clo;
                dhi = chi;
                continue;
            }
        }
        for (uint32_t i = base; i < end; ++i) {
            if (!intLiteralBits(list.get0(i).bits, &c)) return false;
            dlo = std::min(dlo, static_cast<double>(c));
            dhi = std::max(dhi, static_cast<double>(c));
        }
    }
    *lo = static_cast<int64_t>(dlo);
    *hi = static_cast<int64_t>(dhi);
    return true;
}

/// 型解析の結果を使うのは変数・リストを読み書きする IR だけ。IR 構築前に
/// 呼ばれた場合は判断できないので true。
bool touchesVariables(Module& m) {
    if (m.functions().empty()) return true;
    bool found = false;
    m.forEachOp([&](Op& o) {
        found = found || o.name == "xyo.getvar" || o.name == "xyo.setvar" ||
                o.name == "xyo.list.ptr";
    });
    return found;
}

/// slider 監視の変数は UI スレッドが concurrent に書く。
std::unordered_set<std::string> sliderVariables(const Runtime& runtime) {
    std::unordered_set<std::string> sliders;
    for (const auto& [id, rec] : runtime.monitorState.records)
        if (rec.mode == "slider" && rec.opcode == "data_variable") {
            sliders.insert(id);
            sliders.insert(rec.id);
        }
    return sliders;
}

} // namespace

/// 変数とリストの「常に数値」を不動点で求める。
void computeNumericTypes(Runtime& runtime, Target* target, Blocks* blocks,
                         Module& m) {
    ensureRuntimeEvalHooks();
    static const bool off = [] {
        const char* e = std::getenv("XYO_MLIR_NONUMTYPE");
        return e && e[0] == '1';
    }();
    if (off || !target || !blocks) return;
    if (!touchesVariables(m)) return;
    using Num = ProjectFacts::Num;
    using Kind = ProjectFacts::Kind;
    const std::unordered_set<std::string> sliders = sliderVariables(runtime);
    const FactsView view = projectFacts(runtime);
    const ProjectFacts& pf = *view.facts;
    const size_t n = pf.names.size();

    // 書き込みにも式にも現れない（= 表に無い）変数は初期値だけで決まる。
    std::vector<uint8_t> vars(n, 0), lists(n, 0);
    // リスト要素の走査は全長に比例するので、静的に棄却されるリストと、
    // このスクリプトにも他リスト/変数の証明にも関係しないリストは
    // 読まない。
    std::vector<uint8_t> need(n, 0), rejected(n, 0);
    const bool needAll =
        !pf.markScriptLists(blocks->revision(), m.scriptRootId, need);
    for (const auto& w : pf.writes) {
        if (w.num == Num::IfList) need[w.numId] = 1;
        if (w.kind == Kind::ListStore && w.num == Num::Never)
            rejected[w.id] = 1;
    }
    for (const auto& [vid, var] : target->variables) {
        if (var.isCloud || sliders.count(vid)) continue;
        const uint32_t id = pf.find(vid);
        if (var.type == Variable::kListType) {
            // set/add は生の Value を保存するので、初期要素に文字列や
            // boolean が混ざるリストは数値専用と証明できない。空リストは
            // この時点では vacuous に数値専用だが、後続の全ストアも
            // 不動点で検査する。
            if (id == kNoId) {
                if (!needAll) continue;
            } else if (rejected[id] || (!needAll && !need[id])) {
                continue;
            }
            if (var.list && !isNumericList(*var.list)) continue;
            if (id == kNoId) m.numericLists.insert(vid);
            else lists[id] = 1;
        } else if (var.value.isNumber()) {
            // 初期値が素の数値であること（数値文字列・bool・空文字は不可）。
            if (id == kNoId) m.numericVars.insert(vid);
            else vars[id] = 1;
        }
    }
    // 候補の削除だけを行うので必ず最大不動点へ収束する。
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& w : pf.writes) {
            std::vector<uint8_t>& set =
                w.kind == Kind::ListStore ? lists : vars;
            if (!set[w.id]) continue;
            // change-by は入力の storage type に関係なく結果を数値へ
            // coercion して書く。set だけは生の入力型を残す。
            if (w.kind == Kind::Change) continue;
            // for-each は反復開始時に VARIABLE へ要素を暗黙代入する。
            // 要素型を証明できないばかりか、0 回反復では入口型が残る
            // ため、単一の storage type 証明には使えない。
            if (w.kind != Kind::ForEach &&
                (w.num == Num::Always ||
                 (w.num == Num::IfVar && vars[w.numId]) ||
                 (w.num == Num::IfList && lists[w.numId])))
                continue;
            set[w.id] = 0;
            changed = true;
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (vars[i]) m.numericVars.insert(pf.names[i]);
        if (lists[i]) m.numericLists.insert(pf.names[i]);
    }
    if (getenv("XYO_MLIR_NUMDBG")) {
        std::fprintf(stderr, "[mlir-num] vars=%zu lists=%zu\n",
                     m.numericVars.size(), m.numericLists.size());
        for (const auto& id : m.numericLists)
            std::fprintf(stderr, "[mlir-num] list %s\n", id.c_str());
    }
    if (m.numericVars.empty() && m.numericLists.empty()) return;
    // list.ptr op に印を付ける（lowering がタグ検査を省く）。
    // intvalued=1 は要素が全て整数（NaN なし）と証明できた場合に付け、
    // lowering が NaN 正規化を省くのに使う。
    for (auto& f : m.functions()) {
        if (!f.body) continue;
        std::function<void(Block&)> walk = [&](Block& blk) {
            for (Op* o : blk.ops) {
                if (o->name == "xyo.list.ptr") {
                    const std::string id(o->attrStr("id"));
                    if (m.numericLists.count(id))
                        o->attrs["numeric"] = Attr::integer(1);
                    if (m.intValuedLists.count(id))
                        o->attrs["intvalued"] = Attr::integer(1);
                }
                for (auto& r : o->regions)
                    if (r)
                        for (auto& cb : r->blocks) walk(*cb);
            }
        };
        walk(*f.body);
    }
}

void computeIntEligibility(Runtime& runtime, Target* target, Blocks* blocks,
                           Module& m) {
    ensureRuntimeEvalHooks();
    static const bool noInt = [] {
        const char* e = std::getenv("XYO_MLIR_NOINT");
        return e && e[0] == '1';
    }();
    if (noInt || !target || !blocks || !touchesVariables(m)) return;
    using Kind = ProjectFacts::Kind;
    const std::unordered_set<std::string> sliders = sliderVariables(runtime);
    for (const auto& [vid, var] : target->variables) {
        if (var.isCloud) continue;
        if (sliders.count(vid)) continue;
        // 初期値も整数でなければ整数輸送できない（yield 後に他スクリプトが
        // `change by 1` した結果が非整数になり得るため）。数値の整数また
        // は正準形の整数文字列だけを許す（"3.5"・"abc"・"" は不可）。
        int64_t init = 0;
        if (!intLiteralBits(var.value.bits, &init)) continue;
        m.intEligibleVars.insert(vid);
    }
    if (m.intEligibleVars.empty()) return;
    const bool debug = getenv("XYO_MLIR_INTDBG") != nullptr;
    const FactsView view = projectFacts(runtime);
    const ProjectFacts& pf = *view.facts;
    const size_t n = pf.names.size();
    if (debug)
        std::fprintf(stderr, "[mlir-int] eligible=%zu blocks=%zu writes=%zu\n",
                     m.intEligibleVars.size(), blocks->allBlocks().size(),
                     pf.writes.size());

    // このスクリプトが参照するリストだけ実際の要素を調べる。整数式の
    // 証明に現れるリストは cleanVars を通じて間接的に効くので含める。
    std::vector<uint8_t> scriptLists(n, 0);
    const bool allLists =
        !pf.markScriptLists(blocks->revision(), m.scriptRootId, scriptLists);

    // リストの整数レンジ: 初期要素と全ストアが整数リテラルのリストだけ
    // [lo,hi] を持つ。範囲外読みは ""→0 になるので 0 で広げる。
    // 空リスト＋ストアなしは [0,0]（常に範囲外→常に 0）。
    // 変数読みのストアがあるリストは対象外（範囲が分からない）。
    // XYO_MLIR_NOITEMRANGE=1 で無効化（A/B 用）。
    static const bool noItemRange = [] {
        const char* e = std::getenv("XYO_MLIR_NOITEMRANGE");
        return e && e[0] == '1';
    }();
    std::vector<uint8_t> literalOnly(n, 1);  // 全ストアが整数リテラル
    std::vector<uint8_t> intStores(n, 1);    // 全ストアが整数証明可能
    std::vector<int64_t> storeLo(n, 0), storeHi(n, 0);
    for (const auto& w : pf.writes) {
        if (w.kind != Kind::ListStore) continue;
        if (!w.expr.possible) intStores[w.id] = 0;
        if (!w.literal) {
            literalOnly[w.id] = 0;
            continue;
        }
        storeLo[w.id] = std::min(storeLo[w.id], w.lit);
        storeHi[w.id] = std::max(storeHi[w.id], w.lit);
    }
    // 要素走査の結果は同じ解析内で使い回す（レンジと整数値リストの両方が
    // 同じ全要素走査を必要とする）。
    struct Scan { bool ok; int64_t lo, hi; };
    std::unordered_map<const SList*, Scan> scans;
    const auto scan = [&](const SList& list) -> const Scan& {
        const auto [it, fresh] = scans.try_emplace(&list);
        if (fresh)
            it->second.ok =
                scanIntList(list, &it->second.lo, &it->second.hi);
        return it->second;
    };
    std::vector<uint8_t> intLists(n, 0);
    if (!noItemRange)
        for (Target* t : runtime.targets) {
            if (!t) continue;
            for (const auto& [vid, var] : t->variables) {
                if (var.type != Variable::kListType || !var.list ||
                    var.isCloud)
                    continue;
                const uint32_t id = pf.find(vid);
                if (id == kNoId) {
                    if (!allLists) continue;
                } else if (!literalOnly[id] ||
                           (!allLists && !scriptLists[id] &&
                            !pf.listInIntExpr[id])) {
                    continue;
                }
                const Scan& s = scan(*var.list);
                if (!s.ok) continue;
                int64_t lo = std::min<int64_t>(s.lo, 0);
                int64_t hi = std::max<int64_t>(s.hi, 0);
                if (id != kNoId) {
                    lo = std::min(lo, storeLo[id]);
                    hi = std::max(hi, storeHi[id]);
                    intLists[id] = 1;
                }
                m.intListRanges[vid] = {lo, hi};
            }
        }

    // clean fixpoint: 全書き込みがリテラル整数・四則・mod・round・clean
    // 変数読みから成る変数だけが残る。clean 変数への書き込みは実行順序・
    // スレッド交錯によらず整数を保つ（初期値整数＋各書き込みが整数保存）。
    // 変数 id はプロジェクト全体で一意なので、全ターゲットの書き込みを
    // 見れば「誰が書くか」を正しく数えられる。
    std::vector<uint8_t> clean(n, 0);
    for (const std::string& vid : m.intEligibleVars)
        if (const uint32_t id = pf.find(vid); id != kNoId) clean[id] = 1;
    const auto isInt = [&](const ProjectFacts::IntExpr& e) {
        if (!e.possible) return false;
        for (uint32_t v : e.vars) if (!clean[v]) return false;
        for (uint32_t l : e.lists) if (!intLists[l]) return false;
        return true;
    };
    // for_each の添字代入は要素型が不定（文字列があり得る）なので、
    // clean には入れない（読み側の信頼を広げない）。
    for (const auto& w : pf.writes)
        if (w.kind == Kind::ForEach) clean[w.id] = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& w : pf.writes) {
            if (w.kind != Kind::Set && w.kind != Kind::Change) continue;
            if (!clean[w.id] || isInt(w.expr)) continue;
            clean[w.id] = 0;
            changed = true;
        }
    }

    // 「非整数になり得る書き込み」を変数ごとに数え、そのブロックへ到達
    // し得る実行ルート（トップレベル hat）を添える。promoter がループ内の
    // 内訳と突き合わせ、交錯し得る外側の書き込みがあれば整数化しない。
    // clone は同じ Blocks を共有するので、ターゲット数だけ重ねて数える。
    // ルートは異なる 2 件で飽和させる（「自分だけか」の判定に十分）。
    for (const auto& w : pf.writes) {
        if (w.kind != Kind::Set && w.kind != Kind::Change) continue;
        if (isInt(w.expr)) continue;
        const std::string& vid = pf.names[w.id];
        m.intNonLiteralWrites[vid] += view.sharers[w.blocks];
        auto& roots = m.intNonLiteralWriteRoots[vid];
        for (uint32_t r : w.roots)
            if (r != kNoId && roots.size() < 2) roots.insert(pf.names[r]);
    }

    // 整数値のみを持つリスト（NaN チェック省略用）。初期要素が全て整数
    // かつ全ストアが整数証明可能なら登録する。intListRanges より緩い
    // （変数 append を許す、範囲は追跡しない）。印を付ける先はこの
    // スクリプトの list.ptr だけなので、参照しないリストは調べない。
    for (const auto& w : pf.writes)
        if (w.kind == Kind::ListStore && intStores[w.id] && !isInt(w.expr))
            intStores[w.id] = 0;
    for (Target* t : runtime.targets) {
        if (!t) continue;
        for (const auto& [vid, var] : t->variables) {
            if (var.type != Variable::kListType || !var.list || var.isCloud)
                continue;
            const uint32_t id = pf.find(vid);
            if (id == kNoId ? !allLists
                            : !intStores[id] ||
                                  (!allLists && !scriptLists[id]))
                continue;
            if (scan(*var.list).ok) m.intValuedLists.insert(vid);
        }
    }

    // 書き込みが 1 つも無い（表に無い）適格変数は自明に clean。
    for (const std::string& vid : m.intEligibleVars) {
        const uint32_t id = pf.find(vid);
        if (id == kNoId || clean[id]) m.intCleanVars.insert(vid);
    }
    if (debug) {
        std::string vs, ls, iv;
        for (const auto& id : m.intCleanVars) { vs += id; vs += " "; }
        for (const auto& [id, box] : m.intListRanges) {
            ls += id + "[" + std::to_string(box.first) + "," +
                  std::to_string(box.second) + "] ";
        }
        for (const auto& id : m.intValuedLists) { iv += id; iv += " "; }
        std::fprintf(stderr,
                     "[mlir-int] clean vars=[%s] lists=[%s] intValued=[%s]\n",
                     vs.c_str(), ls.c_str(), iv.c_str());
    }
}

/// LLVM 非依存バックエンド向け公開ラッパ（frontend.hpp 宣言）。
/// 実体はこのファイルの computeIntEligibility/computeNumericTypes。
void computeIntEligibilityForBackend(Runtime& runtime, Target* target,
                                     Blocks* blocks, Module& m) {
    ensureRuntimeEvalHooks();
    computeIntEligibility(runtime, target, blocks, m);
}
void computeNumericTypesForBackend(Runtime& runtime, Target* target,
                                   Blocks* blocks, Module& m) {
    ensureRuntimeEvalHooks();
    computeNumericTypes(runtime, target, blocks, m);
}

namespace detail {
std::atomic<int> g_force{-1};
std::atomic<uint64_t> g_compiled{0};
std::atomic<uint64_t> g_fallback{0};
std::mutex g_dumpMutex;
std::string g_lastDump;

bool truthful(const char* s) {
    if (!s || !*s) return false;
    return std::strcmp(s, "0") != 0 && std::strcmp(s, "off") != 0 &&
           std::strcmp(s, "false") != 0 && std::strcmp(s, "no") != 0;
}

bool traceEnabled() {
    static const bool on = truthful(std::getenv("XYO_MLIR_TRACE"));
    return on;
}

void trace(const char* fmt, ...) {
    if (!traceEnabled()) return;
    va_list ap;
    va_start(ap, fmt);
    std::fputs("[mlir] ", stderr);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}
} // namespace detail

void setForceEnabled(int value) {
    detail::g_force.store(value, std::memory_order_relaxed);
}

namespace {
/// ユーザーが `XYO_MLIR` / `XYO_JIT_MLIR` を明示したか。
bool explicitMlirEnv() {
    return std::getenv("XYO_MLIR") != nullptr ||
           std::getenv("XYO_JIT_MLIR") != nullptr;
}
}  // namespace

bool isEnabled() {
    const int forced = detail::g_force.load(std::memory_order_relaxed);
    if (forced >= 0) return forced != 0;
    // 非 Mega の Eager ティアでは既定で MLIR を使わない。Mega プリセット
    // 下は compat 層の yield 標記修正（general_bcastwait）で既定 ON。
    // 明示的に `XYO_MLIR`/`XYO_JIT_MLIR` を渡した場合は従う。
    if (!explicitMlirEnv() && jitMode() == JitMode::Eager &&
        !megaPresetRequested())
        return false;
    const char* e = std::getenv("XYO_MLIR");
    if (!e) e = std::getenv("XYO_JIT_MLIR");
    // 既定で有効。`XYO_MLIR=0`（または `XYO_JIT_MLIR=0`）で従来の
    // codegen に戻せる。未対応 opcode・検証失敗・lowering 失敗では
    // tryEmitScript が false を返し、従来経路がそのまま走る
    // （フォールバックは常に安全側）。
    if (!e) return true;
    return detail::truthful(e);
}

uint64_t compiledScripts() {
    return detail::g_compiled.load(std::memory_order_relaxed);
}
uint64_t fallbackScripts() {
    return detail::g_fallback.load(std::memory_order_relaxed);
}

std::string lastDump() {
    std::lock_guard<std::mutex> lock(detail::g_dumpMutex);
    return detail::g_lastDump;
}

} // namespace xyo::mlir
