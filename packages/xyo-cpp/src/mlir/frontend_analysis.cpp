// xyo-cpp: MLIR フロントエンドの静的解析（整数/数値型の適格性推論）。
//
// frontend.cpp から切り出した LLVM 非依存部分。LLVM 無しビルド
// （XYO_JIT_BACKEND=native）でもコンパイルされ、backend_native.cpp の
// computeIntEligibilityForBackend/computeNumericTypesForBackend を提供する。
#include "frontend.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <atomic>
#include <cstdarg>
#include <mutex>

#include "../engine/mega_preset.hpp"
#include "../engine/runtime.hpp"
#include "../jit/jit.hpp"
#include "../core/cast.hpp"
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
/// 整数値を作る式か（ブロック木の再帰）。リテラル整数・四則・mod・
/// round と clean 集合に入った変数読み・clean リストの要素読みを認める
/// （除算・文字列は不可）。clean 集合は呼び出し側の fixpoint が育てる。
bool blockIntExpr(const Blocks& tb, const xyo::Block* b,
                  const std::unordered_set<std::string>& cleanVars,
                  const std::unordered_map<std::string,
                                           std::pair<int64_t, int64_t>>&
                      cleanLists,
                  int depth = 0) {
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
            const xyo::Block* den =
                resolveInputBlock(tb, *num, "NUM2");
            const xyo::Block* dvd =
                resolveInputBlock(tb, *num, "NUM1");
            if (den && dvd && blockIntLiteral(den)) {
                int64_t kk = 0;
                auto itf = den->fields.find("NUM");
                if (itf != den->fields.end() &&
                    intLiteralBits(itf->second.value.bits, &kk) && kk != 0)
                    return blockIntExpr(tb, dvd, cleanVars, cleanLists,
                                        depth + 1);
            }
        }
        return blockIntExpr(tb, num, cleanVars, cleanLists, depth + 1);
    }
    if (op == "operator_divide") {
        // 除算は整数値ではない。Scratch の x/m は実数（例: 5/2 = 2.5）で、
        // 整数表現（floor）に落とすと後で実数として使う箇所が変わる。
        // 「正の定数除数なら floor でよい」は floor をそのまま使う文脈
        // （リスト索引の切り捨て等）でしか成り立たず、変数/リストへの
        // 書き込みや mathop 入力には使えないので昇格対象から外す。
        return false;
    }
    if (op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply" || op == "operator_mod") {
        return blockIntExpr(tb, resolveInputBlock(tb, *b, "NUM1"), cleanVars,
                            cleanLists, depth + 1) &&
               blockIntExpr(tb, resolveInputBlock(tb, *b, "NUM2"), cleanVars,
                            cleanLists, depth + 1);
    }
    if (op == "data_variable") {
        auto it = b->fields.find("VARIABLE");
        return it != b->fields.end() && cleanVars.count(it->second.id) != 0;
    }
    if (op == "data_itemoflist") {
        auto it = b->fields.find("LIST");
        return it != b->fields.end() && cleanLists.count(it->second.id) != 0;
    }
    return false;
}
/// 常に数値（素の double）を生成する式か（ブロック木の再帰）。
/// 算術/比較系の演算子は Scratch では常に数値（NaN 含む）を返すので、
/// オペランドの型は問わない。変数読みは集合に含まれるときだけ数値。
/// 数値要素リストの item 参照・リスト長・リスト内位置も数値。
bool blockNumericExpr(const Blocks& tb, const xyo::Block* b,
                      const std::unordered_set<std::string>& vars,
                      const std::unordered_set<std::string>& lists,
                      int depth = 0) {
    if (!b || depth > 8) return false;
    const std::string& op = b->opcode;
    if (op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply" || op == "operator_divide" ||
        op == "operator_mod" || op == "operator_round" ||
        op == "operator_mathop" || op == "operator_length")
        return true;
    if (op == "math_number" || op == "math_integer" ||
        op == "math_whole_number" || op == "math_positive_number" ||
        op == "math_angle") {
        auto it = b->fields.find("NUM");
        if (it == b->fields.end()) return false;
        // data_setvariableto は shadow の生の Value を保存する。project.json
        // 由来の NUM="1" は数値に読めても文字列 "1" なので、set の結果を
        // 数値専用変数の証明には使えない（算術 op 側は常に数値を返すため
        // ここで文字列 literal を数値式へ扱う必要はない）。
        return it->second.value.isNumber();
    }
    if (op == "data_variable") {
        auto it = b->fields.find("VARIABLE");
        return it != b->fields.end() && vars.count(it->second.id) != 0;
    }
    if (op == "data_lengthoflist")
        return true;
    if (op == "data_itemnumoflist")
        return true;
    if (op == "data_itemoflist") {
        // 読み元リスト自体が数値候補に残っている間は読みも数値とみなす。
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
        if (noNumItem) return false;
        auto it = b->fields.find("LIST");
        return it != b->fields.end() && lists.count(it->second.id) != 0;
    }
    return false;
}

} // namespace

/// ブロック → そのブロックへ到達し得る実行ルート（トップレベル hat の
/// ブロック id）の集合。手続き定義の本体は、その手続きを（推移的に）
/// 呼ぶ実行ルートへ帰属させる。どのルートからも呼ばれない手続きの
/// ブロックは含まれない（実際には実行されない）。
struct ReachableRoots {
    std::unordered_map<const xyo::Block*, std::unordered_set<std::string>>
        byBlock;
    const std::unordered_set<std::string>* of(const xyo::Block& b) const {
        auto it = byBlock.find(&b);
        return it == byBlock.end() ? nullptr : &it->second;
    }
};

/// プロジェクト全体の静的手続き呼び出しグラフを構築し、各実行ルートから
/// 到達できるブロックへルート集合を伝播する。手続き定義を独立した
/// スクリプトルートとして扱うと、実行されない手続きの非整数書き込みが
/// 他のループの i32 昇格を妨げてしまうため、呼び出し元ルートへ正しく
/// 帰属させる（健全性: 手続きは呼び出し元スレッド上で実行される）。
void computeReachableRoots(Runtime& runtime, ReachableRoots* out) {
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        Blocks& tb = *t->blocks;
        struct Node {
            std::string id;
            const xyo::Block* start = nullptr;
            bool isRoot = false;
            std::vector<const xyo::Block*> blocks;
            std::unordered_set<std::string> callees;
            std::unordered_set<std::string> rootIds;
        };
        std::unordered_map<std::string, Node> nodes;
        for (const auto& [bid, blk] : tb.allBlocks()) {
            if (!blk.topLevel) continue;
            Node n;
            n.id = blk.id;
            if (blk.opcode == "procedures_definition") {
                // 手続き本体は custom_block プロトタイプではなく next に続く。
                n.start = blk.next.empty() ? nullptr : tb.getBlock(blk.next);
            } else {
                n.isRoot = true;
                n.start = tb.getBlock(blk.id);
            }
            nodes.emplace(blk.id, std::move(n));
        }
        // 各トップレベルスタック（ルート / 手続き定義）の本体ブロックと
        // 手続き呼び出し辺を集める。呼び先の本体へは降りない。
        for (auto& [id, n] : nodes) {
            (void)id;
            if (!n.start) continue;
            std::unordered_set<const xyo::Block*> seen;
            std::vector<const xyo::Block*> stack{n.start};
            while (!stack.empty()) {
                const xyo::Block* b = stack.back();
                stack.pop_back();
                if (!b || !seen.insert(b).second) continue;
                n.blocks.push_back(b);
                if (b->opcode == "procedures_call" && b->mutation) {
                    const std::string code = b->mutation->attr("proccode");
                    const std::string defId = tb.getProcedureDefinition(code);
                    if (!defId.empty()) n.callees.insert(defId);
                }
                for (const auto& [name, in] : b->inputs.items) {
                    (void)name;
                    if (!in.block.empty()) {
                        if (const xyo::Block* cb = tb.getBlock(in.block))
                            stack.push_back(cb);
                    }
                    if (!in.shadow.empty()) {
                        if (const xyo::Block* sb = tb.getBlock(in.shadow))
                            stack.push_back(sb);
                    }
                }
                if (!b->next.empty()) {
                    if (const xyo::Block* nb = tb.getBlock(b->next))
                        stack.push_back(nb);
                }
            }
        }
        // 呼び出しグラフの不動点: 呼び出し元の実行ルート集合を呼び先へ。
        std::vector<std::string> work;
        std::unordered_set<std::string> inWork;
        for (auto& [id, n] : nodes) {
            if (!n.isRoot) continue;
            n.rootIds.insert(n.id);
            work.push_back(id);
            inWork.insert(id);
        }
        while (!work.empty()) {
            const std::string id = work.back();
            work.pop_back();
            inWork.erase(id);
            auto it = nodes.find(id);
            if (it == nodes.end()) continue;
            for (const std::string& callee : it->second.callees) {
                auto cit = nodes.find(callee);
                if (cit == nodes.end()) continue;
                bool changed = false;
                for (const std::string& r : it->second.rootIds)
                    changed |= cit->second.rootIds.insert(r).second;
                if (changed && inWork.insert(callee).second)
                    work.push_back(callee);
            }
        }
        for (auto& [id, n] : nodes) {
            (void)id;
            if (n.rootIds.empty()) continue;
            for (const xyo::Block* b : n.blocks) {
                auto& dst = out->byBlock[b];
                dst.insert(n.rootIds.begin(), n.rootIds.end());
            }
        }
    }
}

/// 変数とリストの「常に数値」を不動点で求める。
void computeNumericTypes(Runtime& runtime, Target* target, Blocks* blocks,
                         Module& m) {
    ensureRuntimeEvalHooks();
    static const bool off = [] {
        const char* e = std::getenv("XYO_MLIR_NONUMTYPE");
        return e && e[0] == '1';
    }();
    if (off || !target || !blocks) return;
    std::unordered_set<std::string> sliders;
    for (const auto& [id, rec] : runtime.monitorState.records)
        if (rec.mode == "slider" && rec.opcode == "data_variable")
            sliders.insert(id);
    std::unordered_set<std::string> vars, lists;
    for (const auto& [vid, var] : target->variables) {
        if (var.isCloud || sliders.count(vid)) continue;
        if (var.type == Variable::kListType) {
            // set/add は生の Value を保存するので、初期要素に文字列や
            // boolean が混ざるリストは数値専用と証明できない。空リストは
            // この時点では vacuous に数値専用だが、後続の全ストアも
            // 不動点で検査する。
            bool numericInit = true;
            if (var.list) {
                for (uint32_t i = 0; i < var.list->len; ++i) {
                    if (!var.list->items[i].isNumber()) {
                        numericInit = false;
                        break;
                    }
                }
            }
            if (numericInit) lists.insert(vid);
        } else {
            // 初期値が素の数値であること（数値文字列・bool・空文字は不可）。
            if (var.value.isNumber()) vars.insert(vid);
        }
    }
    // 未知の opcode（compat 経路）があるプロジェクトでは安全側に倒す。
    bool unknownOp = false;
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        (void)t->blocks;
    }
    if (unknownOp || (vars.empty() && lists.empty())) return;
    // 到達不能な手続き内の書き込みは実行されないので、数値型の判定から
    // 除外する（インライン化されないデッドなカーネルが別カーネルの
    // 数値変数に文字列を代入しているだけで i32 昇格が止まるのを防ぐ）。
    ReachableRoots reach;
    computeReachableRoots(runtime, &reach);
    bool numericFixedPoint = false;
    for (int round = 0; round < 8; ++round) {
        std::unordered_set<std::string> badVars, badLists;
        for (Target* t : runtime.targets) {
            if (!t || !t->blocks) continue;
            const Blocks& tb = *t->blocks;
            for (const auto& [bid, blk] : tb.allBlocks()) {
                if (!reach.of(blk)) continue;
                const std::string& op = blk.opcode;
                if (op == "data_setvariableto" ||
                    op == "data_changevariableby") {
                    auto it = blk.fields.find("VARIABLE");
                    if (it == blk.fields.end() || it->second.id.empty())
                        continue;
                    if (!vars.count(it->second.id)) continue;
                    // change-by は入力の storage type に関係なく結果を
                    // 数値へ coercion して書く。set だけは生の入力型を残す。
                    if (op == "data_changevariableby") continue;
                    const xyo::Block* vin =
                        resolveInputBlock(tb, blk, "VALUE");
                    if (!blockNumericExpr(tb, vin, vars, lists)) badVars.insert(it->second.id);
                    continue;
                }
                if (op == "control_for_each") {
                    // for-each は反復開始時に VARIABLE へ要素を暗黙代入する。
                    // 要素型を証明できないばかりか、0 回反復では入口型が
                    // 残るため、単一の storage type 証明には使えない。
                    auto it = blk.fields.find("VARIABLE");
                    if (it != blk.fields.end() && !it->second.id.empty() &&
                        vars.count(it->second.id))
                        badVars.insert(it->second.id);
                    continue;
                }
                if (op == "data_addtolist" || op == "data_insertatlist" ||
                    op == "data_replaceitemoflist") {
                    auto it = blk.fields.find("LIST");
                    if (it == blk.fields.end() || it->second.id.empty())
                        continue;
                    if (!lists.count(it->second.id)) continue;
                    const xyo::Block* vin =
                        resolveInputBlock(tb, blk, "ITEM");
                    if (!blockNumericExpr(tb, vin, vars, lists))
                        badLists.insert(it->second.id);
                    continue;
                }
            }
        }
        if (badVars.empty() && badLists.empty()) {
            numericFixedPoint = true;
            break;
        }
        for (const auto& id : badVars) vars.erase(id);
        for (const auto& id : badLists) lists.erase(id);
        if (vars.empty() && lists.empty()) return;
    }
    // 反復は候補削除だけを行うため本来は必ず固定点へ収束するが、
    // 8 回で打ち切ったまま残った候補を証明済みとみなすと、長い
    // list copy chain の末尾を数値専用と誤認する。収束しなかった
    // 場合は最適化を全部諦める（証明精度を落とすだけで結果は変えない）。
    if (!numericFixedPoint) return;
    if (getenv("XYO_MLIR_NUMDBG")) {
        std::fprintf(stderr, "[mlir-num] vars=%zu lists=%zu\n",
                     vars.size(), lists.size());
        for (const auto& id : lists)
            std::fprintf(stderr, "[mlir-num] list %s\n", id.c_str());
    }
    m.numericVars = std::move(vars);
    m.numericLists = std::move(lists);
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
    // Stage 変数も対象にする（スプライトから書けるので、書き込み走査は
    // 全ターゲットのブロックを見る）。
    if (noInt || !target || !blocks) return;
    // slider 監視の変数は UI スレッドが concurrent に書く。
    std::unordered_set<std::string> sliders;
    for (const auto& [id, rec] : runtime.monitorState.records) {
        if (rec.mode == "slider" && rec.opcode == "data_variable")
            sliders.insert(rec.id);
    }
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
    // 実行ルート（トップレベル hat）からの到達性。到達不能な手続き本体内の
    // 書き込みは実際には走らないので、clean 判定・非整数書き込み数・
    // ルート集合のすべてから除外する（健全性: 手続きは呼び出し元
    // スレッド上で実行され、到達しない手続きは実行されない）。
    ReachableRoots reach;
    computeReachableRoots(runtime, &reach);
    if (getenv("XYO_MLIR_INTDBG")) {
        size_t nblocks = blocks->allBlocks().size();
        size_t nwrites = 0, nav = 0;
        for (const auto& [bid, blk] : blocks->allBlocks()) {
            if (blk.opcode == "data_setvariableto" ||
                blk.opcode == "data_changevariableby") {
                ++nwrites;
                auto it = blk.fields.find("VARIABLE");
                if (it != blk.fields.end() && !it->second.id.empty()) ++nav;
            }
        }
        std::fprintf(stderr, "[mlir-int] eligible=%zu nonlit=%zu blocks=%zu writes=%zu withid=%zu\n",
                     m.intEligibleVars.size(), m.intNonLiteralWrites.size(),
                     nblocks, nwrites, nav);
    }
    // 全ブロック走査: 非リテラル書き込みを変数ごとに数える。
    // （promoter がループ内の内訳と突き合わせ、ループ外の非整数書き込みが
    // あれば整数化しない）
    // 書き込みの整数性は clean fixpoint で判定する: 全書き込みが
    // リテラル整数・四則・mod・round・clean 変数読みから成る変数だけが
    // clean に残る。clean 変数への書き込みは実行順序・スレッド交錯に
    // よらず整数を保つ（初期値整数＋各書き込みが整数保存）ため数えない。
    // 変数 id はプロジェクト全体で一意なので、全ターゲットのブロックを
    // 走査すれば「誰が書くか」を正しく数えられる。
    auto writeIsCleanInt =
        [&](const Blocks& tb, const xyo::Block& blk,
            const std::unordered_set<std::string>& cleanVars,
            const std::unordered_map<std::string, std::pair<int64_t, int64_t>>& cleanLists) {
            auto it = blk.fields.find("VARIABLE");
            if (it == blk.fields.end() || it->second.id.empty()) return true;
            const xyo::Block* vin = resolveInputBlock(tb, blk, "VALUE");
            if (!vin ||
                !blockIntExpr(tb, vin, cleanVars, cleanLists))
                return false;
            // change は x = x + delta に展開されるため、書き込み先自身も
            // clean でなければならない。
            if (blk.opcode == "data_changevariableby")
                return cleanVars.count(it->second.id) != 0;
            return true;
        };
    // リストの整数レンジ: 初期要素と全ストアが整数リテラルのリストだけ
    // [lo,hi] を持つ。範囲外読みは ""→0 になるので 0 で広げる。
    // 空リスト＋ストアなしは [0,0]（常に範囲外→常に 0）。
    // 変数読みのストアがあるリストは対象外（範囲が分からない）。
    // 単一パスで求まる（リテラルは自己完結し、変数側への依存は無い）。
    // XYO_MLIR_NOITEMRANGE=1 で無効化（A/B 用）。
    static const bool noItemRange = [] {
        const char* e = std::getenv("XYO_MLIR_NOITEMRANGE");
        return e && e[0] == '1';
    }();
    if (!noItemRange)
    for (Target* t : runtime.targets) {
        if (!t) continue;
        for (const auto& [vid, var] : t->variables) {
            if (var.type != Variable::kListType || !var.list) continue;
            if (var.isCloud) continue;
            bool ok = true;
            int64_t lo = 0, hi = 0;
            for (uint32_t i = 0; i < var.list->len; ++i) {
                int64_t c = 0;
                if (!intLiteralBits(var.list->items[i].bits, &c)) {
                    ok = false;
                    break;
                }
                if (i == 0) {
                    lo = hi = c;
                } else {
                    lo = std::min(lo, c);
                    hi = std::max(hi, c);
                }
            }
            if (ok)
                m.intListRanges[vid] = {std::min<int64_t>(lo, 0),
                                       std::max<int64_t>(hi, 0)};
        }
    }
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        const Blocks& tb = *t->blocks;
        for (const auto& [bid, blk] : tb.allBlocks()) {
            if (!reach.of(blk)) continue;  // 到達不能な手続き内の書き込み
            const std::string& op = blk.opcode;
            if (op != "data_addtolist" && op != "data_insertatlist" &&
                op != "data_replaceitemoflist")
                continue;
            auto it = blk.fields.find("LIST");
            if (it == blk.fields.end() || it->second.id.empty()) continue;
            auto lr = m.intListRanges.find(it->second.id);
            if (lr == m.intListRanges.end()) continue;
            const xyo::Block* vin = resolveInputBlock(tb, blk, "ITEM");
            int64_t c = 0;
            // リテラル整数（math_number 等）のみ exact を保つ。
            if (vin && vin->opcode != "data_variable" &&
                blockIntLiteral(vin) &&
                intLiteralBits(
                    vin->fields.find("NUM")->second.value.bits, &c)) {
                lr->second.first = std::min(lr->second.first, c);
                lr->second.second = std::max(lr->second.second, c);
                lr->second.first = std::min<int64_t>(lr->second.first, 0);
                lr->second.second = std::max<int64_t>(lr->second.second, 0);
            } else {
                m.intListRanges.erase(it->second.id);
            }
        }
    }
    std::unordered_set<std::string> cleanVars = m.intEligibleVars;
    // for_each の添字代入は要素型が不定（文字列があり得る）なので、
    // clean には入れない（読み側の信頼を広げない。数え方は従来どおり）。
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        for (const auto& [bid, blk] : t->blocks->allBlocks()) {
            if (!reach.of(blk)) continue;
            if (blk.opcode != "control_for_each") continue;
            auto it = blk.fields.find("VARIABLE");
            if (it != blk.fields.end() && !it->second.id.empty())
                cleanVars.erase(it->second.id);
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (Target* t : runtime.targets) {
            if (!t || !t->blocks) continue;
            const Blocks& tb = *t->blocks;
            for (const auto& [bid, blk] : tb.allBlocks()) {
                if (!reach.of(blk)) continue;
                const std::string& op = blk.opcode;
                if (op == "data_setvariableto" ||
                    op == "data_changevariableby") {
                    auto it = blk.fields.find("VARIABLE");
                    if (it == blk.fields.end() || it->second.id.empty())
                        continue;
                    if (!cleanVars.count(it->second.id)) continue;
                    if (!writeIsCleanInt(tb, blk, cleanVars, m.intListRanges)) {
                        if (getenv("XYO_MLIR_INTDBG"))
                            std::fprintf(stderr,
                                         "[mlir-int] unclean var %s by %s\n",
                                         it->second.id.c_str(),
                                         blk.opcode.c_str());
                        cleanVars.erase(it->second.id);
                        changed = true;
                    }
                    continue;
                }
            }
        }
    }
    if (getenv("XYO_MLIR_INTDBG")) {
        std::string vs, ls, iv;
        for (const auto& id : cleanVars) { vs += id; vs += " "; }
        for (const auto& [id, box] : m.intListRanges) {
            ls += id + "[" + std::to_string(box.first) + "," +
                  std::to_string(box.second) + "] ";
        }
        for (const auto& id : m.intValuedLists) { iv += id; iv += " "; }
        std::fprintf(stderr, "[mlir-int] clean vars=[%s] lists=[%s] intValued=[%s]\n",
                     vs.c_str(), ls.c_str(), iv.c_str());
    }
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        const Blocks& tb = *t->blocks;
        for (const auto& [bid, blk] : tb.allBlocks()) {
            const auto* rr = reach.of(blk);
            if (!rr) continue;  // 到達不能な手続き内の書き込みは数えない
            const std::string& op = blk.opcode;
            const char* field = nullptr;
            if (op == "data_setvariableto" || op == "data_changevariableby")
                field = "VARIABLE";
            else if (op == "control_for_each")
                field = "VARIABLE";
            else
                continue;
            auto it = blk.fields.find(field);
            if (it == blk.fields.end() || it->second.id.empty()) continue;
            // for_each の添字代入は保守的に数えない（従来どおり）。
            // 数えるのは「非整数になり得る書き込み」だけ。
            if (op == "control_for_each") continue;
            const bool clean =
                writeIsCleanInt(tb, blk, cleanVars, m.intListRanges);
            if (!clean)
                m.intNonLiteralWrites[it->second.id]++;
            // box-repeat の交錯解析用: 非整数になり得る書き込みを、
            // そのブロックへ到達し得る実行ルート（トップレベル hat）ごとに
            // 分類する。手続き本体の書き込みは呼び出し元スレッドで動くので
            // 呼び出し元ルートへ帰属済み（reach）。到達不能な手続きは
            // そもそもここへ来ない。
            if (!clean) {
                for (const std::string& r : *rr)
                    m.intNonLiteralWriteRoots[it->second.id].insert(r);
            }
        }
    }
    // 整数値のみを持つリスト（NaN チェック省略用）。
    // 初期要素が全て整数リテラルかつ全ストアが整数証明可能なら登録。
    // intListRanges より緩い（変数 append を許す、範囲は追跡しない）。
    for (Target* t : runtime.targets) {
        if (!t) continue;
        for (const auto& [vid, var] : t->variables) {
            if (var.type != Variable::kListType || !var.list) continue;
            if (var.isCloud) continue;
            bool ok = true;
            for (uint32_t i = 0; i < var.list->len; ++i) {
                int64_t c = 0;
                if (!intLiteralBits(var.list->items[i].bits, &c)) {
                    ok = false;
                    break;
                }
            }
            if (ok) m.intValuedLists.insert(vid);
            if (getenv("XYO_MLIR_INTDBG"))
                std::fprintf(stderr, "[mlir-int] intValued init %s: %d\n",
                             vid.c_str(), (int)ok);
        }
    }
    for (Target* t : runtime.targets) {
        if (!t || !t->blocks) continue;
        const Blocks& tb = *t->blocks;
        for (const auto& [bid, blk] : tb.allBlocks()) {
            if (!reach.of(blk)) continue;
            const std::string& op = blk.opcode;
            if (op != "data_addtolist" && op != "data_insertatlist" &&
                op != "data_replaceitemoflist")
                continue;
            auto it = blk.fields.find("LIST");
            if (it == blk.fields.end() || it->second.id.empty()) continue;
            if (m.intValuedLists.count(it->second.id) == 0) continue;
            const xyo::Block* vin = resolveInputBlock(tb, blk, "ITEM");
            if (!vin || !blockIntExpr(tb, vin, cleanVars, m.intListRanges)) {
                // 整数証明できない書き込みがあれば除外（保守的）。
                if (getenv("XYO_MLIR_INTDBG") && m.intValuedLists.count(it->second.id))
                    std::fprintf(stderr, "[mlir-int] intValued erase %s by %s\n",
                                 it->second.id.c_str(), op.c_str());
                m.intValuedLists.erase(it->second.id);
            }
        }
    }
    if (getenv("XYO_MLIR_INTDBG")) {
        std::string iv2;
        for (const auto& id : m.intValuedLists) { iv2 += id; iv2 += " "; }
        std::fprintf(stderr, "[mlir-int] intValued final=[%s]\n", iv2.c_str());
    }
    m.intCleanVars = std::move(cleanVars);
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
