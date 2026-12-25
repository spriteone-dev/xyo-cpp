// xyo-mir: MLIR 風 IR の pass（canonicalize / CSE / DCE / 数値 SSA 昇格）。
//
// スタンドアロン版（ランタイム / GC / LLVM 非依存）。定数畳み込みは
// EvalHooks（dialect_ir.hpp）経由で行う。ホストが実ランタイムの評価器を
// 登録すれば fold 結果と実行結果を一致させられる。未登録時は純粋既定
// 実装（数値・真偽値・空文字列のみ正確、ヒープ文字列は番兵で保守的）。
#include "xyo_mir/dialect_ir.hpp"
#include "xyo_mir/int128_compat.hpp"
#include "xyo_mir/value_bits.hpp"
#include "dialect_util.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>


namespace xyo::mir::dialect {
namespace {

// 定数畳み込み用評価器。ホスト登録済みの EvalHooks へ委譲する
// （既定は dialect_ir.cpp の純粋実装で常時埋まっている）。フックが
// null の場合は番兵/0 を返し、呼び出し側のガードで畳み込みを諦める。
inline uint64_t xyo_add(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.add ? h.add(a, b) : xyo::mir::val::kUndefined;
}
inline uint64_t xyo_sub(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.sub ? h.sub(a, b) : xyo::mir::val::kUndefined;
}
inline uint64_t xyo_mul(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.mul ? h.mul(a, b) : xyo::mir::val::kUndefined;
}
inline uint64_t xyo_div(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.div ? h.div(a, b) : xyo::mir::val::kUndefined;
}
inline uint64_t xyo_mod(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.mod ? h.mod(a, b) : xyo::mir::val::kUndefined;
}
inline int32_t xyo_lt(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.lt ? h.lt(a, b) : 0;
}
inline int32_t xyo_gt(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.gt ? h.gt(a, b) : 0;
}
inline int32_t xyo_eq(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    return h.eq ? h.eq(a, b) : 0;
}
inline int32_t xyo_truthy(uint64_t a) {
    const auto& h = getEvalHooks();
    return h.truthy ? h.truthy(a) : 0;
}
inline double xyo_to_num(uint64_t a) {
    const auto& h = getEvalHooks();
    return h.to_num ? h.to_num(a) : 0.0;
}
inline int32_t xyo_int_exact_ok(uint64_t a, int32_t nonneg) {
    const auto& h = getEvalHooks();
    return h.int_exact_ok ? h.int_exact_ok(a, nonneg) : 0;
}
inline uint64_t xyo_num(double d) {
    const auto& h = getEvalHooks();
    return h.num ? h.num(d) : xyo::mir::val::numCanonicalBits(d);
}
inline double xyo_round(double d) {
    const auto& h = getEvalHooks();
    return h.round ? h.round(d) : 0.0;
}
inline uint64_t xyo_join(uint64_t a, uint64_t b) {
    const auto& h = getEvalHooks();
    // 純粋既定実装は確保できない場合 kUndefined を番兵として返す。
    return h.join ? h.join(a, b) : xyo::mir::val::kUndefined;
}

int64_t repeatTripCount(double c);

/// 定数ループ評価の追跡ログ（XYO_MLIR_FOLDDBG）。getenv は環境変数を線形に
/// 探すので、op ごとに呼ぶ場所では一度だけ読む。
bool foldDebug() {
    static const bool on = std::getenv("XYO_MLIR_FOLDDBG") != nullptr;
    return on;
}

bool blockTerminated(const Block& b) {
    return !b.ops.empty() && dialect::isTerminator(b.ops.back()->name);
}

/// Module 内の全 block（関数本体 + region 内）を外側から列挙する。
template <typename Fn>
void walkBlockTree(Block& b, Fn&& fn) {
    fn(b);
    for (Op* op : b.ops)
        for (auto& r : op->regions)
            for (auto& child : r->blocks) walkBlockTree(*child, fn);
}
template <typename Fn>
void walkBlocks(Module& m, Fn&& fn) {
    for (auto& f : m.functions()) walkBlockTree(*f.body, fn);
}

Op* insertBefore(Module& m, Block& b, size_t index, Op* op) {
    op->parent = &b;
    b.ops.insert(b.ops.begin() + static_cast<ptrdiff_t>(index), op);
    return op;
}

Op* insertAfter(Module& m, Block& b, size_t index, Op* op) {
    return insertBefore(m, b, index + 1, op);
}

void replaceAllUses(Module& m, Op* from, uint32_t fromIndex,
                    const Value& to) {
    m.forEachOp([&](Op& op) {
        for (auto& operand : op.operands)
            if (operand.op == from && operand.index == fromIndex)
                operand = to;
    });
}

/// 「この op の結果 0 は別の値で置き換えた」を溜め、使用側を訪ねたときに
/// 書き換える表。置換のたびに Module 全体を走査する replaceAllUses は
/// 「置換数 × op 数」になる。値の定義は使用より先に訪ねられる（外側の
/// block → 内側、block 内は前 → 後）ので、訪問時に引けば同じ結果になる。
/// 置換先は常に解決済みの値なので連鎖しない。
class PendingUses {
public:
    void replace(const Op* from, const Value& to) {
        const size_t id = static_cast<size_t>(from->debugId);
        if (to_.size() <= id) to_.resize(id + 1);
        to_[id] = to;
    }
    void rewrite(Op& op) const {
        if (to_.empty()) return;
        for (Value& v : op.operands) {
            if (!v.op || v.index != 0) continue;
            const size_t id = static_cast<size_t>(v.op->debugId);
            if (id < to_.size() && to_[id].valid()) v = to_[id];
        }
    }
    /// 訪問順の都合で残った使用（あれば）を片付ける。
    void finish(Module& m) const {
        if (to_.empty()) return;
        m.forEachOp([&](Op& op) { rewrite(op); });
    }

private:
    std::vector<Value> to_;
};

void eraseFromBlock(Block& b, Op* op) {
    b.ops.erase(std::remove(b.ops.begin(), b.ops.end(), op), b.ops.end());
}

Value makeConstant(Module& m, Type type, const char* name, AttrMap attrs) {
    return m.create(name, {}, {type}, std::move(attrs))->result(0);
}

Value makeBoxedConst(Module& m, uint64_t bits) {
    return makeConstant(m, Type::value(), "xyo.const",
                        {{"bits", Attr::integer(static_cast<int64_t>(bits))}});
}

bool constF64(Op* op, double* out) {
    const Attr* a = op->attr("d");
    if (!a || !a->isDouble()) return false;
    *out = a->d;
    return true;
}

bool constBits(Op* op, uint64_t* out) {
    const Attr* a = op->attr("bits");
    if (!a || !a->isInt()) return false;
    *out = static_cast<uint64_t>(a->i);
    return true;
}

bool isNumericBits(uint64_t bits) {
    return xyo::mir::val::isNumberBits(bits);
}

/// ヒープ文字列タグ付きで空文字列シングルトンでないビット列か
/// （ポインタ内容は不透明。SStr レイアウトには依存しない）。
bool isOpaqueHeapString(uint64_t bits) {
    return xyo::mir::val::isStringBits(bits) &&
           bits != xyo::mir::val::kEmptyStr;
}

/// ヒープ文字列の不透明ポインタ（`pinnedStrings` へ入れる用）。
/// 空文字列・非文字列・null ポインタでは nullptr。
void* heapStringPtr(uint64_t bits) {
    if (!isOpaqueHeapString(bits)) return nullptr;
    const uint64_t p = bits & xyo::mir::val::kPtrMask;
    return p != 0 ? reinterpret_cast<void*>(static_cast<uintptr_t>(p))
                  : nullptr;
}

/// opaque なヒープ文字列を const として埋め込み/pin してよいか。
/// スタンドアロン既定フックはヒープポインタを解釈できないため、
/// ホストが `int_literal_bits` を登録していない（= 解釈能力なし）間は
/// 保守的に拒否する（畳み込みを諦めるだけで意味論は壊れない）。
bool canPinHeapString(uint64_t bits) {
    if (heapStringPtr(bits) == nullptr) return false;
    if (getEvalHooks().int_literal_bits == nullptr) return false;
    return true;
}

double scratchMod(double n, double m) {
    double r = std::fmod(n, m);
    if (r / m < 0) r += m;
    return r;
}

// ======================================================= canonicalize ====

struct Folder {
    Module& m;
    PassStats* stats;
    uint64_t folded = 0;
    PendingUses pending{};

    // 現在の op を定数 op に差し替え、以降の使用を結果値へ向ける。
    bool replaceWith(Block& b, size_t index, Op* op, const Value& c) {
        c.op->parent = &b;
        b.ops[index] = c.op;
        pending.replace(op, c);
        ++folded;
        return true;
    }
    bool replaceWithBoxed(Block& b, size_t index, Op* op, uint64_t bits) {
        return replaceWith(b, index, op,
                           makeBoxedConst(m, bits));
    }
    bool replaceWithF64(Block& b, size_t index, Op* op, double d) {
        return replaceWith(b, index, op,
                           makeConstant(m, Type::f64(), "xyo.const.f64",
                                        {{"d", Attr::real(d)}}));
    }
    bool replaceWithBool(Block& b, size_t index, Op* op, bool v) {
        return replaceWith(b, index, op,
                           makeBoxedConst(m, v ? kTrueBits : kFalseBits));
    }
    static constexpr uint64_t kTrueBits = xyo::mir::val::kTrue;
    static constexpr uint64_t kFalseBits = xyo::mir::val::kFalse;

    void run(Block& b) {
        for (size_t i = 0; i < b.ops.size();) {
            Op* op = b.ops[i];
            pending.rewrite(*op);
            if (foldOp(b, i, op)) continue;  // op が定数に変わった
            ++i;
        }
    }

    bool foldOp(Block& b, size_t i, Op* op) {
        const OpName& n = op->name;
        // xyo.int_exact_ok(xyo.const) / (xyo.const.f64) はコンパイル時に
        // 確定できる。lower_llvm と同じ条件（素の非 -0.0 double・整数・
        // nonneg 時は [0,2^20]、それ以外は |v|<=2^20）で畳む。
        // 特にトリップ数の文字列リテラル（"10000" 等）は false と畳まれ、
        // int 昇格ループ全体が dead になるのを防ぐ。
        if (n == "xyo.int_exact_ok" && op->operands.size() == 1 &&
            op->operands[0].op) {
            Op* src = op->operands[0].op;
            uint64_t bits = 0;
            bool have = false;
            if (src->name == "xyo.const" && constBits(src, &bits))
                have = true;
            else if (src->name == "xyo.const.f64") {
                double d = 0;
                if (constF64(src, &d)) {
                    std::memcpy(&bits, &d, sizeof(bits));
                    have = true;
                }
            }
            if (have) {
                const bool nonNeg = op->attrInt("nonneg", 0) != 0;
                const bool ok = xyo_int_exact_ok(bits, nonNeg ? 1 : 0) != 0;
                // boolean 定数（raw 0/1）。int_exact_ok の結果は常に
                // and/if の i1 経路に載るので !xyo.value ボックスには
                // しない（lowerer の bool 正規化が i1 化する）。
                Value c = makeConstant(
                    m, Type::boolean(), "xyo.const",
                    {{"bits", Attr::integer(ok ? 1 : 0)}});
                return replaceWith(b, i, op, c);
            }
        }
        // 数値定数だけを対象にする（文字列/GC パスには触れない）。
        auto boxedNum = [&](size_t k, double* out) {
            if (k >= op->operands.size()) return false;
            Value v = op->operands[k];
            if (!v.op) return false;
            uint64_t bits = 0;
            if (!constBits(v.op, &bits) || !isNumericBits(bits)) return false;
            *out = xyo_to_num(bits);
            return true;
        };
        auto f64Const = [&](size_t k, double* out) {
            return k < op->operands.size() && op->operands[k].op &&
                   constF64(op->operands[k].op, out);
        };

        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.div" || n == "xyo.mod") {
            double a = 0, c = 0;
            if (!boxedNum(0, &a) || !boxedNum(1, &c)) return false;
            uint64_t bits = 0;
            // 実行時ヘルパをそのまま呼ぶ（-0/NaN/Inf も同一経路）。
            uint64_t ab = xyo::mir::val::numCanonicalBits(a);
            uint64_t cb = xyo::mir::val::numCanonicalBits(c);
            if (n == "xyo.add") bits = xyo_add(ab, cb);
            else if (n == "xyo.sub") bits = xyo_sub(ab, cb);
            else if (n == "xyo.mul") bits = xyo_mul(ab, cb);
            else if (n == "xyo.div") bits = xyo_div(ab, cb);
            else bits = xyo_mod(ab, cb);
            return replaceWithBoxed(b, i, op, bits);
        }
        if (n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
            n == "xyo.div.f" || n == "xyo.mod.f") {
            double a = 0, c = 0;
            if (!f64Const(0, &a) || !f64Const(1, &c)) return false;
            double r = 0;
            if (n == "xyo.add.f") r = a + c;
            else if (n == "xyo.sub.f") r = a - c;
            else if (n == "xyo.mul.f") r = a * c;
            else if (n == "xyo.div.f") r = a / c;
            else r = scratchMod(a, c);
            return replaceWithF64(b, i, op, r);
        }
        if (n == "xyo.lt" || n == "xyo.gt" || n == "xyo.eq") {
            double a = 0, c = 0;
            if (!boxedNum(0, &a) || !boxedNum(1, &c)) return false;
            uint64_t ab = xyo::mir::val::numCanonicalBits(a);
            uint64_t cb = xyo::mir::val::numCanonicalBits(c);
            int32_t r = n == "xyo.lt" ? xyo_lt(ab, cb)
                                      : n == "xyo.gt" ? xyo_gt(ab, cb)
                                                      : xyo_eq(ab, cb);
            return replaceWithBool(b, i, op, r != 0);
        }
        if (n == "xyo.truthy") {
            double a = 0;
            if (!boxedNum(0, &a)) return false;
            uint64_t ab = xyo::mir::val::numCanonicalBits(a);
            return replaceWithBool(b, i, op, xyo_truthy(ab) != 0);
        }
        if (n == "xyo.to_num") {
            double a = 0;
            if (!boxedNum(0, &a)) {
                // 数値でない定数（文字列等）も実行時と同じヘルパで畳み込む。
                // SStr は pinner 保持で実行時まで生きる。
                if (op->operands.size() == 1 && op->operands[0].op &&
                    op->operands[0].op->name == "xyo.const") {
                    uint64_t bits = 0;
                    if (constBits(op->operands[0].op, &bits))
                        return replaceWithF64(b, i, op, xyo_to_num(bits));
                }
                return false;
            }
            return replaceWithF64(
                b, i, op,
                xyo_to_num(xyo::mir::val::numCanonicalBits(a)));
        }
        if (n == "xyo.from_num") {
            double a = 0;
            if (!f64Const(0, &a)) return false;
            return replaceWithBoxed(b, i, op, xyo_num(a));
        }
        if (n == "xyo.round") {
            double a = 0;
            if (!boxedNum(0, &a)) return false;
            return replaceWithBoxed(b, i, op, xyo_num(xyo_round(a)));
        }
        if (n == "xyo.round.f") {
            double a = 0;
            if (!f64Const(0, &a)) return false;
            return replaceWithF64(b, i, op, xyo_round(a));
        }
        return false;
    }
};

// ==================================================================== CSE ====

/// 「同じ計算か」を比べる鍵。人が読む必要は無いので、数値は十進へ直さず
/// 生のバイト列で足す。可変長の部分は長さを前置して区切りの曖昧さを防ぐ。
struct KeyBuilder {
    std::string& out;

    void raw(uint64_t v) {
        char b[sizeof v];
        std::memcpy(b, &v, sizeof v);
        out.append(b, sizeof v);
    }
    void text(std::string_view s) {
        raw(s.size());
        out.append(s);
    }
    void attrs(const Op& op) {
        for (const auto& [k, a] : op.attrs) {
            text(k);
            out += static_cast<char>(a.kind);
            switch (a.kind) {
                case Attr::Kind::Double: {
                    // double 属性（xyo.const.f64 の d など）を鍵に含める。
                    // 以前は i/s しか連結しておらず、**同ブロックの別値の
                    // const.f64 が全部 1 個に畳まれて 0 になっていた**
                    // （mandel で 1957 → 556 の誤答として発覚）。
                    uint64_t bits = 0;
                    std::memcpy(&bits, &a.d, sizeof(bits));
                    raw(bits);
                    break;
                }
                case Attr::Kind::Int: raw(static_cast<uint64_t>(a.i)); break;
                case Attr::Kind::Str: text(a.s); break;
                case Attr::Kind::None: break;
            }
        }
    }
    /// SSA 上の位置で値を識別する。
    void ssa(const Value& v) {
        out += v.op ? 'o' : 'b';
        raw(v.op ? reinterpret_cast<uintptr_t>(v.op)
                 : reinterpret_cast<uintptr_t>(v.block));
        raw(v.op ? v.index : v.argIndex);
    }
};

void cseKey(const Op& op, std::string& key) {
    key.clear();
    KeyBuilder k{key};
    k.text(op.name);
    k.raw(op.operands.size());
    for (const Value& v : op.operands) k.ssa(v);
    k.attrs(op);
}

bool cseEligible(Op& op) {
    static const NameSet kOk = {
        "xyo.const",  "xyo.const.f64", "xyo.add",     "xyo.sub",
        "xyo.mul",    "xyo.div",       "xyo.mod",     "xyo.add.f",
        "xyo.sub.f",  "xyo.mul.f",     "xyo.div.f",   "xyo.mod.f",
        "xyo.round",  "xyo.round.f",   "xyo.mathop",  "xyo.mathop.f",
        "xyo.to_num", "xyo.from_num",
        "xyo.const.i", "xyo.add.i",    "xyo.sub.i",   "xyo.mul.i",
        "xyo.mod.i",  "xyo.cmp.i",     "xyo.from_int", "xyo.to_int",
    };
    return kOk.contains(op.name);
}

// ==================================================================== DCE ====

void runDce(Module& m, uint64_t* removed) {
    // 使用数を 1 回数え、0 になった純粋 op を芋づる式に消す。消えるものが
    // 無くなるまで全体を走査し直すと、死んだ式の深さだけ走査が増える。
    const size_t limit = m.opIdLimit();
    std::vector<uint32_t> uses(limit, 0);
    std::vector<uint8_t> state(limit, 0);  // 1 = Module 内, 2 = 削除
    m.forEachOp([&](Op& op) {
        state[static_cast<size_t>(op.debugId)] = 1;
        for (const Value& v : op.operands)
            if (v.op) ++uses[static_cast<size_t>(v.op->debugId)];
    });
    std::vector<Op*> dead;
    auto consider = [&](Op* op) {
        const size_t id = static_cast<size_t>(op->debugId);
        if (state[id] != 1 || uses[id] != 0 || op->resultTypes.empty() ||
            !dialect::isPure(op->name))
            return;
        state[id] = 2;
        dead.push_back(op);
    };
    m.forEachOp([&](Op& op) { consider(&op); });
    if (dead.empty()) return;
    for (size_t i = 0; i < dead.size(); ++i)
        for (const Value& v : dead[i]->operands)
            if (v.op && --uses[static_cast<size_t>(v.op->debugId)] == 0)
                consider(v.op);
    *removed += dead.size();
    walkBlocks(m, [&](Block& b) {
        std::erase_if(b.ops, [&](const Op* op) {
            return state[static_cast<size_t>(op->debugId)] == 2;
        });
    });
}

// ====================================================== 数値 SSA 昇格 ====


struct LoopCandidate {
    std::string id;
    std::string name;
    // 現在の SSA 値。昇格変数は (Value ビット, f64 影) の対で持つ。
    Value bits;
    Value d;
    // ループ前の実メモリ値（0 回反復のときに書き戻す値）。
    Value initBits;
    // 整数プロモーション: i64 で持ち回る。entry は定数。
    bool isInt = false;
    Value iv;
    int64_t intEntry = 0;
    int64_t intLo = 0;
    int64_t intHi = 0;
    // ガード版: entry は定数でなく、入口ガード（int_exact_ok）が
    // 整数性を保証する。区間の起点はガード範囲。
    bool intGuarded = false;
    // 入口を外側の昇格ループ（repeat）が運ぶ i32 SSA 値から直接もらう。
    // 入れ子ループの読み取り専用変数や、外側で初期化されるカウンタ用。
    bool intOuter = false;
    // このループ本体が変数へ書き込むか。getvar だけの読取専用変数も
    // 値を運搬するが、実メモリへの書き戻し/spill は絶対に行わない
    // （yield で他スクリプトが更新した値を古い運搬値で潰さない）。
    bool written = false;
};

/// 昇格できる「葉」の op（入れ子 region は xyo.if だけ別扱い）。
bool promotableLeaf(const std::string& n) {
    static const NameSet kOk = {
        "xyo.const",   "xyo.const.f64", "xyo.getvar",  "xyo.setvar",
        // 手続き引数の読み（pure — 呼出し時確定の値を fn arg から読む
        // だけ）。昇格の対象にも spill 対象にもならない葉。
        "xyo.arg",
        "xyo.add",     "xyo.sub",       "xyo.mul",     "xyo.div",
        "xyo.mod",     "xyo.round",     "xyo.mathop",  "xyo.to_num",
        "xyo.from_num", "xyo.boolval",  "xyo.lt",      "xyo.gt",
        "xyo.eq",      "xyo.truthy",    "xyo.not",     "xyo.and",
        "xyo.or",      "xyo.band",      "xyo.bor",     "xyo.bnot",
        "xyo.cmp.f",   "xyo.select",    "xyo.to_str",
        "xyo.strlen",  "xyo.loop_yield", "xyo.condition",
        // 時計 reporter は変数を書かない純粋な葉（until/while の
        // 経過時間条件で使われる）。許可しないと条件ブロックごと
        // scanBlock に拒否され、ループ内の変数昇格が一切起きない。
        "xyo.days2000", "xyo.days2000.f64",
        // 空本体 repeat（回数は scanBlock が整数定数と検証し、rewriteBlock
        // が trips 属性を焼き込む → lowering は yield しない純カウンタ
        // 加算へ落とす）は葉として許可する。
        "xyo.empty_repeat",
        // リスト操作は変数を書かない（実メモリの shadow を汚さない）ので
        // 昇格ループ内に置いてよい。sensing_of や compat は書く可能性が
        // あるため引き続き不許可。
        "xyo.list.ptr",    "xyo.list.item",    "xyo.list.itemnum",
        "xyo.list.length", "xyo.list.add",     "xyo.list.deleteall",
        "xyo.list.replace", "xyo.list.insert", "xyo.list.delete",
        "xyo.list.contains", "xyo.list.contents",
        // 文字列 reporter（変数を書かない）。join は可変長の
        // オペランド列を持つため昇格ループ内では未対応。
        "xyo.letterof", "xyo.strcontains", "xyo.join",
    };
    return kOk.contains(n);
}

/// 内側ループを持つループの昇格（`XYO_MLIR_NONESTPROMOTE=1` で無効化）。
///
/// Round 234 で入れたときは `math_mandel` の結果が legacy と一致しなかった
/// が、原因はこの機能ではなく **CSE の鍵が double 属性を含んでいなかった**
/// こと（同ブロックの別値の `xyo.const.f64` が全部 1 個に畳まれていた）。
/// 鍵を直した Round 236 以降、47 ベンチのデータ系チェックサムは
/// すべて legacy と一致する。
bool nestedLoopEnabled() {
    static const bool on = [] {
        const char* e = std::getenv("XYO_MLIR_NONESTPROMOTE");
        return !(e && e[0] == '1');
    }();
    return on;
}

/// 本体に置いてよい「昇格前の入れ子ループ」か。
///
/// 外側を昇格すると、昇格値はレジスタ（SSA）に載る。入れ子ループは
/// 実メモリの変数を読み書きするので、入る前に spill・抜けたら reload
/// すれば、入れ子の中断中もメモリの値は常に正しい（＝他のスクリプトから
/// 見える値が変わらない）。その条件は:
///   - 入れ子の中に中断点（call / compat / 待機 / さらに深いループ）が無い
///     （あれば、その時点でメモリと SSA が食い違う可能性を排除できない）
///   - 入れ子が書く変数が分かる（分からないものは整数化の対象から外す）
bool plainNestedLoop(Op* op, std::unordered_set<std::string>* writes) {
    if (op->name != "xyo.while" && op->name != "xyo.repeat" &&
        op->name != "xyo.forever")
        return false;
    if (op->regions.empty()) return false;
    bool ok = true;
    std::function<void(Block&)> walk = [&](Block& b) {
        for (Op* o : b.ops) {
            if (!ok) return;
            if (o->name == "xyo.setvar" && !o->operands.empty())
                writes->insert(std::string(o->attrStr("id")));
            if (o->name == "xyo.if" || o->name == "xyo.yield" ||
                o->name == "xyo.condition" || o->name == "xyo.loop_yield" ||
                o->name == "xyo.warp_yield" || o->name == "xyo.getvar" ||
                o->name == "xyo.setvar") {
                for (auto& r : o->regions)
                    if (r)
                        for (auto& bp : r->blocks) walk(*bp);
                continue;
            }
            // さらに深い入れ子ループ: 再帰的に plain 判定し、内部の書き込み
            // 変数を合流させる。中断点（call/compat/待機）を含まない plain
            // ループなら、各段の spill/reload が自分の境界で memory/SSA を
            // 一致させるので、深さに関わらず安全に包める。
            if (o->name == "xyo.while" || o->name == "xyo.repeat" ||
                o->name == "xyo.forever") {
                if (!plainNestedLoop(o, writes)) {
                    ok = false;
                    return;
                }
                continue;
            }
            if (dialect::isRegionOp(o->name) || !promotableLeaf(o->name)) {
                ok = false;
                return;
            }
        }
    };
    for (auto& r : op->regions)
        if (r)
            for (auto& bp : r->blocks) walk(*bp);
    return ok;
}

/// setvar の被演算子を透過 op（from_int/to_int/to_num/box.f/from_num）
/// を潜って block 引数まで還元する。spill/reload は「変数の運搬値
/// （block 引数）をそのまま書き戻す」だけで値を変えないので、実書き込み
/// と区別するために使う。
inline const Value* stripToBlockArg(const Value* v) {
    while (v && v->op) {
        const OpName& n = v->op->name;
        if ((n == "xyo.from_int" || n == "xyo.to_int" || n == "xyo.to_num" ||
             n == "xyo.box.f" || n == "xyo.from_num") &&
            v->op->operands.size() == 1)
            v = &v->op->operands[0];
        else
            break;
    }
    return v;
}

/// setvar op が spill/reload 由来（被演算子が「同じ変数 id の運搬
/// block 引数」に還元される）か。blockArgVar が nullptr なら判定しない
/// （昇格前の本体には spill が無いので全 setvar を実書き込みとみなす）。
inline bool isSpillSetvar(
    Op* op,
    const std::map<std::pair<const Block*, uint32_t>, std::string>*
        blockArgVar) {
    if (!blockArgVar || op->operands.empty()) return false;
    const Value* leaf = stripToBlockArg(&op->operands[0]);
    if (!leaf || !leaf->isBlockArg()) return false;
    auto it = blockArgVar->find({leaf->block, leaf->argIndex});
    if (it == blockArgVar->end()) return false;
    return it->second == std::string(op->attrStr("id"));
}

/// op の全 region を再帰的に走査し、現れる setvar の変数 id を out へ
/// 集める（if・入れ子ループ等あらゆる深さ）。祖先ループが「この変数を
/// 書き換えるか」を昇格の成否に依らず判定するために使う。
/// blockArgVar を渡すと spill/reload の setvar（値を変えない書き戻し）
/// を実書き込みから除外する。nullptr なら全 setvar を数える。
inline void collectAllSetvars(
    Op* op, std::unordered_set<std::string>& out,
    const std::map<std::pair<const Block*, uint32_t>, std::string>*
        blockArgVar = nullptr) {
    for (auto& r : op->regions) {
        if (!r) continue;
        for (auto& b : r->blocks) {
            for (Op* o : b->ops) {
                if (o->name == "xyo.setvar" && !o->operands.empty() &&
                    !isSpillSetvar(o, blockArgVar))
                    out.insert(std::string(o->attrStr("id")));
                collectAllSetvars(o, out, blockArgVar);
            }
        }
    }
}

/// op を字句的に囲む最も近いループ op（while/repeat/forever/for_each）。
/// region 所有の親を辿る。無ければ nullptr。入れ子ループの外側変数を
/// 「字句スコープで有効な i32 範囲」として引くために使う。
inline Op* enclosingLoopOp(Op* op) {
    if (!op) return nullptr;
    Block* b = op->parent;
    while (b) {
        Region* r = b->parent;
        Op* owner = r ? r->owner : nullptr;
        if (!owner) return nullptr;
        if (owner->name == "xyo.while" || owner->name == "xyo.repeat" ||
            owner->name == "xyo.forever" || owner->name == "xyo.for_each")
            return owner;
        b = owner->parent;
    }
    return nullptr;
}

/// 本体（if の奥も含む）に「昇格前の入れ子ループ」があるか。
bool bodyHasPlainNestedLoop(Block& body) {
    bool found = false;
    std::function<void(Block&)> walk = [&](Block& b) {
        for (Op* op : b.ops) {
            if (found) return;
            if (op->name == "xyo.if") {
                for (auto& r : op->regions)
                    if (r)
                        for (auto& bp : r->blocks) walk(*bp);
                continue;
            }
            std::unordered_set<std::string> w;
            if (plainNestedLoop(op, &w)) found = true;
        }
    };
    walk(body);
    return found;
}

struct Scan {
    std::map<std::string, LoopCandidate> cands;
    std::vector<Op*> nestedOps;
    std::unordered_set<std::string> nestedWrites;
};

/// op の深い複製（region/block 引数を含む）。複製範囲内の参照
/// （複製した op の結果・複製した block 引数）は付け替え、範囲外への
/// 参照はそのまま保つ（可視性は呼び出し側が保証する）。
/// 入口ガード付きループ複製（変数単位整数化＋途中脱出なし）で使う。
struct Cloner {
    Module& m;
    std::unordered_map<Op*, Op*> opMap;
    struct ArgKey {
        const Block* b = nullptr;
        uint32_t i = 0;
        bool operator==(const ArgKey& o) const = default;
    };
    struct ArgHash {
        size_t operator()(const ArgKey& k) const noexcept {
            return std::hash<const void*>{}(k.b) * 31u + k.i;
        }
    };
    std::unordered_map<ArgKey, Value, ArgHash> argMap;

    Value remap(const Value& v) {
        if (!v.valid()) return v;
        if (v.isBlockArg()) {
            auto it = argMap.find({v.block, v.argIndex});
            if (it != argMap.end()) return it->second;
            return v;  // 複製範囲外（count 等の親値）は共有する。
        }
        if (v.op) {
            auto it = opMap.find(v.op);
            if (it != opMap.end()) return it->second->result(v.index);
            return v;
        }
        return v;
    }

    Op* cloneInto(Op* src, Block& dest) {
        Op* c = m.create(src->name, {}, src->resultTypes, src->attrs);
        for (const Value& v : src->operands)
            c->operands.push_back(remap(v));
        c->parent = &dest;
        dest.ops.push_back(c);
        opMap[src] = c;
        for (auto& r : src->regions) {
            Region* nr = c->addRegion();
            for (auto& sb : r->blocks) {
                Block* nb = nr->addBlock();
                for (size_t i = 0; i < sb->args.size(); ++i) {
                    Value a;
                    a.block = nb;
                    a.argIndex = static_cast<uint32_t>(i);
                    a.type = sb->args[i].type;
                    nb->args.push_back(a);
                    argMap[{sb.get(), static_cast<uint32_t>(i)}] = a;
                }
            }
            for (size_t bi = 0; bi < r->blocks.size(); ++bi)
                for (Op* o : r->blocks[bi]->ops)
                    cloneInto(o, *nr->blocks[bi]);
        }
        return c;
    }
};

bool constNumValue(const Value& v, double* out);

/// 本体（と入れ子の xyo.if）を走査して昇格可否と変数一覧を作る。
bool scanBlock(Block& b, Scan* s, int depth) {
    if (depth > 8) return false;
    for (Op* op : b.ops) {
        if (op->name == "xyo.if") {
            if (op->regions.size() != 2) return false;
            for (auto& r : op->regions) {
                if (!r || r->blocks.size() != 1) return false;
                if (!scanBlock(*r->entry(), s, depth + 1)) return false;
            }
            continue;
        }
        if (dialect::isRegionOp(op->name)) {
            // 昇格前の入れ子ループはブラックボックスとして置ける。
            // 値の受け渡しは rewriteBlock が spill/reload で行う。
            std::unordered_set<std::string> w;
            if (nestedLoopEnabled() && plainNestedLoop(op, &w)) {
                s->nestedOps.push_back(op);
                for (auto& id : w) s->nestedWrites.insert(id);
                continue;
            }
            return false;
        }
        if (op->name == "xyo.yield") continue;
        if (op->name == "xyo.empty_repeat") {
            // 回数がコンパイル時整数定数なら yield しない純カウンタ加算に
            // 落とせるので昇格ループの葉として許可する。動的な回数は
            // helper が途中で yield し得るため不許可（従来どおり）。
            double d = 0.0;
            if (op->operands.size() != 1 ||
                !constNumValue(op->operands[0], &d) || !(d >= 0.0) ||
                d > 1099511627776.0 || std::floor(d) != d)
                return false;
            continue;
        }
        if (!promotableLeaf(op->name)) return false;
        if (op->name == "xyo.getvar" || op->name == "xyo.setvar") {
            LoopCandidate c;
            c.id = std::string(op->attrStr("id"));
            c.name = std::string(op->attrStr("name"));
            c.written = op->name == "xyo.setvar";
            auto [it, inserted] = s->cands.emplace(c.id, c);
            if (c.written) it->second.written = true;
        }
    }
    return true;
}

bool constBitsOf(Op* op, uint64_t* out) {
    if (!op || op->name != "xyo.const") return false;
    return constBits(op, out);
}

/// 整数リテラルの値。xyo.const（素の double ビット）または xyo.const.f64
/// で、有限・整数・i32 範囲のときだけ true。
bool intConstValue(const Value& v, int64_t* out) {
    if (!v.op) return false;
    if (v.op->name == "xyo.const") {
        uint64_t bits = 0;
        if (!constBits(v.op, &bits)) return false;
        // opaque なヒープ文字列は、ヒープポインタを解釈できるフックが
        // 登録されていない間は整数リテラルとして扱わない。
        if (isOpaqueHeapString(bits) &&
            getEvalHooks().int_literal_bits == nullptr)
            return false;
        return intLiteralBits(bits, out);
    }
    if (v.op->name == "xyo.const.f64") {
        // Attr の double は綴りを持たない素の数値として扱う。
        const Attr* a = v.op->attr("d");
        if (!a || !a->isDouble()) return false;
        double d = a->d;
        if (d != d || d < -2147483648.0 || d > 2147483647.0) return false;
        if (std::trunc(d) != d) return false;
        *out = static_cast<int64_t>(d);
        return true;
    }
    return false;
}

/// 定数を Scratch の数値として評価する（数値リテラルは文字列 Value で
/// 来ることがある — shadow フィールドは文字列のまま保持される）。
bool constNumValue(const Value& v, double* out) {
    if (!v.op) return false;
    if (v.op->name == "xyo.const.f64") {
        const Attr* a = v.op->attr("d");
        if (!a || !a->isDouble()) return false;
        *out = a->d;
        return true;
    }
    if (v.op->name != "xyo.const") return false;
    uint64_t bits = 0;
    if (!constBits(v.op, &bits)) return false;
    *out = xyo_to_num(bits);
    return true;
}

struct Promoter {
    Module& m;
    Block& parent;
    size_t loopIndex;
    Op* loop;
    Block& body;
    std::map<std::string, LoopCandidate> cands;
    Scan scanTmp;
    std::unordered_map<Op*, std::string> getvarOf;  // 除去した getvar → id
    PassStats* stats;
    bool warpLoop = false;
    bool condTerm = false;  // while の cond 領域を書き換え中か
    std::vector<std::string> order;
    // 変数ごとの運搬表現: i=i32, d=f64 のみ, b=(bits,f64)。
    // d は while ループ + 数値専用変数（m.numericVars）だけに使い、
    // lowering の xyo.warp_yield kinds="d"（実際に譲る 1 回だけ box.f を
    // 作る）と対にする。既定は b（従来動作）。
    std::unordered_map<std::string, char> kinds_;
    char kindOf(const std::string& id) const {
        auto it = kinds_.find(id);
        return it == kinds_.end() ? 'b' : it->second;
    }
    static bool pairEnabled() {
        // native バックエンドだけが kinds='p'（bits+i32 対）を lowering する。
        // xyo-mir はバックエンド非依存ライブラリなので、ホストが
        // setPairKindsSupported(true) を呼ぶ（frontend_analysis.cpp）。
        // LLVM バックエンドでは従来の 'i' のみ（非 numericVars は f64 運搬）。
        if (!dialect::pairKindsSupported()) return false;
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_NOOUTERP");
            return !(e && e[0] == '1');
        }();
        return on;
    }
    static bool dOnlyEnabled() {
        // f64 影は演算結果が NaN になった時点で Scratch キャスト仕様の
        // 0 へ heal するが、変数スロットには canonical NaN を残す必要が
        // ある。したがって bits を持たない d-only 運搬は NaN 到達可能性を
        // 別途証明しない限り表現を失う。整数ループは i 運搬が使えるため、
        // 既定では正確な (bits,f64) ペアへ倒す（実験用だけ opt-in）。
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_DONLY");
            return e && e[0] == '1';
        }();
        return on;
    }
    // kinds='i' へ降格したが入口 bits は生メモリ値のまま保持する変数
    // （非 numericVars の p から降格。0-trip の型を commit で守る）。
    std::unordered_set<std::string> rawInit_;
    // while/until の直接昇格 int ループで p→i 降格した書込み変数の
    // 0-trip / 初回書込み前の生 bits を復元する ran フラグ。
    bool needsRan_ = false;
    Value ranCond_{}, ranBody_{}, ranOne_{};
    // repeat 直接ループで「全書き込みが数値・bits 未読」の p 変数を i へ
    // 降格する（Target 1: dead value-shadow elimination）。
    bool allowWrittenDemote_ = false;
    bool pExprReadsVar(const Value& v, const std::string& id,
                       const OpSet& inside,
                       int depth = 0) const {
        if (!v.op || depth > 12) return false;
        if (!inside.count(v.op)) return false;
        if (v.op->name == "xyo.getvar")
            return std::string(v.op->attrStr("id")) == id;
        for (const Value& u : v.op->operands)
            if (pExprReadsVar(u, id, inside, depth + 1)) return true;
        return false;
    }
    bool pBitsReadSafe(const std::string& id, std::vector<Op*>& loopOps,
                       const OpSet& inside) {
        for (Op* op : loopOps) {
            const OpName& n = op->name;
            if (n == "xyo.getvar") continue;
            for (size_t i = 0; i < op->operands.size(); ++i) {
                // 直接の被演算子が getvar の場合だけをその消費 op で判定
                // する（祖先の cond/if/and は子 op 側で検査済み）。
                const Value& ov = op->operands[i];
                if (!(ov.op && ov.op->name == "xyo.getvar" &&
                      std::string(ov.op->attrStr("id")) == id))
                    continue;
                bool ok = false;
                if (n == "xyo.condition" || n == "xyo.yield" ||
                    n == "xyo.warp_yield" || n == "xyo.loop_yield") {
                    ok = true;
                } else if (n == "xyo.setvar") {
                    std::string tid(op->attrStr("id"));
                    if (tid == id) {
                        ok = true;
                    } else {
                        auto it = cands.find(tid);
                        ok = it != cands.end() && it->second.isInt &&
                             !op->operands.empty() &&
                             intOkOf(op->operands[0]).ok;
                    }
                } else if (n == "xyo.add" || n == "xyo.sub" ||
                           n == "xyo.mul" || n == "xyo.div" ||
                           n == "xyo.mod") {
                    ok = !op->resultTypes.empty() &&
                         intOkOf(op->result(0)).ok &&
                         intOkOf(op->operands[i]).ok;
                } else if (n == "xyo.lt" || n == "xyo.gt" ||
                           n == "xyo.eq") {
                    ok = op->operands.size() == 2 &&
                         intOkOf(op->operands[0]).ok &&
                         intOkOf(op->operands[1]).ok;
                } else if ((n == "xyo.list.item" ||
                            n == "xyo.list.item.i") && i == 1) {
                    ok = intOkOf(op->operands[1]).ok;
                } else if ((n == "xyo.list.replace" ||
                            n == "xyo.list.replace.i") &&
                           (i == 1 || i == 2)) {
                    ok = intOkOf(op->operands[i]).ok;
                }
                if (!ok) {
                    if (intDebug())
                        std::fprintf(stderr,
                                     "[mlir-int] pRead reject %s op=%s i=%zu\n",
                                     id.c_str(), n.c_str(), i);
                    return false;
                }
            }
        }
        return true;
    }
    bool pAllWritesNumeric(
        const std::string& id, std::vector<Op*>& loopOps,
        const std::unordered_map<std::string,
                                 std::pair<int64_t, int64_t>>& iv) {
        bool ok = true;
        for (Op* op : loopOps) {
            if (op->name != "xyo.setvar" || op->operands.empty()) continue;
            if (std::string(op->attrStr("id")) != id) continue;
            if (!intOkOf(op->operands[0]).ok ||
                !exactIntOperand(op->operands[0], iv))
                ok = false;
        }
        return ok;
    }
    static bool pDemoteEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_NOPDEMOTE");
            return !(e && e[0] == '1');
        }();
        return on;
    }
    static bool promoteWEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_NOPROMOTEW");
            return !(e && e[0] == '1');
        }();
        return on;
    }
    void planKinds(bool allowD) {
        kinds_.clear();
        rawInit_.clear();
        const bool demoteOn = pDemoteEnabled();
        std::vector<Op*> loopOps;
        OpSet inside;
        for (auto& r : loop->regions) {
            if (!r) continue;
            std::function<void(Block&)> walk = [&](Block& blb) {
                for (Op* o : blb.ops) {
                    loopOps.push_back(o);
                    inside.insert(o);
                    for (auto& rr : o->regions)
                        if (rr)
                            for (auto& cb : rr->blocks) walk(*cb);
                }
            };
            for (auto& cb : r->blocks) walk(*cb);
        }
        std::unordered_map<std::string, std::pair<int64_t, int64_t>> iv;
        for (auto& [id, c] : cands)
            if (c.isInt) iv[id] = {c.intLo, c.intHi};
        auto bodyTopWrite = [&](const std::string& id) {
            // 最初の scheduler yield / loop_yield より前に、無条件の
            // トップレベル代入があること（yield 中に旧型が観測されない）。
            for (Op* o : body.ops) {
                if (o->name == "xyo.loop_yield" ||
                    o->name == "xyo.warp_yield")
                    return false;
                if (o->name == "xyo.setvar" &&
                    std::string(o->attrStr("id")) == id)
                    return true;
            }
            return false;
        };
        for (const std::string& id : order) {
            if (intLoop && cands[id].isInt) {
                if (pairKinds_ && !m.numericVars.count(id)) {
                    const bool readSafe =
                        demoteOn && pBitsReadSafe(id, loopOps, inside);
                    if (!cands[id].written) {
                        if (readSafe) {
                            kinds_[id] = 'i';
                            continue;
                        }
                    } else if (allowWrittenDemote_ && demoteOn &&
                               (loop->name == "xyo.repeat" ||
                                (loop->name == "xyo.while" &&
                                 promoteWEnabled())) &&
                               nestedOps_.empty() && bodyTopWrite(id) &&
                               readSafe &&
                               pAllWritesNumeric(id, loopOps, iv)) {
                        kinds_[id] = 'i';
                        rawInit_.insert(id);
                        continue;
                    } else if (intDebug()) {
                        std::fprintf(stderr,
                                     "[mlir-int] pKeep %s loop=%s demote=%d "
                                     "wr=%d wren=%d nested=%zu top=%d "
                                     "read=%d writes=%d\n",
                                     id.c_str(), loop->name.c_str(),
                                     int(allowWrittenDemote_),
                                     int(cands[id].written),
                                     int(promoteWEnabled()),
                                     nestedOps_.size(),
                                     int(bodyTopWrite(id)), int(readSafe),
                                     int(pAllWritesNumeric(id, loopOps, iv)));
                    }
                    kinds_[id] = 'p';
                } else {
                    kinds_[id] = 'i';
                }
            } else if (allowD && warpLoop && dOnlyEnabled() &&
                       m.numericVars.count(id)) {
                kinds_[id] = 'd';
            } else {
                kinds_[id] = 'b';
            }
        }
    }
    // 非数値 storage 型（正準整数文字列など）の変数も i32 影で回すとき
    // true。値の型を保つため運搬は 'p'（bits + i32 iv の対）になる。
    // 入口ガード／box 版は実行時に数値型を検査するので 'i' のままでよい。
    bool pairKinds_ = false;
    // 整数プロモーション: 全昇格変数が i64 で回る（all-or-nothing）。
    // entry は定数・本体は整数閉・区間は i32・書き込みは全てループ内か
    // 整数リテラルであることが静的に証明できたときだけ true。
    bool intLoop = false;
    // preheader 走査で集めた定数（entry 候補 + 本体が読む不変量）。
    std::unordered_map<std::string, int64_t> intConsts;
    // その定数が -0.0 ビットだった変数（int_exact_ok は -0.0 を弾くので
    // 入口ガードを省く判定から除外する）。
    std::unordered_set<std::string> intConstNegZero;
    // preheader の分岐（if の両枝）が定数範囲を証明した変数の入口区間。
    // scanIntConstsFrom が backward 走査で集める（例: if rdx<0 {stx=0}
    // else {stx=1} → [0,1]）。単一点は intConsts 側にも入る。
    std::unordered_map<std::string, std::pair<int64_t, int64_t>>
        intEntryRanges;
    static bool preHeaderRangeEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_NOPREHEADERRANGE");
            return !(e && e[0] == '1');
        }();
        return on;
    }
    // 最終区間で「i32 で閉じた」と証明できた op（書き換え時の判定用）。
    // 書き換えで op 名が .i に変わっても同じポインタで引ける。
    std::unordered_set<Op*> intProvenOps;
    // if の substack を書き換えている間、その if が代入する変数だけを
    // yield に載せる（全昇格変数を載せると phi が爆発する）。
    const std::unordered_set<std::string>* ifAssigned_ = nullptr;
    // 最終区間での mod 被除数の非負性（書き換え時の urem 選択用）。
    // mod op -> 整数化の方針。-1: srem+補正、-2: urem、
    // 0 以上: sub+select をその回数だけ繰り返す（被除数 < (k+1)*m 証明済み）。
    std::unordered_map<Op*, int> modSubK;
    // 分岐で証明された偶数性（`if (mod(V,2)==0)` の真側）。V が偶数
    // なら `div(V,2)` は正確で整数化できる。分岐内だけ有効なスコープ
    // 付き集合で、setvar で解除する。div op 自体の精密区間は
    // divRanges_（永続）に記録し、書換え時の intOkOf からも引く。
    // op が分岐内にしか存在しないため、分岐依存の区間でも健全。
    std::unordered_set<std::string> evenVars_;
    // IntVal は後方定義のため pair で持つ（{lo,hi}）。
    std::unordered_map<Op*, std::pair<int64_t, int64_t>> divRanges_;
    // 入口ガード版プロモーション（変数単位整数化＋入口検査）。
    // entry 非定数の変数にガード範囲を与えた解析が成功したときだけ使う。
    // ガード範囲: |v| ≤ 2^30 の正確な整数（int_exact_ok が検査）。
    // i32 表現域に十分な余裕を残す（中間値の add.i は区間証明で守る）。
    static constexpr int64_t kGuardBound = 1073741824;
    // ガード版の解析中に参照する entry 範囲（nullptr なら通常解析）。
    const std::map<std::string, std::pair<int64_t, int64_t>>*
        guardEntries_ = nullptr;
    /// true なら head 区間を毎ラウンド guardEntries_ のボックスへ交差
    /// させる（ループ条件がボックスを強制する版だけが使う）。
    bool clampToBox_ = false;
    /// true なら「ループ内の書き込みが全て整数式」だけを要求し、
    /// プロジェクト全体の非整数書き込みは問わない（ボックス版のみ）。
    /// 健全性は入口ガード＋head の inrange＋yield reload の検証で担保する。
    bool relaxClean_ = false;
    /// この promoter が担当する int ループがボックス版か（reload 検証用）。
    bool boxLoop_ = false;
    static bool boxEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_BOX");
            return !(e && e[0] == '0');
        }();
        return on;
    }
    // ガード版の検査極性。true なら全ガード変数に [0, 2^20] の
    // 非負ボックスを仮定し、int_exact_ok に nonneg 属性を付ける。
    bool guardNonNeg_ = false;
    /// 強制反復回数（box-repeat 解析用）。0 以上なら tripBound() が
    /// 実際の被演算子の代わりにこの値を返す。動的 trip の repeat を
    /// 解析可能にする（実行時は trip ガードで上限を保証する）。
    /// 解析の前後で呼び出し側が設定・復帰する。
    int64_t forcedTrips_ = -1;
    /// 本体にある昇格前の入れ子ループ（spill/reload の対象）。
    std::vector<Op*> nestedOps_;
    std::unordered_set<std::string> nestedWrites_;
    /// このループの i32 block 引数（c.iv が body->args[aoff] のもの）→
    /// 値の区間。evalIntValue が block 引数を整数証明するときに引く。
    /// rewriteBlock が本体を書く前に埋める（字句スコープ = このループ本体）。
    std::map<std::pair<const Block*, uint32_t>,
             std::pair<int64_t, int64_t>> argRanges_;
    /// このループが運ぶ全 block 引数（i32/f64/value の別なく）→ 変数 id。
    /// 読み取り専用の外側変数は i32 でなく f64/value の block 引数として
    /// 運ばれるため、argRanges_ では拾えない。それらを変数 id 経由で
    /// outerRanges_ の区間へ結び付ける。
    std::map<std::pair<const Block*, uint32_t>, std::string> argVar_;
    /// 祖先ループが i32 昇格した「このループでは変更しない」変数 id →
    /// 区間。evalIntValue の getvar が iv/intConsts の後に引く。
    /// tryPromote で祖先ループを辿って埋める（字句スコープ）。
    std::unordered_map<std::string, std::pair<int64_t, int64_t>>
        outerRanges_;
    /// 外側の昇格ループが入れ子ループ op の位置で運んでいる現在値。
    /// second は i32 の値（'i'/'p' 変数のみ）、first は bits（'p' の
    /// 型保持用）。intOuter の入口にそのまま使う。
    std::unordered_map<std::string, std::pair<Value, Value>> outerVals_;
    /// このループ本体（if 領域・入れ子ループを含む）で書き込まれる変数
    /// id の集合。outerRanges_ を適用してよいのは「書かれない」変数だけ
    /// なので、getvar がこれを見て除外する。cands は読み取りも含むため
    /// 書き込み判定には使えない。
    std::unordered_set<std::string> loopWrites_;
    bool isNestedOp(Op* op) const {
        for (Op* o : nestedOps_)
            if (o == op) return true;
        return false;
    }

    Promoter(Module& mm, Block& pp, size_t li, Op* lp, Block& bb,
             std::map<std::string, LoopCandidate> cc = {},
             Scan ss = {}, std::unordered_map<Op*, std::string> gv = {},
             PassStats* st = nullptr)
        : m(mm),
          parent(pp),
          loopIndex(li),
          loop(lp),
          body(bb),
          cands(std::move(cc)),
          scanTmp(std::move(ss)),
          getvarOf(std::move(gv)),
          stats(st) {}
    static bool guardEnabled() {
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_GUARD");
            return !(e && e[0] == '0');
        }();
        return on;
    }

    Op* make(std::string name, std::vector<Value> operands,
             std::vector<Type> results, AttrMap attrs = {}) {
        Op* op = m.create(std::move(name), std::move(operands),
                          std::move(results), std::move(attrs));
        return op;
    }
    void push(Block& b, std::vector<Op*>& out, Op* op) {
        op->parent = &b;
        out.push_back(op);
    }

    /// 整数プロモーションの i64 値。getvar(候補)→運搬値、定数→const.i、
    /// 整数 op 結果→そのまま。失敗時は空 Value（呼び出し側で proof との
    /// 不整合として扱う。proof が通った本体では起きない）。
    /// 整数プロモーションの i64 値。in-place 変換済みの .i op・
    /// const.i・getvar（運搬値/定数）を返す。to_num/round は恒等なので
    /// 辿る。失敗時は空 Value（呼び出し側で verifier に落とさせる）。
    Value iOf(const Value& v, Block& b, std::vector<Op*>& out) {
        if (v.op) {
            auto it = getvarOf.find(v.op);
            if (it != getvarOf.end()) {
                LoopCandidate& c = cands[it->second];
                if (c.isInt) {
                    if (!c.iv.op && !c.iv.isBlockArg() && intDebug())
                        std::fprintf(stderr,
                                     "[mlir-int] iOf empty iv for var %s\n",
                                     it->second.c_str());
                    return c.iv;
                }
                // isInt でないが祖先ループが i32 証明した読み取り専用変数
                // （入れ子ループの index 式で f64 運搬される外側 i32 変数）。
                // 運搬 f64 を to_int で i32 化する。呼び出し側は intOkOf が
                // outerRanges_ 経由で証明済み。書き込みのある変数は外側区間が
                // stale なので対象外（evalIntValue の getvar と同じ条件）。
                const std::string& oid = it->second;
                static const bool noIofOuter = [] {
                    const char* e = std::getenv("XYO_MLIR_NOIOFOUTER");
                    return e && e[0] == '1';
                }();
                if (!noIofOuter && !loopWrites_.count(oid) &&
                    outerRanges_.count(oid) &&
                    (c.d.op || c.d.isBlockArg())) {
                    Op* t = make("xyo.to_int", {c.d}, {Type::i32()});
                    push(b, out, t);
                    return t->result(0);
                }
                if (!noIofOuter && !loopWrites_.count(oid) &&
                    outerRanges_.count(oid) &&
                    (c.bits.op || c.bits.isBlockArg())) {
                    Op* t = make("xyo.to_int", {c.bits}, {Type::i32()});
                    push(b, out, t);
                    return t->result(0);
                }
                return Value{};
            }
            const OpName& n = v.op->name;
            if (n == "xyo.from_int" && !v.op->operands.empty())
                return v.op->operands[0];
            if (n == "xyo.add.i" || n == "xyo.sub.i" || n == "xyo.mul.i" ||
                n == "xyo.mod.i" || n == "xyo.div.i" ||
                n == "xyo.const.i" || n == "xyo.to_int") {
                // in-place 変換前の古い型が残っていることがあるため付け直す。
                Value r = v;
                r.type = Type::i32();
                return r;
            }
            if (n == "xyo.getvar") {
                std::string id(v.op->attrStr("id"));
                int64_t c = 0;
                // in-body 非候補は preheader 定数（ループ内で書かれない）。
                if (inLoopBody(v.op)) {
                    auto cit = intConsts.find(id);
                    if (cit == intConsts.end()) return Value{};
                    c = cit->second;
                } else if (!outerIntConst(v, &c)) {
                    return Value{};
                }
                Op* k = make("xyo.const.i", {}, {Type::i32()},
                             {{"v", Attr::integer(c)}});
                push(b, out, k);
                return k->result(0);
            }
            if (n == "xyo.list.item" || n == "xyo.list.item.i") {
                // 要素整数リストの読みは to_int で i32 にする（内容証明に
                // より正確。範囲外は空文字列→ 0 になる）。
                Op* t = make("xyo.to_int", {v}, {Type::i32()});
                push(b, out, t);
                return t->result(0);
            }
            // box.f(f64) が整数 i32 と証明済み（evalIntValue が ok を返し
            // intProvenOps に記録した）なら to_int で i32 化する。入れ子
            // ループの index 式（外側 i32 変数 + 内側 i32 変数の f64 算術を
            // box したもの）を .i index へ運ぶために使う。
            if (n == "xyo.box.f" && intProvenOps.count(v.op)) {
                Op* t = make("xyo.to_int", {v}, {Type::i32()});
                push(b, out, t);
                return t->result(0);
            }
            // int 証明済みの float 演算（round.f 等）は to_int で
            // i32 化する（box.f 経由で checked 変換。結果が整数と
            // 証明済みなので正確）。
            if (v.op->resultTypes.size() == 1 &&
                v.op->resultTypes[0] == Type::f64() &&
                divRanges_.count(v.op) != 0) {
                // f64 値を box して to_int（fast path、呼び出しなし）。
                Op* bf = make("xyo.box.f", {v}, {Type::value()});
                push(b, out, bf);
                Op* ti = make("xyo.to_int", {bf->result(0)}, {Type::i32()});
                push(b, out, ti);
                return ti->result(0);
            }
            if ((n == "xyo.div" || n == "xyo.div.i") &&
                v.op->operands.size() == 2 &&
                divRanges_.count(v.op) != 0) {
                // 偶数証明済みの div。arith 書換えが先に .i 化していれば
                // 上（.i 集合）で拾う。ここに来るのは書換えが飛ばした
                // 場合で、i32 で運ぶ。証明なしの div は通さない
                // （不健全な i32 化になる）。
                int64_t dd = 0;
                if (!intConstValue(v.op->operands[1], &dd) || dd <= 0)
                    return Value{};
                Value av = iOf(v.op->operands[0], b, out);
                Value cv = iOf(v.op->operands[1], b, out);
                if (!av || !cv) return Value{};
                Op* d = make("xyo.div.i", {av, cv}, {Type::i32()});
                push(b, out, d);
                return d->result(0);
            }
            int64_t c = 0;
            if (intConstValue(v, &c)) {
                Op* k = make("xyo.const.i", {}, {Type::i32()},
                             {{"v", Attr::integer(c)}});
                push(b, out, k);
                return k->result(0);
            }
        }
        if (v.type == Type::i64() || v.type == Type::i32()) return v;
        if (intDebug())
            std::fprintf(stderr, "[mlir-int] iOf miss: %s\n",
                         v.op ? v.op->name.c_str() : "(blockarg)");
        // 証明は整数を通したが SSA 復元に失敗した（書換え順で元の op 形が
        // 失われた等）。ここで空を返すと呼出し側が空 Value を operand に
        // 流し込み、verifier がスクリプト全体を interpreter fallback へ
        // 落として致命的に遅くなる。昇格対象は証明済み整数なので、
        // f64/Value 表現から to_int で復元しても数学的に同じ値になる
        // （i32 範囲の整数は to_int で正確）。それすら作れないときだけ
        // 空を返す。
        {
            Value dv = dOf(v, b, out);
            if (dv) {
                Op* t = make("xyo.to_int", {dv}, {Type::i32()});
                push(b, out, t);
                return t->result(0);
            }
            Value bv = bitsOf(v, b, out);
            if (bv) {
                Op* tn = make("xyo.to_num", {bv}, {Type::f64()});
                push(b, out, tn);
                Op* t = make("xyo.to_int", {tn->result(0)}, {Type::i32()});
                push(b, out, t);
                return t->result(0);
            }
        }
        return Value{};
    }

    /// 昇格変数の Value ビット（必要なら作る）。
    /// 整数変数は from_int で作る（i32 範囲の整数なので正確）。
    Value intBitsOf(const Value& iv, Block& b, std::vector<Op*>& out) {
        Op* f = make("xyo.from_int", {iv}, {Type::value()});
        push(b, out, f);
        return f->result(0);
    }
    /// オペランド Value に記録された型は書き換え前のことがある（op の
    /// resultTypes は in-place で更新されるため）。現在の型を引く。
    static Type curType(const Value& v) {
        if (v.op && v.index < v.op->resultTypes.size())
            return v.op->resultTypes[v.index];
        return v.type;
    }

    Value bitsOf(const Value& v, Block& b, std::vector<Op*>& out) {
        if (v.op) {
            auto it = getvarOf.find(v.op);
            if (it != getvarOf.end()) {
                LoopCandidate& c = cands[it->second];
                if (c.isInt) {
                    if (kindOf(it->second) == 'p' &&
                        (c.bits.op || c.bits.isBlockArg()))
                        return c.bits;
                    return intBitsOf(c.iv, b, out);
                }
                if (c.bits) return c.bits;
                // d-only 運搬: 必要になった時点で box.f を作る。
                if (c.d) {
                    Op* bx = make("xyo.box.f", {c.d}, {Type::value()});
                    push(b, out, bx);
                    c.bits = bx->result(0);
                }
                return c.bits;
            }
        }
        const Type ct = curType(v);
        if (ct == Type::i32() || ct == Type::i64()) {
            // 書き換え済みの整数 SSA（mod.i 等）を値として使う箇所。
            Op* fx = make("xyo.from_int", {v}, {Type::value()});
            push(b, out, fx);
            return fx->result(0);
        }
        if (ct == Type::boolean()) {
            Op* bv = make("xyo.boolval", {v}, {Type::value()});
            push(b, out, bv);
            return bv->result(0);
        }
        if (ct == Type::f64()) {
            Op* bx = make("xyo.box.f", {v}, {Type::value()});
            push(b, out, bx);
            return bx->result(0);
        }
        return v;
    }
    /// 昇格変数の f64 影。整数変数は to_num(from_int(iv))（正確）。
    Value dOf(const Value& v, Block& b, std::vector<Op*>& out) {
        if (v.op) {
            // box.f(f) の数値影は f 自身（to_num を挟まない）。
            if (v.op->name == "xyo.box.f" && !v.op->operands.empty())
                return v.op->operands[0];
            // days2000 の f64 影は専用 op で直接得る（boxed 値→to_num の
            // tag 検査/スロット往復を経ない。生成した boxed 側は DCE で消える）。
            if (v.op->name == "xyo.days2000") {
                Op* c = make("xyo.days2000.f64", {}, {Type::f64()});
                push(b, out, c);
                return c->result(0);
            }
            auto it = getvarOf.find(v.op);
            if (it != getvarOf.end()) {
                LoopCandidate& c = cands[it->second];
                if (c.isInt) {
                    Value bits = intBitsOf(c.iv, b, out);
                    Op* t = make("xyo.to_num", {bits}, {Type::f64()});
                    push(b, out, t);
                    return t->result(0);
                }
                return c.d;
            }
        }
        if (curType(v) == Type::f64()) return v;
        uint64_t bits = 0;
        if (v.op && constBitsOf(v.op, &bits)) {
            Op* c = make("xyo.const.f64", {}, {Type::f64()},
                         {{"d", Attr::real(xyo_to_num(bits))}});
            push(b, out, c);
            return c->result(0);
        }
        Value bv = bitsOf(v, b, out);
        Op* t = make("xyo.to_num", {bv}, {Type::f64()});
        push(b, out, t);
        return t->result(0);
    }
    /// 「素の非 NaN double か」の i1。定数はコンパイル時に畳む。
    Value okOf(const Value& v, Block& b, std::vector<Op*>& out) {
        if (v.op) {
            auto it = getvarOf.find(v.op);
            if (it != getvarOf.end()) {
                Value cb = bitsOf(v, b, out);
                Op* ok = make("xyo.num_ok", {cb}, {Type::boolean()});
                push(b, out, ok);
                return ok->result(0);
            }
            uint64_t bits = 0;
            if (constBitsOf(v.op, &bits)) {
                double d;
                std::memcpy(&d, &bits, sizeof(d));
                const bool ok = bits < static_cast<uint64_t>(xyo::mir::val::kNan) &&
                                d == d;
                Op* c = make("xyo.const", {}, {Type::boolean()},
                             {{"bits", Attr::integer(ok ? 1 : 0)}});
                push(b, out, c);
                return c->result(0);
            }
            if (v.op->name == "xyo.cmp.f" || v.op->name == "xyo.lt" ||
                v.op->name == "xyo.gt" || v.op->name == "xyo.eq" ||
                v.op->name == "xyo.truthy" || v.op->name == "xyo.not" ||
                v.op->name == "xyo.and" || v.op->name == "xyo.or") {
                Op* c = make("xyo.const", {}, {Type::boolean()},
                             {{"bits", Attr::integer(0)}});
                push(b, out, c);
                return c->result(0);
            }
        }
        Value bv = bitsOf(v, b, out);
        Op* ok = make("xyo.num_ok", {bv}, {Type::boolean()});
        push(b, out, ok);
        return ok->result(0);
    }
    /// 定数の i1 を作る（コンパイル時定数）。
    Value constBool(bool v, Block& b, std::vector<Op*>& out) {
        Op* c = make("xyo.const", {}, {Type::boolean()},
                     {{"bits", Attr::integer(v ? 1 : 0)}});
        push(b, out, c);
        return c->result(0);
    }
    Value constF64(double d, Block& b, std::vector<Op*>& out) {
        Op* c = make("xyo.const.f64", {}, {Type::f64()}, {{"d", Attr::real(d)}});
        push(b, out, c);
        return c->result(0);
    }

    /// --- 整数プロモーションの解析 ---
    /// 整数値の抽象値。ok=false は「整数と証明できない」。
    /// tainted=true は昇格候補の getvar を含む（= ループ運搬値に依存）。
    struct IntVal {
        bool ok = false;
        bool tainted = false;
        int64_t lo = 0;
        int64_t hi = 0;
    };

    static IntVal intUnknown(bool tainted) {
        IntVal r;
        r.ok = false;
        r.tainted = tainted;
        return r;
    }

    static IntVal intRange(int64_t lo, int64_t hi, bool tainted) {
        IntVal r;
        r.ok = true;
        r.tainted = tainted;
        r.lo = lo;
        r.hi = hi;
        return r;
    }

    /// preheader の SSA 値が整数定数範囲に収まるか（if の両枝 yield と
    /// select を再帰的に辿る）。外側ループの昇格で preheader の if が
    /// 値 select 形へ書き換わっても stx/sty の 0/1 範囲を回復する。
    bool preValueIntRange(const Value& v,
                          std::pair<int64_t, int64_t>* out,
                          int depth = 0) const {
        if (!v.op || depth > 6) return false;
        int64_t c = 0;
        if (intConstValue(v, &c)) {
            *out = {c, c};
            return true;
        }
        const OpName& n = v.op->name;
        if (n == "xyo.if") {
            if (v.op->regions.size() != 2) return false;
            Region* r0 = v.op->region(0);
            Region* r1 = v.op->region(1);
            if (!r0 || !r1 || r0->blocks.size() != 1 ||
                r1->blocks.size() != 1 || !r0->entry() || !r1->entry())
                return false;
            auto yieldRange = [&](Block* b,
                                  std::pair<int64_t, int64_t>* r) -> bool {
                Op* y = b->lastOp();
                if (!y || y->name != "xyo.yield" ||
                    v.index >= y->operands.size())
                    return false;
                return preValueIntRange(y->operands[v.index], r,
                                        depth + 1);
            };
            std::pair<int64_t, int64_t> a, b;
            if (!yieldRange(r0->entry(), &a) ||
                !yieldRange(r1->entry(), &b))
                return false;
            *out = {std::min(a.first, b.first),
                    std::max(a.second, b.second)};
            return true;
        }
        if (n == "xyo.select" && v.op->operands.size() == 3) {
            std::pair<int64_t, int64_t> a, b;
            if (!preValueIntRange(v.op->operands[1], &a, depth + 1) ||
                !preValueIntRange(v.op->operands[2], &b, depth + 1))
                return false;
            *out = {std::min(a.first, b.first),
                    std::max(a.second, b.second)};
            return true;
        }
        return false;
    }

    /// preheader の 1 枝を前進走査し、代入された変数の証明範囲を集める。
    /// setvar の右辺が整数定数なら concrete、それ以外は unknown。
    /// 入れ子 if は両枝の合流（両枝 concrete のみ範囲化）を行う。
    /// 副作用・未知 op・複数ブロック region は false（呼び出し側は打ち切り）。
    struct PreBranchRanges {
        std::unordered_map<std::string, std::pair<int64_t, int64_t>> concrete;
        std::unordered_set<std::string> unknown;
    };
    bool preBranchRanges(Block& blk, PreBranchRanges& info,
                         int depth = 0) const {
        if (depth > 6) return false;
        for (Op* op : blk.ops) {
            const OpName& n = op->name;
            if (n == "xyo.setvar") {
                if (op->operands.empty()) continue;
                std::string id(op->attrStr("id"));
                info.concrete.erase(id);
                info.unknown.erase(id);
                int64_t c = 0;
                if (intConstValue(op->operands[0], &c))
                    info.concrete[id] = {c, c};
                else
                    info.unknown.insert(id);
                continue;
            }
            if (n == "xyo.if") {
                if (op->regions.size() != 2) return false;
                Region* r0 = op->region(0);
                Region* r1 = op->region(1);
                if (!r0 || !r1 || r0->blocks.size() != 1 ||
                    r1->blocks.size() != 1 || !r0->entry() || !r1->entry())
                    return false;
                PreBranchRanges t, e;
                if (!preBranchRanges(*r0->entry(), t, depth + 1) ||
                    !preBranchRanges(*r1->entry(), e, depth + 1))
                    return false;
                std::unordered_set<std::string> keys;
                for (const auto& kv : t.concrete) keys.insert(kv.first);
                for (const auto& kv : t.unknown) keys.insert(kv);
                for (const auto& kv : e.concrete) keys.insert(kv.first);
                for (const auto& kv : e.unknown) keys.insert(kv);
                for (const std::string& id : keys) {
                    info.concrete.erase(id);
                    info.unknown.erase(id);
                    auto tc = t.concrete.find(id);
                    auto ec = e.concrete.find(id);
                    if (tc != t.concrete.end() && ec != e.concrete.end()) {
                        info.concrete[id] = {
                            std::min(tc->second.first, ec->second.first),
                            std::max(tc->second.second, ec->second.second)};
                    } else {
                        info.unknown.insert(id);
                    }
                }
                continue;
            }
            // 変数を書かない op のみ許可する（yield は構造的終端で
            // スケジューラへの実際の譲りではない。loop_yield は不許可）。
            if (dialect::isPure(n) || n == "xyo.getvar" || n == "xyo.yield")
                continue;
            if (n.size() > 9 && n.compare(0, 9, "xyo.list.") == 0 &&
                op->regions.empty())
                continue;
            return false;
        }
        return true;
    }

    /// preheader（parent の fromIndex より前）を逆走し、定数代入を集める。
    /// 最も近い同一 var への setvar が整数リテラルなら entry。
    /// 直前の if が両枝で定数を代入する場合は範囲（両枝で異なるなら
    /// intEntryRanges）として拾う。region・呼び出し・compat・停止・待機
    /// などに当たったら打ち切り。
    /// 本体内の getvar はループ運搬値、preheader の getvar はこの写像で
    /// 定数化できる（位置に依存するため呼び出し側で使い分ける）。
    void scanIntConstsFrom(
        size_t fromIndex, std::unordered_map<std::string, int64_t>& out,
        std::unordered_set<std::string>* negZero = nullptr,
        std::unordered_map<std::string, std::pair<int64_t, int64_t>>*
            outRanges = nullptr) const {
        out.clear();
        if (outRanges) outRanges->clear();
        if (intDebug()) {
            std::fprintf(stderr, "[mlir-int] scan from=%zu size=%zu\n",
                         fromIndex, parent.ops.size());
        }
        std::unordered_set<std::string> killed;
        for (size_t k = fromIndex; k > 0;) {
            --k;
            Op* op = parent.ops[k];
            if (intDebug() && k < 5) {
                std::string extra;
                if (op->name == "xyo.setvar")
                    extra = " id=" + std::string(op->attrStr("id"));
                std::fprintf(stderr, "[mlir-int]   [%zu] %s%s\n", k,
                             op->name.c_str(), extra.c_str());
            }
            const OpName& n = op->name;
            if (n == "xyo.setvar") {
                if (op->operands.empty()) continue;
                std::string id(op->attrStr("id"));
                if (killed.count(id)) continue;
                killed.insert(id);
                int64_t c = 0;
                if (intConstValue(op->operands[0], &c)) {
                    out[id] = c;
                    if (outRanges) (*outRanges)[id] = {c, c};
                    if (negZero) {
                        bool nz = false;
                        const Value& cv = op->operands[0];
                        if (cv.op && cv.op->name == "xyo.const") {
                            uint64_t b = 0;
                            if (constBits(cv.op, &b) &&
                                b < static_cast<uint64_t>(val::kNan)) {
                                double d = 0.0;
                                std::memcpy(&d, &b, sizeof(d));
                                if (d == 0.0 && std::signbit(d)) nz = true;
                            }
                        } else if (cv.op &&
                                   cv.op->name == "xyo.const.f64") {
                            const Attr* a = cv.op->attr("d");
                            if (a && a->isDouble() && a->d == 0.0 &&
                                std::signbit(a->d))
                                nz = true;
                        }
                        if (nz) negZero->insert(id);
                        else negZero->erase(id);
                    }
                } else if (preHeaderRangeEnabled()) {
                    std::pair<int64_t, int64_t> rg;
                    if (preValueIntRange(op->operands[0], &rg)) {
                        if (outRanges) (*outRanges)[id] = rg;
                        if (rg.first == rg.second) {
                            out[id] = rg.first;
                            if (negZero && rg.first <= 0 && 0 <= rg.second)
                                negZero->insert(id);
                        } else {
                            out.erase(id);
                        }
                    }
                }
                continue;
            }
            if (preHeaderRangeEnabled() && n == "xyo.if") {
                if (op->regions.size() != 2) return;
                Region* r0 = op->region(0);
                Region* r1 = op->region(1);
                if (!r0 || !r1 || r0->blocks.size() != 1 ||
                    r1->blocks.size() != 1 || !r0->entry() || !r1->entry())
                    return;
                PreBranchRanges t, e;
                if (!preBranchRanges(*r0->entry(), t, 0) ||
                    !preBranchRanges(*r1->entry(), e, 0))
                    return;
                std::unordered_set<std::string> keys;
                for (const auto& kv : t.concrete) keys.insert(kv.first);
                for (const auto& kv : t.unknown) keys.insert(kv);
                for (const auto& kv : e.concrete) keys.insert(kv.first);
                for (const auto& kv : e.unknown) keys.insert(kv);
                for (const std::string& id : keys) {
                    if (killed.count(id)) continue;
                    killed.insert(id);
                    auto tc = t.concrete.find(id);
                    auto ec = e.concrete.find(id);
                    if (tc == t.concrete.end() || ec == e.concrete.end()) {
                        out.erase(id);
                        if (outRanges) outRanges->erase(id);
                        continue;
                    }
                    const int64_t lo =
                        std::min(tc->second.first, ec->second.first);
                    const int64_t hi =
                        std::max(tc->second.second, ec->second.second);
                    if (outRanges) (*outRanges)[id] = {lo, hi};
                    if (lo == hi) {
                        out[id] = lo;
                        // 分岐定数の -0.0 判定は値の明示を持たないため
                        // 0 を含む範囲は保守的に negZero 扱いにする
                        // （実行時ガードが付くだけで意味は不変）。
                        if (negZero && lo <= 0 && 0 <= hi)
                            negZero->insert(id);
                    } else {
                        out.erase(id);
                    }
                }
                continue;
            }
            if (dialect::isPure(n) || n == "xyo.getvar") continue;
            // リスト葉 op はスカラー変数を書かないので飛ばす。fill と
            // 初期化の順序（add→set／set→add）に依らず entry を拾う。
            // region を持つものは従来どおり打ち切り（保守側）。
            if (n.size() > 9 && n.compare(0, 9, "xyo.list.") == 0 &&
                op->regions.empty())
                continue;
            return;  // 打ち切り（これより前は見ない）
        }
    }

    void scanIntConsts() {
        intConstNegZero.clear();
        intEntryRanges.clear();
        scanIntConstsFrom(loopIndex, intConsts, &intConstNegZero,
                          &intEntryRanges);
    }

    /// 入れ子 if の内側で昇格候補へ書き込むか（区間合流が要るため
    /// 整数プロモーションの対象外にする）。
    bool hasIntIfWrite(Block& b, int depth = 0) const {
        if (depth > 8) return true;
        for (Op* op : b.ops) {
            if (op->name == "xyo.if") {
                for (auto& r : op->regions) {
                    if (!r || r->blocks.size() != 1) continue;
                    if (hasIntIfWrite(*r->entry(), depth + 1)) return true;
                }
                continue;
            }
            if (op->name == "xyo.setvar" && !op->operands.empty()) {
                std::string id(op->attrStr("id"));
                if (cands.count(id) && depth > 0) return true;
            }
        }
        return false;
    }

    /// 本体中の if がすべて「候補変数への単純代入のみ」で構成された
    /// 2 領域か。そうなら両分岐を評価して select にできる（分岐なし）。
    bool intIfsSupported(Block& b, int depth = 0) const {
        if (depth > 4) return false;
        for (Op* op : b.ops) {
            if (op->name == "xyo.if") {
                if (op->regions.size() != 2) return false;
                for (auto& r : op->regions) {
                    if (!r || r->blocks.size() != 1) return false;
                    Block* rb = r->entry();
                    std::unordered_set<std::string> seen;
                    for (Op* o : rb->ops) {
                        if (ifRegionOpOk(o, &seen)) continue;
                        return false;
                    }
                }
                continue;
            }
            if (op->name == "xyo.while" || op->name == "xyo.repeat" ||
                op->name == "xyo.for_each" || op->name == "xyo.forever")
                return false;
        }
        return true;
    }

    /// if 領域内で許す op: terminator / 純粋 op / 候補の getvar /
    /// 候補への setvar（同一領域で 1 回まで）。
    bool ifRegionOpOk(Op* o, std::unordered_set<std::string>* seen) const {
        if (!o) return false;
        if (o->name == "xyo.yield") return true;
        if (o->name == "xyo.setvar") {
            if (o->operands.empty()) return false;
            const std::string id(o->attrStr("id"));
            if (!cands.count(id)) return false;
            return seen->insert(id).second;
        }
        if (o->name == "xyo.getvar" || dialect::isPure(o->name))
            return o->regions.empty();
        return false;
    }

    /// 1 個の if が「候補への単純代入のみ」の 2 領域か（倍精度 select 用）。
    bool floatIfSelectable(const Op* op) const {
        if (!op || op->regions.size() != 2 || op->operands.size() != 1)
            return false;
        for (auto& r : op->regions) {
            if (!r || r->blocks.size() != 1) return false;
            std::unordered_set<std::string> seen;
            for (Op* o : r->entry()->ops) {
                if (ifRegionOpOk(o, &seen)) continue;
                return false;
            }
        }
        return true;
    }

    /// 1 個の if が「候補への単純代入のみ」の 2 領域か（select 化の前提）。
    bool intIfSelectable(const Op* op) const {
        if (!op || op->name != "xyo.if" || op->regions.size() != 2 ||
            op->operands.size() != 1)
            return false;
        for (auto& r : op->regions) {
            if (!r || r->blocks.size() != 1) return false;
            std::unordered_set<std::string> seen;
            for (Op* o : r->entry()->ops) {
                if (ifRegionOpOk(o, &seen)) continue;
                return false;
            }
        }
        return true;
    }

    /// op がループ本体（+入れ子 if）の内側にあるか。
    bool inLoopBody(const Op* op) const {
        const Block* b = op ? op->parent : nullptr;
        while (b) {
            if (b == &body) return true;
            // while の cond 領域もこのループの一部（値は loop-carried の
            // iv から来る）。条件式の区間評価（condBound）で getvar を
            // 外側定数扱いにしない。
            if (b->parent && b->parent->owner == loop) return true;
            if (!b->parent) return false;
            Op* owner = b->parent->owner;
            b = owner ? owner->parent : nullptr;
        }
        return false;
    }

    /// 本体内 getvar の整数定数（preheader 由来）。本体外は位置で判定。
    bool outerIntConst(const Value& v, int64_t* out) const {
        if (!v.op || v.op->name != "xyo.getvar") return false;
        // 親ブロック内の位置を探す（preheader の直線コードのみ対象）。
        const Block* pb = v.op->parent;
        if (pb != &parent) return false;
        size_t idx = 0;
        bool found = false;
        for (size_t i = 0; i < parent.ops.size(); ++i) {
            if (parent.ops[i] == v.op) {
                idx = i;
                found = true;
                break;
            }
        }
        if (!found) return false;
        std::unordered_map<std::string, int64_t> m;
        scanIntConstsFrom(idx, m);
        auto it = m.find(std::string(v.op->attrStr("id")));
        if (it == m.end()) return false;
        *out = it->second;
        return true;
    }

    /// 値の整数評価（DAG 再帰。ループ運搬は iv 写像経由で読む）。
    IntVal evalIntValue(
        const Value& v,
        const std::unordered_map<std::string, std::pair<int64_t, int64_t>>& iv,
        std::unordered_map<Op*, IntVal>& memo) {
        auto mit = memo.find(v.op);
        if (v.op && mit != memo.end()) return mit->second;
        // 分岐依存の精密区間（div の偶数証明）。op が分岐内にしかない
        // ため、記録時の区間がそのまま有効。
        if (v.op) {
            auto dit = divRanges_.find(v.op);
            if (dit != divRanges_.end())
                return intRange(dit->second.first, dit->second.second,
                                true);
        }
        IntVal r = evalIntUnmemo(v, iv, memo);
        if (v.op && r.ok) intProvenOps.insert(v.op);
        return r;
    }

    IntVal evalIntUnmemo(
        const Value& v,
        const std::unordered_map<std::string, std::pair<int64_t, int64_t>>& iv,
        std::unordered_map<Op*, IntVal>& memo) {
        if (!v.op) {
            // i32 block 引数（昇格ループが運ぶ整数値）は argRanges_ に
            // 区間があれば整数として証明できる。
            if (v.isBlockArg()) {
                auto ait = argRanges_.find({v.block, v.argIndex});
                if (ait != argRanges_.end())
                    return intRange(ait->second.first, ait->second.second,
                                    true);
                // f64/value の運搬 block 引数は変数 id 経由で外側範囲を
                // 引く。読み取り専用の外側 i32 変数が f64 で運ばれる
                // 入れ子ループの index 式を証明するために使う。
                auto vit = argVar_.find({v.block, v.argIndex});
                if (vit != argVar_.end() &&
                    !loopWrites_.count(vit->second)) {
                    auto oit = outerRanges_.find(vit->second);
                    if (oit != outerRanges_.end())
                        return intRange(oit->second.first,
                                        oit->second.second, true);
                }
            }
            return intUnknown(false);
        }
        Op* op = v.op;
        const OpName& n = op->name;
        if (n == "xyo.getvar") {
            std::string id(op->attrStr("id"));
            if (inLoopBody(op)) {
                // 本体内: 候補は運搬値、それ以外は loop entry 時の
                // preheader 定数（ループ内で書かれないため不変）。
                auto it = iv.find(id);
                if (it != iv.end())
                    return intRange(it->second.first, it->second.second,
                                    true);
                // preheader 定数は「ループ内で書かれない変数」にだけ
                // 適用できる。書き換えられる変数（mandel の k_x/k_y 等）を
                // 入口の値で固定すると、反復ごとに値が変わるのに定数として
                // 評価し、整数性を誤証明して i32 輸送で値を壊す
                // （found: mandel 型 while の acc 倍増）。
                static const bool noFix = [] {
                    const char* e = std::getenv("XYO_MLIR_LOOPWRITECONST");
                    return e && e[0] == '1';
                }();
                auto cit = (!noFix && loopWrites_.count(id))
                               ? intConsts.end()
                               : intConsts.find(id);
                if (cit != intConsts.end())
                    return intRange(cit->second, cit->second, false);
                // 祖先ループが i32 昇格したループ不変変数: このループで
                // 書き込まれないものだけ、その区間を引く（書き込まれる
                // 変数は値が変わるので外側の区間は使えない）。
                if (!loopWrites_.count(id)) {
                    auto oit = outerRanges_.find(id);
                    if (oit != outerRanges_.end())
                        return intRange(oit->second.first,
                                        oit->second.second, true);
                }
                return intUnknown(false);
            }
            // 本体外（preheader 等）: 位置依存の定数のみ信用する。
            int64_t c = 0;
            if (outerIntConst(v, &c)) return intRange(c, c, false);
            return intUnknown(false);
        }
        if (n == "xyo.const" || n == "xyo.const.f64") {
            int64_t c = 0;
            if (intConstValue(v, &c)) return intRange(c, c, false);
            return intUnknown(false);
        }
        if (n == "xyo.const.i") {
            // i32 定数（{v} attr）。i32 範囲なのでそのまま整数。
            const Attr* a = op->attr("v");
            if (a && a->isInt())
                return intRange(a->i, a->i, false);
            return intUnknown(false);
        }
        // 値を保存する変換: box.f(f64→value) / to_num(value→f64) /
        // from_int(i32→value) は整数値をそのまま運ぶ。to_int(value→i32)
        // は入力が i32 範囲の整数と証明できたときだけ恒等。
        if (n == "xyo.box.f" || n == "xyo.to_num" || n == "xyo.from_int") {
            if (op->operands.empty()) return intUnknown(false);
            return evalIntValue(op->operands[0], iv, memo);
        }
        if (n == "xyo.to_int") {
            if (op->operands.empty()) return intUnknown(false);
            IntVal a = evalIntValue(op->operands[0], iv, memo);
            if (!a.ok) return intUnknown(a.tainted);
            if (a.lo < INT32_MIN || a.hi > INT32_MAX)
                return intUnknown(a.tainted);
            return a;
        }
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
            n == "xyo.add.i" || n == "xyo.sub.i" || n == "xyo.mul.i") {
            if (op->operands.size() != 2)
                return intUnknown(false);
            // .f/.i 変種を基底名へ正規化（整数値なら範囲算術は同一。
            // 結果が i32 に収まることを下で検査するので f64 精度も安全）。
            std::string base = n;
            if (base.size() > 2 &&
                (base.compare(base.size() - 2, 2, ".f") == 0 ||
                 base.compare(base.size() - 2, 2, ".i") == 0))
                base.resize(base.size() - 2);
            IntVal a = evalIntValue(op->operands[0], iv, memo);
            IntVal b = evalIntValue(op->operands[1], iv, memo);
            if (!a.ok || !b.ok)
                return intUnknown(a.tainted || b.tainted);
            if (base == "xyo.mul") {
                // -0.0 の生成を避ける（i32 輸送で +0 になり 1/x の符号が
                // 変わる）。+0 と負数の積だけが -0 になり得る。
                const bool aHasZero = a.lo <= 0 && 0 <= a.hi;
                const bool bHasZero = b.lo <= 0 && 0 <= b.hi;
                if ((aHasZero && b.lo < 0) || (bHasZero && a.lo < 0))
                    return intUnknown(a.tainted || b.tainted);
            }
            xyo_i128 lo, hi;
            if (base == "xyo.add") {
                lo = (xyo_i128)a.lo + b.lo;
                hi = (xyo_i128)a.hi + b.hi;
            } else if (base == "xyo.sub") {
                lo = (xyo_i128)a.lo - b.hi;
                hi = (xyo_i128)a.hi - b.lo;
            } else {
                xyo_i128 p[4] = {(xyo_i128)a.lo * b.lo, (xyo_i128)a.lo * b.hi,
                                (xyo_i128)a.hi * b.lo, (xyo_i128)a.hi * b.hi};
                lo = hi = p[0];
                for (int k = 1; k < 4; ++k) {
                    if (p[k] < lo) lo = p[k];
                    if (p[k] > hi) hi = p[k];
                }
            }
            if (lo < INT32_MIN || hi > INT32_MAX)
                return intUnknown(a.tainted || b.tainted);
            return intRange((int64_t)lo, (int64_t)hi,
                            a.tainted || b.tainted);
        }
        if (n == "xyo.round") {
            // round は有限値を有限の整数値へ写す。入力が NaN になり得ない
            // ことが分かれば整数化できる。
            // - 入力が整数証明済み → そのまま（round(int) == int）。
            // - 入力が div(intV, 非零定数) → 有限（intV 有限 ÷ 非零は有限、
            //   オーバーフローなし）なので区間を丸めて返す。
            //   math_round の round(k_i/7) 典型形。
            if (op->operands.size() != 1) return intUnknown(false);
            const Value& xr = op->operands[0];
            IntVal xa = evalIntValue(xr, iv, memo);
            if (xa.ok) {
                // 整数入力はそのまま。
                if (xa.lo < INT32_MIN || xa.hi > INT32_MAX)
                    return intUnknown(xa.tainted);
                IntVal r = intRange(xa.lo, xa.hi, xa.tainted);
                divRanges_[op] = {r.lo, r.hi};
                return r;
            }
            if (xr.op && xr.op->name == "xyo.div" &&
                xr.op->operands.size() == 2) {
                const Value& num = xr.op->operands[0];
                const Value& den = xr.op->operands[1];
                int64_t kk = 0;
                if (!intConstValue(den, &kk) || kk == 0)
                    return intUnknown(false);
                IntVal na = evalIntValue(num, iv, memo);
                if (!na.ok) return intUnknown(na.tainted);
                if (na.lo < INT32_MIN || na.hi > INT32_MAX)
                    return intUnknown(na.tainted);
                // 有限 ÷ 非零 = 有限。round は単調非減少なので
                // [round(lo/k), round(hi/k)] が健全（k の符号で逆転に注意）。
                auto jround = [](double x) -> int64_t {
                    double r = std::floor(x + 0.5);
                    // jsRound の端点調整（+0.5 ちょうど等）は区間の外側へ
                    // 丸めるので無視できる（2 以内の誤差は許さないため
                    // 正確に floor(x+0.5) を使う）。
                    if (r < (double)INT32_MIN || r > (double)INT32_MAX)
                        return INT64_MAX;
                    return (int64_t)r;
                };
                double kd = (double)kk;
                int64_t rlo = jround((double)na.lo / kd);
                int64_t rhi = jround((double)na.hi / kd);
                if (rlo == INT64_MAX || rhi == INT64_MAX)
                    return intUnknown(na.tainted);
                int64_t nlo = std::min(rlo, rhi);
                int64_t nhi = std::max(rlo, rhi);
                if (nlo < INT32_MIN || nhi > INT32_MAX)
                    return intUnknown(na.tainted);
                IntVal r = intRange(nlo, nhi, na.tainted);
                divRanges_[op] = {r.lo, r.hi};
                return r;
            }
            return intUnknown(false);
        }
        if (n == "xyo.div") {
            // 除算は原則として整数値ではない（5/2 = 2.5）。
            // ただし除数が定数 2 で被除数が偶数証明済みなら正確
            // （collatz の n/2）。偶数性は `if (mod(V,2)==0)` の真側で
            // evenVars_ に記録される。trig の atan(i/100) のように
            // 証明が無いものは従来どおり対象外。
            if (op->operands.size() != 2) return intUnknown(false);
            int64_t dd = 0;
            if (!intConstValue(op->operands[1], &dd) || dd != 2)
                return intUnknown(false);
            const Value& num = op->operands[0];
            int64_t lo = 0, hi = 0;
            bool tainted = false;
            if (num.op && num.op->name == "xyo.getvar") {
                std::string id(num.op->attrStr("id"));
                auto it = iv.find(id);
                if (it == iv.end() || !evenVars_.count(id))
                    return intUnknown(false);
                lo = it->second.first;
                hi = it->second.second;
                tainted = true;
            } else {
                int64_t c = 0;
                if (!intConstValue(num, &c) || (c & 1) != 0)
                    return intUnknown(false);
                lo = hi = c;
            }
            // 偶数 ÷ 2 は正確。ceil/floor で区間を狭める
            // （境界が奇数でも外側へ丸めるので健全）。
            auto ceilDiv2 = [](int64_t x) -> int64_t {
                return x >= 0 ? (x + 1) / 2 : x / 2;
            };
            auto floorDiv2 = [](int64_t x) -> int64_t {
                return x >= 0 ? x / 2 : (x - 1) / 2;
            };
            int64_t nlo = ceilDiv2(lo), nhi = floorDiv2(hi);
            if (nlo > nhi) return intUnknown(false);
            if (nlo < INT32_MIN || nhi > INT32_MAX)
                return intUnknown(false);
            IntVal r = intRange(nlo, nhi, tainted);
            divRanges_[op] = {nlo, nhi};
            return r;
        }
        if (n == "xyo.mod") {
            if (op->operands.size() != 2)
                return intUnknown(false);
            IntVal a = evalIntValue(op->operands[0], iv, memo);
            if (!a.ok) return intUnknown(a.tainted);
            // i32 輸送は -0.0 を表現できない。負の被除数が割り切れると
            // runtime の fmod 経路は -0.0 を返すが、整数剰余は +0 に
            // なるため、非負と証明できる入力だけを整数とみなす。
            if (a.lo < 0) return intUnknown(a.tainted);
            int64_t m = 0;
            if (intConstValue(op->operands[1], &m)) {
                if (m <= 0 || m > INT32_MAX)
                    return intUnknown(a.tainted);
                // 正の除数で被除数が非負なら [0, min(hi,m-1)]。
                return intRange(0, std::min(a.hi, m - 1), a.tainted);
            }
            // ネイティブ lowering は正除数なら変数除数も srem+補正で i32
            // のまま計算できる（LLVM の mod.i は定数除数限定なので、
            // native backend 実行時だけ有効にする — xyo-mir 自体は
            // XYO_JIT_BACKEND_NATIVE 付きでビルドされないため実行時フック）。
            if (dialect::pairKindsSupported()) {
                IntVal d = evalIntValue(op->operands[1], iv, memo);
                if (!d.ok || d.lo <= 0 || d.hi > INT32_MAX)
                    return intUnknown(a.tainted || d.tainted);
                return intRange(0, std::min(a.hi, d.hi - 1),
                                a.tainted || d.tainted);
            }
            return intUnknown(a.tainted);
        }
        if (n == "xyo.list.item" || n == "xyo.list.item.i") {
            // exact range のあるリストの読みは整数。範囲外は空文字列→
            // 数値 0 になるので、区間は 0 で広げたものを返す。
            if (op->operands.empty() || !op->operands[0].op)
                return intUnknown(false);
            std::string lid(op->operands[0].op->attrStr("id"));
            auto lr = m.intListRanges.find(lid);
            if (lr == m.intListRanges.end()) {
                bool t = false;
                for (const Value& u : op->operands)
                    t = t || evalIntValue(u, iv, memo).tainted;
                return intUnknown(t);
            }
            bool t = false;
            if (op->operands.size() > 1)
                t = evalIntValue(op->operands[1], iv, memo).tainted;
            return intRange(lr->second.first, lr->second.second, t);
        }
        // 未知 op（select を含む）: 汚染だけ伝播（呼び出し側で
        // tainted&&!ok を弾く）。select は書き換えで扱わないため、
        // 候補に触れるとループ全体が倍精度になる。
        // 未知 op: 汚染だけ伝播（呼び出し側で tainted&&!ok を弾く）。
        bool t = false;
        for (const Value& u : op->operands)
            t = t || evalIntValue(u, iv, memo).tainted;
        return intUnknown(t);
    }

    /// `setvar` のオペランドが「必ず数値 Value を生成する」か。int 輸送は
    /// store を num(int) にするので、整数として読めるが数値でない値
    /// （正準形の整数文字列、bool、文字を返し得る op）を書き込むと表現が
    /// interp とずれる。ここで保守的に拒否した変数は 'b' 運搬（生 bits
    /// 保持）に落ちるため意味は壊れない。
    bool exactIntOperand(
        const Value& v,
        const std::unordered_map<std::string, std::pair<int64_t, int64_t>>&
            iv,
        int depth = 0) const {
        // block 引数（'b' 運搬の生 bits）は文字列を持ち得るので不可。
        if (!v.op || depth > 8) return false;
        Op* op = v.op;
        const OpName& n = op->name;
        if (n == "xyo.const") {
            uint64_t bits = 0;
            if (!constBits(op, &bits)) return false;
            // 整数輸送は store を数値 bits へ変える。正準形の整数文字列
            // （s:"1"）は数値として読めても storage type が違うので、
            // set/copy でそのまま残る限り数値 Value 確定とはみなせない。
            return isNumericBits(bits);
        }
        if (n == "xyo.const.f64") return true;
        if (n == "xyo.getvar") {
            // 整数候補（i32 運搬 = 常に数値）だけ。他の変数は文字列を
            // 持ち得る。entry の const は値ではなく型を見るので除外。
            return iv.count(std::string(op->attrStr("id"))) != 0;
        }
        // .i 系・from_int・to_int は常に数値 Value。
        if (n == "xyo.from_int" ||
            (n.size() > 2 && n.compare(n.size() - 2, 2, ".i") == 0 &&
             n != "xyo.list.item.i" && n != "xyo.list.itemnum.i"))
            return true;
        // 四則・mod・round・from_num 等はオペランドの storage type に
        // 関係なく必ず数値 Value を返す。整数性と範囲は直前の
        // evalIntValue が証明済みなので、ここでオペランドへ raw bits の
        // 数値性まで要求すると `change i by "1"` のような正しい形まで
        // 落ちる。逆に boolval/num_ok は boolean Value なので数値とは
        // みなさない。
        if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
            n == "xyo.div" || n == "xyo.mod" || n == "xyo.round" ||
            n == "xyo.from_num" || n == "xyo.mathop" ||
            n == "xyo.list.len" || n == "xyo.list.itemnum" ||
            n == "xyo.strlen")
            return true;
        // select/if の両分岐が数値確定なら数値。
        if (n == "xyo.select" && op->operands.size() == 3)
            return exactIntOperand(op->operands[1], iv, depth + 1) &&
                   exactIntOperand(op->operands[2], iv, depth + 1);
        return false;
    }

    /// 本体（+ 入れ子 if）を走査する共有ヘルパー。
    template <typename F> void walkIntBody(Block& b, F&& fn, int depth = 0) {
        if (depth > 8) return;
        for (Op* op : b.ops) {
            if (op->name == "xyo.if" && op->regions.size() == 2) {
                bool ok = true;
                for (auto& r : op->regions) {
                    if (!r || r->blocks.size() != 1) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    for (auto& r : op->regions)
                        walkIntBody(*r->entry(), fn, depth + 1);
                    fn(op);
                    continue;
                }
            }
            fn(op);
        }
    }

    /// ループ全体の整数証明。成功時は cands の isInt/intEntry/intLo/intHi

    /// frontend の clean fixpoint と同じ基準での整数式判定（IR 版）。
    /// sameFuncOutside の計数に使い、数え方（ext）と一致させる。
    /// getvar は clean 集合（全書き込みが整数生成式）で判定する。
    bool cleanProvable(const Value& v, int depth = 0) const {
        if (!v.op || depth > 8) return false;
        int64_t c = 0;
        if (intConstValue(v, &c)) return true;
        Op* op = v.op;
        if (op->name == "xyo.getvar")
            return m.intCleanVars.count(std::string(op->attrStr("id"))) != 0;
        if (op->name == "xyo.list.item" || op->name == "xyo.list.item.i") {
            if (op->operands.empty() || !op->operands[0].op) return false;
            std::string lid(op->operands[0].op->attrStr("id"));
            return m.intListRanges.count(lid) != 0;
        }
        // xyo.div は整数値ではない（実数値と切り捨て表現が一致しない）。
        if (op->name == "xyo.add" || op->name == "xyo.sub" ||
            op->name == "xyo.mul" || op->name == "xyo.mod" ||
            op->name == "xyo.round" || op->name == "xyo.to_num") {
            for (const Value& u : op->operands)
                if (!cleanProvable(u, depth + 1)) return false;
            return true;
        }
        return false;
    }

    /// 整数値を作る式か（IR）。const 整数・整数化対象の getvar・
    /// add/sub/mul/mod/round/to_num（整数オペランド）・exact range リストの
    /// 要素読みを認める。
    bool intExprProvable(const Value& v,
                         const std::unordered_set<std::string>& intVars,
                         int depth = 0) const {
        if (!v.op || depth > 8) return false;
        int64_t c = 0;
        if (intConstValue(v, &c)) return true;
        Op* op = v.op;
        if (op->name == "xyo.getvar")
            return intVars.count(std::string(op->attrStr("id"))) != 0;
        if (op->name == "xyo.list.item" || op->name == "xyo.list.item.i") {
            if (op->operands.empty() || !op->operands[0].op) return false;
            std::string lid(op->operands[0].op->attrStr("id"));
            return m.intListRanges.count(lid) != 0;
        }
        // xyo.div は整数値ではない（実数値と切り捨て表現が一致しない）。
        // ただし round(div(X, 非零定数)) は有限値の丸めなので整数になる。
        if (op->name == "xyo.round" && op->operands.size() == 1) {
            const Value& x = op->operands[0];
            if (x.op && x.op->name == "xyo.div" &&
                x.op->operands.size() == 2) {
                int64_t kk = 0;
                if (intConstValue(x.op->operands[1], &kk) && kk != 0)
                    return intExprProvable(x.op->operands[0], intVars,
                                           depth + 1);
            }
        }
        if (op->name == "xyo.add" || op->name == "xyo.sub" ||
            op->name == "xyo.mul" || op->name == "xyo.mod" ||
            op->name == "xyo.round" || op->name == "xyo.to_num") {
            for (const Value& u : op->operands)
                if (!intExprProvable(u, intVars, depth + 1)) return false;
            return true;
        }
        return false;
    }

    /// ループ条件から head 時点の変数の範囲を求める（1 変数 vs 定数の
    /// 比較だけ）。until の条件は否定されているので bnot の個数で極性を
    /// 決める。条件が真である間しか body は走らないため、body 内の演算は
    /// この範囲を前提にしてよい。
    bool condBound(
        const std::string& id,
        const std::unordered_map<std::string,
                                 std::pair<int64_t, int64_t>>& iv,
        int64_t* lo, int64_t* hi) {
        if (loop->name != "xyo.while" || !loop->region(0)) return false;
        Block* cond = loop->region(0)->entry();
        if (!cond) return false;
        Op* term = cond->lastOp();
        if (!term || term->name != "xyo.condition" || term->operands.empty())
            return false;
        auto floorSqrt = [](int64_t v) -> int64_t {
            if (v <= 0) return 0;
            int64_t r = static_cast<int64_t>(std::sqrt((double)v));
            while ((r + 1) * (r + 1) <= v) ++r;
            while (r * r > v) --r;
            return r;
        };
        auto ceilSqrt = [&](int64_t v) -> int64_t {
            int64_t r = floorSqrt(v);
            if (r * r < v) ++r;
            return r;
        };
        // 変数 x の二乗（x*x）を返す。box/to_num 程度の変換は透過する。
        auto squareVar = [](const Value& x) -> std::string {
            Op* o = x.op;
            if (!o || (o->name != "xyo.mul" && o->name != "xyo.mul.f") ||
                o->operands.size() != 2)
                return {};
            auto varOf = [](const Value& v) -> std::string {
                Op* q = v.op;
                while (q && !q->operands.empty() &&
                       (q->name == "xyo.box.f" || q->name == "xyo.to_num" ||
                        q->name == "xyo.from_int" ||
                        q->name == "xyo.to_int"))
                    q = q->operands[0].op;
                if (q && q->name == "xyo.getvar")
                    return std::string(q->attrStr("id"));
                return {};
            };
            std::string a = varOf(o->operands[0]);
            if (!a.empty() && a == varOf(o->operands[1])) return a;
            return {};
        };
        // and/or の木を極性付きで降りる（条件が真のとき）。
        //   not(x)      : 極性反転
        //   and(a,b) 真 : 両方真   / 偽 : 不明
        //   or(a,b)  偽 : 両方偽   / 真 : 不明
        std::function<bool(const Value&, bool)> walk =
            [&](const Value& v, bool wantTrue) -> bool {
            if (!v.op) return false;
            const OpName& n = v.op->name;
            if (n == "xyo.bnot" || n == "xyo.not") {
                return !v.op->operands.empty() &&
                       walk(v.op->operands[0], !wantTrue);
            }
            const bool isAnd = n == "xyo.and" || n == "xyo.band";
            const bool isOr = n == "xyo.or" || n == "xyo.bor";
            if ((isAnd && wantTrue) || (isOr && !wantTrue)) {
                bool any = false;
                for (const Value& u : v.op->operands)
                    any = walk(u, wantTrue) || any;
                return any;
            }
            if (isAnd || isOr) return false;  // 片方だけの制約は不明
            if (v.op->operands.size() != 2) return false;
            const std::string& cmp = n;
            if (cmp != "xyo.gt" && cmp != "xyo.lt") return false;
            Value a = v.op->operands[0], b = v.op->operands[1];
            bool flipped = false;
            auto isSelf = [&](const Value& x) {
                return x.op && x.op->name == "xyo.getvar" &&
                       std::string(x.op->attrStr("id")) == id;
            };
            if (!isSelf(a) && !isSelf(b)) {
                // 二乗比較 x*x <= expr / >= expr（expr の区間は現在の iv で
                // 評価できる）。例: `until k_j*k_j > k_i || ...` の否定は
                // k_j*k_j <= k_i であり、k_i の区間（外側ループ由来）から
                // k_j の上界が得られる。これが無いと k_j の区間が発散して
                // 内側ループが box 経路（毎回の入口ガード）へ落ちる。
                const std::string sa = squareVar(a);
                const std::string sb = squareVar(b);
                std::string sid;
                bool sqLeft = true;
                Value other;
                if (sa == id) {
                    sid = sa;
                    other = b;
                    sqLeft = true;
                } else if (sb == id) {
                    sid = sb;
                    other = a;
                    sqLeft = false;
                } else {
                    return false;
                }
                std::string op = cmp;
                if (!sqLeft)
                    op = (cmp == "xyo.gt") ? "xyo.lt" : "xyo.gt";
                std::unordered_map<Op*, IntVal> memo;
                IntVal rv = evalIntValue(other, iv, memo);
                if (!rv.ok) return false;
                auto it = iv.find(id);
                if (it == iv.end()) return false;
                const int64_t curLo = it->second.first;
                const int64_t curHi = it->second.second;
                bool wantLe = false, wantGe = false;
                int64_t bound = 0;
                if (op == "xyo.gt") {
                    if (wantTrue) {  // sq > other >= rv.lo
                        wantGe = true;
                        bound = rv.lo + 1;
                    } else {  // sq <= other <= rv.hi
                        wantLe = true;
                        bound = rv.hi;
                    }
                } else {  // lt
                    if (wantTrue) {  // sq < other <= rv.hi
                        wantLe = true;
                        bound = rv.hi - 1;
                    } else {  // sq >= other >= rv.lo
                        wantGe = true;
                        bound = rv.lo;
                    }
                }
                if (wantLe) {
                    if (bound < 0) return false;
                    int64_t s = floorSqrt(bound);
                    if (s > 2147483647) s = 2147483647;
                    if (curLo >= 0) {
                        if (*hi > s) *hi = s;
                    } else if (curHi <= 0) {
                        if (*lo < -s) *lo = -s;
                    } else {
                        if (*hi > s) *hi = s;
                        if (*lo < -s) *lo = -s;
                    }
                    return true;
                }
                if (wantGe) {
                    if (bound <= 0) return false;
                    int64_t s = ceilSqrt(bound);
                    if (s > 2147483647) return false;
                    if (curLo >= 0) {
                        if (*lo < s) *lo = s;
                    } else if (curHi <= 0) {
                        if (*hi > -s) *hi = -s;
                    } else {
                        return false;
                    }
                    return true;
                }
                return false;
            }
            if (!isSelf(a)) {
                if (!isSelf(b)) return false;
                std::swap(a, b);
                flipped = true;
            }
            int64_t c = 0;
            if (!intConstValue(b, &c)) return false;
            std::string op = cmp;
            if (flipped) op = (cmp == "xyo.gt") ? "xyo.lt" : "xyo.gt";
            if (op == "xyo.gt") {
                if (wantTrue) {
                    if (*lo < c + 1) *lo = c + 1;
                } else {
                    if (*hi > c) *hi = c;
                }
            } else {  // lt
                if (wantTrue) {
                    if (*hi > c - 1) *hi = c - 1;
                } else {
                    if (*lo < c) *lo = c;
                }
            }
            return true;
        };
        return walk(term->operands[0], true);
    }

    /// repeat の定数回数 C から、その変数の head 区間の上界を求める。
    /// 本体の書き込みが「定数代入」または「自分自身 + 定数」だけで、
    /// 入れ子ループ内に書き込みが無いときだけ計算する。
    /// 変数 id の 1 反復あたりの変化量を「定数代入範囲 [cmin,cmax] と
    /// 正側・負側の増分合計 pos/neg」に分解する。repeatBoundOf と
    /// runBoxRepeat の実行時 prefix 計算の共通部品。
    struct DeltaSums {
        bool ok = false;
        int64_t cmin = INT64_MAX;
        int64_t cmax = INT64_MIN;
        int64_t pos = 0;  // clamp 済み（|delta| > 2^40 は飽和）
        int64_t neg = 0;
    };
    bool repeatDeltaSumsOf(const std::string& id,
                           const std::unordered_map<
                               std::string, std::pair<int64_t, int64_t>>& iv,
                           DeltaSums* out) {
        bool sawWrite = false;
        bool ok = true;
        int64_t cmin = INT64_MAX, cmax = INT64_MIN;
        xyo_i128 pos = 0, neg = 0;
        std::unordered_map<Op*, IntVal> memo;
        std::function<void(Block&, int)> walk = [&](Block& blk, int depth) {
            if (!ok || depth > 8) return;
            for (Op* op : blk.ops) {
                if (!ok) return;
                if (op->name == "xyo.if") {
                    if (op->regions.size() != 2) { ok = false; return; }
                    for (auto& r : op->regions) {
                        if (!r || r->blocks.size() != 1) { ok = false; return; }
                        walk(*r->entry(), depth + 1);
                    }
                    continue;
                }
                if (op->name == "xyo.while" || op->name == "xyo.repeat" ||
                    op->name == "xyo.for_each" || op->name == "xyo.forever") {
                    // 入れ子ループ内の書き込みは反復回数が不明 → 上界なし。
                    std::function<void(Block&, int)> scan =
                        [&](Block& nb, int d) {
                            if (d > 8) return;
                            for (Op* o : nb.ops) {
                                if (o->name == "xyo.setvar" &&
                                    !o->operands.empty() &&
                                    std::string(o->attrStr("id")) == id)
                                    ok = false;
                                if (o->regions.empty()) continue;
                                for (auto& r : o->regions)
                                    if (r && r->blocks.size() == 1)
                                        scan(*r->entry(), d + 1);
                            }
                        };
                    for (auto& r : op->regions)
                        if (r && r->blocks.size() == 1) scan(*r->entry(), 0);
                    continue;
                }
                if (op->name != "xyo.setvar" || op->operands.empty()) continue;
                if (std::string(op->attrStr("id")) != id) continue;
                sawWrite = true;
                const Value& v = op->operands[0];
                int64_t c = 0;
                if (intConstValue(v, &c)) {
                    cmin = std::min(cmin, c);
                    cmax = std::max(cmax, c);
                    continue;
                }
                if (!v.op || v.op->operands.size() != 2) { ok = false; return; }
                Op* a = v.op;
                if (a->name != "xyo.add" && a->name != "xyo.sub") {
                    ok = false;
                    return;
                }
                const Value& x = a->operands[0];
                const Value& y = a->operands[1];
                auto self = [&](const Value& q) {
                    return q.op && q.op->name == "xyo.getvar" &&
                           std::string(q.op->attrStr("id")) == id;
                };
                int64_t d = 0;
                bool found = false;
                const Value* delta = nullptr;
                if (self(x) && intConstValue(y, &d)) {
                    found = true;
                } else if (a->name == "xyo.add" && self(y) &&
                           intConstValue(x, &d)) {
                    found = true;
                } else if (self(x)) {
                    delta = &y;
                } else if (a->name == "xyo.add" && self(y)) {
                    delta = &x;
                }
                if (delta) {
                    // 非定数増分: 現在の区間で評価し、正側・負側に分けて
                    // 加算する（定数増分と同じ式。区間は音な上界）。
                    IntVal r = evalIntValue(*delta, iv, memo);
                    if (!r.ok) {
                        ok = false;
                        return;
                    }
                    if (a->name == "xyo.sub") {
                        int64_t t = r.lo;
                        r.lo = -r.hi;
                        r.hi = -t;
                    }
                    if (r.hi > 0) pos += r.hi;
                    if (r.lo < 0) neg += r.lo;
                    found = true;
                }
                if (!found) { ok = false; return; }
                if (a->name == "xyo.sub") d = -d;
                if (d >= 0) pos += d;
                else neg += d;
            }
        };
        walk(body, 0);
        if (!ok || !sawWrite) return false;
        // i32 算術に乗せるため飽和させる。
        auto clamp128 = [](xyo_i128 x) -> int64_t {
            if (x > (1LL << 40)) return (1LL << 40);
            if (x < -(1LL << 40)) return -(1LL << 40);
            return (int64_t)x;
        };
        out->ok = true;
        out->cmin = cmin;
        out->cmax = cmax;
        out->pos = clamp128(pos);
        out->neg = clamp128(neg);
        return true;
    }

    bool repeatBoundOf(const std::string& id, int64_t trips,
                        const std::unordered_map<std::string,
                                                 std::pair<int64_t, int64_t>>&
                            iv,
                        int64_t* lo, int64_t* hi) {
        DeltaSums ds;
        if (!repeatDeltaSumsOf(id, iv, &ds)) return false;
        const int64_t cmin = ds.cmin, cmax = ds.cmax;
        const xyo_i128 pos = ds.pos, neg = ds.neg;
        const LoopCandidate& lc = cands.at(id);
        int64_t baseLo = lc.intEntry;
        int64_t baseHi = lc.intEntry;
        if (lc.intOuter && outerRanges_.count(id)) {
            const auto& gr = outerRanges_.at(id);
            baseLo = gr.first;
            baseHi = gr.second;
        } else if (lc.intGuarded && guardEntries_) {
            const auto gr = entryGuardRange(id);
            baseLo = gr.first;
            baseHi = gr.second;
        }
        if (cmin != INT64_MAX) {
            baseLo = std::min(baseLo, cmin);
            baseHi = std::max(baseHi, cmax);
        }
        xyo_i128 l = (xyo_i128)baseLo + (xyo_i128)trips * neg;
        xyo_i128 h = (xyo_i128)baseHi + (xyo_i128)trips * pos;
        if (l < INT32_MIN || h > INT32_MAX || l > h) return false;
        *lo = (int64_t)l;
        *hi = (int64_t)h;
        return true;
    }

    /// 反復回数とループ条件から、その変数の head 区間の音な上界を返す。
    bool headBoundOf(const std::string& id, int64_t trips,
                     const std::unordered_map<std::string,
                                              std::pair<int64_t, int64_t>>& iv,
                     const std::unordered_map<std::string,
                                              std::pair<int64_t, int64_t>>&
                         condIv,
                     int64_t* lo, int64_t* hi) {
        int64_t l = INT64_MIN, h = INT64_MAX;
        bool have = false;
        // ループ条件は head の値に対して評価されるので、条件由来の範囲は
        // head 状態の区間（condIv）で評価する。本体末尾の iv を渡すと
        // 「本体が他の変数を小さくした」ケースで head の範囲を誤って
        // 締めてしまう（条件は head 時点の値）。repeat の DeltaSums は
        // 本体の書き込みを見るので従来どおり iv を使う。
        if (loop->name == "xyo.while" && condBound(id, condIv, &l, &h))
            have = true;
        if (trips >= 0) {
            int64_t tl = 0, th = 0;
            if (repeatBoundOf(id, trips, iv, &tl, &th)) {
                l = std::max(l, tl);
                h = std::min(h, th);
                have = true;
            }
        }
        if (!have) return false;
        *lo = l;
        *hi = h;
        return true;
    }

    /// ループ種別から反復回数（定数の repeat / for_each のみ）を求める。
    int64_t tripBound() const {
        if (forcedTrips_ >= 0) return forcedTrips_;
        if (!loop->operands.empty()) {
            double c = 0;
            if (loop->name == "xyo.repeat" && constNumValue(loop->operands[0], &c))
                return repeatTripCount(c);
            if (loop->name == "xyo.for_each" &&
                constNumValue(loop->operands[0], &c) && c >= 0.0 && c < 1e9 &&
                c == std::floor(c))
                return (int64_t)c;
        }
        return -1;
    }

    /// head 区間を反復回数・条件で締める（音な上界なので交差してよい）。
    /// box ループで代表区間内に留まると証明できた変数（毎反復 inrange
    /// 検査を省ける）。analyzeIntLoop の clampToBox 版が埋める。
    std::unordered_set<std::string> boxStable_;
    /// 入口ガード変数の有効区間。preheader が証明した範囲があれば
    /// それを優先する（ガードの実行時受理域より狭くても、分岐定数など
    /// の静的証明なので健全）。
    std::pair<int64_t, int64_t> entryGuardRange(const std::string& id) const {
        auto er = intEntryRanges.find(id);
        if (er != intEntryRanges.end()) return er->second;
        if (guardEntries_) {
            auto g = guardEntries_->find(id);
            if (g != guardEntries_->end()) return g->second;
        }
        return {INT32_MIN, INT32_MAX};
    }
    /// box ループで実行時に強制する範囲。preheader が範囲を証明した
    /// 変数（stx/sty = [-1,1] 等）はそれを、それ以外は非負ボックス
    /// [0, kGuardBound] を使う。
    std::pair<int64_t, int64_t> boxGuardRange(const std::string& id) const {
        // repeat checks the full unsigned box on every backedge, unlike
        // while, which emits the narrower per-variable bounds. A constant
        // entry (e.g. i = 0) does not constrain later iterations of i % m.
        if (loop->name == "xyo.repeat") return {0, kGuardBound};
        auto er = intEntryRanges.find(id);
        if (er != intEntryRanges.end()) return er->second;
        return {0, kGuardBound};
    }
    void clampHeadIntervals(
            std::unordered_map<std::string, std::pair<int64_t, int64_t>>&
                headIv,
            const std::unordered_set<std::string>& active) {
        const int64_t trips = tripBound();
        for (const std::string& id : active) {
            auto& h = headIv[id];
            int64_t lo = 0, hi = 0;
            if (clampToBox_ && guardEntries_) {
                auto g = boxGuardRange(id);
                h.first = std::max(h.first, g.first);
                h.second = std::min(h.second, g.second);
                if (h.first > h.second) h.second = h.first;
            }
            if (!headBoundOf(id, trips, headIv, headIv, &lo, &hi))
                continue;
            int64_t nl = std::max(h.first, lo);
            int64_t nh = std::min(h.second, hi);
            // 音な上界どうしの交差は空にならない（entry を含む）が、
            // 万一空になったら締めない（誤った narrowing を避ける）。
            if (nl > nh) continue;
            h.first = nl;
            h.second = nh;
        }
    }

    /// 最終区間で本体の各式を評価し、i32 で閉じた op を記録する。
    /// 書き換えは前から順に op 名を .i へ変えるため、後続の op から見ると
    /// オペランドが「未知の op」になる。ポインタで覚えておけば同じ DAG を
    /// 再評価できる。
    void recordIntOps() {
        intProvenOps.clear();
        std::unordered_map<std::string, std::pair<int64_t, int64_t>> iv;
        for (auto& [id, c] : cands)
            if (c.isInt) iv[id] = {c.intLo, c.intHi};
        std::unordered_map<Op*, IntVal> memo;
        std::function<void(Block&)> eval = [&](Block& blk) {
            for (Op* op : blk.ops) {
                // 任意の op のオペランドと結果を評価して、整数で閉じた
                // 部分式を記録する（setvar 式の外にある添字計算も含む）。
                if (op->name != "xyo.if" && !dialect::isRegionOp(op->name)) {
                    for (const Value& u : op->operands)
                        evalIntValue(u, iv, memo);
                    if (!op->resultTypes.empty())
                        evalIntValue(op->result(0), iv, memo);
                }
                if (op->name == "xyo.setvar") {
                    if (op->operands.empty()) continue;
                    std::string id(op->attrStr("id"));
                    auto it = cands.find(id);
                    if (it == cands.end() || !it->second.isInt) continue;
                    IntVal r = evalIntValue(op->operands[0], iv, memo);
                    if (r.ok) iv[id] = {r.lo, r.hi};
                    continue;
                }
                if (op->name == "xyo.if") {
                    if (op->regions.size() != 2) continue;
                    auto pre = iv;
                    if (op->region(0)) eval(*op->region(0)->entry());
                    auto thenIv = iv;
                    iv = pre;
                    if (op->region(1)) eval(*op->region(1)->entry());
                    for (auto& [k, v] : iv) {
                        auto t = thenIv.find(k);
                        if (t == thenIv.end()) continue;
                        v.first = std::min(v.first, t->second.first);
                        v.second = std::max(v.second, t->second.second);
                    }
                }
            }
        };
        eval(body);
    }

    /// ループ全体の整数証明。成功時は「整数で持ち回れる変数」だけに
    /// isInt/intEntry/intLo/intHi を立てる（部分整数化）。整数化できない
    /// 変数は従来どおり (bits, f64) の対で持ち回る。
    /// 祖先ループが i32 昇格した変数の区間を outerRanges_ へ集める。
    /// 字句スコープ: このループを囲むループだけが有効（無関係な場所の
    /// 同名変数へ誤った範囲を適用しない）。近い祖先を優先（emplace で
    /// 先勝ち）。収集自体は全祖先分行い、実際に使うかは evalIntValue が
    /// 「このループで変更されない」ことを確認してから決める。
    void collectOuterRanges() {
        outerRanges_.clear();
        outerVals_.clear();
        // このループが書き込む変数 = 全 region（cond・body・if・入れ子
        // ループ全て）の setvar。外側範囲を適用してよいのは「書かれない」
        // 変数だけなので、ここで全書き込みを保守的に集める。
        loopWrites_.clear();
        collectAllSetvars(loop, loopWrites_);
        // 祖先を近い順に辿る。blocked = 現在ループと祖先の「間」にある
        // ループが書き込む変数。祖先 X の区間 v は、X..現在 の間のどの
        // ループも v を書かず、現在ループも書かないときだけ有効。
        // 祖先の書き込みは昇格の成否に依らず全 setvar を走査して集める
        // （非昇格の中間ループが変数を変えると祖先の区間は stale になる）。
        static const bool noOuter = [] {
            const char* e = std::getenv("XYO_MLIR_NOOUTERRANGE");
            return e && e[0] == '1';
        }();
        if (noOuter) return;
        std::unordered_set<std::string> blocked;
        for (Op* anc = enclosingLoopOp(loop); anc;
             anc = enclosingLoopOp(anc)) {
            auto ait = m.loopIntRanges.find(anc);
            if (ait != m.loopIntRanges.end()) {
                for (const auto& [vid, rg] : ait->second) {
                    if (blocked.count(vid) || loopWrites_.count(vid))
                        continue;
                    outerRanges_.emplace(vid, rg);
                }
            }
            // 祖先は昇格済みで spill/reload の setvar を含むため、
            // blockArgVar で「値を変えない書き戻し」を除外して実書き込み
            // だけを集める（spill が外側変数を実書き込みと誤認して範囲を
            // 塞ぐのを防ぐ）。
            std::unordered_set<std::string> aw;
            collectAllSetvars(anc, aw, &m.blockArgVar);
            for (const std::string& vid : aw) blocked.insert(vid);
        }
        // 直近の外側 repeat がこの入れ子ループ op の位置で運んでいる現在値。
        // 区間は loopIntRanges（祖先すべて）から引き、値は直近の親が
        // 記録したもの（外側の値もそこから伝播済み）。
        auto nit = m.loopNestedVals.find(loop);
        if (nit != m.loopNestedVals.end()) {
            for (const auto& [vid, pr] : nit->second) {
                if (loopWrites_.count(vid)) continue;
                outerVals_.emplace(vid, pr);
            }
        }
    }

    bool analyzeIntLoop(const std::map<std::string,
                         std::pair<int64_t, int64_t>>* guardEntries = nullptr,
                         bool clampToBox = false,
                         bool relaxClean = false,
                         bool allowPair = false) {
        guardEntries_ = guardEntries;
        clampToBox_ = clampToBox;
        relaxClean_ = relaxClean;
        collectOuterRanges();
        // 試行ごとに証明セットを清める（失敗時の残留が rewrite の
        // 判定に混ざらないようにする）。
        intProvenOps.clear();
        modSubK.clear();
        evenVars_.clear();
        divRanges_.clear();
        boxStable_.clear();
        for (auto& [id, c] : cands) { c.intGuarded = false; c.intOuter = false; }
        if (m.intEligibleVars.empty()) {
            intTrace("no eligible vars (%s)", std::string());
            return false;
        }
        std::unordered_set<std::string> active;
        for (auto& [id, c] : cands) {
            // 整数値だけでなく storage type も数値と証明できる変数だけを
            // i32/i64 輸送する。intEligibleVars は canonical integer string
            // を整数値として許すが、そのままでは set/copy の文字列型を
            // 数値へ変えてしまうため、numericVars との交差を使う。
            // ボックス版（relaxClean）は入口ガード int_exact_ok・反復内
            // inrange・0-trip での元 bits 書き戻しが型を実行時に守り、
            // ループ内の書き込みが整数式かは後段の badWrite 検査が見る。
            // ループ外に非数値書き込みがある変数こそ救う設計なので、
            // プロジェクト全体の numericVars は要求しない。
            if (!m.intEligibleVars.count(id)) continue;
            // 値が常に整数と証明済み（intEligible）なら、storage 型が
            // 数値と証明できなくても入口／本体の値は i32 で回せる。
            // 型を保つため非 numericVars は 'p'（bits+i32）で運ぶ。
            if (!relaxClean && !m.numericVars.count(id) &&
                !(allowPair && m.intEligibleVars.count(id)))
                continue;
            active.insert(id);
        }
        if (intDebug()) {
            std::string as;
            for (const auto& id : active) { as += id; as += " "; }
            std::fprintf(stderr, "[mlir-int] active(%zu)=[%s] loop=%s\n",
                         active.size(), as.c_str(), loop->name.c_str());
        }
        if (active.empty()) {
            intTrace("no eligible cands (%s)", std::string());
            return false;
        }
        scanIntConsts();
        // if 領域が「候補への単純代入だけ」でないなら、if 内で書かれる
        // 変数は制御依存で区間を狭められないため整数化しない。
        if (!intIfsSupported(body)) {
            std::unordered_set<std::string> ifWrites;
            std::function<void(Block&)> collect = [&](Block& blk) {
                for (Op* op : blk.ops) {
                    if (op->name != "xyo.if") continue;
                    for (auto& r : op->regions) {
                        if (!r || r->blocks.size() != 1) continue;
                        for (Op* o : r->entry()->ops)
                            if (o->name == "xyo.setvar" &&
                                !o->operands.empty())
                                ifWrites.insert(std::string(o->attrStr("id")));
                        collect(*r->entry());
                    }
                }
            };
            collect(body);
            for (const std::string& id : ifWrites) active.erase(id);
            if (active.empty()) {
                intTrace("if regions not selectable: no int vars",
                         std::string());
                return false;
            }
        }
        // entry が定数の変数だけを残す。ガード版では entry 非定数の
        // 変数にガード範囲を与えて続行する（入口検査が整数性を保証）。
        for (auto& [id, c] : cands) {
            if (!active.count(id)) continue;
            auto it = intConsts.find(id);
            if (it == intConsts.end()) {
                if (guardEntries) {
                    auto g = guardEntries->find(id);
                    if (g == guardEntries->end()) {
                        active.erase(id);
                        continue;
                    }
                    c.intGuarded = true;
                    continue;
                }
                // 外側の昇格ループがこの位置で運ぶ i32 SSA 値とその区間を
                // 入口に使う（read-only の外側カウンタ・入れ子添字）。
                auto ov = outerVals_.find(id);
                auto org = outerRanges_.find(id);
                if (allowPair && ov != outerVals_.end() && ov->second.second &&
                    org != outerRanges_.end()) {
                    c.intOuter = true;
                    continue;
                }
                active.erase(id);
                continue;
            }
            c.intEntry = it->second;
        }
        if (active.empty()) {
            if (intDebug()) {
                std::string cs, ks;
                for (auto& [id, c] : cands) cs += id + " ";
                for (auto& [id, v] : intConsts)
                    ks += id + "=" + std::to_string(v) + " ";
                std::fprintf(stderr, "[mlir-int] no const entry loop=%s cands=[%s] consts=[%s]\n",
                             loop->name.c_str(), cs.c_str(), ks.c_str());
                for (size_t zi = 0; zi <= loopIndex && zi < parent.ops.size(); ++zi)
                    std::fprintf(stderr, "[mlir-int]   p[%zu] %s\n", zi,
                                 parent.ops[zi]->name.c_str());
            }
            intTrace("no const entry (%s)", std::string());
            return false;
        }
        std::unordered_map<std::string, std::pair<int64_t, int64_t>> headIv;
        for (const std::string& id : active) {
            const LoopCandidate& lc = cands[id];
            if (lc.intOuter && outerRanges_.count(id)) {
                headIv[id] = outerRanges_.at(id);
            } else if (lc.intGuarded && guardEntries) {
                headIv[id] = entryGuardRange(id);
            } else {
                headIv[id] = {cands[id].intEntry, cands[id].intEntry};
            }
        }
        // fixpoint: ループ頭の区間を backedge 値の和集合で更新する。
        // 本体内の途中書き込みは和集合に入れない（mod で抑えられる前の
        // 中間値が上限を押し上げ続ける発散を避けるため）。
        // 上限が 3 回連続で伸びたら program 由来の閾値（mod の除数と
        // INT32_MAX）へワイドニングする。証明できない変数は落とし、
        // 残りだけで続行する（部分整数化）。
        std::unordered_set<int64_t> thresholds;
        walkIntBody(body, [&](Op* op) {
            if (op->name != "xyo.mod" || op->operands.size() != 2) return;
            int64_t mm = 0;
            if (intConstValue(op->operands[1], &mm) && mm > 0 &&
                mm <= INT32_MAX)
                thresholds.insert(mm - 1);
        });
        thresholds.insert(INT32_MAX);
        std::unordered_map<std::string, int> growth;
        // if 条件から得た変数ごとの上界候補（wrap カウンタ用）。
        // widening の発火時に閾値の代わりにここへジャンプする。
        // 不正な候補は union で戻り、収束判定が健全性を保証する。
        std::unordered_map<std::string, int64_t> narrowCapHi;
        const int64_t trips = tripBound();
        bool converged = false;
        for (int round = 0; round < 64; ++round) {
            bool changed = false;
            using IvMap =
                std::unordered_map<std::string, std::pair<int64_t, int64_t>>;
            IvMap iv;
            // 反復回数・ループ条件が与える上界を先に適用する（適用しないと
            // `i = i + 1` の評価が i32 を溢れて変数ごと落ちる）。
            clampHeadIntervals(headIv, active);
            for (const std::string& id : active) iv[id] = headIv[id];
            std::unordered_map<Op*, IntVal> memo;
            // Gauss-Seidel: iv をその場で更新しながら走査する。
            // setvar は上書き（REPLACE）。中間値は head に入れない。
            // if は両分岐を評価して区間を union する（条件付き書き込みを
            // 片側の値で狭めると不健全になる）。
            // if 条件による区間の絞り込み（wrap カウンタ用）。
            // `if (i > 1000) i = 1` の形は反復回数によらず i を有界に
            // 保つが、単なる union では else 側が際限なく広がる。条件が
            // 「整数候補 V と定数 C の比較」であれば、各分岐の評価前に
            // V の区間を条件の含意で交差させる（到達不能な分岐の絞り込み
            // は union で吸収されるため安全側に倒れる）。
            // condTrue: 条件が真の分岐を評価中か。V が active の整数候補
            // であること（実行時は必ず整数＝NaN なし）が前提。
            std::function<bool(const Value&, int, int64_t, bool, IvMap&,
                               int)>
                assumeConstBound = [&](const Value& x, int pred, int64_t c,
                                      bool condTrue, IvMap& m,
                                      int depth) -> bool {
                if (depth > 8) return false;
                if (x.op) {
                    const std::string& xn = x.op->name;
                    // to_num / box.f は値の恒等写像として辿る。
                    if ((xn == "xyo.to_num" || xn == "xyo.box.f") &&
                        !x.op->operands.empty())
                        return assumeConstBound(x.op->operands[0], pred, c,
                                                condTrue, m, depth + 1);
                    if (xn == "xyo.getvar") {
                        std::string id(x.op->attrStr("id"));
                        if (!active.count(id)) return false;
                        auto it = m.find(id);
                        if (it == m.end()) return false;
                        int64_t lo = it->second.first;
                        int64_t hi = it->second.second;
                        // 仮定の上界（head 非依存）。widening のジャンプ先
                        // 候補にする。有効性は不動点の収束判定が保証する
                        // （外れ値は union で戻り、収束しなければ従来の
                        // 閾値ジャンプへフォールバックする）。
                        const int64_t INF = INT64_MAX;
                        int64_t capHi = INF;
                        // pred: 0=LT 1=GT 2=LE 3=GE 4=EQ（NE は非凸で不可）。
                        if (pred == 0) {
                            if (condTrue) {
                                hi = std::min(hi, c - 1);
                                capHi = c - 1;
                            } else
                                lo = std::max(lo, c);
                        } else if (pred == 1) {
                            if (condTrue)
                                lo = std::max(lo, c + 1);
                            else {
                                hi = std::min(hi, c);
                                capHi = c;
                            }
                        } else if (pred == 2) {
                            if (condTrue) {
                                hi = std::min(hi, c);
                                capHi = c;
                            } else
                                lo = std::max(lo, c + 1);
                        } else if (pred == 3) {
                            if (condTrue)
                                lo = std::max(lo, c);
                            else {
                                hi = std::min(hi, c - 1);
                                capHi = c - 1;
                            }
                        } else if (pred == 4) {
                            if (!condTrue) return false;
                            lo = hi = c;
                            capHi = c;
                        } else {
                            return false;
                        }
                        // 空にすると到達不能分岐。union 側の過近似を保つ
                        // ため絞らない（精度は落ちるが健全）。
                        if (lo > hi) return false;
                        // i32 を溢れる絞り込みは落下判定に任せる（ここでは
                        // 現状維持＝過近似）。
                        if (lo < INT32_MIN || hi > INT32_MAX) return false;
                        it->second = {lo, hi};
                        if (capHi != INF) {
                            auto nc = narrowCapHi.find(id);
                            if (nc == narrowCapHi.end())
                                narrowCapHi[id] = capHi;
                            else if (capHi < nc->second)
                                nc->second = capHi;
                        }
                        return true;
                    }
                    // add/sub(定数) は逆向きに辿る（(i+1)>1000 → i>999）。
                    if ((xn == "xyo.add" || xn == "xyo.sub" ||
                         xn == "xyo.add.i" || xn == "xyo.sub.i") &&
                        x.op->operands.size() == 2) {
                        int64_t k = 0;
                        const Value* base = nullptr;
                        if (intConstValue(x.op->operands[1], &k)) {
                            base = &x.op->operands[0];
                        } else if ((xn == "xyo.add" || xn == "xyo.add.i") &&
                                   intConstValue(x.op->operands[0], &k)) {
                            base = &x.op->operands[1];
                        } else {
                            return false;
                        }
                        const bool isSub =
                            xn == "xyo.sub" || xn == "xyo.sub.i";
                        xyo_i128 nc = isSub ? (xyo_i128)c + k
                                            : (xyo_i128)c - k;
                        if (nc < INT32_MIN || nc > INT32_MAX) return false;
                        return assumeConstBound(*base, pred, (int64_t)nc,
                                                condTrue, m, depth + 1);
                    }
                }
                return false;
            };
            // if の条件式から (pred, var側, 定数側, 極性) を取り出す。
            // bnot/not は極性反転して辿る。成功時は assumeConstBound で
            // 分岐側の区間を絞る。
            // `eq(mod(V,K),0)` 形から V の K 倍数性を取り出す
            // （K==2 なら偶数）。box.f/to_num を透過し、両順序に対応。
            // 成功時は真側の評価用に evenVars_ へ登録する。
            std::function<bool(Op*, bool)> assumeEven =
                [&](Op* condOp, bool condTrue) -> bool {
                if (!condOp) return false;
                const OpName& n = condOp->name;
                int pred = -1;
                std::vector<Value> ops;
                if (n == "xyo.eq") {
                    pred = 4;
                    ops = condOp->operands;
                } else if ((n == "xyo.cmp.i" || n == "xyo.cmp.f" ||
                            n == "xyo.cmp.guarded") &&
                           condOp->attrInt("pred", -1) == 4) {
                    pred = 4;
                    if (n == "xyo.cmp.guarded" &&
                        condOp->operands.size() == 4)
                        ops = {condOp->operands[2],
                               condOp->operands[3]};
                    else if (condOp->operands.size() >= 2)
                        ops = {condOp->operands[0],
                               condOp->operands[1]};
                    else
                        return false;
                } else {
                    return false;
                }
                if (ops.size() != 2 || !condTrue) return false;
                // mod 側と 0 側を特定する。
                const Value* modV = nullptr;
                const Value* zeroV = nullptr;
                auto isZeroConst = [&](const Value& v) -> bool {
                    int64_t z = 0;
                    if (intConstValue(v, &z) && z == 0) return true;
                    if (v.op && v.op->name == "xyo.const.f64") {
                        const Attr* a = v.op->attr("d");
                        return a && a->isDouble() && a->d == 0.0;
                    }
                    return false;
                };
                auto asMod = [&](const Value& v) -> Op* {
                    Op* o = v.op;
                    if (!o) return nullptr;
                    if ((o->name == "xyo.box.f" ||
                         o->name == "xyo.to_num") &&
                        !o->operands.empty())
                        o = o->operands[0].op;
                    if (!o) return nullptr;
                    if (o->name != "xyo.mod" && o->name != "xyo.mod.i" &&
                        o->name != "xyo.mod.f")
                        return nullptr;
                    if (o->operands.size() != 2) return nullptr;
                    int64_t kk = 0;
                    const Value& dv = o->operands[1];
                    if (dv.op && dv.op->name == "xyo.const.i") {
                        const Attr* a = dv.op->attr("v");
                        if (!a || !a->isInt()) return nullptr;
                        kk = a->i;
                        if (kk == 0) return nullptr;
                    } else if (!intConstValue(dv, &kk) || kk == 0) {
                        return nullptr;
                    }
                    // 偶数性だけを追う（K==2）。一般の K は div 側が
                    // 対応していない。
                    if (kk != 2 && kk != -2) return nullptr;
                    return o;
                };
                Op* mo = nullptr;
                if (isZeroConst(ops[1])) {
                    mo = asMod(ops[0]);
                } else if (isZeroConst(ops[0])) {
                    mo = asMod(ops[1]);
                }
                if (!mo || mo->operands.empty()) return false;
                // 被除数が整数候補の getvar なら偶数とみなす（非 NaN は
                // 整数証明の帰結として不動点の健全性で担保）。
                Op* base = mo->operands[0].op;
                if (!base || base->name != "xyo.getvar") return false;
                std::string id(base->attrStr("id"));
                if (!active.count(id)) return false;
                evenVars_.insert(id);
                if (intDebug()) {
                    std::fprintf(stderr, "[mlir-int] even %s\n",
                                 id.c_str());
                }
                return true;
            };
            std::function<void(Op*, bool, IvMap&)> assumeBranch =
                [&](Op* condOp, bool condTrue, IvMap& m) {
                    if (!condOp) return;
                    // 偶数性の記録（真側のみ）。区間の絞り込みとは独立。
                    if (condOp->name != "xyo.bnot" &&
                        condOp->name != "xyo.not")
                        assumeEven(condOp, condTrue);
                    const OpName& n = condOp->name;
                    if (n == "xyo.bnot" || n == "xyo.not") {
                        if (!condOp->operands.empty() &&
                            condOp->operands[0].op)
                            assumeBranch(condOp->operands[0].op, !condTrue,
                                         m);
                        return;
                    }
                    int pred = -1;
                    std::vector<Value> ops;
                    if (n == "xyo.cmp.i" || n == "xyo.cmp.f" ||
                        n == "xyo.cmp.guarded") {
                        pred = (int)condOp->attrInt("pred", -1);
                        // cmp.guarded は (bits, bits, f64, f64)。f64 側は
                        // const.f64 との比較、bits 側は const との比較で
                        // 取り出す（どちらか片方で足りる）。
                        if (n == "xyo.cmp.guarded" &&
                            condOp->operands.size() == 4) {
                            const Value& ad = condOp->operands[2];
                            const Value& cd = condOp->operands[3];
                            int64_t cf = 0;
                            auto asInt = [&](const Value& v,
                                             int64_t* o) -> bool {
                                if (!v.op) return false;
                                if (v.op->name == "xyo.const.f64") {
                                    const Attr* a = v.op->attr("d");
                                    if (!a || !a->isDouble()) return false;
                                    double d = a->d;
                                    if (!(d >= -2147483648.0 &&
                                          d <= 2147483647.0))
                                        return false;
                                    // 整数値でなければ絞れない。
                                    if (std::trunc(d) != d) return false;
                                    *o = (int64_t)d;
                                    return true;
                                }
                                return intConstValue(v, o);
                            };
                            if (asInt(cd, &cf)) {
                                assumeConstBound(ad, pred, cf, condTrue, m,
                                                0);
                                return;
                            }
                            if (asInt(ad, &cf)) {
                                // 左右反転: pred を反対向きに読み替える。
                                int rp = pred;
                                if (pred == 0) rp = 2;
                                else if (pred == 1) rp = 3;
                                else if (pred == 2) rp = 0;
                                else if (pred == 3) rp = 1;
                                assumeConstBound(cd, rp, cf, condTrue, m,
                                                0);
                                return;
                            }
                        }
                        if (condOp->operands.size() >= 2)
                            ops = {condOp->operands[0],
                                   condOp->operands[1]};
                        else
                            return;
                    } else if (n == "xyo.lt" || n == "xyo.gt" ||
                               n == "xyo.eq") {
                        pred = n == "xyo.lt" ? 0 : n == "xyo.gt" ? 1 : 4;
                        ops = condOp->operands;
                    } else {
                        return;
                    }
                    if (ops.size() != 2 || pred < 0 || pred > 4) return;
                    int64_t c = 0;
                    // f64 定数は整数値のときだけ使う（cmp.f の定数側）。
                    auto constInt = [&](const Value& v,
                                        int64_t* o) -> bool {
                        if (!v.op) return false;
                        if (v.op->name == "xyo.const.f64") {
                            const Attr* a = v.op->attr("d");
                            if (!a || !a->isDouble()) return false;
                            double d = a->d;
                            if (!(d >= -2147483648.0 && d <= 2147483647.0))
                                return false;
                            // cmp.f の定数は [<|>|<=|>=] をそのまま整数に
                            // 読める必要がある。非整数は絞らない。
                            // LT/GT: X<C ⟺ X<=ceil(C)-1、X>C ⟺ X>=floor(C)+1。
                            // LE/GE: X<=C ⟺ X<=floor(C)、X>=C ⟺ X>=ceil(C)。
                            double bnd = d;
                            if (n == "xyo.cmp.f" || n == "xyo.cmp.guarded") {
                                if (pred == 0 || pred == 1) {
                                    bnd = pred == 0 ? std::ceil(d) - 1
                                                    : std::floor(d) + 1;
                                    // 変換後は LE/GE として扱う。
                                    pred = pred == 0 ? 2 : 3;
                                } else {
                                    bnd = pred == 2 ? std::floor(d)
                                                    : std::ceil(d);
                                }
                                if (!(bnd >= -2147483648.0 &&
                                      bnd <= 2147483647.0))
                                    return false;
                            } else if (std::trunc(d) != d) {
                                return false;
                            }
                            *o = (int64_t)bnd;
                            return true;
                        }
                        return intConstValue(v, o);
                    };
                    if (constInt(ops[1], &c)) {
                        assumeConstBound(ops[0], pred, c, condTrue, m, 0);
                        return;
                    }
                    if (constInt(ops[0], &c)) {
                        int rp = pred;
                        if (pred == 0) rp = 2;
                        else if (pred == 1) rp = 3;
                        else if (pred == 2) rp = 0;
                        else if (pred == 3) rp = 1;
                        assumeConstBound(ops[1], rp, c, condTrue, m, 0);
                        return;
                    }
                };
            std::function<bool(Block&)> evalBlock = [&](Block& blk) -> bool {
                for (Op* op : blk.ops) {
                    if (op->name == "xyo.setvar") {
                        std::string id(op->attrStr("id"));
                        if (!active.count(id) || op->operands.empty())
                            continue;
                        IntVal r = evalIntValue(op->operands[0], iv, memo);
                        // 右辺の評価後に偶数性は失われる（3n+1 は反転）。
                        // 右辺自体の評価（div の被除数など）には
                        // 分岐の仮定が有効でなければならない。
                        evenVars_.erase(id);
                        // 証明できない書き込み = その変数だけ整数化を諦める。
                        // 加えて、オペランドが「必ず数値 Value を返す」証明
                        // が無い書き込みも落とす — int 輸送は store を
                        // from_int（num）にするので、整数として読める文字列
                        // （item of list が s:"0" を返す等）を書き込むと
                        // 表現が変わり interp とずれる（found: truthRun）。
                        // kinds='p' は生 bits を運搬するので、整数値と
                        // 証明できた値なら storage type を保てる（正準形
                        // 整数文字列リテラル等）。'p' が使えない構成では
                        // 従来どおり数値 Value 確定の RHS だけを許す。
                        bool typeOk = exactIntOperand(op->operands[0], iv);
                        if (!typeOk && allowPair && pairEnabled() &&
                            !m.numericVars.count(id)) {
                            static const bool noRelax = [] {
                                const char* e = std::getenv(
                                    "XYO_MLIR_NOPAIRRELAX");
                                return e && e[0] == '1';
                            }();
                            if (!noRelax) typeOk = true;
                        }
                        if (!r.ok || r.lo < INT32_MIN || r.hi > INT32_MAX ||
                            !typeOk) {
                            if (intDebug())
                                std::fprintf(stderr,
                                    "[mlir-int] drop %s ok=%d range=[%lld,%lld] type=%d exact=%d\n",
                                    id.c_str(), (int)r.ok, (long long)r.lo,
                                    (long long)r.hi, (int)typeOk,
                                    (int)exactIntOperand(op->operands[0], iv));
                            active.erase(id);
                            iv.erase(id);
                            changed = true;
                            continue;
                        }
                        iv[id] = {r.lo, r.hi};
                        continue;
                    }
                    if (op->name == "xyo.if") {
                        if (op->regions.size() != 2) return false;
                        const IvMap pre = iv;
                        const auto preEven = evenVars_;
                        memo.clear();
                        if (!op->operands.empty() && op->operands[0].op)
                            assumeBranch(op->operands[0].op,
                                         /*condTrue=*/true, iv);
                        if (!evalBlock(*op->region(0)->entry())) return false;
                        const IvMap thenIv = iv;
                        iv = pre;
                        evenVars_ = preEven;
                        memo.clear();
                        if (!op->operands.empty() && op->operands[0].op)
                            assumeBranch(op->operands[0].op,
                                         /*condTrue=*/false, iv);
                        if (!evalBlock(*op->region(1)->entry())) return false;
                        evenVars_ = preEven;
                        for (auto& [id, v] : iv) {
                            auto it = thenIv.find(id);
                            if (it == thenIv.end()) continue;
                            v.first = std::min(v.first, it->second.first);
                            v.second = std::max(v.second, it->second.second);
                        }
                        memo.clear();
                        continue;
                    }
                    bool isNested = false;
                    for (Op* no : nestedOps_)
                        if (no == op) isNested = true;
                    if (isNested) {
                        // 入れ子ループが書く変数は、抜けた後の値が不明。
                        // 整数化の対象から落とす（読むだけの変数は残る）。
                        for (const std::string& vid : nestedWrites_) {
                            if (!active.count(vid)) continue;
                            active.erase(vid);
                            iv.erase(vid);
                            changed = true;
                        }
                        continue;
                    }
                    if (dialect::isRegionOp(op->name)) return false;
                }
                return true;
            };
            if (!evalBlock(body)) {
                intTrace("body proof failed round %s", std::to_string(round));
                return false;
            }
            // head の更新は backedge 値（最終書き込み）との和集合。
            // 中間値は含めない。
            for (auto& [id, c] : cands) {
                if (!active.count(id)) continue;
                auto& head = headIv[id];
                auto iit = iv.find(id);
                if (iit == iv.end()) continue;
                int64_t lo = std::min(head.first, iit->second.first);
                int64_t hi = std::max(head.second, iit->second.second);
                // 上界を先に交差させる（これをしないと、締めた区間へ
                // 戻すたびに「変化した」と判定されて収束しない）。
                int64_t bl = 0, bh = 0;
                if (headBoundOf(id, trips, iv, headIv, &bl, &bh)) {
                    lo = std::max(lo, bl);
                    hi = std::min(hi, bh);
                    if (lo > hi) {
                        lo = std::min(head.first, iit->second.first);
                        hi = std::max(head.second, iit->second.second);
                    }
                }
                // ボックス強制版: head もボックスへ交差させる（これを
                // しないと本体側の union で毎ラウンド「変化した」になり
                // 収束しない）。
                if (clampToBox_ && guardEntries_) {
                    auto g = boxGuardRange(id);
                    lo = std::max(lo, g.first);
                    hi = std::min(hi, g.second);
                    if (lo > hi) lo = hi;
                }
                if (hi > head.second) {
                    if (++growth[id] >= 3) {
                        int64_t t = INT32_MAX;
                        for (int64_t th : thresholds) {
                            if (th >= hi && th < t) t = th;
                        }
                        // 条件キャップが現在値を覆うなら閾値より手前へ
                        // ジャンプする（wrap カウンタの早期収束）。
                        // 覆わない場合は消費して従来の閾値へ。
                        auto nc = narrowCapHi.find(id);
                        if (nc != narrowCapHi.end()) {
                            if (nc->second >= hi &&
                                nc->second < t)
                                t = nc->second;
                            narrowCapHi.erase(nc);
                        }
                        hi = t;
                        growth[id] = 0;
                    }
                } else {
                    growth[id] = 0;
                }
                if (lo < INT32_MIN || hi > INT32_MAX) {
                    active.erase(id);
                    changed = true;
                    continue;
                }
                if (lo != head.first || hi != head.second) {
                    head = {lo, hi};
                    changed = true;
                }
            }
            clampHeadIntervals(headIv, active);
            if (active.empty()) {
                intTrace("all int vars dropped (%s)", std::string());
                return false;
            }
            if (intDebug() && (round < 6 || round % 10 == 0)) {
                std::string s;
                for (auto& [id, r] : headIv)
                    s += id + "=[" + std::to_string(r.first) + "," +
                         std::to_string(r.second) + "] ";
                std::fprintf(stderr, "[mlir-int] round %d %s\n", round,
                             s.c_str());
            }
            if (!changed) {
                converged = true;
                break;
            }
        }
        if (!converged) {
            intTrace("int intervals did not converge", std::string());
            return false;
        }
        // ループ内の「非整数になり得る書き込み」を数え、プロジェクト全体の
        // 同数（frontend が数える）と一致する変数だけを採用する。
        // 整数式（リテラル・四則・mod・round・整数変数読み）は数えない。
        // ガード変数は例外: 同一関数（同一スレッド・逐次実行）の外書きは
        // 入口ガードが値を検証するので許す。他関数（他スレッドが yield を
        // 跨いで書ける）は従来どおり一致を要求する。
        std::unordered_map<std::string, int> insideNonLiteral;
        OpSet insideOps;
        walkIntBody(body, [&](Op* op) {
            insideOps.insert(op);
            if (op->name != "xyo.setvar" || op->operands.empty()) return;
            std::string id(op->attrStr("id"));
            if (!active.count(id)) return;
            if (!intExprProvable(op->operands[0], active))
                insideNonLiteral[id]++;
        });
        // 同一関数の本体外書き込み（ガード変数の入口設定など）。
        // singleSpawn のスクリプト関数に限り有効。手続き本体や多重起動
        // し得るハットでは他スレッドが yield を跨いで書けるため、従来の
        // 厳密な一致を要求する（sameFuncOutside は空のまま）。
        // 計数は frontend の ext と同じ基準（clean 集合）で行う。解析基準
        // （active）で数えると、clean な入口設定（例: y = getvar_x）が
        // ext 側で数えられず二重に効いて不一致になる。
        std::unordered_map<std::string, int> sameFuncOutside;
        if (guardEntries && m.singleSpawn) {
            Block* fb = &parent;
            while (fb) {
                Region* r = fb->parent;
                if (!r || !r->owner) break;
                Op* o = r->owner;
                if (o->name == "func.func") {
                    if (o->hasAttr("proc")) break;  // 手続き本体は除外。
                    std::function<void(Block&)> walkFn = [&](Block& blk) {
                        for (Op* w : blk.ops) {
                            if (w->name == "xyo.setvar" &&
                                !w->operands.empty() &&
                                !insideOps.count(w)) {
                                std::string id(w->attrStr("id"));
                                if (active.count(id) &&
                                    !cleanProvable(w->operands[0]))
                                    sameFuncOutside[id]++;
                            }
                            for (auto& rr : w->regions) {
                                if (!rr) continue;
                                for (auto& bb : rr->blocks) walkFn(*bb);
                            }
                        }
                    };
                    for (auto& fr : o->regions)
                        if (fr)
                            for (auto& fb2 : fr->blocks) walkFn(*fb2);
                    break;
                }
                fb = o->parent;
            }
        }
        for (auto& [id, c] : cands) {
            if (!active.count(id)) continue;
            auto total = m.intNonLiteralWrites.find(id);
            int n = total == m.intNonLiteralWrites.end() ? 0 : total->second;
            if (intDebug()) {
                std::fprintf(stderr,
                             "[mlir-int] cand %s entry=%lld range=[%lld,%lld] ext=%d inbody=%d samefn=%d\n",
                             id.c_str(), (long long)c.intEntry,
                             (long long)headIv[id].first,
                             (long long)headIv[id].second,
                             n, insideNonLiteral[id], sameFuncOutside[id]);
            }
            if (relaxClean_) {
                // ボックス版: ループ内の書き込みだけ整数式であればよい。
                // 入口は int_exact_ok、各反復の頭は inrange、yield 後は
                // reload 検証が守る。div は intExprProvable に入らないが、
                // 偶数証明で整数化できたもの（divRanges_ 記録済み）は許す。
                bool badWrite = false;
                if (insideNonLiteral[id] != 0) {
                    walkIntBody(body, [&](Op* op) {
                        if (badWrite || op->name != "xyo.setvar" ||
                            op->operands.empty())
                            return;
                        if (std::string(op->attrStr("id")) != id) return;
                        if (intExprProvable(op->operands[0], active))
                            return;
                        Op* wop = op->operands[0].op;
                        if (wop && wop->name == "xyo.div" &&
                            divRanges_.count(wop))
                            return;
                        badWrite = true;
                    });
                }
                if (badWrite) {
                    intTrace("box: non-literal write in body: %s", id);
                    active.erase(id);
                    continue;
                }
                // 非整数になり得る書き込みが他スクリプト（他スレッド）に
                // あると、反復末の yield の間に文字列や小数を書き込まれ得る。
                // reload は to_int で丸めるだけなので、書かれた値が整数で
                // ないと黙って切り捨てられる（interp では小数のまま
                // 計算が進む）。同一スクリプトの書き込みは逐次なので
                // ループと交錯せず、入口ガードと 0-trip 書き戻しが型を
                // 守れる。そこで非整数書き込みがこのスクリプト以外に
                // ある変数は整数化しない（module はスクリプト単位なので
                // frontend がブロックレベルで集計したルート集合を見る）。
                // 多重起動し得るハットでは同一スクリプトの書き込みも
                // 交錯し得るため、単一起動のときだけ許す。
                if (!m.atomicLoopBackend) {
                    auto wr = m.intNonLiteralWriteRoots.find(id);
                    if (wr != m.intNonLiteralWriteRoots.end() &&
                        !wr->second.empty()) {
                        const bool onlyOwn = wr->second.size() == 1 &&
                            wr->second.count(m.scriptRootId) != 0;
                        if (!onlyOwn || !m.singleSpawn) {
                            intTrace("box: cross-thread write: %s", id);
                            active.erase(id);
                        }
                    }
                }
                continue;
            }
            int own = insideNonLiteral[id];
            if (c.intGuarded) own += sameFuncOutside[id];
            // Transactional backends do not let another Scratch thread
            // interpose between the preheader writes and loop exit: either
            // the warp slice runs atomically, or it rolls back before any
            // speculative write becomes visible. External writes can still
            // choose the entry state, but the strict proof only promotes
            // variables whose integer entry/range is established statically
            // inside the slice or checked by the entry guard; otherwise
            // range analysis rejects them.
            if (!m.atomicLoopBackend && n != own) {
                // 非整数書き込みの数がループ内訳と一致しなくても、同じ
                // 実行ルート（単一スポーン）の逐次書き込みならループと
                // 交錯しない。同じ緑旗ルート配下の別カーネルが共有グローバル
                // 変数（k_i/k_j/k_n 等）へ小数や文字列を代入しても、その
                // カーネルはこのループの前後に逐次実行されるだけで、
                // ループ実行中の値はループ自身の入口定数/ガードと本体の
                // 整数式が保証する。交錯し得るのは別ルート（別ハット）や
                // 多重起動し得るハットの書き込みだけなので、box 版と同じ
                // 基準でそこだけ拒否する。
                auto wr = m.intNonLiteralWriteRoots.find(id);
                const bool onlyOwnRoot =
                    wr == m.intNonLiteralWriteRoots.end() ||
                    wr->second.empty() ||
                    (wr->second.size() == 1 &&
                     wr->second.count(m.scriptRootId) != 0);
                if (!onlyOwnRoot || !m.singleSpawn) {
                    intTrace("count mismatch: %s", id);
                    active.erase(id);
                }
            }
        }
        if (active.empty()) return false;
        // 読み取り専用の整数候補は、実際に整数化される式から参照される
        // ものだけを残す。浮動小数式（例: raycast の sdx += ddx）にしか
        // 使わない変数まで int にすると、入口ガードが非整数値で落ちて
        // int ループ全体が実行されず box/guard の意味がなくなる。
        {
            static const bool noPrune = [] {
                const char* e = std::getenv("XYO_MLIR_NONEEDPRUNE");
                return e && e[0] == '1';
            }();
            if (!noPrune) {
                std::vector<Op*> loopOps;
                OpSet insideOps;
                std::function<void(Block&)> collectOps = [&](Block& blk) {
                    for (Op* o : blk.ops) {
                        loopOps.push_back(o);
                        insideOps.insert(o);
                        for (auto& r : o->regions)
                            if (r)
                                for (auto& cb : r->blocks) collectOps(*cb);
                    }
                };
                for (auto& r : loop->regions)
                    if (r)
                        for (auto& cb : r->blocks) collectOps(*cb);
                auto collectReads =
                    [&](const Value& v,
                        std::unordered_set<std::string>& out, int depth,
                        const auto& self) -> void {
                    if (depth > 12) return;
                    Op* o = v.op;
                    if (!o || !insideOps.count(o)) return;
                    if (o->name == "xyo.getvar") {
                        out.insert(std::string(o->attrStr("id")));
                        return;
                    }
                    for (const Value& u : o->operands)
                        self(u, out, depth + 1, self);
                };
                // preheader で整数範囲を証明できた読み取り専用変数だけを
                // 「硬い」依存とみなす。入口ガードで整数と仮定するしかない
                // 非証明の読み取り専用変数（raycast の ddx=1/rdx 等）に
                // 依存する書き込み変数（sdx += ddx）は、実行時ガードが
                // 非整数で落ちるので整数昇格の根本にしない。
                std::unordered_set<std::string> hardReadOnly;
                for (const std::string& id : active) {
                    if (cands[id].written) continue;
                    if (intConsts.count(id) || intEntryRanges.count(id) ||
                        cands[id].intOuter)
                        hardReadOnly.insert(id);
                }
                std::unordered_map<std::string,
                                   std::unordered_set<std::string>>
                    writesReads;
                for (Op* o : loopOps) {
                    if (o->name != "xyo.getvar" && o->name != "xyo.setvar")
                        continue;
                    if (o->name != "xyo.setvar" || o->operands.empty())
                        continue;
                    std::string id(o->attrStr("id"));
                    if (!active.count(id) || !cands[id].written) continue;
                    auto& rd = writesReads[id];
                    collectReads(o->operands[0], rd, 0, collectReads);
                }
                std::unordered_set<std::string> hardWritten;
                for (const std::string& id : active)
                    if (cands[id].written) hardWritten.insert(id);
                for (bool changed = true; changed;) {
                    changed = false;
                    for (auto it = hardWritten.begin();
                         it != hardWritten.end();) {
                        bool bad = false;
                        auto wit = writesReads.find(*it);
                        if (wit != writesReads.end()) {
                            for (const std::string& r : wit->second) {
                                if (!active.count(r)) continue;
                                if (cands[r].written) {
                                    if (!hardWritten.count(r)) {
                                        bad = true;
                                        break;
                                    }
                                } else if (!hardReadOnly.count(r)) {
                                    bad = true;
                                    break;
                                }
                            }
                        }
                        if (bad) {
                            it = hardWritten.erase(it);
                            changed = true;
                        } else {
                            ++it;
                        }
                    }
                }
                std::unordered_set<std::string> needed;
                if (hardWritten.empty()) {
                    // 判定できる書き込み整数変数が無いループは従来どおり
                    // 全候補を残す（退行回避）。
                    for (const std::string& id : active) needed.insert(id);
                } else {
                    needed = hardWritten;
                    bool changed = true;
                    while (changed) {
                        changed = false;
                        for (Op* o : loopOps) {
                            if (o->name == "xyo.getvar") continue;
                            std::unordered_set<std::string> reads;
                            for (const Value& u : o->operands)
                                collectReads(u, reads, 0, collectReads);
                            bool usesNeeded = false;
                            for (const std::string& r : reads)
                                if (needed.count(r)) {
                                    usesNeeded = true;
                                    break;
                                }
                            if (!usesNeeded) continue;
                            for (const std::string& r : reads)
                                if (active.count(r) &&
                                    (hardWritten.count(r) ||
                                     hardReadOnly.count(r)) &&
                                    needed.insert(r).second)
                                    changed = true;
                        }
                    }
                }
                for (auto it = active.begin(); it != active.end();) {
                    if (!needed.count(*it)) {
                        if (intDebug())
                            std::fprintf(stderr,
                                         "[mlir-int] prune soft %s\n",
                                         it->c_str());
                        it = active.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (active.empty()) return false;
            }
        }
        // 最終区間で各 mod の被除数の区間を確定する。
        // 本体内の書き込み順に辿る Gauss-Seidel 評価（中間値込み）。
        // subk: -1 srem+補正、-2 urem、0 以上なら sub+select をその回数。
        // if を含む本体はこの走査が条件付き書き込みを無条件として扱うため、
        // 被除数区間が狭く出る可能性がある。sub-chain は使わず srem に落とす
        // （srem は常に正しい）。
        bool bodyHasIf = false;
        walkIntBody(body, [&](Op* op) {
            if (op->name == "xyo.if") bodyHasIf = true;
        });
        if (!bodyHasIf) {
            std::unordered_map<std::string, std::pair<int64_t, int64_t>> iv;
            for (const std::string& id : active)
                iv[id] = {headIv[id].first, headIv[id].second};
            std::unordered_map<Op*, IntVal> memo;
            bool finalBad = false;
            walkIntBody(body, [&](Op* op) {
                if (finalBad) return;
                if (op->name == "xyo.setvar") {
                    std::string id(op->attrStr("id"));
                    if (!active.count(id) || op->operands.empty()) return;
                    IntVal r = evalIntValue(op->operands[0], iv, memo);
                    if (!r.ok) {
                        finalBad = true;
                        return;
                    }
                    iv[id] = {r.lo, r.hi};
                    return;
                }
                if (op->name != "xyo.mod" || op->operands.size() != 2)
                    return;
                int64_t mm = 0;
                if (!intConstValue(op->operands[1], &mm) || mm <= 0 ||
                    mm > INT32_MAX) {
                    modSubK[op] = -1;
                    return;
                }
                IntVal ra = evalIntValue(op->operands[0], iv, memo);
                if (!ra.ok || ra.lo < 0) {
                    modSubK[op] = -1;
                    return;
                }
                // [0, hi] が [(k)*m, (k+1)*m) に収まる最小の k（最大3）。
                int k = -2;
                xyo_i128 bound = (xyo_i128)mm;
                for (int t = 0; t <= 3; ++t, bound += mm) {
                    if ((xyo_i128)ra.hi < bound) {
                        k = t;
                        break;
                    }
                }
                modSubK[op] = k;
            });
            if (finalBad) modSubK.clear();
        }
        // 採用した変数に区間を確定する。
        for (auto& [id, c] : cands) {
            if (!active.count(id)) continue;
            c.isInt = true;
            c.intLo = headIv[id].first;
            c.intHi = headIv[id].second;
        }
        // box 版: 各変数の全書き込みが代表区間 [guard range] に収まるなら
        // 反復内 inrange 検査を省略できる（入口検査で区間内、不変）。
        if (clampToBox_ && guardEntries_) {
            std::vector<Op*> wops;
            OpSet winside;
            for (auto& r : loop->regions) {
                if (!r) continue;
                std::function<void(Block&)> walk = [&](Block& blb) {
                    for (Op* o : blb.ops) {
                        wops.push_back(o);
                        winside.insert(o);
                        for (auto& rr : o->regions)
                            if (rr)
                                for (auto& cb : rr->blocks) walk(*cb);
                    }
                };
                for (auto& cb : r->blocks) walk(*cb);
            }
            std::unordered_map<std::string, std::pair<int64_t, int64_t>> iv;
            for (const std::string& id : active)
                iv[id] = {headIv[id].first, headIv[id].second};
            for (const std::string& id : active) {
                const LoopCandidate& c = cands[id];
                if (!c.written) {
                    boxStable_.insert(id);
                    continue;
                }
                const auto rg = entryGuardRange(id);
                bool stable = true;
                for (Op* o : wops) {
                    if (o->name != "xyo.setvar" || o->operands.empty())
                        continue;
                    if (std::string(o->attrStr("id")) != id) continue;
                    std::unordered_map<Op*, IntVal> memo;
                    IntVal r = evalIntValue(o->operands[0], iv, memo);
                    if (!r.ok || r.lo < rg.first || r.hi > rg.second) {
                        stable = false;
                        break;
                    }
                }
                if (stable) boxStable_.insert(id);
            }
        }
        // 入れ子ループが外側変数を i32 として読めるよう、確定した区間を
        // このループ op へ記録する（字句スコープでのみ参照される）。
        {
            auto& dst = m.loopIntRanges[loop];
            for (auto& [id, c] : cands) {
                if (!active.count(id) || !c.isInt) continue;
                dst[id] = {c.intLo, c.intHi};
            }
        }
        recordIntOps();
        intTrace("int loop: %s", std::to_string(active.size()) + " vars");
        return true;
    }

    /// c.iv が block 引数に割り当てられた i32 変数の区間を argRanges_ へ
    /// 記録する。rewriteBlock(body) が index 式等を評価する前に呼ぶ。
    /// block 引数は op を持たず evalIntValue が範囲を引けないため、
    /// ここで (block, argIndex) → 区間 を用意する。
    void noteArgRanges() {
        argRanges_.clear();
        argVar_.clear();
        for (auto& [id, c] : cands) {
            // i32 block 引数は直接区間を持つ。
            if (c.isInt && c.iv.isBlockArg())
                argRanges_[{c.iv.block, c.iv.argIndex}] = {c.intLo,
                                                         c.intHi};
            // 全運搬表現（i32/f64/value）の block 引数を変数 id へ結ぶ。
            // f64/value の block 引数は evalIntValue が変数 id 経由で
            // outerRanges_ の区間を引くために使う。
            for (const Value* pv : {&c.iv, &c.d, &c.bits}) {
                if (pv->isBlockArg()) {
                    argVar_[{pv->block, pv->argIndex}] = id;
                    m.blockArgVar[{pv->block, pv->argIndex}] = id;
                }
            }
        }
    }

    /// 書き換え時の整数判定（解析と同じ evalInt を最終区間で再評価）。
    IntVal intOkOf(const Value& v) {
        // 証明セットは「書き換えで .i に改名済みの op」を引くためのもの。
        // 別の op（box.f 等）へ改名された後にヒットすると型が合わないので、
        // 現在の名前が整数 op のときだけ信用する。
        auto intNamed = [](const std::string& n) {
            if (n == "xyo.const.i" || n == "xyo.to_int" ||
                n == "xyo.from_int")
                return true;
            if (n.size() > 2 && n.compare(n.size() - 2, 2, ".i") == 0)
                return true;
            // まだ .i へ改名していない整数 op。集合には「最終区間で整数と
            // 評価できた op」しか入らないので信用してよい。改名済みの
            // box.f / *.f はここに来ない（stale 対策）。
            return n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
                   n == "xyo.mod" || n == "xyo.div";
        };
        // div の精密区間を優先（intProvenOps は全域を返すため、
        // 下流のオーバーフロー判定が落ちることがある）。
        if (v.op) {
            auto dit = divRanges_.find(v.op);
            if (dit != divRanges_.end())
                return intRange(dit->second.first, dit->second.second,
                                true);
        }
        if (v.op && intProvenOps.count(v.op) && intNamed(v.op->name) &&
            v.op->name != "xyo.list.item" &&
            v.op->name != "xyo.list.item.i")
            return intRange(INT32_MIN, INT32_MAX, true);
        // list.item は exact range を返すため常に再評価する（集合ヒットは
        // 全域を返すため、積算等の下流が発散して落ちる）。
        std::unordered_map<std::string, std::pair<int64_t, int64_t>> iv;
        for (auto& [id, c] : cands)
            if (c.isInt) iv[id] = {c.intLo, c.intHi};
        std::unordered_map<Op*, IntVal> memo;
        return evalIntValue(v, iv, memo);
    }

    static bool intDebug() {
        static const bool on = [] {
            const char* e = std::getenv("XYO_MLIR_INTDBG");
            return e && e[0] == '1';
        }();
        return on;
    }
    static void intTrace(const char* fmt, const std::string& a,
                         const std::string& b = {}) {
        if (!intDebug()) return;
        std::fprintf(stderr, "[mlir-int] ");
        std::fprintf(stderr, fmt, a.c_str(), b.c_str());
        std::fprintf(stderr, "\n");
    }

    /// 1 つのブロック（ループ本体または if の substack）を書き換える。
    void rewriteBlock(Block& b) {
        std::vector<Op*> out;
        for (Op* op : b.ops) {
            const OpName& n = op->name;
            if (n == "xyo.getvar") {
                auto it = cands.find(std::string(op->attrStr("id")));
                if (it != cands.end()) {
                    getvarOf[op] = it->first;  // 以降の use で bits/d に置換
                    continue;
                }
                push(b, out, op);
                continue;
            }
            if (n == "xyo.setvar") {
                auto it = cands.find(std::string(op->attrStr("id")));
                if (it == cands.end() || op->operands.empty()) {
                    push(b, out, op);
                    continue;
                }
                LoopCandidate& c = it->second;
                if (intLoop && c.isInt) {
                    // 整数ループ: SSA 値を運ぶだけで実メモリに触れない。
                    // iOf が空を返したら空のまま伝播させ、verifier が
                    // 落として既存 JIT へフォールバックする（黙った誤りなし）。
                    Value nb;
                    if (kindOf(c.id) == 'p')
                        nb = bitsOf(op->operands[0], b, out);
                    Value ivv = iOf(op->operands[0], b, out);
                    if (!ivv && intDebug()) {
                        Op* src = op->operands[0].op;
                        std::fprintf(stderr,
                            "[mlir-int] iOf EMPTY id=%s op=%s\n",
                            it->first.c_str(),
                            src ? src->name.c_str() : "(null)");
                    }
                    c.iv = ivv;
                    if (kindOf(c.id) == 'p') c.bits = nb;
                    continue;
                }
                Value x = op->operands[0];
                if (kindOf(c.id) == 'd') {
                    // f64 だけを持ち回る。ビットは必要になった時点で
                    // bitsOf が box.f で作る。
                    c.d = dOf(x, b, out);
                    c.bits = {};
                    continue;
                }
                Value newBits = bitsOf(x, b, out);
                Value newD = dOf(x, b, out);
                c.bits = newBits;
                c.d = newD;
                continue;
            }
            if (n == "xyo.empty_repeat") {
                // 空 repeat（scanBlock で整数定数と検証済み）。回数を trips
                // 属性に焼き込み、lowering は yield しない純カウンタ加算
                // （yieldCheckN += trips）へ落とす。チャンク境界の
                // stop/stuck 検査はエンクロージングループの loop_yield が
                // 64 反復ごとに担うため、意味論は保たれる。
                double d = 0.0;
                if (op->operands.size() == 1 &&
                    constNumValue(op->operands[0], &d) && d >= 0.0)
                    op->attrs["trips"] = Attr::integer(static_cast<int64_t>(d));
                push(b, out, op);
                continue;
            }
            if (n == "xyo.loop_yield") {
                // warp ループは 64 回に 1 回だけ実際に譲るので、spill も
                // その分岐の中だけに置く（xyo.warp_yield）。
                if (warpLoop) {
                    // すべての書き込みが数値と分かるループでは、ビット影を
                    // 持ち回らず d だけを spill/reload する（本体が
                    // add.f/mod.f だけになり LLVM が最適化しやすい）。
                    // 整数ループは i64 だけを持ち回る。
                    std::string vars, kinds, wmask;
                    std::vector<Value> operands;
                    std::vector<Type> results;
                    for (size_t i = 0; i < order.size(); ++i) {
                        LoopCandidate& c = cands[order[i]];
                        if (i) vars += '\x1e';
                        vars += c.id;
                        vars += '\x1f';
                        vars += c.name;
                        wmask += c.written ? '1' : '0';
                        // 変数ごとの運搬表現: i=i32, d=f64 のみ, b=(bits,f64)。
                        const char kd = kindOf(c.id);
                        if (kd == 'i') {
                            operands.push_back(c.iv);
                            results.push_back(Type::i32());
                            kinds += 'i';
                        } else if (kd == 'p') {
                            operands.push_back(c.bits);
                            operands.push_back(c.iv);
                            results.push_back(Type::value());
                            results.push_back(Type::i32());
                            kinds += 'p';
                        } else if (kd == 'd') {
                            operands.push_back(c.d);
                            results.push_back(Type::f64());
                            kinds += 'd';
                        } else {
                            operands.push_back(c.bits);
                            operands.push_back(c.d);
                            results.push_back(Type::value());
                            results.push_back(Type::f64());
                            kinds += 'b';
                        }
                    }
                    AttrMap wyAttrs{{"vars", Attr::str(std::move(vars))},
                                    {"kinds", Attr::str(std::move(kinds))},
                                    {"wmask", Attr::str(std::move(wmask))}};
                    if (boxLoop_) wyAttrs["box"] = Attr::integer(1);
                    Op* wy = make("xyo.warp_yield", std::move(operands),
                                  std::move(results), std::move(wyAttrs));
                    push(b, out, wy);
                    size_t roff = 0;
                    for (size_t i = 0; i < order.size(); ++i) {
                        LoopCandidate& c = cands[order[i]];
                        if (kindOf(c.id) == 'i') {
                            c.iv = wy->result(roff++);
                        } else if (kindOf(c.id) == 'p') {
                            c.bits = wy->result(roff++);
                            c.iv = wy->result(roff++);
                        } else if (kindOf(c.id) == 'd') {
                            c.d = wy->result(roff++);
                            c.bits = {};
                        } else {
                            c.bits = wy->result(roff);
                            c.d = wy->result(roff + 1);
                            roff += 2;
                        }
                    }
                    continue;
                }
                // 非 warp: 毎反復譲るので、その都度 spill して読み直す。
                // 整数ループは from_int で spill し to_int で戻す。
                for (const std::string& id : order) {
                    LoopCandidate& c = cands[id];
                    if (!c.written) continue;  // 読取専用: 古い値で潰さない
                    Value sv = c.bits;
                    if (intLoop && c.isInt && kindOf(c.id) != 'p')
                        sv = intBitsOf(c.iv, b, out);
                    Op* st = make("xyo.setvar", {sv}, {},
                                  {{"id", Attr::str(c.id)},
                                   {"name", Attr::str(c.name)}});
                    push(b, out, st);
                }
                push(b, out, op);
                for (const std::string& id : order) {
                    LoopCandidate& c = cands[id];
                    Op* g = make("xyo.getvar", {}, {Type::value()},
                                 {{"id", Attr::str(c.id)},
                                  {"name", Attr::str(c.name)}});
                    push(b, out, g);
                    if (intLoop && c.isInt) {
                        Op* t = make("xyo.to_int", {g->result(0)},
                                     {Type::i32()});
                        push(b, out, t);
                        c.iv = t->result(0);
                        if (kindOf(c.id) == 'p') c.bits = g->result(0);
                        continue;
                    }
                    Op* t = make("xyo.to_num", {g->result(0)}, {Type::f64()});
                    push(b, out, t);
                    c.bits = g->result(0);
                    c.d = t->result(0);
                }
                continue;
            }
            if (!nestedOps_.empty() && isNestedOp(op)) {
                // 入れ子ループ op の位置で運んでいる現在値を記録する。
                // 内側ループの昇格はこの値（と loopIntRanges）を入口に使える。
                // while は本体途中の値が head 区間を超え得るので記録しない。
                if (loop->name == "xyo.repeat") {
                    auto& dst = m.loopNestedVals[op];
                    for (const std::string& id : order) {
                        LoopCandidate& c = cands[id];
                        dst[id] = {c.bits,
                                   (intLoop && c.isInt) ? c.iv : Value{}};
                    }
                }
                // 昇格前の入れ子ループ: 昇格値を実メモリへ spill してから
                // 入り、抜けたら読み直す。入れ子の中の中断点では、メモリが
                // 「入る直前の値（または入れ子自身が書いた値）」になって
                // いるので、他のスクリプトから見える値は変わらない。
                // repeat の回数など、Value を取るオペランドが整数 SSA に
                // 書き換わっている場合は box し直す（型不一致は verifier
                // ではなく ISel で落ちる）。
                {
                    std::vector<Value> ops = op->operands;
                    bool touched = false;
                    for (size_t i = 0; i < ops.size(); ++i) {
                        if (ops[i].op && getvarOf.count(ops[i].op)) {
                            ops[i] = bitsOf(ops[i], b, out);
                            touched = true;
                        } else if (curType(ops[i]) == Type::i32() ||
                                   curType(ops[i]) == Type::i64()) {
                            ops[i] = bitsOf(ops[i], b, out);
                            touched = true;
                        }
                    }
                    if (touched) op->operands = std::move(ops);
                }
                for (const std::string& id : order) {
                    LoopCandidate& c = cands[id];
                    if (!c.written) continue;  // 読取専用: 古い値で潰さない
                    Value sv = c.bits;
                    if (intLoop && c.isInt && kindOf(c.id) != 'p')
                        sv = intBitsOf(c.iv, b, out);
                    Op* st = make("xyo.setvar", {sv}, {},
                                  {{"id", Attr::str(c.id)},
                                   {"name", Attr::str(c.name)}});
                    push(b, out, st);
                }
                push(b, out, op);
                for (const std::string& id : order) {
                    LoopCandidate& c = cands[id];
                    Op* g = make("xyo.getvar", {}, {Type::value()},
                                 {{"id", Attr::str(c.id)},
                                  {"name", Attr::str(c.name)}});
                    push(b, out, g);
                    if (intLoop && c.isInt) {
                        Op* t = make("xyo.to_int", {g->result(0)},
                                     {Type::i32()});
                        push(b, out, t);
                        c.iv = t->result(0);
                        if (kindOf(c.id) == 'p') c.bits = g->result(0);
                        continue;
                    }
                    Op* t = make("xyo.to_num", {g->result(0)}, {Type::f64()});
                    push(b, out, t);
                    c.bits = g->result(0);
                    c.d = t->result(0);
                }
                continue;
            }
            if (n == "xyo.condition" && condTerm) {
                // while の cond 領域: 条件に続けて現在値を forward する。
                for (const std::string& id : order) {
                    if (kindOf(id) == 'i') {
                        op->operands.push_back(cands[id].iv);
                        continue;
                    }
                    if (kindOf(id) == 'p') {
                        op->operands.push_back(cands[id].bits);
                        op->operands.push_back(cands[id].iv);
                        continue;
                    }
                    if (kindOf(id) == 'd') {
                        op->operands.push_back(cands[id].d);
                        continue;
                    }
                    op->operands.push_back(cands[id].bits);
                    op->operands.push_back(cands[id].d);
                }
                if (needsRan_) op->operands.push_back(ranCond_);
                push(b, out, op);
                continue;
            }
            if (n == "xyo.yield") {
                // ループ/if の結果として昇格変数の現在値を返す。
                // if の substack では、その if が代入する変数だけを載せる。
                for (const std::string& id : order) {
                    if (ifAssigned_ && !ifAssigned_->count(id)) continue;
                    if (kindOf(id) == 'i') {
                        op->operands.push_back(cands[id].iv);
                        continue;
                    }
                    if (kindOf(id) == 'p') {
                        op->operands.push_back(cands[id].bits);
                        op->operands.push_back(cands[id].iv);
                        continue;
                    }
                    if (kindOf(id) == 'd') {
                        op->operands.push_back(cands[id].d);
                        continue;
                    }
                    op->operands.push_back(cands[id].bits);
                    op->operands.push_back(cands[id].d);
                }
                if (needsRan_ && !ifAssigned_)
                    op->operands.push_back(ranOne_);
                push(b, out, op);
                continue;
            }
            if (n == "xyo.if" && !intLoop && floatIfSelectable(op)) {
                // 倍精度影のループでも、両分岐が「候補への単純代入のみ」
                // なら select にできる（分岐を消して LLVM に最適化させる）。
                Value cond = op->operands.empty() ? Value{} : op->operands[0];
                bool okSel = static_cast<bool>(cond);
                // 途中で失敗しても IR を汚さないよう、生成した op は
                // 一時配列に溜めて成功時だけ確定する（失敗＝従来の
                // region 形式の if にフォールバック）。
                std::vector<Op*> tmp;
                struct Shadow2 {
                    Value bits, d;
                };
                std::map<std::string, Shadow2> pre, thenV, elseV;
                for (auto& [id, c] : cands) pre[id] = {c.bits, c.d};
                auto evalRegion = [&](Region* r) -> bool {
                    for (Op* o : r->entry()->ops) {
                        if (o->name == "xyo.yield") continue;
                        if (o->name != "xyo.setvar" || o->operands.empty())
                            return false;
                        const std::string id(o->attrStr("id"));
                        if (!cands.count(id)) return false;
                        LoopCandidate& c = cands[id];
                        const bool dOnly = kindOf(id) == 'd';
                        Value nb = dOnly ? Value{}
                                         : bitsOf(o->operands[0], b, tmp);
                        Value nd = dOf(o->operands[0], b, tmp);
                        if ((!dOnly && !nb) || !nd) return false;
                        c.bits = nb;
                        c.d = nd;
                    }
                    return true;
                };
                if (okSel) {
                    okSel = evalRegion(op->region(0));
                    for (auto& [id, c] : cands) thenV[id] = {c.bits, c.d};
                    for (auto& [id, c] : cands) {
                        c.bits = pre[id].bits;
                        c.d = pre[id].d;
                    }
                    if (okSel) {
                        okSel = evalRegion(op->region(1));
                        for (auto& [id, c] : cands) elseV[id] = {c.bits, c.d};
                    }
                }
                if (!okSel) {
                    // 失敗: 影を入口へ戻して従来経路（region 形式）へ。
                    for (auto& [id, c] : cands) {
                        c.bits = pre[id].bits;
                        c.d = pre[id].d;
                    }
                } else {
                for (Op* o : tmp) out.push_back(o);
                for (auto& [id, c] : cands) {
                    auto& t = thenV[id];
                    auto& e = elseV[id];
                    auto same = [](const Value& x, const Value& y) {
                        return x.op == y.op && x.block == y.block &&
                               x.argIndex == y.argIndex;
                    };
                    if (kindOf(id) == 'd') {
                        c.bits = {};
                    } else if (!same(t.bits, e.bits)) {
                        Op* sb = make("xyo.select", {cond, t.bits, e.bits},
                                      {Type::value()});
                        push(b, out, sb);
                        c.bits = sb->result(0);
                    } else {
                        c.bits = t.bits;
                    }
                    if (!same(t.d, e.d)) {
                        Op* sd = make("xyo.select", {cond, t.d, e.d},
                                      {Type::f64()});
                        push(b, out, sd);
                        c.d = sd->result(0);
                    } else {
                        c.d = t.d;
                    }
                }
                continue;
                }
            }
            if (n == "xyo.if" && intLoop && intIfSelectable(op) &&
                [&] {
                    for (size_t r = 0; r < op->regions.size(); ++r) {
                        if (!op->region(r)) continue;
                        for (Op* o : op->region(r)->entry()->ops) {
                            if (o->name != "xyo.setvar" ||
                                o->operands.empty())
                                continue;
                            auto it2 = cands.find(
                                std::string(o->attrStr("id")));
                            if (it2 == cands.end() || !it2->second.isInt)
                                return false;
                            // 'p' は bits も条件分岐で更新する必要があり、
                            // i32 だけの select では表現できない。
                            if (kindOf(it2->first) == 'p') return false;
                        }
                    }
                    return true;
                }()) {
                // 整数ループ: 両分岐の値を SSA で作り、select で統合する。
                // 分岐が消えるので LLVM がループを最適化しやすい
                // （legacy の rep.region と同じ形）。
                Value cond = op->operands.empty() ? Value{} : op->operands[0];
                bool okSel = static_cast<bool>(cond);
                const size_t outMark = out.size();
                std::map<std::string, Value> pre, thenVals, elseVals;
                for (auto& [id, c] : cands) pre[id] = c.iv;
                auto evalRegion = [&](Region* r) -> bool {
                    for (Op* o : r->entry()->ops) {
                        if (o->name == "xyo.yield") continue;
                        if (o->name != "xyo.setvar" || o->operands.empty())
                            return false;
                        const std::string id(o->attrStr("id"));
                        if (!cands.count(id)) return false;
                        Value v = iOf(o->operands[0], b, out);
                        if (!v) return false;
                        cands[id].iv = v;
                    }
                    return true;
                };
                if (okSel) {
                    okSel = evalRegion(op->region(0));
                    for (auto& [id, c] : cands) thenVals[id] = c.iv;
                    for (auto& [id, c] : cands) c.iv = pre[id];
                    if (okSel) {
                        okSel = evalRegion(op->region(1));
                        for (auto& [id, c] : cands) elseVals[id] = c.iv;
                    }
                }
                if (!okSel) {
                    // select 化できない（値が整数でない等）。生成した途中の
                    // op を捨て、状態を入口へ戻して汎用の region 形式へ
                    // フォールバックする（空 Value を伝播させない）。
                    out.resize(outMark);
                    for (auto& [id, c] : cands) c.iv = pre[id];
                }
                if (okSel) {
                for (auto& [id, c] : cands) {
                    const Value& t = thenVals[id];
                    const Value& e = elseVals[id];
                    if (t.op == e.op && t.block == e.block &&
                        t.argIndex == e.argIndex) {
                        c.iv = t;
                        continue;
                    }
                    Op* sel = make("xyo.select", {cond, t, e}, {Type::i32()});
                    push(b, out, sel);
                    c.iv = sel->result(0);
                }
                continue;
                }
                // ここから下は汎用 if 経路（select 化に失敗した場合）。
            }
            if (n == "xyo.if") {
                // 両方の substack を書き換え、昇格変数の更新を結果として
                // 受け取る（if の後で phi を新しい現在値にする）。
                // **代入する変数だけ**を結果にする — 全昇格変数を結果に
                // すると、if 1 個あたり 2N 個の phi が増え、ループ内の
                // 分岐でレジスタ圧と命令数が跳ね上がる。
                struct Shadow {
                    Value bits, d, iv;
                };
                std::unordered_set<std::string> assigned;
                std::function<void(Block&)> collectAssigned = [&](Block& blk) {
                    for (Op* o : blk.ops) {
                        if (o->name == "xyo.setvar" && !o->operands.empty()) {
                            std::string id(o->attrStr("id"));
                            if (cands.count(id)) assigned.insert(id);
                        }
                        for (auto& r : o->regions)
                            if (r)
                                for (auto& cb : r->blocks)
                                    collectAssigned(*cb);
                    }
                };
                std::vector<Shadow> entryState;
                entryState.reserve(order.size());
                for (const std::string& id : order)
                    entryState.push_back(
                        {cands[id].bits, cands[id].d, cands[id].iv});
                // 両方の領域の代入先を先に集める（領域ごとに集めると、
                // 先に書き換える領域の yield 個数が後から増えて phi と
                // 不一致になる）。
                for (size_t ri = 0; ri < op->regions.size(); ++ri) {
                    Region* r = op->region(ri);
                    if (r && r->entry()) collectAssigned(*r->entry());
                }
                for (size_t ri = 0; ri < op->regions.size(); ++ri) {
                    Region* r = op->region(ri);
                    if (!r) continue;
                    for (size_t i = 0; i < order.size(); ++i) {
                        cands[order[i]].bits = entryState[i].bits;
                        cands[order[i]].d = entryState[i].d;
                        cands[order[i]].iv = entryState[i].iv;
                    }
                    const std::unordered_set<std::string>* saved = ifAssigned_;
                    ifAssigned_ = &assigned;
                    rewriteBlock(*r->entry());
                    ifAssigned_ = saved;
                }
                // 分岐内の入れ子ループは spill/reload を挿入するため、
                // 最後に書き換えた分岐の reload getvar が候補の影に残る。
                // if が実際に代入しない変数は入口状態へ戻し、分岐外から
                // 分岐内の値へ参照が漏れないようにする。
                for (size_t i = 0; i < order.size(); ++i) {
                    if (assigned.count(order[i])) continue;
                    cands[order[i]].bits = entryState[i].bits;
                    cands[order[i]].d = entryState[i].d;
                    cands[order[i]].iv = entryState[i].iv;
                }
                for (const std::string& id : order) {
                    if (!assigned.count(id)) continue;
                    if (kindOf(id) == 'i') {
                        op->resultTypes.push_back(Type::i32());
                        continue;
                    }
                    if (kindOf(id) == 'p') {
                        op->resultTypes.push_back(Type::value());
                        op->resultTypes.push_back(Type::i32());
                        continue;
                    }
                    if (kindOf(id) == 'd') {
                        op->resultTypes.push_back(Type::f64());
                        continue;
                    }
                    op->resultTypes.push_back(Type::value());
                    op->resultTypes.push_back(Type::f64());
                }
                push(b, out, op);
                size_t roff2 = 0;
                for (const std::string& id : order) {
                    if (!assigned.count(id)) continue;
                    if (kindOf(id) == 'i') {
                        cands[id].iv = op->result(roff2++);
                        continue;
                    }
                    if (kindOf(id) == 'p') {
                        cands[id].bits = op->result(roff2++);
                        cands[id].iv = op->result(roff2++);
                        continue;
                    }
                    if (kindOf(id) == 'd') {
                        cands[id].d = op->result(roff2++);
                        cands[id].bits = {};
                        continue;
                    }
                    cands[id].bits = op->result(roff2++);
                    cands[id].d = op->result(roff2++);
                }
                continue;
            }
            if (n == "xyo.lt" || n == "xyo.gt" || n == "xyo.eq") {
                const int64_t pred = n == "xyo.lt" ? 0 : n == "xyo.gt" ? 1 : 4;
                Value a = op->operands[0], c = op->operands[1];
                // intOkOf は entry 定数でも ok を返すことがあるが、iOf は
                // 非 int 運搬の変数に空を返す。その場合は float へ
                // フォールスルー（空のまま置くと verifier 落ち）。
                bool useInt = intLoop && intOkOf(a).ok && intOkOf(c).ok;
                Value ai, ci;
                if (useInt) {
                    ai = iOf(a, b, out);
                    ci = iOf(c, b, out);
                    useInt = static_cast<bool>(ai) && static_cast<bool>(ci);
                }
                if (useInt) {
                    // 両辺とも整数証明済み → 整数比較（ガード不要）。
                    op->name = "xyo.cmp.i";
                    op->operands = {ai, ci};
                    op->attrs["pred"] = Attr::integer(pred);
                    push(b, out, op);
                    continue;
                }
                Value ab = bitsOf(a, b, out), cb = bitsOf(c, b, out);
                Value ad = dOf(a, b, out), cd = dOf(c, b, out);
                uint64_t xb = 0, yb = 0;
                auto plain = [](uint64_t bits) {
                    double d;
                    std::memcpy(&d, &bits, sizeof(d));
                    return bits < static_cast<uint64_t>(xyo::mir::val::kNan) && d == d;
                };
                const bool ca = a.op && constBitsOf(a.op, &xb) && plain(xb);
                const bool cc = c.op && constBitsOf(c.op, &yb) && plain(yb);
                if (ca && cc) {
                    // 両方が素の数値定数 → コンパイル時に f64 比較へ。
                    op->name = "xyo.cmp.f";
                    op->operands = {ad, cd};
                    op->attrs["pred"] = Attr::integer(pred);
                    push(b, out, op);
                    continue;
                }
                op->name = "xyo.cmp.guarded";
                op->operands = {ab, cb, ad, cd};
                op->attrs["pred"] = Attr::integer(pred);
                push(b, out, op);
                continue;
            }
            if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
                n == "xyo.div" || n == "xyo.mod" || n == "xyo.round" ||
                n == "xyo.mathop") {
                if (intLoop &&
                    (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
                     n == "xyo.mod" || n == "xyo.div") &&
                    op->operands.size() == 2 && intOkOf(op->operands[0]).ok &&
                    intOkOf(op->operands[1]).ok &&
                    !op->resultTypes.empty() && intOkOf(op->result(0)).ok &&
                    (n != "xyo.mod" || [&] {
                        int64_t mm = 0;
                        if (intConstValue(op->operands[1], &mm) && mm > 0)
                            return true;
                        // native lowering は変数除数も正なら i32 の
                        // srem+補正で扱える（除数 > 0 を区間で証明）。
                        if (!dialect::pairKindsSupported()) return false;
                        IntVal dv = intOkOf(op->operands[1]);
                        return dv.ok && dv.lo > 0;
                    }()) &&
                    (n != "xyo.div" || [&] {
                        int64_t dd = 0;
                        return intConstValue(op->operands[1], &dd) && dd > 0;
                    }())) {
                    // 整数ループの純整数演算は in-place で i64 化する。
                    // 後続の iOf がそのまま拾える。
                    std::string target = n + ".i";
                    AttrMap attrs;
                    if (n == "xyo.mod") {
                        auto it = modSubK.find(op);
                        int subk = (it == modSubK.end()) ? -1 : it->second;
                        attrs["subk"] = Attr::integer(subk);
                    }
                    std::vector<Value> ios;
                    bool ok = true;
                    for (const Value& v : op->operands) {
                        Value ivv = iOf(v, b, out);
                        if (!ivv) {
                            ok = false;
                            break;
                        }
                        ios.push_back(ivv);
                    }
                    if (ok) {
                        op->name = std::move(target);
                        op->operands = std::move(ios);
                        op->resultTypes = {Type::i32()};
                        op->attrs = std::move(attrs);
                        push(b, out, op);
                        continue;
                    }
                    // proof と不整合（到達不能のはず）。空のまま残し
                    // verifier に落とさせる。
                }
                // 昇格変数を直接読むか、影（box.f）から来た値なら f64 で
                // 計算できる。box.f を数えないと、影の連鎖
                // （mul.f → box.f → mod）で mod 以降が Value 演算のまま
                // 残り、毎反復 xyo_mod 呼び出しになっていた。
                // xyo.days2000 も常に素の有限 double を返すので同じ扱い
                // （until の経過時間条件が Value 演算のままにならない）。
                bool promoted = false;
                for (const Value& v : op->operands) {
                    if (v.op && (getvarOf.count(v.op) ||
                                 v.op->name == "xyo.box.f" ||
                                 v.op->name == "xyo.days2000" ||
                                 v.op->name == "xyo.days2000.f64"))
                        promoted = true;
                    else if (curType(v) == Type::i32() ||
                             curType(v) == Type::i64())
                        promoted = true;
                }
                if (promoted) {
                    std::string target = n == "xyo.mathop" ? "xyo.mathop.f"
                                       : n == "xyo.round" ? "xyo.round.f"
                                       : n + ".f";
                    AttrMap attrs;
                    if (const Attr* a = op->attr("op")) attrs["op"] = *a;
                    std::vector<Value> operands;
                    for (const Value& v : op->operands)
                        operands.push_back(dOf(v, b, out));
                    Op* f = make(target, std::move(operands), {Type::f64()},
                                 std::move(attrs));
                    push(b, out, f);
                    // 値としての同一性は保つ（bits 側は box.f で作る）。
                    op->name = "xyo.box.f";
                    op->operands = {f->result(0)};
                    op->resultTypes = {Type::value()};
                    op->attrs.clear();
                    push(b, out, op);
                    continue;
                }
                push(b, out, op);
                continue;
            }
            if ((n == "xyo.list.item" || n == "xyo.list.replace") &&
                intLoop && op->operands.size() >= 2 &&
                (intOkOf(op->operands[1]).ok ||
                 curType(op->operands[1]) == Type::i32())) {
                // 索引が整数で証明できる（または既に i32 に書き換え済み）
                // なら、i32 のまま lowering へ渡す。浮動小数の範囲・整数
                // 検査と fptosi が消える。
                Value idx = intOkOf(op->operands[1]).ok
                                ? iOf(op->operands[1], b, out)
                                : op->operands[1];
                if (!idx.op && !idx.isBlockArg()) {
                    // 空 Value は伝播させない（従来経路に任せる）。
                    push(b, out, op);
                    continue;
                }
                if (idx) {
                    if (n == "xyo.list.item") {
                        op->name = "xyo.list.item.i";
                        op->operands[1] = idx;
                        push(b, out, op);
                        continue;
                    }
                    if (op->operands.size() == 3) {
                        std::vector<Value> ops = op->operands;
                        ops[1] = idx;
                        // ITEM は整数運搬のときだけ from_int へ。entry 定数
                        // のみで運搬が float の変数は iOf が空を返すため、
                        // その場合は bits 影へ（未変換だと getvar が残り、
                        // verifier 落ちでスクリプト全体が fallback する）。
                        // intOkOf は正準形整数"文字列"リテラル（s:"1"）も
                        // int と評価するが、from_int にすると格納 bits が
                        // num(1) に変わり interp と型がずれる。const 等は
                        // 生 bits をそのまま書き、本当に i32 由来の値だけ
                        // from_int にする。
                        bool rawBits = false;
                        if (ops[2].op &&
                            (ops[2].op->name == "xyo.const" ||
                             ops[2].op->name == "xyo.const.f64"))
                            rawBits = true;
                        Value iv2 = !rawBits && intOkOf(ops[2]).ok
                                        ? iOf(ops[2], b, out)
                                        : Value{};
                        if (iv2) {
                            Op* fx = make("xyo.from_int", {iv2},
                                          {Type::value()});
                            push(b, out, fx);
                            ops[2] = fx->result(0);
                        } else {
                            ops[2] = bitsOf(ops[2], b, out);
                        }
                        op->name = "xyo.list.replace.i";
                        op->operands = std::move(ops);
                        push(b, out, op);
                        continue;
                    }
                }
            }
            if (n == "xyo.to_num" || n == "xyo.truthy" || n == "xyo.not" ||
                n == "xyo.and" || n == "xyo.or" || n == "xyo.band" ||
                n == "xyo.bor" || n == "xyo.bnot" || n == "xyo.select" ||
                n == "xyo.to_str" || n == "xyo.strlen" || n == "xyo.from_num" ||
                n == "xyo.boolval" || n == "xyo.cmp.f" ||
                n == "xyo.const" || n == "xyo.const.f64") {
                // オペランドに昇格変数があれば Value 形（bits）へ差し替える。
                bool touched = false;
                std::vector<Value> operands = op->operands;
                for (size_t i = 0; i < operands.size(); ++i) {
                    if (operands[i].op && getvarOf.count(operands[i].op)) {
                        operands[i] = bitsOf(operands[i], b, out);
                        touched = true;
                    } else if (curType(operands[i]) == Type::i32() ||
                               curType(operands[i]) == Type::i64()) {
                        operands[i] = bitsOf(operands[i], b, out);
                        touched = true;
                    }
                }
                if (touched) op->operands = std::move(operands);
                push(b, out, op);
                continue;
            }
            // 未対応 op（リスト操作など）でも、昇格変数を直接読んでいたら
            // 影の bits に差し替える。getvar は除去済みなので、そのまま
            // 残すと「定義前使用」で verifier に落ちる。
            {
                bool touched = false;
                std::vector<Value> operands = op->operands;
                for (size_t i = 0; i < operands.size(); ++i) {
                    if (operands[i].op && getvarOf.count(operands[i].op)) {
                        operands[i] = bitsOf(operands[i], b, out);
                        touched = true;
                    } else if (curType(operands[i]) == Type::i32() ||
                               curType(operands[i]) == Type::i64()) {
                        // 書き換えで整数化された SSA をそのまま渡すと
                        // 型が合わない（i32 と i64 の比較など）。box する。
                        operands[i] = bitsOf(operands[i], b, out);
                        touched = true;
                    }
                }
                if (touched) op->operands = std::move(operands);
            }
            push(b, out, op);
        }
        b.ops = std::move(out);
    }

    /// repeat until / while の昇格。cond 領域と body 領域の両方に
    /// iter_arg（bits, f64 の対）を足し、cond の terminator で forward、
    /// body の yield で戻す。0 回反復なら cond の phi が入口値のまま
    /// なので、脱出後の書き戻しはそのまま result を使ってよい。
    void runWhile() {
        Block* cond = loop->region(0) ? loop->region(0)->entry() : nullptr;
        Block* body = loop->region(1) ? loop->region(1)->entry() : nullptr;
        if (!cond || !body) return;
        if (!scanBlock(*cond, &scanTmp, 0)) {
            if (intDebug()) {
                std::string names;
                for (Op* op : cond->ops) names += op->name + " ";
                std::fprintf(stderr, "[mlir-int] while cond reject: %s\n",
                             names.c_str());
            }
            return;
        }
        if (!scanBlock(*body, &scanTmp, 0)) {
            if (intDebug()) {
                std::string names;
                for (Op* op : body->ops) names += op->name + " ";
                std::fprintf(stderr, "[mlir-int] while body reject: %s\n",
                             names.c_str());
            }
            return;
        }
        cands = std::move(scanTmp.cands);
        if (cands.empty()) return;
        // 昇格前の入れ子ループは spill/reload 対象として採用する（repeat
        // 経路と同じ）。忘れると isNestedOp が効かず、入れ子が書いた値を
        // ループ先頭の古い SSA のまま参照して壊れる（quicksort の
        // パーティションで実際にソート破壊を確認）。
        nestedOps_ = std::move(scanTmp.nestedOps);
        nestedWrites_ = std::move(scanTmp.nestedWrites);
        for (auto& [id, c] : cands) order.push_back(id);
        // while 系ループも warp 手続き内なら静的 warp（フロントが印を付ける）。
        // 印が無い/非 warp は従来どおり毎反復 spill する。
        warpLoop = loop->attrInt("warp") != 0;
        auto countWrittenInt = [&]() {
            size_t n = 0;
            for (const auto& [id, c] : cands)
                if (c.isInt && c.written) ++n;
            return n;
        };
        auto countEligibleWritten = [&]() {
            size_t n = 0;
            for (const auto& [id, c] : cands)
                if (c.written && m.intEligibleVars.count(id)) ++n;
            return n;
        };
        auto resetIsInt = [&]() {
            for (auto& [id, c] : cands) {
                c.isInt = false;
                c.intGuarded = false;
                c.intOuter = false;
            }
        };
        intLoop = analyzeIntLoop(nullptr, false, false, pairEnabled());
        pairKinds_ = intLoop && pairEnabled();
        // entry 非定数で落ちた場合は入口ガード版を試す。
        bool useGuard = false;
        const size_t directWritten = intLoop ? countWrittenInt() : 0;
        const bool directOk = intLoop;
        // 直接版が定数入口の一部だけを昇格して成功しても、非定数入口の
        // 整数変数（例: raycast の DDA カウンタ）が取り残されるなら、
        // 入口ガード／box 版の方が多くの書き込み変数を i32 化できる。
        // 昇格できる書き込み変数が strictly 増えるときだけ乗り換える。
        static const bool boxStrong = [] {
            const char* e = std::getenv("XYO_MLIR_BOXSTRONG");
            return e && e[0] == '1';
        }();
        const bool wantStronger =
            !directOk ||
            (guardEnabled() &&
             directWritten < countEligibleWritten() &&
             (boxStrong || directWritten == 0));
        if (wantStronger && guardEnabled() && nestedOps_.empty()) {
            const std::map<std::string, LoopCandidate> savedCands = cands;
            const bool savedPairKinds = pairKinds_;
            const bool savedGuardNonNeg = guardNonNeg_;
            size_t bestWritten = directWritten;
            bool haveBetterGuard = false;
            bool guardNegNonneg = false;
            std::map<std::string, LoopCandidate> bestGuardCands;
            // (a) 入口ガード版（非負なし／あり）
            scanIntConsts();
            std::map<std::string, std::pair<int64_t, int64_t>> guardMap;
            for (auto& [id, c] : cands) {
                if (!m.intEligibleVars.count(id)) continue;
                if (intConsts.count(id)) continue;
                guardMap[id] = {-kGuardBound, kGuardBound};
            }
            auto tryGuard = [&](bool nonneg) {
                if (guardMap.empty()) return;
                for (auto& [id, b] : guardMap) {
                    if (nonneg)
                        b = {0, kGuardBound};
                    else
                        b = {-kGuardBound, kGuardBound};
                }
                cands = savedCands;
                resetIsInt();
                guardNonNeg_ = nonneg;
                intLoop = analyzeIntLoop(&guardMap);
                guardEntries_ = nullptr;
                if (intLoop) {
                    const size_t w = countWrittenInt();
                    if (w > bestWritten) {
                        bestWritten = w;
                        haveBetterGuard = true;
                        guardNegNonneg = nonneg;
                        bestGuardCands = cands;
                    }
                }
            };
            tryGuard(false);
            tryGuard(true);
            guardNonNeg_ = savedGuardNonNeg;
            // (b) box while（途中脱出つき）。書き込み変数をより多く
            // i32 化できるなら優先する（実行時 inrange で float 継続）。
            bool chooseBox = false;
            if (boxEnabled() && loop->name == "xyo.while" &&
                !haveBetterGuard) {
                std::map<std::string, std::pair<int64_t, int64_t>> boxMap;
                for (auto& [id, c] : cands) {
                    if (!m.intEligibleVars.count(id)) continue;
                    boxMap[id] = {0, kGuardBound};
                }
                if (!boxMap.empty()) {
                    cands = savedCands;
                    resetIsInt();
                    if (analyzeIntLoop(&boxMap, /*clampToBox=*/true,
                                       /*relaxClean=*/true, pairEnabled())) {
                        const size_t w = countWrittenInt();
                        if (!directOk || w > directWritten) {
                            chooseBox = true;
                        }
                    }
                    guardEntries_ = nullptr;
                }
            }
            if (chooseBox) {
                pairKinds_ = pairEnabled();
                intLoop = true;
                planKinds(/*allowD=*/false);
                if (runBoxWhile()) return;
                // box を断念したら従来の選択へ戻す。
                chooseBox = false;
                cands = savedCands;
                resetIsInt();
                guardNonNeg_ = savedGuardNonNeg;
                haveBetterGuard = false;
                pairKinds_ = savedPairKinds;
                intLoop = false;
            }
            if (haveBetterGuard) {
                // 選択したガード版を再解析して証明集合を揃える。
                for (auto& [id, b] : guardMap) {
                    if (guardNegNonneg)
                        b = {0, kGuardBound};
                    else
                        b = {-kGuardBound, kGuardBound};
                }
                guardNonNeg_ = guardNegNonneg;
                cands = bestGuardCands;
                resetIsInt();
                intLoop = analyzeIntLoop(&guardMap);
                guardEntries_ = nullptr;
                pairKinds_ = false;
                useGuard = intLoop;
            } else {
                // 直接版へ戻す（証明集合を再構築）。
                cands = savedCands;
                resetIsInt();
                guardNonNeg_ = savedGuardNonNeg;
                pairKinds_ = savedPairKinds;
                intLoop = false;
                if (directOk) {
                    intLoop = analyzeIntLoop(nullptr, false, false,
                                             pairEnabled());
                    pairKinds_ = intLoop && pairEnabled();
                }
            }
        }
        allowWrittenDemote_ = intLoop && !useGuard;
        planKinds(/*allowD=*/true);
        needsRan_ = intLoop && !useGuard && loop->name == "xyo.while" &&
                    !rawInit_.empty();
        if (useGuard) {
            // ガード版は変数単位の int/float 運搬だけ使う（d-only は
            // 対象外）。失敗時は従来の float 昇格へ。
            needsRan_ = false;
            allowWrittenDemote_ = false;
            planKinds(/*allowD=*/false);
            if (runGuardedWhile()) return;
            intLoop = false;
            planKinds(/*allowD=*/true);
        }
        if (!nestedOps_.empty()) {
            // repeat 経路と同じく、入れ子 spill は bits が要るので
            // d-only 運搬をペア運搬へ降格する。
            for (const std::string& id : order)
                if (kindOf(id) == 'd') kinds_[id] = 'b';
        }
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            if (intLoop && c.isInt) {
                const bool kindP = kindOf(c.id) == 'p';
                if (kindP || rawInit_.count(c.id)) {
                    Value entryBits;
                    if (kindP && c.intOuter && outerVals_.count(id) &&
                        outerVals_.at(id).first) {
                        entryBits = outerVals_.at(id).first;
                    } else {
                        Op* g = m.create("xyo.getvar", {}, {Type::value()},
                                         {{"id", Attr::str(c.id)},
                                          {"name", Attr::str(c.name)}});
                        g->parent = &parent;
                        parent.ops.insert(parent.ops.begin() +
                                              static_cast<ptrdiff_t>(loopIndex),
                                          g);
                        ++loopIndex;
                        entryBits = g->result(0);
                    }
                    Value entryIv;
                    if (c.intOuter && outerVals_.count(id) &&
                        outerVals_.at(id).second) {
                        entryIv = outerVals_.at(id).second;
                    } else {
                        Op* k = m.create("xyo.const.i", {}, {Type::i32()},
                                         {{"v", Attr::integer(c.intEntry)}});
                        k->parent = &parent;
                        parent.ops.insert(parent.ops.begin() +
                                              static_cast<ptrdiff_t>(loopIndex),
                                          k);
                        ++loopIndex;
                        entryIv = k->result(0);
                    }
                    c.initBits = entryBits;
                    Value cb{};
                    if (kindP) {
                        loop->operands.push_back(entryBits);
                        loop->resultTypes.push_back(Type::value());
                        cb.block = cond;
                        cb.argIndex = static_cast<uint32_t>(cond->args.size());
                        cb.type = Type::value();
                        cond->args.push_back(cb);
                        Value bb{};
                        bb.block = body;
                        bb.argIndex = static_cast<uint32_t>(body->args.size());
                        bb.type = Type::value();
                        body->args.push_back(bb);
                    }
                    loop->operands.push_back(entryIv);
                    loop->resultTypes.push_back(Type::i32());
                    Value ci{};
                    ci.block = cond;
                    ci.argIndex = static_cast<uint32_t>(cond->args.size());
                    ci.type = Type::i32();
                    cond->args.push_back(ci);
                    Value bi{};
                    bi.block = body;
                    bi.argIndex = static_cast<uint32_t>(body->args.size());
                    bi.type = Type::i32();
                    body->args.push_back(bi);
                    if (kindP) c.bits = cb;
                    c.iv = ci;
                    continue;
                }
                Value entryIv;
                if (c.intOuter && outerVals_.count(id)) {
                    entryIv = outerVals_.at(id).second;
                } else {
                    Op* k = m.create("xyo.const.i", {}, {Type::i32()},
                                     {{"v", Attr::integer(c.intEntry)}});
                    k->parent = &parent;
                    parent.ops.insert(parent.ops.begin() +
                                          static_cast<ptrdiff_t>(loopIndex), k);
                    ++loopIndex;
                    entryIv = k->result(0);
                }
                Op* fx = m.create("xyo.from_int", {entryIv},
                                   {Type::value()});
                fx->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex), fx);
                ++loopIndex;
                c.initBits = fx->result(0);
                loop->operands.push_back(entryIv);
                loop->resultTypes.push_back(Type::i32());
                Value cb{};
                cb.block = cond;
                cb.argIndex = static_cast<uint32_t>(cond->args.size());
                cb.type = Type::i32();
                cond->args.push_back(cb);
                Value bb{};
                bb.block = body;
                bb.argIndex = static_cast<uint32_t>(body->args.size());
                bb.type = Type::i32();
                body->args.push_back(bb);
                c.iv = cb;
                continue;
            }
            Op* g = m.create("xyo.getvar", {}, {Type::value()},
                             {{"id", Attr::str(c.id)},
                              {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), g);
            ++loopIndex;
            Op* t = m.create("xyo.to_num", {g->result(0)}, {Type::f64()});
            t->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), t);
            ++loopIndex;
            c.initBits = g->result(0);
            if (kindOf(c.id) == 'd') {
                // f64 だけを iter_arg にする（ビットは必要時に box.f）。
                c.bits = {};
                c.d = t->result(0);
                loop->operands.push_back(t->result(0));
                loop->resultTypes.push_back(Type::f64());
                Value cd0{};
                cd0.block = cond;
                cd0.argIndex = static_cast<uint32_t>(cond->args.size());
                cd0.type = Type::f64();
                cond->args.push_back(cd0);
                Value bd0{};
                bd0.block = body;
                bd0.argIndex = static_cast<uint32_t>(body->args.size());
                bd0.type = Type::f64();
                body->args.push_back(bd0);
                c.d = cd0;
                continue;
            }
            loop->operands.push_back(g->result(0));
            loop->resultTypes.push_back(Type::value());
            loop->operands.push_back(t->result(0));
            loop->resultTypes.push_back(Type::f64());
            Value cb{};
            cb.block = cond;
            cb.argIndex = static_cast<uint32_t>(cond->args.size());
            cb.type = Type::value();
            cond->args.push_back(cb);
            Value cd = cb;
            cd.type = Type::f64();
            Value cdArg;
            cdArg.block = cond;
            cdArg.argIndex = static_cast<uint32_t>(cond->args.size());
            cdArg.type = Type::f64();
            cond->args.push_back(cdArg);
            Value bb{};
            bb.block = body;
            bb.argIndex = static_cast<uint32_t>(body->args.size());
            bb.type = Type::value();
            body->args.push_back(bb);
            Value bd{};
            bd.block = body;
            bd.argIndex = static_cast<uint32_t>(body->args.size());
            bd.type = Type::f64();
            body->args.push_back(bd);
            c.bits = cb;
            c.d = cdArg;
        }
        if (needsRan_) {
            Op* rk = m.create("xyo.const.i", {}, {Type::i32()},
                              {{"v", Attr::integer(0)}});
            rk->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), rk);
            ++loopIndex;
            loop->operands.push_back(rk->result(0));
            loop->resultTypes.push_back(Type::i32());
            Value rc{};
            rc.block = cond;
            rc.argIndex = static_cast<uint32_t>(cond->args.size());
            rc.type = Type::i32();
            cond->args.push_back(rc);
            ranCond_ = rc;
            Value rb{};
            rb.block = body;
            rb.argIndex = static_cast<uint32_t>(body->args.size());
            rb.type = Type::i32();
            body->args.push_back(rb);
            ranBody_ = rb;
        }
        // cond 領域 → body へ forward
        condTerm = true;
        rewriteBlock(*cond);
        condTerm = false;
        // body 領域: cond から forward された値を現在値にする
        size_t aoff = 0;
        for (size_t i = 0; i < order.size(); ++i) {
            LoopCandidate& c = cands[order[i]];
            if (kindOf(c.id) == 'i') {
                c.iv = body->args[aoff++];
                continue;
            }
            if (kindOf(c.id) == 'p') {
                c.bits = body->args[aoff++];
                c.iv = body->args[aoff++];
                continue;
            }
            if (kindOf(c.id) == 'd') {
                c.d = body->args[aoff++];
                c.bits = {};
                continue;
            }
            c.bits = body->args[aoff++];
            c.d = body->args[aoff++];
        }
        if (needsRan_) {
            ranBody_ = body->args[aoff++];
            Op* one = m.create("xyo.const.i", {}, {Type::i32()},
                               {{"v", Attr::integer(1)}});
            one->parent = body;
            body->ops.insert(body->ops.begin(), one);
            ranOne_ = one->result(0);
        }
        noteArgRanges();
        rewriteBlock(*body);
        // 脱出時の書き戻し（while の結果 = cond 側の phi）。
        // 整数ループは from_int で Value に戻す。
        {
            std::vector<Op*> wb;
            size_t ranResIdx = 0;
            if (needsRan_) {
                for (const std::string& id : order) {
                    const char k = kindOf(id);
                    ranResIdx += (k == 'p' || k == 'b') ? 2 : 1;
                }
            }
            size_t roff = 0;
            for (size_t i = 0; i < order.size(); ++i) {
                LoopCandidate& c = cands[order[i]];
                Value wv;
                if (intLoop && c.isInt) {
                    if (kindOf(c.id) == 'p') {
                        if (c.written) {
                            wv = loop->result(roff);
                            Op* st = m.create("xyo.setvar", {wv}, {},
                                              {{"id", Attr::str(c.id)},
                                               {"name", Attr::str(c.name)}});
                            st->parent = &parent;
                            wb.push_back(st);
                        }
                        roff += 2;
                        continue;
                    }
                    if (c.written) {
                        Op* fx = m.create("xyo.from_int", {loop->result(roff)},
                                           {Type::value()});
                        fx->parent = &parent;
                        wb.push_back(fx);
                        wv = fx->result(0);
                        if (needsRan_ && rawInit_.count(c.id)) {
                            // ran==0（0 反復）なら入口の生 bits を残す。
                            Op* rz = m.create("xyo.const.i", {}, {Type::i32()},
                                              {{"v", Attr::integer(0)}});
                            rz->parent = &parent;
                            wb.push_back(rz);
                            Op* nz = m.create(
                                "xyo.cmp.i",
                                {rz->result(0), loop->result(ranResIdx)},
                                {Type::boolean()},
                                {{"pred", Attr::integer(0)}});
                            nz->parent = &parent;
                            wb.push_back(nz);
                            Op* sel = m.create(
                                "xyo.select",
                                {nz->result(0), fx->result(0), c.initBits},
                                {Type::value()});
                            sel->parent = &parent;
                            wb.push_back(sel);
                            wv = sel->result(0);
                        }
                    }
                    ++roff;
                    if (!c.written) continue;
                    Op* st = m.create("xyo.setvar", {wv}, {},
                                      {{"id", Attr::str(c.id)},
                                       {"name", Attr::str(c.name)}});
                    st->parent = &parent;
                    wb.push_back(st);
                    continue;
                }
                if (kindOf(c.id) == 'd') {
                    if (c.written) {
                        Op* bx = m.create("xyo.box.f", {loop->result(roff)},
                                           {Type::value()});
                        bx->parent = &parent;
                        wb.push_back(bx);
                    }
                    ++roff;
                    if (!c.written) continue;
                    Op* st = m.create("xyo.setvar", {wb.back()->result(0)}, {},
                                      {{"id", Attr::str(c.id)},
                                       {"name", Attr::str(c.name)}});
                    st->parent = &parent;
                    wb.push_back(st);
                    continue;
                }
                if (!c.written) { roff += 2; continue; }
                wv = loop->result(roff);
                roff += 2;
                Op* st = m.create("xyo.setvar", {wv}, {},
                                  {{"id", Attr::str(c.id)},
                                   {"name", Attr::str(c.name)}});
                st->parent = &parent;
                wb.push_back(st);
            }
            for (size_t i = 0; i < wb.size(); ++i)
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex + 1 + i),
                                  wb[i]);
        }
        if (stats) {
            ++stats->promotedLoops;
            stats->promotedVars += order.size();
            if (intLoop) ++stats->intLoops;
        }
    }

    /// ガード版の配線（float 運搬）。init は親で作った getvar/to_num を
    /// 共有する（guard 検査と同一値）。
    void wireFloat(const std::map<std::string, Value>& gv,
                   const std::map<std::string, Value>& dv) {
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            c.initBits = gv.at(id);
            if (kindOf(id) == 'd') {
                // f64 だけを運ぶ。bits は必要時に box.f で作る。
                loop->operands.push_back(dv.at(id));
                loop->resultTypes.push_back(Type::f64());
                Value ad;
                ad.block = &body;
                ad.argIndex = static_cast<uint32_t>(body.args.size());
                ad.type = Type::f64();
                body.args.push_back(ad);
                c.bits = {};
                c.d = ad;
                continue;
            }
            loop->operands.push_back(gv.at(id));
            loop->resultTypes.push_back(Type::value());
            loop->operands.push_back(dv.at(id));
            loop->resultTypes.push_back(Type::f64());
            Value abits;
            abits.block = &body;
            abits.argIndex = static_cast<uint32_t>(body.args.size());
            abits.type = Type::value();
            body.args.push_back(abits);
            Value ad;
            ad.block = &body;
            ad.argIndex = static_cast<uint32_t>(body.args.size());
            ad.type = Type::f64();
            body.args.push_back(ad);
            c.bits = abits;
            c.d = ad;
        }
    }

    /// ガード版の配線（int 運搬）。int 変数は to_int(getvar) を iter_arg
    /// にする（ガード成功で正確）。非 int は float 運搬。
    void wireInt(const std::map<std::string, Value>& gv,
                 const std::map<std::string, Value>& dv,
                 const std::map<std::string, Value>& tv) {
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            if (c.isInt) {
                c.initBits = gv.at(id);
                loop->operands.push_back(tv.at(id));
                loop->resultTypes.push_back(Type::i32());
                Value ai;
                ai.block = &body;
                ai.argIndex = static_cast<uint32_t>(body.args.size());
                ai.type = Type::i32();
                body.args.push_back(ai);
                c.iv = ai;
                continue;
            }
            c.initBits = gv.at(id);
            if (kindOf(id) == 'd') {
                loop->operands.push_back(dv.at(id));
                loop->resultTypes.push_back(Type::f64());
                Value ad;
                ad.block = &body;
                ad.argIndex = static_cast<uint32_t>(body.args.size());
                ad.type = Type::f64();
                body.args.push_back(ad);
                c.bits = {};
                c.d = ad;
                continue;
            }
            loop->operands.push_back(gv.at(id));
            loop->resultTypes.push_back(Type::value());
            loop->operands.push_back(dv.at(id));
            loop->resultTypes.push_back(Type::f64());
            Value abits;
            abits.block = &body;
            abits.argIndex = static_cast<uint32_t>(body.args.size());
            abits.type = Type::value();
            body.args.push_back(abits);
            Value ad;
            ad.block = &body;
            ad.argIndex = static_cast<uint32_t>(body.args.size());
            ad.type = Type::f64();
            body.args.push_back(ad);
            c.bits = abits;
            c.d = ad;
        }
    }

    /// 入口ガード付きループ複製（repeat 専用）。前提: ガード範囲つき
    /// analyzeIntLoop が成功し、cands[].isInt、order、warpLoop が確定。
    /// 元ループは else 分岐へ移し、整数化した複製を then 分岐へ置く。
    /// ガード偽なら元ループが走るため意味論は不変。成功時は true。
    /// 失敗時（int 変数なし）は IR を変更せず false を返す。
    bool runGuarded() {
        bool hasInt = false;
        for (const std::string& id : order)
            if (cands[id].isInt) {
                hasInt = true;
                break;
            }
        if (!hasInt) return false;
        // (1) 親ブロックに guard + 両分岐の init を作る。
        std::map<std::string, Value> gv, dv, tv;
        std::vector<Value> oks;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            Op* g = make("xyo.getvar", {}, {Type::value()},
                         {{"id", Attr::str(c.id)},
                          {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              g);
            ++loopIndex;
            gv[id] = g->result(0);
            Op* d = make("xyo.to_num", {g->result(0)}, {Type::f64()});
            d->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              d);
            ++loopIndex;
            dv[id] = d->result(0);
            if (!c.isInt) continue;
            if (!c.intGuarded && !intConstNegZero.count(id) &&
                c.intEntry <= kGuardBound &&
                c.intEntry >= (guardNonNeg_ ? 0 : -kGuardBound)) {
                // 入口値が preheader の定数と証明済みで、int_exact_ok の
                // 受理域（±2^30、nonneg なら非負）に収まるので実行時の
                // 整数検査・変換は不要（定数 i32 をそのまま運搬）。
                Op* k = make("xyo.const.i", {}, {Type::i32()},
                             {{"v", Attr::integer(c.intEntry)}});
                k->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex),
                                  k);
                ++loopIndex;
                tv[id] = k->result(0);
                continue;
            }
            AttrMap ga;
            if (guardNonNeg_) ga["nonneg"] = Attr::integer(1);
            Op* ok = make("xyo.int_exact_ok", {g->result(0)},
                          {Type::boolean()}, std::move(ga));
            ok->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              ok);
            ++loopIndex;
            oks.push_back(ok->result(0));
            Op* t = make("xyo.to_int", {g->result(0)}, {Type::i32()});
            t->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              t);
            ++loopIndex;
            tv[id] = t->result(0);
        }
        // (2) guard 結合（2 項 and の連鎖）。
        Value guardVal;
        if (oks.empty()) {
            // 全 int 変数が定数入口なら検査は不要（常に真）。
            Op* cbool = make("xyo.const", {}, {Type::boolean()},
                             {{"bits", Attr::integer(1)}});
            cbool->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              cbool);
            ++loopIndex;
            guardVal = cbool->result(0);
        } else {
            guardVal = oks[0];
        }
        for (size_t i = 1; i < oks.size(); ++i) {
            Op* a = make("xyo.and", {guardVal, oks[i]}, {Type::boolean()});
            a->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              a);
            ++loopIndex;
            guardVal = a->result(0);
        }
        // (3) xyo.if の殻を作る。結果は (bits,f64)×変数で両分岐統一。
        // この経路の if は (bits,f64) ペアを前提に書き戻すので、f64 運搬の
        // 変数はここではペア運搬へ降格する（意味論は不変）。
        for (const std::string& id : order)
            if (kindOf(id) == 'd') kinds_[id] = 'b';
        std::vector<Type> ifResults;
        for (size_t i = 0; i < order.size(); ++i) {
            ifResults.push_back(Type::value());
            ifResults.push_back(Type::f64());
        }
        Op* ifOp = make("xyo.if", {guardVal}, std::move(ifResults));
        Region* rThen = ifOp->addRegion();
        Block* thenB = rThen->addBlock();
        Region* rElse = ifOp->addRegion();
        Block* elseB = rElse->addBlock();
        ifOp->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          ifOp);
        ++loopIndex;
        // (4) 配線前の素朴なループを複製（then 用）し、元を else へ移す。
        Cloner cl{m};
        Op* thenLoop = cl.cloneInto(loop, *thenB);
        Block* thenBody = thenLoop->region(0)->entry();
        auto it = std::find(parent.ops.begin(), parent.ops.end(), loop);
        if (it != parent.ops.end()) parent.ops.erase(it);
        loop->parent = elseB;
        elseB->ops.push_back(loop);
        // (5a) else（元ループ・float 運搬）を配線＋書き換え。
        // isInt は落とす（else は整数運搬しない。bitsOf が空の iv を
        // 使って from_int を作るのを防ぐ）。
        Promoter pe(m, *elseB, 0, loop, body, {}, {}, {}, stats);
        pe.cands = cands;
        for (auto& [id, c] : pe.cands) c.isInt = false;
        pe.order = order;
        pe.warpLoop = warpLoop;
        pe.planKinds(false);
        pe.wireFloat(gv, dv);
        pe.rewriteBlock(body);
        {
            std::vector<Value> outs;
            for (size_t i = 0; i < loop->resultTypes.size(); ++i)
                outs.push_back(loop->result(i));
            Op* y = pe.make("xyo.yield", std::move(outs), {});
            y->parent = elseB;
            elseB->ops.push_back(y);
        }
        // (5b) then（複製・int 運搬）を配線＋書き換え。証明セットは
        // 複製先へ付け替える（素朴名での再評価も健全だが、改名後の
        // ヒットにはポインタ対応が要る）。
        Promoter pt(m, *thenB, 0, thenLoop, *thenBody, {}, {}, {}, stats);
        pt.cands = cands;
        pt.order = order;
        pt.warpLoop = warpLoop;
        pt.intLoop = true;
        pt.planKinds(false);
        for (auto& [o, k] : modSubK) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pt.modSubK[f->second] = k;
        }
        for (auto& [o, r] : divRanges_) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pt.divRanges_[f->second] = r;
        }
        for (Op* o : intProvenOps) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pt.intProvenOps.insert(f->second);
        }
        pt.wireInt(gv, dv, tv);
        pt.rewriteBlock(*thenBody);
        {
            // then の結果を (bits,f64) に揃える（ガード成功で正確）。
            // ループ結果（thenB 内で定義）を使う。body 引数は別
            // リージョンのため参照できない。
            std::vector<Value> outs;
            size_t roff = 0;
            for (const std::string& id : order) {
                LoopCandidate& c = pt.cands[id];
                if (c.isInt) {
                    Op* fx = pt.make("xyo.from_int", {thenLoop->result(roff)},
                                     {Type::value()});
                    fx->parent = thenB;
                    thenB->ops.push_back(fx);
                    Op* dn = pt.make("xyo.to_num", {fx->result(0)},
                                     {Type::f64()});
                    dn->parent = thenB;
                    thenB->ops.push_back(dn);
                    outs.push_back(fx->result(0));
                    outs.push_back(dn->result(0));
                    ++roff;
                } else {
                    outs.push_back(thenLoop->result(roff));
                    outs.push_back(thenLoop->result(roff + 1));
                    roff += 2;
                }
            }
            Op* y = pt.make("xyo.yield", std::move(outs), {});
            y->parent = thenB;
            thenB->ops.push_back(y);
        }
        // (6) 脱出後の書き戻し（従来の repeat commit と同じ）。
        // initBits はループ前の実メモリ値（select の 0 回反復側）。
        for (const std::string& id : order) cands[id].initBits = gv.at(id);
        commitRepeat(ifOp);
        if (stats) {
            ++stats->promotedLoops;
            stats->promotedVars += order.size();
            ++stats->guardedLoops;
            ++stats->intLoops;
        }
        return true;
    }

    void run() {
        if (loop->name == "xyo.while") {
            runWhile();
            return;
        }
        Scan scan;
        if (!scanBlock(body, &scan, 0)) {
            if (intDebug()) {
                std::string names;
                for (Op* op : body.ops) names += op->name + " ";
                std::fprintf(stderr, "[mlir-int] scan reject %s: %s\n",
                             loop->name.c_str(), names.c_str());
            }
            return;
        }
        cands = std::move(scan.cands);
        if (cands.empty()) return;
        nestedOps_ = std::move(scan.nestedOps);
        nestedWrites_ = std::move(scan.nestedWrites);
        warpLoop = loop->attrInt("warp") != 0;
        // 非 warp ループは毎反復で他スクリプトへ譲るため、昇格しても
        // 毎回 real メモリへ spill/reload が必要になり得る。A/B 用の
        // 非常口（既定は従来どおり昇格する）。
        static const bool noNonWarp = [] {
            const char* e = std::getenv("XYO_MLIR_PROMOTE_WARP_ONLY");
            return e && e[0] == '1';
        }();
        if (noNonWarp && !warpLoop) return;
        const Value countOperand =
            loop->operands.empty() ? Value{} : loop->operands[0];
        for (auto& [id, c] : cands) order.push_back(id);
        // 整数プロモーションの可否判定（all-or-nothing）。
        intLoop = analyzeIntLoop(nullptr, false, false, pairEnabled());
        pairKinds_ = intLoop && pairEnabled();
        // entry 非定数で落ちた場合は入口ガード版を試す（変数単位
        // 整数化＋入口検査）。成功すれば複製ループを出す。
        bool useGuard = false;
        bool useBoxRepeat = false;
        // 入れ子ループ入りのループは複製版（guard/box）を作らない。
        // 複製は入れ子ループも複製するため、spill/reload の対象 op を
        // ポインタで追えなくなる。
        const bool nested = !nestedOps_.empty();
        const bool hasNestedLoop = nested;
        if (!intLoop && guardEnabled() && !nested) {
            scanIntConsts();
            std::map<std::string, std::pair<int64_t, int64_t>> guardMap;
            for (auto& [id, c] : cands) {
                if (!m.intEligibleVars.count(id)) continue;
                if (intConsts.count(id)) continue;
                guardMap[id] = {-kGuardBound, kGuardBound};
            }
            if (!guardMap.empty()) {
                intLoop = analyzeIntLoop(&guardMap);
                guardEntries_ = nullptr;
                useGuard = intLoop;
            }
            // 下側発散で落ちるループ向けに非負ボックス [0, 2^20] で
            // 再試行する（カウンタ・添字・蓄積の典型形）。
            if (!intLoop && !guardMap.empty()) {
                for (auto& [id, box] : guardMap) box = {0, kGuardBound};
                intLoop = analyzeIntLoop(&guardMap);
                guardEntries_ = nullptr;
                guardNonNeg_ = intLoop;
                useGuard = intLoop;
            }
            // repeat 版ボックス（途中脱出つき整数化）。プロジェクト全体の
            // 非整数書き込みで落ちる repeat（添字・カウンタの典型形）を、
            // ループ内書き込みだけが整数式であること＋入口ガード＋
            // 反復内 inrange＋float 継続で救う。動的 trip は上限を
            // 仮定して解析し、実行時ガードで保証する。
            // 定数 entry の変数も対象にする（guardMap は非定数のみで
            // 空になり得るが、count 不一致の定数 entry 変数こそ
            // relaxClean で救うべき）。clampToBox が guardEntries_ を
            // ボックスとして使うため、定数 entry でもボックス全体を
            // 入れる（正確な定数は intConsts 側に残るが、guardEntries_
            // が優先されて intGuarded になる。範囲はボックスに収まる
            // ので健全。ガードが実行時に検証する）。
            if (!intLoop && boxEnabled() && !hasNestedLoop &&
                loop->name == "xyo.repeat") {
                std::map<std::string, std::pair<int64_t, int64_t>> boxMap;
                for (auto& [id, c] : cands) {
                    if (!m.intEligibleVars.count(id)) continue;
                    boxMap[id] = {0, kGuardBound};
                }
                // 動的 trip は上限つきで解析（実行時ガードが保証する）。
                // 定数 trip はそのまま（tripBound が解決する）。
                bool dynTrip = tripBound() < 0;
                if (dynTrip) forcedTrips_ = kGuardBound;
                if (intDebug()) {
                    std::string bk;
                    for (auto& [id, v] : boxMap) {
                        if (!bk.empty()) bk += ",";
                        bk += id;
                    }
                    std::fprintf(stderr,
                                 "[mlir-int] box-repeat try boxMap=%zu dynTrip=%d ids=%s\n",
                                 boxMap.size(), (int)dynTrip, bk.c_str());
                }
                if (!boxMap.empty() &&
                    analyzeIntLoop(&boxMap, /*clampToBox=*/true,
                                   /*relaxClean=*/true)) {
                    guardEntries_ = nullptr;
                    forcedTrips_ = -1;
                    guardNonNeg_ = true;
                    useBoxRepeat = true;
                    intLoop = true;
                    intTrace("box-repeat analyze ok (%s)", std::string());
                } else {
                    guardEntries_ = nullptr;
                    forcedTrips_ = -1;
                }
            }
        }
        allowWrittenDemote_ = intLoop && !useGuard && !useBoxRepeat;
        planKinds(/*allowD=*/true);
        if (!nestedOps_.empty()) {
            // 入れ子ループの spill は bits を使う。d-only 運搬（bits を
            // 持たない）では渡せないので、該当変数だけペア運搬へ降格する
            // （昇格自体は維持する）。
            for (const std::string& id : order)
                if (kindOf(id) == 'd') kinds_[id] = 'b';
        }
        if (useGuard) {
            if (runGuarded()) return;
            // ガード版を断念 → 従来の float 昇格へ。
            intLoop = false;
        }
        if (useBoxRepeat) {
            if (runBoxRepeat()) return;
            // ボックス版を断念 → 従来の float 昇格へ。
            intLoop = false;
        }
        // 1) ループ入口で実メモリから (bits, f64) を取り出して iter_arg に。
        // 整数ループは entry 定数だけを i64 で渡す。
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            if (intLoop && c.isInt) {
                const bool kindP = kindOf(c.id) == 'p';
                if (kindP || rawInit_.count(c.id)) {
                    Value entryBits;
                    if (c.intOuter && outerVals_.count(id) &&
                        outerVals_.at(id).first) {
                        entryBits = outerVals_.at(id).first;
                    } else {
                        // 実メモリの現在値（文字列のままかもしれない）を
                        // ビット影の初期値にする。値は intEntry と等しい。
                        Op* g = m.create("xyo.getvar", {}, {Type::value()},
                                         {{"id", Attr::str(c.id)},
                                          {"name", Attr::str(c.name)}});
                        g->parent = &parent;
                        parent.ops.insert(parent.ops.begin() +
                                              static_cast<ptrdiff_t>(loopIndex),
                                          g);
                        ++loopIndex;
                        entryBits = g->result(0);
                    }
                    Value entryIv;
                    if (c.intOuter && outerVals_.count(id) &&
                        outerVals_.at(id).second) {
                        entryIv = outerVals_.at(id).second;
                    } else {
                        Op* k = m.create("xyo.const.i", {}, {Type::i32()},
                                         {{"v", Attr::integer(c.intEntry)}});
                        k->parent = &parent;
                        parent.ops.insert(parent.ops.begin() +
                                              static_cast<ptrdiff_t>(loopIndex),
                                          k);
                        ++loopIndex;
                        entryIv = k->result(0);
                    }
                    c.initBits = entryBits;
                    if (kindP) {
                        loop->operands.push_back(entryBits);
                        loop->resultTypes.push_back(Type::value());
                    }
                    loop->operands.push_back(entryIv);
                    loop->resultTypes.push_back(Type::i32());
                    if (kindP) {
                        Value ab;
                        ab.block = &body;
                        ab.argIndex = static_cast<uint32_t>(body.args.size());
                        ab.type = Type::value();
                        body.args.push_back(ab);
                        c.bits = ab;
                    }
                    Value ai;
                    ai.block = &body;
                    ai.argIndex = static_cast<uint32_t>(body.args.size());
                    ai.type = Type::i32();
                    body.args.push_back(ai);
                    c.iv = ai;
                    continue;
                }
                Value entryIv;
                if (c.intOuter && outerVals_.count(id)) {
                    entryIv = outerVals_.at(id).second;
                } else {
                    Op* k = m.create("xyo.const.i", {}, {Type::i32()},
                                     {{"v", Attr::integer(c.intEntry)}});
                    k->parent = &parent;
                    parent.ops.insert(parent.ops.begin() +
                                          static_cast<ptrdiff_t>(loopIndex), k);
                    ++loopIndex;
                    entryIv = k->result(0);
                }
                Op* fx = m.create("xyo.from_int", {entryIv},
                                   {Type::value()});
                fx->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex), fx);
                ++loopIndex;
                c.initBits = fx->result(0);
                loop->operands.push_back(entryIv);
                loop->resultTypes.push_back(Type::i32());
                Value ai;
                ai.block = &body;
                ai.argIndex = static_cast<uint32_t>(body.args.size());
                ai.type = Type::i32();
                body.args.push_back(ai);
                c.iv = ai;
                continue;
            }
            // ループ直前の同一ブロックに `set v to <数値定数>` があれば、
            // その定数を初期値にする（メモリ経由の読みをやめ、LLVM が
            // ループを折り畳めるようにする）。
            Op* g = m.create("xyo.getvar", {}, {Type::value()},
                             {{"id", Attr::str(c.id)},
                              {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), g);
            ++loopIndex;
            Op* t = m.create("xyo.to_num", {g->result(0)}, {Type::f64()});
            t->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), t);
            ++loopIndex;
            c.initBits = g->result(0);
            if (kindOf(id) == 'd') {
                loop->operands.push_back(t->result(0));
                loop->resultTypes.push_back(Type::f64());
                Value ad0;
                ad0.block = &body;
                ad0.argIndex = static_cast<uint32_t>(body.args.size());
                ad0.type = Type::f64();
                body.args.push_back(ad0);
                c.bits = {};
                c.d = ad0;
                continue;
            }
            c.bits = g->result(0);
            c.d = t->result(0);
            loop->operands.push_back(g->result(0));
            loop->resultTypes.push_back(Type::value());
            loop->operands.push_back(t->result(0));
            loop->resultTypes.push_back(Type::f64());
            Value abits;
            abits.block = &body;
            abits.argIndex = static_cast<uint32_t>(body.args.size());
            abits.type = Type::value();
            body.args.push_back(abits);
            Value ad;
            ad.block = &body;
            ad.argIndex = static_cast<uint32_t>(body.args.size());
            ad.type = Type::f64();
            body.args.push_back(ad);
            // body 側の block arg を現在値にする。
            c.bits = abits;
            c.d = ad;
        }
        // 2) 本体を書き換える。
        noteArgRanges();
        rewriteBlock(body);
        commitRepeat(loop);
        if (stats) {
            ++stats->promotedLoops;
            stats->promotedVars += order.size();
            if (intLoop) ++stats->intLoops;
        }
    }

    /// ガード版 while の配線（float 運搬）。cond と body の両方に
    /// (bits,f64) の iter_arg を足す。
    void wireFloatWhile(const std::map<std::string, Value>& gv,
                        const std::map<std::string, Value>& dv) {
        Block* cond = loop->region(0) ? loop->region(0)->entry() : nullptr;
        if (!cond) return;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            c.initBits = gv.at(id);
            loop->operands.push_back(gv.at(id));
            loop->resultTypes.push_back(Type::value());
            loop->operands.push_back(dv.at(id));
            loop->resultTypes.push_back(Type::f64());
            Value cb;
            cb.block = cond;
            cb.argIndex = static_cast<uint32_t>(cond->args.size());
            cb.type = Type::value();
            cond->args.push_back(cb);
            Value cdArg;
            cdArg.block = cond;
            cdArg.argIndex = static_cast<uint32_t>(cond->args.size());
            cdArg.type = Type::f64();
            cond->args.push_back(cdArg);
            Value bb;
            bb.block = &body;
            bb.argIndex = static_cast<uint32_t>(body.args.size());
            bb.type = Type::value();
            body.args.push_back(bb);
            Value bd;
            bd.block = &body;
            bd.argIndex = static_cast<uint32_t>(body.args.size());
            bd.type = Type::f64();
            body.args.push_back(bd);
            c.bits = cb;
            c.d = cdArg;
        }
    }

    /// ガード版 while の配線（int 運搬）。
    void wireIntWhile(const std::map<std::string, Value>& gv,
                      const std::map<std::string, Value>& dv,
                      const std::map<std::string, Value>& tv) {
        Block* cond = loop->region(0) ? loop->region(0)->entry() : nullptr;
        if (!cond) return;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            c.initBits = gv.at(id);
            if (c.isInt) {
                if (kindOf(id) == 'p') {
                    loop->operands.push_back(gv.at(id));
                    loop->resultTypes.push_back(Type::value());
                    loop->operands.push_back(tv.at(id));
                    loop->resultTypes.push_back(Type::i32());
                    Value cb;
                    cb.block = cond;
                    cb.argIndex = static_cast<uint32_t>(cond->args.size());
                    cb.type = Type::value();
                    cond->args.push_back(cb);
                    Value ci;
                    ci.block = cond;
                    ci.argIndex = static_cast<uint32_t>(cond->args.size());
                    ci.type = Type::i32();
                    cond->args.push_back(ci);
                    Value bb;
                    bb.block = &body;
                    bb.argIndex = static_cast<uint32_t>(body.args.size());
                    bb.type = Type::value();
                    body.args.push_back(bb);
                    Value bi;
                    bi.block = &body;
                    bi.argIndex = static_cast<uint32_t>(body.args.size());
                    bi.type = Type::i32();
                    body.args.push_back(bi);
                    c.bits = cb;
                    c.iv = ci;
                    continue;
                }
                loop->operands.push_back(tv.at(id));
                loop->resultTypes.push_back(Type::i32());
                Value ci;
                ci.block = cond;
                ci.argIndex = static_cast<uint32_t>(cond->args.size());
                ci.type = Type::i32();
                cond->args.push_back(ci);
                Value bi;
                bi.block = &body;
                bi.argIndex = static_cast<uint32_t>(body.args.size());
                bi.type = Type::i32();
                body.args.push_back(bi);
                c.iv = ci;
                continue;
            }
            loop->operands.push_back(gv.at(id));
            loop->resultTypes.push_back(Type::value());
            loop->operands.push_back(dv.at(id));
            loop->resultTypes.push_back(Type::f64());
            Value cb;
            cb.block = cond;
            cb.argIndex = static_cast<uint32_t>(cond->args.size());
            cb.type = Type::value();
            cond->args.push_back(cb);
            Value cdArg;
            cdArg.block = cond;
            cdArg.argIndex = static_cast<uint32_t>(cond->args.size());
            cdArg.type = Type::f64();
            cond->args.push_back(cdArg);
            Value bb;
            bb.block = &body;
            bb.argIndex = static_cast<uint32_t>(body.args.size());
            bb.type = Type::value();
            body.args.push_back(bb);
            Value bd;
            bd.block = &body;
            bd.argIndex = static_cast<uint32_t>(body.args.size());
            bd.type = Type::f64();
            body.args.push_back(bd);
            c.bits = cb;
            c.d = cdArg;
        }
    }

    /// cond 書き換え後、body の影を body 引数に戻す（cond 領域の値は
    /// body から見えないため。runWhile と同じ）。
    void resetBodyShadows() {
        size_t aoff = 0;
        for (size_t i = 0; i < order.size(); ++i) {
            LoopCandidate& c = cands[order[i]];
            if (kindOf(c.id) == 'i') {
                c.iv = body.args[aoff++];
                continue;
            }
            if (kindOf(c.id) == 'p') {
                c.bits = body.args[aoff];
                c.iv = body.args[aoff + 1];
                aoff += 2;
                continue;
            }
            if (kindOf(c.id) == 'd') {
                c.d = body.args[aoff++];
                c.bits = {};
                continue;
            }
            c.bits = body.args[aoff];
            c.d = body.args[aoff + 1];
            aoff += 2;
        }
    }

    /// 入口ガード付きループ複製（while/repeat_until 専用）。
    bool runGuardedWhile() {
        bool hasInt = false;
        for (const std::string& id : order)
            if (cands[id].isInt) {
                hasInt = true;
                break;
            }
        if (!hasInt) return false;
        Block* origCond =
            loop->region(0) ? loop->region(0)->entry() : nullptr;
        if (!origCond) return false;
        // (1) 親ブロックに guard + 両分岐の init を作る。
        std::map<std::string, Value> gv, dv, tv;
        std::vector<Value> oks;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            Op* g = make("xyo.getvar", {}, {Type::value()},
                         {{"id", Attr::str(c.id)},
                          {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              g);
            ++loopIndex;
            gv[id] = g->result(0);
            Op* d = make("xyo.to_num", {g->result(0)}, {Type::f64()});
            d->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              d);
            ++loopIndex;
            dv[id] = d->result(0);
            if (!c.isInt) continue;
            if (!c.intGuarded && !intConstNegZero.count(id) &&
                c.intEntry <= kGuardBound &&
                c.intEntry >= (guardNonNeg_ ? 0 : -kGuardBound)) {
                // 入口値が preheader の定数と証明済みで、int_exact_ok の
                // 受理域（±2^30、nonneg なら非負）に収まるので実行時の
                // 整数検査・変換は不要（定数 i32 をそのまま運搬）。
                Op* k = make("xyo.const.i", {}, {Type::i32()},
                             {{"v", Attr::integer(c.intEntry)}});
                k->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex),
                                  k);
                ++loopIndex;
                tv[id] = k->result(0);
                continue;
            }
            AttrMap ga;
            if (guardNonNeg_) ga["nonneg"] = Attr::integer(1);
            Op* ok = make("xyo.int_exact_ok", {g->result(0)},
                          {Type::boolean()}, std::move(ga));
            ok->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              ok);
            ++loopIndex;
            oks.push_back(ok->result(0));
            Op* t = make("xyo.to_int", {g->result(0)}, {Type::i32()});
            t->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              t);
            ++loopIndex;
            tv[id] = t->result(0);
        }
        // (2) guard 結合。
        Value guardVal;
        if (oks.empty()) {
            // 全 int 変数が定数入口なら検査は不要（常に真）。
            Op* cbool = make("xyo.const", {}, {Type::boolean()},
                             {{"bits", Attr::integer(1)}});
            cbool->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              cbool);
            ++loopIndex;
            guardVal = cbool->result(0);
        } else {
            guardVal = oks[0];
        }
        for (size_t i = 1; i < oks.size(); ++i) {
            Op* a = make("xyo.and", {guardVal, oks[i]}, {Type::boolean()});
            a->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              a);
            ++loopIndex;
            guardVal = a->result(0);
        }
        // (3) xyo.if の殻を作る。結果は (bits,f64)×変数。
        std::vector<Type> ifResults;
        for (size_t i = 0; i < order.size(); ++i) {
            ifResults.push_back(Type::value());
            ifResults.push_back(Type::f64());
        }
        Op* ifOp = make("xyo.if", {guardVal}, std::move(ifResults));
        Region* rThen = ifOp->addRegion();
        Block* thenB = rThen->addBlock();
        Region* rElse = ifOp->addRegion();
        Block* elseB = rElse->addBlock();
        ifOp->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          ifOp);
        ++loopIndex;
        // (4) 配線前の素朴なループを複製（then 用）し、元を else へ移す。
        Cloner cl{m};
        Op* thenLoop = cl.cloneInto(loop, *thenB);
        Block* thenBody = thenLoop->region(1)->entry();
        Block* thenCond = thenLoop->region(0)->entry();
        auto it = std::find(parent.ops.begin(), parent.ops.end(), loop);
        if (it != parent.ops.end()) parent.ops.erase(it);
        loop->parent = elseB;
        elseB->ops.push_back(loop);
        // (5a) else（元ループ・float 運搬）。
        Promoter pe(m, *elseB, 0, loop, body, {}, {}, {}, stats);
        pe.cands = cands;
        for (auto& [id, c] : pe.cands) c.isInt = false;
        pe.order = order;
        pe.warpLoop = warpLoop;
        pe.planKinds(false);
        pe.wireFloatWhile(gv, dv);
        {
            Block* elseCond =
                loop->region(0) ? loop->region(0)->entry() : nullptr;
            pe.condTerm = true;
            pe.rewriteBlock(*elseCond);
            pe.condTerm = false;
            pe.resetBodyShadows();
            pe.rewriteBlock(body);
        }
        {
            std::vector<Value> outs;
            for (size_t i = 0; i < loop->resultTypes.size(); ++i)
                outs.push_back(loop->result(i));
            Op* y = pe.make("xyo.yield", std::move(outs), {});
            y->parent = elseB;
            elseB->ops.push_back(y);
        }
        // (5b) then（複製・int 運搬）。
        Promoter pt(m, *thenB, 0, thenLoop, *thenBody, {}, {}, {}, stats);
        pt.cands = cands;
        pt.order = order;
        pt.warpLoop = warpLoop;
        pt.intLoop = true;
        pt.planKinds(false);
        for (auto& [o, k] : modSubK) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pt.modSubK[f->second] = k;
        }
        for (auto& [o, r] : divRanges_) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pt.divRanges_[f->second] = r;
        }
        for (Op* o : intProvenOps) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pt.intProvenOps.insert(f->second);
        }
        pt.wireIntWhile(gv, dv, tv);
        {
            pt.condTerm = true;
            pt.rewriteBlock(*thenCond);
            pt.condTerm = false;
            pt.resetBodyShadows();
            pt.rewriteBlock(*thenBody);
        }
        {
            std::vector<Value> outs;
            size_t roff = 0;
            for (const std::string& id : order) {
                LoopCandidate& c = pt.cands[id];
                if (c.isInt) {
                    Op* fx = pt.make("xyo.from_int", {thenLoop->result(roff)},
                                     {Type::value()});
                    fx->parent = thenB;
                    thenB->ops.push_back(fx);
                    Op* dn = pt.make("xyo.to_num", {fx->result(0)},
                                     {Type::f64()});
                    dn->parent = thenB;
                    thenB->ops.push_back(dn);
                    outs.push_back(fx->result(0));
                    outs.push_back(dn->result(0));
                    ++roff;
                } else {
                    outs.push_back(thenLoop->result(roff));
                    outs.push_back(thenLoop->result(roff + 1));
                    roff += 2;
                }
            }
            Op* y = pt.make("xyo.yield", std::move(outs), {});
            y->parent = thenB;
            thenB->ops.push_back(y);
        }
        // (6) 脱出後の書き戻し（runWhile と同じく select なし）。
        size_t wpos = loopIndex;
        for (size_t i = 0; i < order.size(); ++i) {
            LoopCandidate& c = cands[order[i]];
            if (!c.written) continue;
            Op* st = make("xyo.setvar", {ifOp->result(2 * i)}, {},
                          {{"id", Attr::str(c.id)},
                           {"name", Attr::str(c.name)}});
            st->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(wpos),
                              st);
            ++wpos;
        }
        loopIndex = wpos;
        if (stats) {
            ++stats->promotedLoops;
            stats->promotedVars += order.size();
            ++stats->guardedLoops;
            ++stats->intLoops;
        }
        return true;
    }

    /// while 系の「範囲強制つき整数ループ＋後続 float ループ」（途中脱出）。
    /// 前提: ボックス [0,2^20] で analyzeIntLoop が成功し cands[].isInt と
    /// order が確定している。cond に inrange を足すので、値がボックスを
    /// 出た時点で int ループは抜け、直後の float ループが引き継ぐ
    /// （cond が偽なら float ループは 0 回反復なので二重実行にならない）。
    /// 入口の値が正確な整数でない場合は if の else（空）で int ループを
    /// 飛ばし、変数を汚さない。
    bool runBoxWhile() {
        bool hasInt = false;
        for (const std::string& id : order)
            if (cands[id].isInt) { hasInt = true; break; }
        Block* origCond = loop->region(0) ? loop->region(0)->entry() : nullptr;
        if (!hasInt || !origCond) return false;
        // (1) 入口値 + ガード。
        std::map<std::string, Value> gv, dv, tv;
        std::vector<Value> oks;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            Op* g = make("xyo.getvar", {}, {Type::value()},
                         {{"id", Attr::str(c.id)}, {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), g);
            ++loopIndex;
            gv[id] = g->result(0);
            Op* d = make("xyo.to_num", {g->result(0)}, {Type::f64()});
            d->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), d);
            ++loopIndex;
            dv[id] = d->result(0);
            if (!c.isInt) continue;
            if (!c.intGuarded && !intConstNegZero.count(id) &&
                c.intEntry >= 0 && c.intEntry <= kGuardBound) {
                Op* k = make("xyo.const.i", {}, {Type::i32()},
                             {{"v", Attr::integer(c.intEntry)}});
                k->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex), k);
                ++loopIndex;
                tv[id] = k->result(0);
                continue;
            }
            // preheader が整数範囲を静的に証明した変数は入口の
            // int_exact_ok を省ける（証明が実行時値の整数性を含む）。
            if (!intEntryRanges.count(id)) {
                const bool nonneg = boxGuardRange(id).first >= 0;
                Op* ok = make("xyo.int_exact_ok", {g->result(0)},
                              {Type::boolean()},
                              {{"nonneg", Attr::integer(nonneg ? 1 : 0)}});
                ok->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex), ok);
                ++loopIndex;
                oks.push_back(ok->result(0));
            }
            Op* t = make("xyo.to_int", {g->result(0)}, {Type::i32()});
            t->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), t);
            ++loopIndex;
            tv[id] = t->result(0);
        }
        Value guardVal;
        if (oks.empty()) {
            // 全 int 変数が定数入口なら検査は不要（常に真）。
            Op* cbool = make("xyo.const", {}, {Type::boolean()},
                             {{"bits", Attr::integer(1)}});
            cbool->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              cbool);
            ++loopIndex;
            guardVal = cbool->result(0);
        } else {
            guardVal = oks[0];
        }
        for (size_t i = 1; i < oks.size(); ++i) {
            Op* a = make("xyo.and", {guardVal, oks[i]}, {Type::boolean()});
            a->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), a);
            ++loopIndex;
            guardVal = a->result(0);
        }
        // (2) if(guard) { intループ; 書き戻し } else { }。
        Op* ifOp = make("xyo.if", {guardVal}, {});
        Region* rThen = ifOp->addRegion();
        Block* thenB = rThen->addBlock();
        Region* rElse = ifOp->addRegion();
        Block* elseB = rElse->addBlock();
        ifOp->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex), ifOp);
        ++loopIndex;
        Cloner cl{m};
        Op* intLoop = cl.cloneInto(loop, *thenB);
        Block* intCond = intLoop->region(0)->entry();
        Block* intBody = intLoop->region(1)->entry();
        auto it = std::find(parent.ops.begin(), parent.ops.end(), loop);
        if (it != parent.ops.end()) parent.ops.erase(it);
        Promoter pi(m, *thenB, 0, intLoop, *intBody, {}, {}, {}, stats);
        pi.cands = cands;
        pi.order = order;
        pi.warpLoop = warpLoop;
        pi.intLoop = true;
        pi.boxLoop_ = true;
        pi.pairKinds_ = pairKinds_;
        // while の複製パスは (bits,f64) ペア前提の writeback なので
        // f64 運搬は使わない（kinds は pt/pe が決める）。
        pi.planKinds(false);
        for (auto& [o, k] : modSubK) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pi.modSubK[f->second] = k;
        }
        for (auto& [o, r] : divRanges_) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pi.divRanges_[f->second] = r;
        }
        for (Op* o : intProvenOps) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pi.intProvenOps.insert(f->second);
        }
        pi.wireIntWhile(gv, dv, tv);
        pi.condTerm = true;
        pi.rewriteBlock(*intCond);
        pi.condTerm = false;
        // cond に inrange を足す（int 変数だけ。ボックスは [0,2^20]）。
        {
            Op* term = intCond->lastOp();
            if (!term || term->name != "xyo.condition" ||
                term->operands.empty()) {
                return false;
            }
            Value cond = term->operands[0];
            std::vector<Op*> chk;
            auto addCheck = [&](Value iv, int64_t lo, int64_t hi) {
                // 範囲 [lo,hi] を満たさなければ int ループを抜ける。
                if (lo >= 0) {
                    Op* hic = pi.make("xyo.const.i", {}, {Type::i32()},
                                      {{"v", Attr::integer(hi)}});
                    hic->parent = intCond;
                    chk.push_back(hic);
                    Op* le = pi.make("xyo.cmp.i", {iv, hic->result(0)},
                                     {Type::boolean()},
                                     {{"pred", Attr::integer(6)}});
                    le->parent = intCond;
                    chk.push_back(le);
                    Op* nc = pi.make("xyo.and", {cond, le->result(0)},
                                     {Type::boolean()});
                    nc->parent = intCond;
                    chk.push_back(nc);
                    cond = nc->result(0);
                    return;
                }
                Op* loc = pi.make("xyo.const.i", {}, {Type::i32()},
                                  {{"v", Attr::integer(lo)}});
                loc->parent = intCond;
                chk.push_back(loc);
                Op* ge = pi.make("xyo.cmp.i", {iv, loc->result(0)},
                                 {Type::boolean()},
                                 {{"pred", Attr::integer(3)}});
                ge->parent = intCond;
                chk.push_back(ge);
                Op* nc = pi.make("xyo.and", {cond, ge->result(0)},
                                 {Type::boolean()});
                nc->parent = intCond;
                chk.push_back(nc);
                cond = nc->result(0);
                Op* hic = pi.make("xyo.const.i", {}, {Type::i32()},
                                  {{"v", Attr::integer(hi)}});
                hic->parent = intCond;
                chk.push_back(hic);
                Op* le = pi.make("xyo.cmp.i", {iv, hic->result(0)},
                                 {Type::boolean()},
                                 {{"pred", Attr::integer(2)}});
                le->parent = intCond;
                chk.push_back(le);
                Op* nc2 = pi.make("xyo.and", {cond, le->result(0)},
                                  {Type::boolean()});
                nc2->parent = intCond;
                chk.push_back(nc2);
                cond = nc2->result(0);
            };
            for (const std::string& id : order) {
                if (!pi.cands[id].isInt || !pi.cands[id].written) continue;
                if (boxStable_.count(id)) continue;
                Value iv = pi.cands[id].iv;
                auto rg = boxGuardRange(id);
                addCheck(iv, rg.first, rg.second);
            }
            // cond を差し替える前に、term より前に chk を挿す。
            auto pos = std::find(intCond->ops.begin(), intCond->ops.end(), term);
            intCond->ops.insert(pos, chk.begin(), chk.end());
            term->operands[0] = cond;
        }
        pi.resetBodyShadows();
        pi.rewriteBlock(*intBody);
        {   // then 内で書き戻し（int → 実メモリ）。
            size_t roff = 0;
            for (const std::string& id : order) {
                LoopCandidate& c = pi.cands[id];
                Value wv;
                if (c.isInt && pi.kindOf(id) == 'p') {
                    // 'p' は (bits, iv) の対で返る。書戻しは生 bits を
                    // そのまま使う（storage type を保つ）。
                    if (c.written) wv = intLoop->result(roff);
                    roff += 2;
                } else if (c.isInt) {
                    if (c.written) {
                        Op* fx = pi.make("xyo.from_int", {intLoop->result(roff)},
                                         {Type::value()});
                        fx->parent = thenB;
                        thenB->ops.push_back(fx);
                        wv = fx->result(0);
                    }
                    ++roff;
                } else if (pi.kindOf(id) == 'd') {
                    if (c.written) {
                        Op* bx = pi.make("xyo.box.f", {intLoop->result(roff)},
                                         {Type::value()});
                        bx->parent = thenB;
                        thenB->ops.push_back(bx);
                        wv = bx->result(0);
                    }
                    ++roff;
                } else {
                    if (c.written) wv = intLoop->result(roff);
                    roff += 2;
                }
                if (!c.written) continue;
                Op* st = pi.make("xyo.setvar", {wv}, {},
                                 {{"id", Attr::str(c.id)},
                                  {"name", Attr::str(c.name)}});
                st->parent = thenB;
                thenB->ops.push_back(st);
            }
            // if は結果を持たないので、then の終端は空 yield。
            Op* y = pi.make("xyo.yield", {}, {});
            y->parent = thenB;
            thenB->ops.push_back(y);
        }
        {
            Op* y = make("xyo.yield", {}, {});
            y->parent = elseB;
            elseB->ops.push_back(y);
        }
        // (3) 後続の float ループ（元の意味論。int ループが範囲外で抜けた
        // 場合の引き継ぎ。cond が偽なら 0 回反復）。
        Op* floatLoop = cl.cloneInto(loop, parent);
        size_t flPos = parent.ops.size() - 1;
        // cl.cloneInto は末尾に push するので、順序を直す（if の直後）。
        {
            Op* tail = parent.ops.back();
            parent.ops.pop_back();
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), tail);
        }
        Block* fCond = floatLoop->region(0)->entry();
        Block* fBody = floatLoop->region(1)->entry();
        Promoter pf(m, parent, loopIndex, floatLoop, *fBody, {}, {}, {}, stats);
        pf.cands = cands;
        for (auto& [id, c] : pf.cands) c.isInt = false;
        pf.order = order;
        pf.warpLoop = warpLoop;
        pf.planKinds(false);
        // int ループが書き戻した最新値を読む（gv/dv は if の前の値なので
        // 使えない。使うと継続ループが古い値から再実行してしまう）。
        std::map<std::string, Value> gv2, dv2;
        for (const std::string& id : order) {
            LoopCandidate& c = pf.cands[id];
            Op* g = pf.make("xyo.getvar", {}, {Type::value()},
                            {{"id", Attr::str(c.id)},
                             {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), g);
            ++loopIndex;
            gv2[id] = g->result(0);
            Op* d = pf.make("xyo.to_num", {g->result(0)}, {Type::f64()});
            d->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex), d);
            ++loopIndex;
            dv2[id] = d->result(0);
        }
        pf.wireFloatWhile(gv2, dv2);
        pf.condTerm = true;
        pf.rewriteBlock(*fCond);
        pf.condTerm = false;
        pf.resetBodyShadows();
        pf.rewriteBlock(*fBody);
        // (4) float ループの書き戻し。
        {
            std::vector<Op*> wb;
            size_t roff = 0;
            for (const std::string& id : order) {
                LoopCandidate& c = pf.cands[id];
                Value wv;
                if (pf.kindOf(id) == 'd') {
                    if (c.written) {
                        Op* bx = pf.make("xyo.box.f", {floatLoop->result(roff)},
                                         {Type::value()});
                        bx->parent = &parent;
                        wb.push_back(bx);
                    }
                    ++roff;
                    if (!c.written) continue;
                    wv = wb.back()->result(0);
                } else {
                    if (c.written) wv = floatLoop->result(roff);
                    roff += 2;
                    if (!c.written) continue;
                }
                Op* st = pf.make("xyo.setvar", {wv}, {},
                                 {{"id", Attr::str(c.id)},
                                  {"name", Attr::str(c.name)}});
                st->parent = &parent;
                wb.push_back(st);
            }
            for (size_t i = 0; i < wb.size(); ++i)
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex + 1 + i),
                                  wb[i]);
        }
        (void)flPos;
        if (stats) {
            ++stats->promotedLoops;
            stats->promotedVars += order.size();
            ++stats->guardedLoops;
            ++stats->intLoops;
        }
        return true;
    }

    /// 本体に loop_yield/warp_yield が末尾の結果計算以外にあるか。
    /// reload された値は検証前に .i 演算へ流れるため、途中 yield のある
    /// ループは box-repeat の対象外にする（従来の float へ）。
    /// 終端 yield は末尾の getvar/to_num/box.f/from_int/to_int/const/yield
    /// だけが後に続く場合に許す。
    bool hasMidBodyYield() {
        auto isPlumbing = [](const Op* o) {
            const OpName& n = o->name;
            if (n == "xyo.getvar" || n == "xyo.to_num" ||
                n == "xyo.box.f" || n == "xyo.from_int" ||
                n == "xyo.to_int" || n == "xyo.const" ||
                n == "xyo.const.f64" || n == "xyo.const.i" ||
                n == "xyo.yield")
                return o->regions.empty();
            return false;
        };
        std::function<bool(Block&)> scan = [&](Block& blk) -> bool {
            for (size_t i = 0; i < blk.ops.size(); ++i) {
                Op* o = blk.ops[i];
                if (o->name == "xyo.loop_yield" ||
                    o->name == "xyo.warp_yield") {
                    for (size_t j = i + 1; j < blk.ops.size(); ++j)
                        if (!isPlumbing(blk.ops[j])) return true;
                    continue;
                }
                for (auto& r : o->regions) {
                    if (!r) continue;
                    for (auto& cb : r->blocks)
                        if (scan(*cb)) return true;
                }
            }
            return false;
        };
        return scan(body);
    }

    /// ボックス版 repeat（途中脱出つき整数化）。
    /// 前提: boxMap+clampToBox+relaxClean の analyzeIntLoop が成功し、
    /// cands[].isInt と order が確定。loop は xyo.repeat。
    /// 入口ガード＋trip ガードで int ループへ入り、各反復末尾の inrange
    /// で範囲外・汚染を検出して bail し、float ループで最初から
    /// やり直す（継続ではなく再実行のため残り回数計算が要らない）。
    /// bail は稀なはず（通常は全反復 int で完走する）。
    bool runBoxRepeat() {
        if (loop->name != "xyo.repeat") return false;
        if (loop->operands.empty()) return false;
        bool hasInt = false;
        for (const std::string& id : order)
            if (cands[id].isInt) {
                hasInt = true;
                break;
            }
        if (!hasInt) return false;
        Value tripVal = loop->operands[0];
        if (hasMidBodyYield()) {
            intTrace("box-repeat mid-body yield reject (%s)", std::string());
            return false;
        }
        // (1) 入口ガード＋trip ガード。
        std::map<std::string, Value> gv, dv, tv;
        std::vector<Value> oks;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            Op* g = make("xyo.getvar", {}, {Type::value()},
                         {{"id", Attr::str(c.id)},
                          {"name", Attr::str(c.name)}});
            g->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              g);
            ++loopIndex;
            gv[id] = g->result(0);
            Op* d = make("xyo.to_num", {g->result(0)}, {Type::f64()});
            d->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              d);
            ++loopIndex;
            dv[id] = d->result(0);
            if (!c.isInt) continue;
            if (!c.intGuarded && !intConstNegZero.count(id) &&
                c.intEntry >= 0 && c.intEntry <= kGuardBound) {
                Op* k = make("xyo.const.i", {}, {Type::i32()},
                             {{"v", Attr::integer(c.intEntry)}});
                k->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex),
                                  k);
                ++loopIndex;
                tv[id] = k->result(0);
                continue;
            }
            Op* ok = make("xyo.int_exact_ok", {g->result(0)},
                          {Type::boolean()},
                          {{"nonneg", Attr::integer(1)}});
            ok->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              ok);
            ++loopIndex;
            oks.push_back(ok->result(0));
            Op* t = make("xyo.to_int", {g->result(0)}, {Type::i32()});
            t->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              t);
            ++loopIndex;
            tv[id] = t->result(0);
        }
        // trip ガード（整数・非負・2^20 以下）。
        // int_exact_ok はビット列を取る（to_num した f64 ではない）。
        // trip が文字列リテラル（"10000" 等の文字列ボックス）の場合、
        // int_exact_ok は false と畳まれ int ループ全体が死ぬ。
        // repeat は入力を to_num するので数値 const へ正規化してよい。
        if (tripVal.op) {
            uint64_t tb = 0;
            if (constBitsOf(tripVal.op, &tb) && !isNumericBits(tb)) {
                Op* tc = make("xyo.const", {}, {Type::value()},
                              {{"bits", Attr::integer(
                                            static_cast<int64_t>(
                                                xyo::mir::val::numCanonicalBits(
                                                    xyo_to_num(tb))))}});
                tc->parent = &parent;
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(loopIndex),
                                  tc);
                ++loopIndex;
                tripVal = tc->result(0);
            }
        }
        Op* tripOk = make("xyo.int_exact_ok", {tripVal},
                          {Type::boolean()},
                          {{"nonneg", Attr::integer(1)}});
        tripOk->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          tripOk);
        ++loopIndex;
        oks.push_back(tripOk->result(0));
        Value guardVal;
        if (oks.empty()) {
            // 全 int 変数が定数入口なら検査は不要（常に真）。
            Op* cbool = make("xyo.const", {}, {Type::boolean()},
                             {{"bits", Attr::integer(1)}});
            cbool->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              cbool);
            ++loopIndex;
            guardVal = cbool->result(0);
        } else {
            guardVal = oks[0];
        }
        for (size_t i = 1; i < oks.size(); ++i) {
            Op* a = make("xyo.and", {guardVal, oks[i]}, {Type::boolean()});
            a->parent = &parent;
            parent.ops.insert(parent.ops.begin() +
                                  static_cast<ptrdiff_t>(loopIndex),
                              a);
            ++loopIndex;
            guardVal = a->result(0);
        }
        // (2) if(guardVal) { intloop; } else { dummy }。
        // 結果は (vars..., bailed)。else 分岐の値は使われない。
        std::vector<Type> ifResults;
        for (const std::string& id : order) {
            LoopCandidate& c = cands[id];
            if (c.isInt)
                ifResults.push_back(Type::i32());
            else if (kindOf(id) == 'd')
                ifResults.push_back(Type::f64());
            else {
                ifResults.push_back(Type::value());
                ifResults.push_back(Type::f64());
            }
        }
        ifResults.push_back(Type::i32());  // bailed flag
        Op* ifOp = make("xyo.if", {guardVal}, std::move(ifResults));
        Region* rThen = ifOp->addRegion();
        Block* thenB = rThen->addBlock();
        Region* rElse = ifOp->addRegion();
        Block* elseB = rElse->addBlock();
        ifOp->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          ifOp);
        ++loopIndex;
        Cloner cl{m};
        Op* intLoop = cl.cloneInto(loop, *thenB);
        // float 継続用に元ループは親に残す（後で needFloat 側へ移す）。
        Promoter pi(m, *thenB, 0, intLoop,
                    *intLoop->region(0)->entry(), {}, {}, {}, stats);
        pi.cands = cands;
        pi.order = order;
        pi.warpLoop = warpLoop;
        pi.intLoop = true;
        pi.boxLoop_ = true;
        pi.planKinds(true);
        for (auto& [o, k] : modSubK) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pi.modSubK[f->second] = k;
        }
        for (auto& [o, r] : divRanges_) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pi.divRanges_[f->second] = r;
        }
        for (Op* o : intProvenOps) {
            auto f = cl.opMap.find(o);
            if (f != cl.opMap.end()) pi.intProvenOps.insert(f->second);
        }
        pi.wireInt(gv, dv, tv);
        Block* intBody = intLoop->region(0)->entry();
        Op* origYield = intBody->lastOp();
        // bail 不要証明: trip が定数で、全 int 変数の反復全体の区間が
        // [0, 2^20] に収まるなら guardian if と bail フラグは発火しない。
        // その場合はフラグ運搬と毎反復の if を丸ごと省く。
        bool noBail = false;
        {
            double tc = 0;
            const int64_t tb =
                constNumValue(tripVal, &tc) ? repeatTripCount(tc) : -1;
            if (tb >= 0) {
                std::unordered_map<std::string,
                                   std::pair<int64_t, int64_t>> iv;
                for (auto& [i2, c2] : cands)
                    if (c2.isInt) iv[i2] = {c2.intLo, c2.intHi};
                noBail = true;
                for (const std::string& id : order) {
                    const LoopCandidate& c = cands[id];
                    if (!c.isInt) continue;
                    // 入口が実行時検査（intGuarded）の変数は入口区間を
                    // 静かに持たないので消去対象外。
                    if (c.intGuarded) {
                        noBail = false;
                        break;
                    }
                    int64_t blo = 0, bhi = 0;
                    if (!repeatBoundOf(id, tb, iv, &blo, &bhi) ||
                        blo < 0 || bhi > kGuardBound) {
                        noBail = false;
                        break;
                    }
                }
            }
        }
        // 実行時 prefix: 全 int 変数の 1 反復あたりの増分区間が取れたら、
        // 入口で「[0, 2^20] を逸脱しない最大回数 Tsafe」を計算し、int
        // ループの trip を min(trip, Tsafe) に絞る。こうすれば範囲外
        // にならないので毎反復の bail 検査と flag 運搬が要らない。
        // Tsafe < trip なら残りは従来通り float で全反復やり直す。
        // 変数の増分が読めない（複雑な式/ネストループ内の書き込み）
        // ときは従来の bail 構造へフォールバックする。
        bool usePrefix = false;
        Value tripIV, prefixV;
        std::vector<DeltaSums> dss;
        if (!noBail) {
            std::unordered_map<std::string,
                               std::pair<int64_t, int64_t>> iv0;
            for (auto& [i2, c2] : cands)
                if (c2.isInt) iv0[i2] = {c2.intLo, c2.intHi};
            bool okAll = true;
            for (const std::string& id : order) {
                const LoopCandidate& c = cands[id];
                if (!c.isInt) continue;
                DeltaSums ds;
                if (!repeatDeltaSumsOf(id, iv0, &ds)) {
                    okAll = false;
                    break;
                }
                // 定数代入（set）が保証範囲を飛ぶと prefix 計算が
                // 意味をなさないので bail 経路へ回す。
                if (ds.cmin != INT64_MAX &&
                    (ds.cmin < 0 || ds.cmax > kGuardBound)) {
                    okAll = false;
                    break;
                }
                dss.push_back(ds);
            }
            if (okAll && !dss.empty()) usePrefix = true;
        }
        // 入口シャドウを保存（else 分岐用）。
        struct Shadow3 {
            Value bits, d, iv;
        };
        std::map<std::string, Shadow3> entrySh;
        for (auto& [id, c] : pi.cands)
            entrySh[id] = {c.bits, c.d, c.iv};
        if (noBail || usePrefix) {
            // prefix 版: Tsafe を入口（then 側・intLoop 直前）で計算し、
            // ループの trip を min(trip, Tsafe) に差し替える
            // （prefix は必ず trip 以下なので全反復が保証範囲内）。
            if (usePrefix) {
                auto ipos = std::find(thenB->ops.begin(),
                                      thenB->ops.end(), intLoop);
                auto emitT = [&](const std::string& n,
                                 std::vector<Value> ops, Type ty,
                                 AttrMap at = {}) {
                    Op* o = pi.make(n, std::move(ops), {ty}, at);
                    o->parent = thenB;
                    ipos = thenB->ops.insert(ipos, o) + 1;
                    return o->result(0);
                };
                auto mkI32 = [&](int64_t x) {
                    return emitT("xyo.const.i", {}, Type::i32(),
                                 {{"v", Attr::integer(x)}});
                };
                auto cmpI = [&](const Value& a, const Value& b,
                                int64_t pred) {
                    return emitT("xyo.cmp.i", {a, b}, Type::boolean(),
                                 {{"pred", Attr::integer(pred)}});
                };
                auto clampNonNeg = [&](const Value& v) {
                    Value z = mkI32(0);
                    Value ge = cmpI(v, z, 5);  // SGE
                    return emitT("xyo.select", {ge, v, z}, Type::i32());
                };
                tripIV = emitT("xyo.to_int", {tripVal}, Type::i32());
                Value ts;
                bool have = false;
                size_t di = 0;
                for (const std::string& id : order) {
                    const LoopCandidate& c = cands[id];
                    if (!c.isInt) continue;
                    const DeltaSums& ds = dss[di++];
                    int64_t v0c = c.intEntry;
                    Value v0 = c.intGuarded ? tv.at(id) : Value{};
                    auto minInto = [&](const Value& t) {
                        if (!have) {
                            ts = t;
                            have = true;
                            return;
                        }
                        Value lt = cmpI(t, ts, 0);  // SLT
                        ts = emitT("xyo.select", {lt, t, ts},
                                   Type::i32());
                    };
                    if (ds.pos > 0) {
                        Value rem;
                        if (!v0.op) {
                            rem = mkI32(std::max<int64_t>(
                                0, kGuardBound - v0c));
                        } else {
                            rem = clampNonNeg(
                                emitT("xyo.sub.i",
                                      {mkI32(kGuardBound), v0},
                                      Type::i32()));
                        }
                        int64_t p = std::min<int64_t>(ds.pos,
                                                      kGuardBound);
                        Value q = emitT("xyo.div.i",
                                        {rem, mkI32(p)}, Type::i32());
                        minInto(q);
                    }
                    if (ds.neg < 0) {
                        int64_t nd = std::min<int64_t>(-ds.neg,
                                                       kGuardBound);
                        Value q;
                        if (!v0.op) {
                            q = mkI32(std::max<int64_t>(0,
                                                        v0c / nd));
                        } else {
                            q = emitT("xyo.div.i",
                                      {clampNonNeg(v0), mkI32(nd)},
                                      Type::i32());
                        }
                        minInto(q);
                    }
                }
                if (have) {
                    Value lt = cmpI(ts, tripIV, 0);  // SLT
                    Value mn = emitT("xyo.select",
                                     {lt, ts, tripIV}, Type::i32());
                    prefixV = clampNonNeg(mn);
                } else {
                    prefixV = tripIV;
                }
                Value ft = emitT("xyo.from_int", {prefixV},
                                 Type::value());
                intLoop->operands[0] = ft;
            }
            // guardian 無し: 本体をそのまま int 運搬で書き換え、
            // 終端 yield は変数値をそのまま運ぶ。
            pi.rewriteBlock(*intBody);
            std::vector<Value> outs;
            for (const std::string& id : order) {
                LoopCandidate& c = pi.cands[id];
                if (c.isInt)
                    outs.push_back(c.iv);
                else if (pi.kindOf(id) == 'd')
                    outs.push_back(c.d);
                else {
                    outs.push_back(c.bits);
                    outs.push_back(c.d);
                }
            }
            Op* y = pi.make("xyo.yield", std::move(outs), {});
            auto it = std::find(intBody->ops.begin(), intBody->ops.end(),
                                origYield);
            if (it != intBody->ops.end()) {
                y->parent = intBody;
                *it = y;
            } else {
                y->parent = intBody;
                intBody->ops.push_back(y);
            }
        } else {
        // bail フラグの iter arg を追加（i32、初期値 0）。
        Op* flagInit = pi.make("xyo.const.i", {}, {Type::i32()},
                               {{"v", Attr::integer(0)}});
        flagInit->parent = thenB;
        {
            auto it = std::find(thenB->ops.begin(), thenB->ops.end(),
                                intLoop);
            if (it != thenB->ops.end())
                thenB->ops.insert(it, flagInit);
            else
                thenB->ops.push_back(flagInit);
        }
        intLoop->operands.push_back(flagInit->result(0));
        intLoop->resultTypes.push_back(Type::i32());
        Value flagArg;
        flagArg.block = intBody;
        flagArg.argIndex = static_cast<uint32_t>(intBody->args.size());
        flagArg.type = Type::i32();
        intBody->args.push_back(flagArg);
        // ガーディアン if(!bailed){本体} を作り、本体 ops を then へ移す。
        Op* grd = pi.make("xyo.if", {}, {});
        grd->parent = intBody;
        intBody->ops.insert(intBody->ops.begin(), grd);
        Region* gThenR = grd->addRegion();
        Block* gThenB = gThenR->addBlock();
        Region* gElseR = grd->addRegion();
        Block* gElseB = gElseR->addBlock();
        // 終端 yield を除く本体 ops を then へ移動する。
        std::vector<Op*> moveOps;
        for (auto it = intBody->ops.begin(); it != intBody->ops.end();
             ++it) {
            Op* o = *it;
            if (o == grd || o == origYield) continue;
            moveOps.push_back(o);
        }
        for (Op* o : moveOps) {
            auto it =
                std::find(intBody->ops.begin(), intBody->ops.end(), o);
            if (it != intBody->ops.end()) intBody->ops.erase(it);
            o->parent = gThenB;
            gThenB->ops.push_back(o);
        }
        // ガード条件 flag==0（親ブロックで計算）。
        Op* gZero = pi.make("xyo.const.i", {}, {Type::i32()},
                            {{"v", Attr::integer(0)}});
        gZero->parent = intBody;
        Op* gOne = pi.make("xyo.const.i", {}, {Type::i32()},
                           {{"v", Attr::integer(1)}});
        gOne->parent = intBody;
        {
            auto gpos =
                std::find(intBody->ops.begin(), intBody->ops.end(), grd);
            intBody->ops.insert(gpos, {gZero, gOne});
        }
        Op* gCmp = pi.make("xyo.cmp.i", {flagArg, gZero->result(0)},
                           {Type::boolean()}, {{"pred", Attr::integer(4)}});
        gCmp->parent = intBody;
        {
            auto gpos =
                std::find(intBody->ops.begin(), intBody->ops.end(), grd);
            intBody->ops.insert(gpos, gCmp);
        }
        grd->operands.push_back(gCmp->result(0));
        // then 側を書き換える（int 運搬）。
        pi.rewriteBlock(*gThenB);
        // 反復末尾の inrange 検査（int 変数のみ）＋bail 更新。
        // [0, 2^20] の検査は符号なし <= 1 命令で等価
        // （負数は符号なしで巨大値になり自動で偽）。
        Op* inHi = pi.make("xyo.const.i", {}, {Type::i32()},
                           {{"v", Attr::integer(kGuardBound)}});
        inHi->parent = gThenB;
        gThenB->ops.push_back(inHi);
        Value inOk;
        bool haveInOk = false;
        for (const std::string& id : order) {
            LoopCandidate& c = pi.cands[id];
            if (!c.isInt) continue;
            Op* le = pi.make("xyo.cmp.i", {c.iv, inHi->result(0)},
                             {Type::boolean()}, {{"pred", Attr::integer(6)}});
            le->parent = gThenB;
            gThenB->ops.push_back(le);
            if (!haveInOk) {
                inOk = le->result(0);
                haveInOk = true;
            } else {
                Op* nc = pi.make("xyo.and", {inOk, le->result(0)},
                                 {Type::boolean()});
                nc->parent = gThenB;
                gThenB->ops.push_back(nc);
                inOk = nc->result(0);
            }
        }
        // bail' = !ok（then 内では flag==0 が保証される）。
        // hasInt が真なので int 変数は必ず1つ以上あり、haveInOk は真。
        (void)haveInOk;
        Op* flagNew = pi.make("xyo.select", {inOk, gZero->result(0),
                                             gOne->result(0)},
                              {Type::i32()});
        flagNew->parent = gThenB;
        gThenB->ops.push_back(flagNew);
        {
            std::vector<Value> outs;
            for (const std::string& id : order) {
                LoopCandidate& c = pi.cands[id];
                if (c.isInt)
                    outs.push_back(c.iv);
                else if (pi.kindOf(id) == 'd')
                    outs.push_back(c.d);
                else {
                    outs.push_back(c.bits);
                    outs.push_back(c.d);
                }
            }
            outs.push_back(flagNew->result(0));
            Op* y = pi.make("xyo.yield", std::move(outs), {});
            y->parent = gThenB;
            gThenB->ops.push_back(y);
        }
        // else 分岐: 変更なし＋bail=1（到達はしないが型を揃える）。
        {
            std::vector<Value> outs;
            for (const std::string& id : order) {
                Shadow3& e = entrySh[id];
                if (pi.cands[id].isInt)
                    outs.push_back(e.iv);
                else if (pi.kindOf(id) == 'd')
                    outs.push_back(e.d);
                else {
                    outs.push_back(e.bits);
                    outs.push_back(e.d);
                }
            }
            outs.push_back(gOne->result(0));
            Op* y = pi.make("xyo.yield", std::move(outs), {});
            y->parent = gElseB;
            gElseB->ops.push_back(y);
        }
        // ガーディアン if の結果型を確定する。
        grd->resultTypes.clear();
        for (const std::string& id : order) {
            LoopCandidate& c = pi.cands[id];
            if (c.isInt)
                grd->resultTypes.push_back(Type::i32());
            else if (pi.kindOf(id) == 'd')
                grd->resultTypes.push_back(Type::f64());
            else {
                grd->resultTypes.push_back(Type::value());
                grd->resultTypes.push_back(Type::f64());
            }
        }
        grd->resultTypes.push_back(Type::i32());
        // 本体終端 yield（ガーディアン結果をそのまま通す）。
        {
            std::vector<Value> outs;
            for (size_t i = 0; i < grd->resultTypes.size(); ++i)
                outs.push_back(grd->result(i));
            Op* y = pi.make("xyo.yield", std::move(outs), {});
            auto it = std::find(intBody->ops.begin(), intBody->ops.end(),
                                origYield);
            if (it != intBody->ops.end()) {
                y->parent = intBody;
                *it = y;
            } else {
                y->parent = intBody;
                intBody->ops.push_back(y);
            }
        }
        }  // !noBail
        // (3) then 分岐の終端: int ループ結果をそのまま yield。
        // noBail では int ループが flag を持たないので末尾に 0 を足す。
        {
            std::vector<Value> outs;
            for (size_t i = 0; i < intLoop->resultTypes.size(); ++i)
                outs.push_back(intLoop->result(i));
            if (noBail) {
                Op* z = pi.make("xyo.const.i", {}, {Type::i32()},
                                {{"v", Attr::integer(0)}});
                z->parent = thenB;
                thenB->ops.push_back(z);
                outs.push_back(z->result(0));
            } else if (usePrefix) {
                // prefix が trip 未満なら残りは float やり直しが要る。
                Op* c = pi.make("xyo.cmp.i",
                                {prefixV, tripIV},
                                {Type::boolean()},
                                {{"pred", Attr::integer(0)}});
                c->parent = thenB;
                thenB->ops.push_back(c);
                Op* one = pi.make("xyo.const.i", {}, {Type::i32()},
                                  {{"v", Attr::integer(1)}});
                one->parent = thenB;
                thenB->ops.push_back(one);
                Op* zero = pi.make("xyo.const.i", {}, {Type::i32()},
                                   {{"v", Attr::integer(0)}});
                zero->parent = thenB;
                thenB->ops.push_back(zero);
                Op* f = pi.make("xyo.select",
                                {c->result(0), one->result(0),
                                 zero->result(0)},
                                {Type::i32()});
                f->parent = thenB;
                thenB->ops.push_back(f);
                outs.push_back(f->result(0));
            }
            Op* y = pi.make("xyo.yield", std::move(outs), {});
            y->parent = thenB;
            thenB->ops.push_back(y);
        }
        // else 分岐: 使われないダミー（needFloat=true になる）。
        {
            std::vector<Value> outs;
            for (const std::string& id : order) {
                LoopCandidate& c = pi.cands[id];
                if (c.isInt) {
                    Op* z = pi.make("xyo.const.i", {}, {Type::i32()},
                                    {{"v", Attr::integer(0)}});
                    z->parent = elseB;
                    elseB->ops.push_back(z);
                    outs.push_back(z->result(0));
                } else if (pi.kindOf(id) == 'd') {
                    Op* z = pi.make("xyo.const.f64", {}, {Type::f64()},
                                    {{"d", Attr::real(0.0)}});
                    z->parent = elseB;
                    elseB->ops.push_back(z);
                    outs.push_back(z->result(0));
                } else {
                    Op* z = pi.make("xyo.const", {}, {Type::value()},
                                    {{"bits", Attr::integer(0)}});
                    z->parent = elseB;
                    elseB->ops.push_back(z);
                    outs.push_back(z->result(0));
                    Op* z2 = pi.make("xyo.const.f64", {}, {Type::f64()},
                                     {{"d", Attr::real(0.0)}});
                    z2->parent = elseB;
                    elseB->ops.push_back(z2);
                    outs.push_back(z2->result(0));
                }
            }
            Op* one = pi.make("xyo.const.i", {}, {Type::i32()},
                              {{"v", Attr::integer(1)}});
            one->parent = elseB;
            elseB->ops.push_back(one);
            outs.push_back(one->result(0));
            Op* y = pi.make("xyo.yield", std::move(outs), {});
            y->parent = elseB;
            elseB->ops.push_back(y);
        }
        // (4) if(needFloat){ float; wb-f } else { wb-i }。
        // bailed は i32 なので i1 に変換してから分岐する。
        Value needFloatRaw = ifOp->result(ifOp->resultTypes.size() - 1);
        Op* needZero = make("xyo.const.i", {}, {Type::i32()},
                            {{"v", Attr::integer(0)}});
        needZero->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          needZero);
        ++loopIndex;
        Op* needCmp = make("xyo.cmp.i", {needFloatRaw, needZero->result(0)},
                           {Type::boolean()}, {{"pred", Attr::integer(5)}});
        needCmp->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          needCmp);
        ++loopIndex;
        Value needFloat = needCmp->result(0);
        std::vector<Value> intVals;
        for (size_t i = 0; i + 1 < ifOp->resultTypes.size(); ++i)
            intVals.push_back(ifOp->result(i));
        Op* finIf = make("xyo.if", {needFloat}, {});
        Region* fThenR = finIf->addRegion();
        Block* fThenB = fThenR->addBlock();
        Region* fElseR = finIf->addRegion();
        Block* fElseB = fElseR->addBlock();
        finIf->parent = &parent;
        parent.ops.insert(parent.ops.begin() +
                              static_cast<ptrdiff_t>(loopIndex),
                          finIf);
        ++loopIndex;
        // float ループ: 元ループを移す。
        {
            auto it =
                std::find(parent.ops.begin(), parent.ops.end(), loop);
            if (it != parent.ops.end()) parent.ops.erase(it);
            loop->parent = fThenB;
            fThenB->ops.push_back(loop);
        }
        Promoter pf(m, *fThenB, 0, loop, body, {}, {}, {}, stats);
        pf.cands = cands;
        for (auto& [id, c] : pf.cands) c.isInt = false;
        pf.order = order;
        pf.warpLoop = warpLoop;
        pf.planKinds(true);
        // bail 時は元の入口値で最初からやり直す（継続ではない）。
        // gv/dv はガード前の SSA 値なので int ループの spill に汚染されない。
        pf.wireFloat(gv, dv);
        pf.rewriteBlock(body);
        // float 書き戻し（ループ結果をそのまま書く。0 回反復なら
        // lowering が init を返すので select は要らない）。
        {
            size_t roff = 0;
            for (const std::string& id : order) {
                LoopCandidate& c = pf.cands[id];
                Value wv;
                if (pf.kindOf(id) == 'd') {
                    if (c.written) {
                        Op* bx = pf.make("xyo.box.f",
                                         {loop->result(roff)}, {Type::value()});
                        bx->parent = fThenB;
                        fThenB->ops.push_back(bx);
                        wv = bx->result(0);
                    }
                    ++roff;
                    if (!c.written) continue;
                } else {
                    if (c.written) wv = loop->result(roff);
                    roff += 2;
                    if (!c.written) continue;
                }
                Op* st = pf.make("xyo.setvar", {wv}, {},
                                 {{"id", Attr::str(c.id)},
                                  {"name", Attr::str(c.name)}});
                st->parent = fThenB;
                fThenB->ops.push_back(st);
            }
            Op* y = pf.make("xyo.yield", {}, {});
            y->parent = fThenB;
            fThenB->ops.push_back(y);
        }
        // int 書き戻し（bail なし側）。0 回反復ではループ結果では
        // なく入口値を書く（commitRepeat と同じ select）。
        Op* wbTripNum = make("xyo.to_num", {tripVal}, {Type::f64()});
        wbTripNum->parent = fElseB;
        fElseB->ops.push_back(wbTripNum);
        Op* wbHalf = make("xyo.const.f64", {}, {Type::f64()},
                          {{"d", Attr::real(0.5)}});
        wbHalf->parent = fElseB;
        fElseB->ops.push_back(wbHalf);
        Op* wbRan = make("xyo.cmp.f", {wbTripNum->result(0),
                                       wbHalf->result(0)},
                         {Type::boolean()}, {{"pred", Attr::integer(3)}});
        wbRan->parent = fElseB;
        fElseB->ops.push_back(wbRan);
        {
            size_t roff = 0;
            for (const std::string& id : order) {
                LoopCandidate& c = cands[id];
                Value wv;
                if (c.isInt) {
                    if (c.written) {
                        Op* fx = make("xyo.from_int", {intVals[roff]},
                                      {Type::value()});
                        fx->parent = fElseB;
                        fElseB->ops.push_back(fx);
                        // 0 回反復では from_int ではなく元の実体を書く。
                        Op* sel = make("xyo.select",
                                       {wbRan->result(0), fx->result(0),
                                        gv.at(id)},
                                       {Type::value()});
                        sel->parent = fElseB;
                        fElseB->ops.push_back(sel);
                        wv = sel->result(0);
                    }
                    ++roff;
                } else if (kindOf(id) == 'd') {
                    if (c.written) {
                        Op* bx = make("xyo.box.f", {intVals[roff]},
                                      {Type::value()});
                        bx->parent = fElseB;
                        fElseB->ops.push_back(bx);
                        // 0 回反復では f64 影ではなく元の実体を書く
                        // （文字列リテラルの型を失わない）。
                        Op* sel = make("xyo.select",
                                       {wbRan->result(0), bx->result(0),
                                        gv.at(id)},
                                       {Type::value()});
                        sel->parent = fElseB;
                        fElseB->ops.push_back(sel);
                        wv = sel->result(0);
                    }
                    ++roff;
                } else {
                    if (c.written) wv = intVals[roff];
                    roff += 2;
                }
                if (!c.written) continue;
                Op* st = make("xyo.setvar", {wv}, {},
                              {{"id", Attr::str(c.id)},
                               {"name", Attr::str(c.name)}});
                st->parent = fElseB;
                fElseB->ops.push_back(st);
            }
            Op* y = make("xyo.yield", {}, {});
            y->parent = fElseB;
            fElseB->ops.push_back(y);
        }
        if (stats) {
            ++stats->promotedLoops;
            stats->promotedVars += order.size();
            ++stats->guardedLoops;
            ++stats->intLoops;
        }
        return true;
    }

    void commitRepeat(Op* resOp) {
        // 3) ループ脱出時の書き戻し（0 回反復では初期値のまま）。
        // resOp はループ自身かガード版の xyo.if（どちらも (bits,f64)×
        // 変数の結果を持つ）。ループ自身の int 運搬のときだけ
        // from_int で戻す。
        const Value countOperand =
            loop->operands.empty() ? Value{} : loop->operands[0];
        const bool directInt = (resOp == loop);
        if (loop->name == "xyo.repeat" && countOperand.valid()) {
            // 反復回数が整数運搬の SSA（i32）や外側ループの block 引数に
            // なっていることがある。block 引数でも書き戻しは必要なので、
            // producer op がある場合だけでなく valid な値なら commit する。
            std::vector<Op*> commit;
            Value countBits = bitsOf(countOperand, parent, commit);
            Op* num = m.create("xyo.to_num", {countBits}, {Type::f64()});
            Op* half = m.create("xyo.const.f64", {}, {Type::f64()},
                                {{"d", Attr::real(0.5)}});
            Op* ran = m.create("xyo.cmp.f", {num->result(0), half->result(0)},
                               {Type::boolean()}, {{"pred", Attr::integer(3)}});
            num->parent = &parent;
            half->parent = &parent;
            ran->parent = &parent;
            commit.push_back(num);
            commit.push_back(half);
            commit.push_back(ran);
            size_t roff = 0;
            for (size_t i = 0; i < order.size(); ++i) {
                LoopCandidate& c = cands[order[i]];
                if (!c.written) {
                    // 読取専用で運搬した変数は実メモリへ書き戻さない
                    // （他スクリプトが更新した値を古い運搬値で潰さない）。
                    // 結果列の消費だけは全変数分そろえて進める。
                    if ((directInt && intLoop && c.isInt &&
                         kindOf(c.id) != 'p'))
                        ++roff;
                    else if (kindOf(c.id) == 'p') roff += 2;
                    else if (kindOf(c.id) == 'd') ++roff;
                    else roff += 2;
                    continue;
                }
                Value resBits;
                if (directInt && intLoop && c.isInt && kindOf(c.id) == 'p') {
                    resBits = resOp->result(roff);
                    roff += 2;
                } else if (directInt && intLoop && c.isInt) {
                    Op* fx = m.create("xyo.from_int", {resOp->result(roff)},
                                       {Type::value()});
                    fx->parent = &parent;
                    commit.push_back(fx);
                    resBits = fx->result(0);
                    ++roff;
                } else if (kindOf(c.id) == 'd') {
                    // f64 運搬の変数は結果を box して Value に戻す。
                    Op* bx = m.create("xyo.box.f", {resOp->result(roff)},
                                       {Type::value()});
                    bx->parent = &parent;
                    commit.push_back(bx);
                    resBits = bx->result(0);
                    ++roff;
                } else {
                    resBits = resOp->result(roff);
                    roff += 2;
                }
                Op* sel = m.create("xyo.select",
                                   {ran->result(0), resBits,
                                    c.initBits},
                                   {Type::value()});
                Op* st = m.create("xyo.setvar", {sel->result(0)}, {},
                                  {{"id", Attr::str(c.id)},
                                   {"name", Attr::str(c.name)}});
                sel->parent = &parent;
                st->parent = &parent;
                commit.push_back(sel);
                commit.push_back(st);
            }
            // resOp の実位置の直後へ挿入する。loopIndex はガード版では
            // ifOp 挿入のたびに進んでいるため +1 では resOp を 1 つ
            // 飛び越えてしまい、func.return の後に commit が置かれて
            // 「terminator is not the last op」で検証失敗していた。
            size_t resIndex = loopIndex;
            for (size_t ri = 0; ri < parent.ops.size(); ++ri) {
                if (parent.ops[ri] == resOp) {
                    resIndex = ri;
                    break;
                }
            }
            for (size_t i = 0; i < commit.size(); ++i)
                parent.ops.insert(parent.ops.begin() +
                                      static_cast<ptrdiff_t>(resIndex + 1 + i),
                                  commit[i]);
        }
    }
};

} // namespace

void canonicalize(Module& m, PassStats* stats) {
    Folder f{m, stats, 0};
    walkBlocks(m, [&](Block& b) { f.run(b); });
    f.pending.finish(m);
    if (stats) stats->folded += f.folded;
}

void cse(Module& m, PassStats* stats) {
    uint64_t hits = 0;
    PendingUses pending;
    std::string key;
    std::unordered_map<std::string, Value> table;
    walkBlocks(m, [&](Block& b) {
        table.clear();
        size_t kept = 0;
        for (Op* op : b.ops) {
            pending.rewrite(*op);
            if (!dialect::isTerminator(op->name)) {
                if (cseEligible(*op)) {
                    cseKey(*op, key);
                    const auto [it, fresh] =
                        table.try_emplace(key, op->result(0));
                    if (!fresh) {
                        pending.replace(op, it->second);
                        ++hits;
                        continue;  // op を捨てる
                    }
                } else if (!table.empty()) {
                    // 副作用・メモリ読みの後では、同じ SSA でも値が変わり得る。
                    table.clear();
                }
            }
            b.ops[kept++] = op;
        }
        b.ops.resize(kept);
    });
    pending.finish(m);
    if (stats) stats->cse += hits;
}

/// if 領域内の純粋式を親ブロックの同一計算へ統合する（領域またぎ CSE）。
/// 昇格が領域内に重複計算を作る（swap の読み直し等）ため、親ですでに
/// 計算済みの値を使い回す。意味は変えない（純粋 op のみ・読みは
/// 同一リストへの先行書き込みが無い場合だけ）。書き換えは領域内のみで、
/// 親ブロックには触らない（追加もしない＝投機実行なし）。
void hoistIfDuplicates(Module& m, PassStats* stats) {
    uint64_t hits = 0;
    static const bool debug = std::getenv("XYO_MLIR_HOISTDBG") != nullptr;
    // 値を一意に識別する（定数は値で、他は SSA 位置で）。
    auto valKey = [](KeyBuilder& k, const Value& v) {
        if (v.op) {
            const OpName& n = v.op->name;
            if (n == "xyo.const") {
                const Attr* a = v.op->attr("bits");
                k.out += a && a->isInt() ? 'i' : '?';
                if (a && a->isInt()) k.raw(static_cast<uint64_t>(a->i));
                return;
            }
            if (n == "xyo.const.f64") {
                const Attr* a = v.op->attr("d");
                k.out += a && a->isDouble() ? 'd' : '?';
                if (a && a->isDouble()) {
                    uint64_t u = 0;
                    std::memcpy(&u, &a->d, sizeof(u));
                    k.raw(u);
                }
                return;
            }
            if (n == "xyo.const.i") {
                k.out += 'I';
                k.raw(static_cast<uint64_t>(v.op->attrInt("v")));
                return;
            }
        } else if (!v.block) {
            k.out += '?';
            return;
        }
        k.ssa(v);
    };
    // リスト id の取得（xyo.list.ptr のみ）。
    auto listIdOf = [&](const Value& v) -> std::string {
        if (!v.op || v.op->name != "xyo.list.ptr") return std::string();
        return std::string(v.op->attrStr("id")) + "\x1f" +
               std::string(v.op->attrStr("name"));
    };
    // 計算の鍵。読みは list id を含める（同一 idx でも別リスト）。
    std::string key;
    auto makeKey = [&](const Op* o, const Value* args, size_t count,
                       const std::string* lid) {
        key.clear();
        KeyBuilder k{key};
        k.text(o->name);
        k.raw(count);
        for (size_t i = 0; i < count; ++i) valKey(k, args[i]);
        k.attrs(*o);
        if (lid) k.text(*lid);
    };
    auto isListStore = [](const std::string& n) {
        return n == "xyo.list.replace" || n == "xyo.list.replace.i" ||
               n == "xyo.list.add" || n == "xyo.list.insert" ||
               n == "xyo.list.delete" || n == "xyo.list.deleteall";
    };
    auto isListRead = [](const std::string& n) {
        return n == "xyo.list.item" || n == "xyo.list.item.i" ||
               n == "xyo.list.item.num" || n == "xyo.list.item.num.i" ||
               n == "xyo.list.itemnum" || n == "xyo.list.length" ||
               n == "xyo.list.contains" || n == "xyo.list.contents";
    };
    // 親スコープ: if より前の純粋 op と読み（読みはストアで無効化）。
    struct Read {
        Value value;
        std::string list;
    };
    struct Scope {
        std::unordered_map<std::string, Value> pure;
        std::unordered_map<std::string, Read> reads;
    };
    auto absorb = [&](Scope& scope, Op* po) {
        const OpName& n = po->name;
        if (dialect::isTerminator(n)) return;
        if (isListStore(n)) {
            const std::string lid =
                po->operands.empty() ? std::string() : listIdOf(po->operands[0]);
            // 不明なストアは読みの一致を全部捨てる。
            if (lid.empty())
                scope.reads.clear();
            else
                std::erase_if(scope.reads, [&](const auto& e) {
                    return e.second.list == lid;
                });
            return;
        }
        if (isListRead(n)) {
            // length/contents は operands[0]=list のみ。
            const size_t args =
                n == "xyo.list.length" || n == "xyo.list.contents" ? 0 : 1;
            if (po->operands.size() < args + 1) return;
            std::string lid = listIdOf(po->operands[0]);
            if (lid.empty()) return;
            makeKey(po, po->operands.data() + 1, args, &lid);
            scope.reads.try_emplace(key, Read{po->result(0), std::move(lid)});
            return;
        }
        if (dialect::isPure(n)) {
            makeKey(po, po->operands.data(), po->operands.size(), nullptr);
            scope.pure.try_emplace(key, po->result(0));
            return;
        }
        // 副作用の可能性がある op の後では読み以外は有効。純粋計算は SSA
        // 値で不変なので残す。呼び出し・リージョン付き・yield 系は読みも
        // 捨てる。
        if (!po->regions.empty() || n == "xyo.call" ||
            n == "xyo.loop_yield" || n == "xyo.warp_yield")
            scope.reads.clear();
    };
    // walk(b) の結果は b 以下の内容だけで決まる。一致が 1 件も出なかった
    // block は、その後どこも書き換わっていなければ再訪しても何も起きない。
    // walkBlocks と再帰の両方から同じ block へ来るので、これが無いと
    // 入れ子の深さだけ同じ走査を繰り返す。
    std::unordered_map<const Block*, uint64_t> settled;
    std::function<void(Block&)> walk = [&](Block& b) {
        if (auto it = settled.find(&b);
            it != settled.end() && it->second == hits)
            return;
        const uint64_t hitsBefore = hits;
        // b の op 自体はこの走査で変わらない（書き換えは領域内だけ）ので、
        // 親スコープは if ごとに作り直さず前から継ぎ足す。
        Scope scope;
        size_t absorbed = 0;
        for (size_t bi = 0; bi < b.ops.size(); ++bi) {
            Op* op = b.ops[bi];
            for (auto& r : op->regions)
                if (r)
                    for (auto& cb : r->blocks) walk(*cb);
            if (op->name != "xyo.if" || op->regions.size() != 2) continue;
            if (debug) std::fprintf(stderr, "[mlir-hoist] if found\n");
            Block* rb[2] = {nullptr, nullptr};
            bool okShape = true;
            for (int r = 0; r < 2; ++r) {
                if (!op->region(r) || op->region(r)->blocks.size() != 1) {
                    okShape = false;
                    break;
                }
                rb[r] = op->region(r)->entry();
            }
            if (!okShape) continue;
            for (; absorbed < bi; ++absorbed) absorb(scope, b.ops[absorbed]);
            // 各領域を走査（読みの重複だけ除去。純粋計算の speculative
            // 持ち上げはしない）。
            for (int r = 0; r < 2; ++r) {
                Block* blk = rb[r];
                std::unordered_map<const Op*, Value> remap;
                std::unordered_set<std::string> stored;
                // 選択的 bail: 未知 op・呼び出し・ネスト制御・yield を
                // 見たら以降の読み hoist を止めるが、純粋計算は続行する
                // （純粋式は関数的なので位置によらず安全）。
                bool readsBlocked = false;
                auto resolve = [&](const Value& v, bool* unres) -> Value {
                    if (!v.op) {
                        // ブロック引数: 領域エントリのものは不可。
                        if (v.block == blk) {
                            *unres = true;
                            return v;
                        }
                        return v;
                    }
                    auto it = remap.find(v.op);
                    if (it != remap.end()) return it->second;
                    // 親スコープの op ならそのまま使える。
                    return v;
                };
                for (Op* o : blk->ops) {
                    const OpName& n = o->name;
                    if (n == "xyo.yield") {
                        for (auto& u : o->operands) {
                            bool un = false;
                            Value rv = resolve(u, &un);
                            if (!un) u = rv;
                        }
                        continue;
                    }
                    if (n == "xyo.setvar") {
                        if (!o->operands.empty()) {
                            bool un = false;
                            Value rv = resolve(o->operands[0], &un);
                            if (!un) o->operands[0] = rv;
                        }
                        continue;
                    }
                    if (n == "xyo.getvar" || n == "xyo.list.ptr") {
                        continue;  // そのまま（getvar は解決しない）。
                    }
                    if (isListStore(n)) {
                        if (!o->operands.empty()) {
                            std::string lid = listIdOf(o->operands[0]);
                            if (!lid.empty())
                                stored.insert(lid);
                            else {
                                // 不明リストへの書き込み: 以降の読みを止める。
                                readsBlocked = true;
                            }
                        }
                        continue;
                    }
                    static const bool hoistItems = [] {
                        const char* e =
                            std::getenv("XYO_MLIR_HOIST_ITEM");
                        // 既定 ON（sorth ミニで +11〜14% を確認）。
                        // スイート全体でも item 一致は 5 件のみで、
                        // fleet 低下の要因にはなり得ない。
                        // 無効化は =0（A/B 用）。
                        return !(e && e[0] == '0');
                    }();
                    const bool isItem = isListRead(n);
                    bool isRead = isItem && hoistItems;
                    // 読みの hoist 無効時は getvar 同様に読み飛ばす
                    // （bail すると純粋式の重複除去まで止まる）。
                    if (isItem && !hoistItems) continue;
                    bool pureCompute =
                        dialect::isPure(n) && !isRead;
                    if (!isRead && !pureCompute) {
                        if (debug)
                            std::fprintf(stderr,
                                         "[mlir-hoist] block reads on %s\n",
                                         n.c_str());
                        // 読み以外は続行（純粋式は関数的なので安全）。
                        readsBlocked = true;
                        continue;
                    }
                    if (o->resultTypes.size() != 1) continue;
                    // length/contents は operands[0]=list のみ（index なし）。
                    size_t needOps = 0;
                    if (isRead)
                        needOps = (n == "xyo.list.length" ||
                                   n == "xyo.list.contents")
                                      ? 1u
                                      : 2u;
                    if (o->operands.size() < needOps) {
                        // 引数なし純粋 op（const 等）はそのまま。
                        continue;
                    }
                    // オペランドを解決する。
                    std::vector<Value> rargs;
                    bool unres = false;
                    size_t startIdx = 0;
                    std::string lid;
                    if (isRead) {
                        // ブロック後は読みを hoist しない（純粋式は継続）。
                        if (readsBlocked) continue;
                        lid = listIdOf(o->operands[0]);
                        if (debug)
                            std::fprintf(stderr,
                                         "[mlir-hoist] read %s lid=%s stored=%d\n",
                                         n.c_str(), lid.c_str(),
                                         (int)(!lid.empty() && stored.count(lid)));
                        if (lid.empty() || stored.count(lid)) continue;
                        startIdx = 1;
                    }
                    for (size_t i = startIdx; i < o->operands.size();
                         ++i) {
                        bool un = false;
                        Value rv = resolve(o->operands[i], &un);
                        if (un) {
                            unres = true;
                            break;
                        }
                        // getvar 由来は追跡しない（保守的）。
                        if (rv.op && rv.op->name == "xyo.getvar" &&
                            rv.op->parent == blk) {
                            unres = true;
                            break;
                        }
                        rargs.push_back(rv);
                    }
                    if (unres) continue;
                    // キーを作る（読みは list id を含める。親スコープと
                    // 同じ形式にする）。
                    makeKey(o, rargs.data(), rargs.size(),
                            isRead ? &lid : nullptr);
                    if (debug && isRead)
                        std::fprintf(stderr, "[mlir-hoist] lookup %s\n",
                                     n.c_str());
                    Value match;
                    if (isRead) {
                        auto f = scope.reads.find(key);
                        if (f == scope.reads.end()) continue;
                        match = f->second.value;
                    } else {
                        auto f = scope.pure.find(key);
                        if (f == scope.pure.end()) continue;
                        match = f->second;
                    }
                    // 一致: 後段で全 use を差し替える（今は記録だけ）。
                    if (debug)
                        std::fprintf(stderr, "[mlir-hoist] match %s\n",
                                     o->name.c_str());
                    remap[o] = match;
                    ++hits;
                }
                if (remap.empty()) continue;
                // 全 use を親の値へ差し替える（全 remap は検証済み）。
                // 読みは readsBlocked で止めているので安全。
                // 入れ子 region（if/loop の本体）の operand も書き換える。
                // ここを見落とすと、入れ子の中でだけ使われている重複 op を
                // 「未使用」と誤判定して消し、lowering が未定義値参照で
                // 失敗する（実測: sched の 6018 op スクリプトで発生）。
                visitOps(*blk, [&](Op& u) {
                    for (Value& v : u.operands)
                        if (v.op)
                            if (auto it = remap.find(v.op); it != remap.end())
                                v = it->second;
                });
                // 領域の値は領域の外から見えないので、重複は全て未使用に
                // なった。
                std::erase_if(blk->ops, [&](const Op* o) {
                    return remap.count(o) != 0;
                });
            }
        }
        if (hits == hitsBefore) settled[&b] = hits;
    };
    walkBlocks(m, walk);
    if (stats) stats->cse += hits;
}

void dce(Module& m, PassStats* stats) {
    uint64_t removed = 0;
    runDce(m, &removed);
    if (stats) stats->dce += removed;
}

// ---------------- 小手続きのインライン化（native backend 用） -----------
//
// xyo.call の callee が「平坦・純粋・小さい」（region op・yield・
// compat/direct・call・reporter 戻りなし）なら、本体を呼出し側へ
// 複製して call を消す。native lowering は手続き呼出しごとに引数
// スロット退避・stopped 検査・call/ret を払うが、LLVM の O2 相当の
// 最適化が効かないため、sha256 系（ROTR/SHR/AND 等の小手続き）では
// この呼出しコストが支配的になる。
//
// 保守的な条件:
//   * callee は単一平坦 block（region op を含まない）で終端は
//     func.return だけ。procret（reporter）は対象外 — 戻り値の代入
//     への変換は複雑なので切り分ける。
//   * 本体に xyo.yield / xyo.condition / xyo.loop_yield / xyo.warp_yield /
//     xyo.call / xyo.compat / xyo.direct / xyo.procret が無い。
//     これにより「isWarp 継承・非 warp yield・rec 再帰・stopped 検査」
//     の意味論差分が起きない（本体に stop 系へ到達する経路が無い）。
//   * call は結果を持たない（void 手続き — 返値は res 変数経由の
//     Scratch 慣用形）。
//   * rec 属性付きの call は対象外（再帰 yield 意味論が付く）。
//   * xyo.arg の index は call の operands 内でなければならない。
//   * 爆発抑制: callee ≤ 200 op、関数全体は 2500 op まで。
// callee 自身が call を含むものは不適格だが、内側から inline が進むと
// 次の round で適格になる（再帰は 1 round も進まず自然に残る）。

namespace {

bool inlineSafeCalleeOp(const Op* op) {
    const OpName& n = op->name;
    if (!op->regions.empty()) return false;
    if (n == "func.return") return true;
    if (n == "xyo.yield" || n == "xyo.condition" || n == "xyo.loop_yield" ||
        n == "xyo.warp_yield" || n == "xyo.call" || n == "xyo.procret" ||
        n == "xyo.compat" || n == "xyo.direct" || n == "xyo.direct.get" ||
        n == "xyo.stop_all" || n == "xyo.stop_script" ||
        n.rfind("xyo.wait", 0) == 0 || n.rfind("xyo.bcast", 0) == 0)
        return false;
    if (dialect::isPure(n)) return true;
    if (dialect::isReadOnly(n)) return true;
    if (n == "xyo.setvar") return true;
    if (n.rfind("xyo.list.", 0) == 0) return true;
    return false;
}

/// callee が inline 適格か。適格なら本体 op 数を out に返す。
bool inlinableCallee(const Module::Function& f, size_t* opsOut) {
    if (!f.body) return false;
    size_t n = 0;
    for (Op* op : f.body->ops) {
        ++n;
        if (!inlineSafeCalleeOp(op)) return false;
    }
    static const size_t kMaxCalleeOps = [] {
        const char* e = std::getenv("XYO_MLIR_INLINE_MAX");
        return e ? static_cast<size_t>(std::atoi(e)) : size_t{200};
    }();
    if (n == 0 || n > kMaxCalleeOps) return false;
    // 関数の形参は entry block の block argument として現れるのが
    // この IR の普通の形（ctx + 引数列）。本体はそれを直接参照せず
    // xyo.arg 経由で読む — 仮に直接参照する op があっても
    // inlineOneCall 側の検証で弾くので、ここでは個数を問わない。
    *opsOut = n;
    return true;
}

size_t countOpsInBlockTree(Block& b) {
    size_t n = b.ops.size();
    for (Op* op : b.ops)
        for (auto& r : op->regions)
            if (r)
                for (auto& rb : r->blocks) n += countOpsInBlockTree(*rb);
    return n;
}

/// モジュール内の全 block（関数本体＋ネストした region）を列挙。
void collectBlocks(Module& m, std::vector<Block*>* out) {
    std::function<void(Block&)> walk = [&](Block& b) {
        out->push_back(&b);
        for (Op* op : b.ops)
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walk(*rb);
    };
    for (auto& f : m.functions())
        if (f.body) walk(*f.body);
}

/// 1 つの callsite を inline する。事前検証が通っている前提。
/// b の op 列で callIdx の位置に callee 本体の複製を挿入し、call を消す。
bool inlineOneCall(Module& m, Block& b, size_t callIdx,
                   Module::Function& callee) {
    Op* call = b.ops[callIdx];
    // callee 本体の各 op を複製する。xyo.arg は call の operand へ
    // 写像し、それ以外は複製した新しい SSA 値へ写像する。
    std::unordered_map<const Op*, Value> clonedResult;
    std::vector<Op*> inserted;
    inserted.reserve(callee.body->ops.size());
    bool failed = false;
    for (Op* src : callee.body->ops) {
        if (src->name == "func.return") continue;  // 平坦末尾はそのまま落とす
        if (src->name == "xyo.arg") {
            const int64_t idx = src->attrInt("index", -1);
            if (idx < 0 || static_cast<size_t>(idx) >= call->operands.size()) {
                failed = true;
                break;
            }
            // xyo.arg は結果だけの op。call の対応 operand へ写像する
            // ため「複製しない」が、後続の remap で解決できるよう記録。
            clonedResult[src] = call->operands[static_cast<size_t>(idx)];
            continue;
        }
        Op* c = m.create(src->name, {}, src->resultTypes, src->attrs);
        for (const Value& v : src->operands) {
            Value nv;
            if (v.isBlockArg() || !v.op) {
                // 形参の block argument 等を直接掴む op は inline しない
                // （支配関係が保てない）。本体は xyo.arg 経由のはず。
                failed = true;
                break;
            }
            auto it = clonedResult.find(v.op);
            if (it == clonedResult.end()) {
                // callee 外で定義された値を掴んでいる = 支配関係が
                // 壊れる可能性があるので inline しない。
                failed = true;
                break;
            }
            nv = it->second;
            c->operands.push_back(nv);
        }
        if (failed) break;
        c->parent = &b;
        inserted.push_back(c);
        if (!src->resultTypes.empty()) clonedResult[src] = c->result(0);
    }
    if (failed) return false;  // 複製した op は arena 残りだが未挿入なので無害
    // call の位置へ挿入して call を除去。
    std::vector<Op*> out;
    out.reserve(b.ops.size() + inserted.size());
    for (size_t i = 0; i < b.ops.size(); ++i) {
        if (i == callIdx) {
            for (Op* c : inserted) out.push_back(c);
            continue;  // call 自体は落とす
        }
        out.push_back(b.ops[i]);
    }
    b.ops = std::move(out);
    return true;
}

} // namespace

uint64_t inlineSmallProcedures(Module& m) {
    uint64_t total = 0;
    for (int round = 0; round < 32; ++round) {
        // 適格 callee 表を作り直す（inline で形状が変わる）。
        std::unordered_map<std::string, size_t> eligible;
        for (auto& f : m.functions()) {
            size_t n = 0;
            if (inlinableCallee(f, &n)) eligible.emplace(f.name, n);
        }
        bool progress = false;
        std::vector<Block*> blocks;
        collectBlocks(m, &blocks);
        for (Block* b : blocks) {
            for (size_t i = 0; i < b->ops.size(); ++i) {
                Op* op = b->ops[i];
                if (op->name != "xyo.call") continue;
                if (!op->resultTypes.empty()) continue;  // reporter は対象外
                if (op->attrInt("rec") != 0) continue;
                const std::string calleeName(op->attrStr("callee"));
                auto it = eligible.find(calleeName);
                if (it == eligible.end()) continue;
                Module::Function* callee = m.function(calleeName);
                if (!callee) continue;
                // 関数サイズの爆発抑制: callsite を含む関数の op 総数が
                // 閾値を超えていたらそれ以上は膨らませない。
                Module::Function* ownerFn = nullptr;
                for (auto& f : m.functions()) {
                    if (!f.body) continue;
                    bool hit = false;
                    std::function<void(Block&)> find = [&](Block& fb) {
                        if (hit) return;
                        if (&fb == b) { hit = true; return; }
                        for (Op* fo : fb.ops) {
                            if (hit) return;
                            for (auto& r : fo->regions)
                                if (r)
                                    for (auto& rb : r->blocks) find(*rb);
                        }
                    };
                    find(*f.body);
                    if (hit) { ownerFn = &f; break; }
                }
                if (!ownerFn) continue;
                static const size_t kMaxFnOps = [] {
                    const char* e = std::getenv("XYO_MLIR_INLINE_FMAX");
                    return e ? static_cast<size_t>(std::atoi(e)) : size_t{2500};
                }();
                if (countOpsInBlockTree(*ownerFn->body) + it->second > kMaxFnOps)
                    continue;
                if (!inlineOneCall(m, *b, i, *callee)) continue;
                // 複製された本体は call を含まない（callee 適格条件）
                // ので index を巻き戻す必要はない。
                progress = true;
                ++total;
            }
        }
        if (!progress) break;
    }
    return total;
}

void promoteNumericLoopVars(Module& m, PassStats* stats) {
    // ループ op を見つけたら、その本体を書き換える。書き換えは同じ
    // block の op 列を変更するので、いったん対象を集めてから処理する。
    struct Target {
        Block* parent;
        size_t index;
        Op* loop;
    };
    std::vector<Target> targets;
    walkBlocks(m, [&](Block& b) {
        for (size_t i = 0; i < b.ops.size(); ++i)
            if (b.ops[i]->name == "xyo.repeat" ||
                b.ops[i]->name == "xyo.while")
                targets.push_back({&b, i, b.ops[i]});
    });
    // 昇格は 2 段階。
    //  1) 本体に入れ子ループを持つループを、外側から順に昇格する。
    //     入れ子はまだ昇格前（実メモリを読み書きする形）なので、
    //     「入る前に spill / 抜けたら reload」で安全に包める。
    //  2) 残りは従来どおり内側から（index のずれを避けるため後ろから）。
    // 1) を分けるのは、外側優先にすると他のループの昇格順まで変わって
    // しまい、無関係なベンチが動くため。
    auto tryPromote = [&](Target& t, bool nestedOnly) -> bool {
        Op* loop = t.loop;
        const bool whileLoop = loop->name == "xyo.while";
        if (loop->regions.size() != (whileLoop ? 2u : 1u)) return false;
        Region* r = loop->region(whileLoop ? 1 : 0);
        if (!r || r->blocks.size() != 1) return false;
        Block* body = r->entry();
        if (body->ops.empty() || body->ops.back()->name != "xyo.yield")
            return false;
        if (nestedOnly && !bodyHasPlainNestedLoop(*body)) return false;
        size_t index = 0;
        bool found = false;
        for (size_t k = 0; k < t.parent->ops.size(); ++k) {
            if (t.parent->ops[k] != loop) continue;
            index = k;
            found = true;
            break;
        }
        if (!found) return false;  // 外側の書き換えで消えた
        Promoter p{m, *t.parent, index, loop, *body, {}, {}, {}, stats};
        p.run();
        return true;
    };
    std::vector<bool> done(targets.size(), false);
    if (nestedLoopEnabled()) {
        for (size_t i = 0; i < targets.size(); ++i)
            done[i] = tryPromote(targets[i], /*nestedOnly=*/true);
    }
    for (size_t i = targets.size(); i-- > 0;) {
        if (done[i]) continue;
        tryPromote(targets[i], /*nestedOnly=*/false);
    }
}


// ============================================ 定数ループのコンパイル時評価 ====
//
// warp repeat の本体が純粋（整数・比較・選択のみ）で、反復回数と本体が
// 読む変数の値がコンパイル時に確定しているなら、ループをその場で解釈
// 実行して最終値を定数に置き換える。legacy codegen の「線形本体を閉形式に
// 畳む」最適化と同じ効果を、SSA 上の定数解釈として一般に得る。
// 意味論は厳密: 反復回数は実行時と同じ数え方（remaining >= 0.5 を 1 ずつ
// 減算）で求め、各 op は実行時ヘルパと同一関数で評価する。
// warp ループに限る（非 warp は毎反復 yield する意味論があるため）。

namespace {

/// 解釈できる op か（値計算のみ・副作用なし・region なし）。
bool interpOp(const Op& op) {
    static const std::unordered_set<std::string> kOk = {
        "xyo.const",   "xyo.const.f64", "xyo.getvar",  "xyo.setvar",
        "xyo.add",     "xyo.sub",       "xyo.mul",     "xyo.div",
        "xyo.mod",     "xyo.round",     "xyo.to_num",  "xyo.from_num",
        "xyo.lt",      "xyo.gt",        "xyo.eq",      "xyo.truthy",
        "xyo.and",     "xyo.or",        "xyo.not",     "xyo.select",
        "xyo.band",    "xyo.bor",       "xyo.bnot",
        "xyo.cmp.f",   "xyo.box.f",     "xyo.boolval", "xyo.num_ok",
        "xyo.loop_yield", "xyo.yield",  "xyo.warp_yield",
        "xyo.condition",  "xyo.for_each", "xyo.join", "xyo.if",
        // matpow.try はコンパイル時評価では常に「未適用（false）」とみなし、
        // 同じ意味論の逐次フォールバック側を解釈して定数畳み込みする。
        "xyo.matpow.try",
    };
    return kOk.count(op.name) != 0;
}

Block* constLoopBody(const Op& op) {
    if (op.name == "xyo.repeat" || op.name == "xyo.for_each" ||
        op.name == "xyo.forever")
        return op.regions.empty() || !op.region(0) ? nullptr
                                                   : op.region(0)->entry();
    if (op.name == "xyo.while")
        return op.regions.size() < 2 || !op.region(1) ? nullptr
                                                      : op.region(1)->entry();
    return nullptr;
}

/// 静的に warp と分かるループだけをコンパイル時評価してよい。
/// repeat/while は frontend が warp 属性を付ける。for_each は属性を持たない
/// 既存 IR があるため、本体終端の warp 付き loop_yield も証拠として見る。
bool staticallyWarpLoop(const Op& op) {
    if (op.attrInt("warp") != 0) return true;
    Block* body = constLoopBody(op);
    if (!body) return false;
    for (Op* inner : body->ops) {
        if (inner->name == "xyo.warp_yield") return true;
        if (inner->name == "xyo.loop_yield" && inner->attrInt("warp") != 0)
            return true;
    }
    return false;
}

/// 本体の読み書きを集める。解釈不能なら false。
bool scanInterpBody(Block& b, std::unordered_set<std::string>* reads,
                    std::unordered_set<std::string>* writes, int depth = 0,
                    std::unordered_map<std::string, Op*>* numeric = nullptr) {
    if (depth > 6) return false;
    for (Op* op : b.ops) {
        if (numeric) {
            // Before region selection: only unpromoted, scalar operations.
            if (op->name == "xyo.join" || op->name == "xyo.matpow.try" ||
                op->name == "xyo.for_each" || op->name == "xyo.warp_yield" ||
                op->resultTypes.size() > 1) return false;
            if (op->name == "xyo.mathop" && op->attrInt("op", -1) >= 0 &&
                op->attrInt("op") <= 3 && op->regions.empty()) continue;
            if (op->name == "xyo.setvar" || op->name == "xyo.getvar") {
                const std::string id(op->attrStr("id"));
                if (id.empty()) return false;
                auto [it, inserted] = numeric->emplace(id, op);
                if (!inserted && it->second->attrStr("name") != op->attrStr("name"))
                    return false;
                if (op->name == "xyo.setvar") it->second = op;
            }
        }
        // 入れ子の定数ループ・if は再帰的に解釈できる。
        if (op->name == "xyo.if") {
            if (op->regions.size() != 2) return false;
            for (auto& r : op->regions) {
                if (!r || r->blocks.size() != 1) return false;
                if (!scanInterpBody(*r->entry(), reads, writes, depth + 1, numeric))
                    return false;
            }
            continue;
        }
        if (op->name == "xyo.repeat" || op->name == "xyo.while") {
            if (!staticallyWarpLoop(*op)) return false;
            if (op->regions.empty()) return false;
            for (auto& r : op->regions) {
                if (!r || r->blocks.size() != 1) return false;
                if (!scanInterpBody(*r->entry(), reads, writes, depth + 1, numeric))
                    return false;
            }
            continue;
        }
        if (!interpOp(*op)) return false;
        if (!op->regions.empty()) return false;
        if (op->name == "xyo.getvar")
            reads->insert(std::string(op->attrStr("id")));
        else if (op->name == "xyo.setvar") {
            if (op->operands.empty()) return false;
            writes->insert(std::string(op->attrStr("id")));
        }
    }
    return true;
}

/// 定数オペランドを実行時と同じ数値化で評価する（文字列定数も含む。
/// SStr は pinner が保持するのでコンパイル時に読んでも安全）。
bool interpFiniteConst(const Value& v, double* out) {
    uint64_t bits = 0;
    if (!v.op || !constBits(v.op, &bits)) return false;
    const double d = xyo_to_num(bits);
    if (!std::isfinite(d)) return false;
    *out = d;
    return true;
}

/// 実行時と同じ反復回数。非有限・巨大なら -1。
int64_t repeatTripCount(double c) {
    if (!std::isfinite(c) || c > 1e9) return -1;
    if (c < 0.5) return 0;
    // remaining を 1 ずつ減らし >= 0.5 の間実行 = floor(c + 0.5)
    return static_cast<int64_t>(std::floor(c + 0.5));
}

struct ConstInterp {
    bool ok = true;
    /// 畳み込み中に連結で作った総文字数（コンパイル時間の暴走防止）。
    uint64_t concatBytes = 0;
    std::unordered_map<std::string, uint64_t> vars;

    bool has(const std::string& id) const { return vars.count(id) != 0; }
    uint64_t get(const std::string& id) {
        auto it = vars.find(id);
        if (it == vars.end()) {
            ok = false;
            return 0;
        }
        return it->second;
    }
    void set(const std::string& id, uint64_t bits) { vars[id] = bits; }

    // SSA results are snapshots: a getvar used after a store still denotes
    // the old value. Never replay an expression tree at each use (which also
    // makes a shared DAG exponential despite the instruction budget).
    std::unordered_map<const Op*, uint64_t> values;
    uint64_t valueOf(Op& op) {
        if (op.name == "xyo.const" || op.name == "xyo.const.f64")
            return evalOp(op);
        auto it = values.find(&op);
        if (it != values.end()) return it->second;
        ok = false; // captured non-constant or missing definition
        return 0;
    }

    uint64_t evalOp(Op& op) {
        const OpName& n = op.name;
        auto arg = [&](size_t i) {
            if (i >= op.operands.size() || !op.operands[i].op) {
                ok = false;
                return uint64_t{0};
            }
            return valueOf(*op.operands[i].op);
        };
        if (n == "xyo.const") {
            uint64_t bits = 0;
            if (!constBits(&op, &bits)) {
                ok = false;
                return 0;
            }
            return bits;
        }
        if (n == "xyo.const.f64") {
            const Attr* a = op.attr("d");
            if (!a || !a->isDouble()) {
                ok = false;
                return 0;
            }
            return xyo_num(a->d);
        }
        if (n == "xyo.getvar") return get(std::string(op.attrStr("id")));
        if (n == "xyo.add") return xyo_add(arg(0), arg(1));
        if (n == "xyo.sub") return xyo_sub(arg(0), arg(1));
        if (n == "xyo.mul") return xyo_mul(arg(0), arg(1));
        if (n == "xyo.div") return xyo_div(arg(0), arg(1));
        if (n == "xyo.mod") return xyo_mod(arg(0), arg(1));
        if (n == "xyo.mathop") {
            const double x = xyo_to_num(arg(0));
            switch (op.attrInt("op", -1)) {
            case 0: return xyo_num(std::fabs(x));
            case 1: return xyo_num(std::floor(x));
            case 2: return xyo_num(std::ceil(x));
            case 3: return xyo_num(std::sqrt(x));
            default: ok = false; return 0;
            }
        }
        if (n == "xyo.round") return xyo_num(xyo_round(xyo_to_num(arg(0))));
        if (n == "xyo.to_num") return xyo_num(xyo_to_num(arg(0)));
        if (n == "xyo.from_num") return xyo_num(xyo_to_num(arg(0)));
        if (n == "xyo.lt") return xyo_lt(arg(0), arg(1)) ? xyo::mir::val::kTrue
                                                         : xyo::mir::val::kFalse;
        if (n == "xyo.gt") return xyo_gt(arg(0), arg(1)) ? xyo::mir::val::kTrue
                                                         : xyo::mir::val::kFalse;
        if (n == "xyo.eq") return xyo_eq(arg(0), arg(1)) ? xyo::mir::val::kTrue
                                                         : xyo::mir::val::kFalse;
        if (n == "xyo.truthy")
            return xyo_truthy(arg(0)) ? xyo::mir::val::kTrue : xyo::mir::val::kFalse;
        if (n == "xyo.and" || n == "xyo.or" || n == "xyo.not" ||
            n == "xyo.band" || n == "xyo.bor" || n == "xyo.bnot") {
            const bool a = xyo_truthy(arg(0)) != 0;
            if (n == "xyo.not" || n == "xyo.bnot")
                return a ? xyo::mir::val::kFalse : xyo::mir::val::kTrue;
            const bool c = xyo_truthy(arg(1)) != 0;
            const bool r = (n == "xyo.and" || n == "xyo.band") ? (a && c)
                                                               : (a || c);
            return r ? xyo::mir::val::kTrue : xyo::mir::val::kFalse;
        }
        if (n == "xyo.select") {
            const bool c = arg(0) == xyo::mir::val::kTrue;
            return c ? arg(1) : arg(2);
        }
        if (n == "xyo.cmp.f") {
            const int64_t pred = op.attrInt("pred");
            const double a = xyo_to_num(arg(0));
            const double c = xyo_to_num(arg(1));
            bool r = false;
            switch (pred) {
            case 0: r = a < c; break;
            case 1: r = a > c; break;
            case 2: r = a <= c; break;
            case 3: r = a >= c; break;
            case 4: r = a == c; break;
            case 5: r = a != c; break;
            default: ok = false; return 0;
            }
            return r ? xyo::mir::val::kTrue : xyo::mir::val::kFalse;
        }
        if (n == "xyo.box.f") {
            const double d = xyo_to_num(arg(0));
            return xyo_num(d);
        }
        if (n == "xyo.boolval") return arg(0);
        if (n == "xyo.num_ok") {
            const uint64_t bits = arg(0);
            const double d = xyo_to_num(bits);
            const bool r = bits < static_cast<uint64_t>(xyo::mir::val::kNan) && d == d;
            return r ? xyo::mir::val::kTrue : xyo::mir::val::kFalse;
        }
        if (n == "xyo.join") {
            // 文字列連結。結果が長すぎる場合は畳まない（コンパイル時間と
            // メモリの保護）。実行時と同じヘルパで評価する。
            const uint64_t a = arg(0);
            const uint64_t b = arg(1);
            if (!ok) return 0;
            const uint64_t r = xyo_join(a, b);
            // スタンドアロン既定フックは非空結果を確保できないため
            // kUndefined を番兵として返す。番兵を見たら畳み込みを諦める
            // （bogus な定数を埋め込まない）。
            if (r == xyo::mir::val::kUndefined) {
                ok = false;
                return 0;
            }
            if (!xyo::mir::val::isStringBits(r)) {
                if (foldDebug())
                    std::fprintf(stderr,
                                 "[fold] join not string a=%llx b=%llx r=%llx\n",
                                 (unsigned long long)a,
                                 (unsigned long long)b,
                                 (unsigned long long)r);
                ok = false;
                return 0;
            }
            // opaque なヒープ文字列はホストフックが解釈できる場合のみ
            // 畳み込む。ヒープ文字列の長さはランタイム SStr レイアウトに
            // 依存するためここでは読めない。ホストフックの結果は既に
            // 確保済みの値なので、長さ予算は空文字列（len=0）として扱う。
            if (isOpaqueHeapString(r) &&
                getEvalHooks().int_literal_bits == nullptr) {
                ok = false;
                return 0;
            }
            const uint32_t len = 0;
            concatBytes += len;
            if (len > 1u << 20 || concatBytes > 2ull * 1024u * 1024u * 1024u) {
                if (foldDebug())
                    std::fprintf(stderr,
                                 "[fold] concat budget: len=%u total=%llu\n",
                                 len, (unsigned long long)concatBytes);
                ok = false;
                return 0;
            }
            return r;
        }
        if (n == "xyo.matpow.try") {
            // Choose the sequential fallback during compile-time evaluation.
            // The fallback is always semantically equivalent and lets the
            // surrounding constant loop / matpow wrapper fold completely.
            return xyo::mir::val::kFalse;
        }
        if (n == "xyo.loop_yield" || n == "xyo.warp_yield" ||
            n == "xyo.yield" || n == "xyo.condition")
            return 0;  // 値に影響しない
        if (foldDebug())
            std::fprintf(stderr, "[fold] unknown op in interp: %s\n",
                         n.c_str());
        ok = false;
        return 0;
    }

    /// ブロック（と入れ子の定数ループ）を解釈実行する。budget は評価回数の
    /// 上限で、超えたら ok=false（コンパイル時間の暴走を防ぐ）。
    void runBlock(Block& b, uint64_t* budget) {
        for (Op* op : b.ops) {
            if (!ok) return;
            if (*budget == 0) {
                ok = false;
                return;
            }
            --*budget;
            const OpName& n = op->name;
            if (n == "xyo.if") {
                if (op->regions.size() != 2 || op->operands.empty() ||
                    !op->operands[0].op) {
                    ok = false;
                    return;
                }
                const bool go =
                    valueOf(*op->operands[0].op) == xyo::mir::val::kTrue;
                if (!ok) return;
                runBlock(*op->region(go ? 0 : 1)->entry(), budget);
                continue;
            }
            if (n == "xyo.for_each") {
                // 1..VALUE を数値ループとして解釈する（変数は都度 set）。
                Block* fbody =
                    op->regions.empty() || !op->region(0)->entry()
                        ? nullptr
                        : op->region(0)->entry();
                double count = 0;
                if (!fbody || op->operands.empty() ||
                    !interpFiniteConst(op->operands[0], &count)) {
                    ok = false;
                    return;
                }
                const std::string id(op->attrStr("id"));
                const double lim = std::ceil(count);
                for (double i = 1; i <= lim; ++i) {
                    set(id, xyo_num(i));
                    runBlock(*fbody, budget);
                    if (!ok || *budget == 0) {
                        ok = false;
                        return;
                    }
                }
                continue;
            }
            if (n == "xyo.repeat") {
                Block* body =
                    op->regions.empty() || !op->region(0)->entry()
                        ? nullptr
                        : op->region(0)->entry();
                double c = 0;
                if (!body || op->operands.empty() ||
                    !interpFiniteConst(op->operands[0], &c)) {
                    ok = false;
                    return;
                }
                const int64_t trip = repeatTripCount(c);
                if (trip < 0) {
                    ok = false;
                    return;
                }
                for (int64_t t = 0; t < trip && ok; ++t) {
                    runBlock(*body, budget);
                    if (*budget == 0) {
                        ok = false;
                        return;
                    }
                }
                continue;
            }
            if (n == "xyo.while") {
                Block* cond =
                    op->regions.size() > 0 && op->region(0)
                        ? op->region(0)->entry()
                        : nullptr;
                Block* body =
                    op->regions.size() > 1 && op->region(1)
                        ? op->region(1)->entry()
                        : nullptr;
                if (!cond || !body) {
                    ok = false;
                    return;
                }
                for (;;) {
                    runBlock(*cond, budget);
                    if (!ok) return;
                    Op* term = cond->lastOp();
                    if (!term || term->name != "xyo.condition" ||
                        term->operands.empty() || !term->operands[0].op) {
                        ok = false;
                        return;
                    }
                    const bool go = valueOf(*term->operands[0].op) ==
                                    xyo::mir::val::kTrue;
                    if (!ok) return;
                    if (!go) break;
                    runBlock(*body, budget);
                    if (!ok || *budget == 0) {
                        ok = false;
                        return;
                    }
                }
                continue;
            }
            if (n == "xyo.setvar") {
                if (op->operands.empty() || !op->operands[0].op) {
                    if (foldDebug())
                        std::fprintf(stderr, "[fold] setvar no operand\n");
                    ok = false;
                    return;
                }
                const uint64_t v = valueOf(*op->operands[0].op);
                if (!ok) return;
                set(std::string(op->attrStr("id")), v);
                continue;
            }
            if (n == "xyo.yield" || n == "xyo.loop_yield" ||
                n == "xyo.warp_yield" || n == "xyo.condition")
                continue;
            if (n == "xyo.const" || n == "xyo.const.f64") continue;
            values[op] = evalOp(*op);
        }
    }
};

}  // namespace

// Run before native regions consume straight-line initializers. Unlike the
// late pass, this accepts temporaries initialized *inside* a loop: a read of
// an unknown value aborts the entire trial, including any preceding stores.
uint64_t foldNumericWarpLoops(Module& m) {
    uint64_t remaining = 2000000, folded = 0;
    walkBlocks(m, [&](Block& block) {
        struct Initial { uint64_t bits; std::string_view name; };
        std::unordered_map<std::string, Initial> known;
        for (size_t i = 0; i < block.ops.size() && remaining; ) {
            Op* op = block.ops[i];
            if (op->name == "xyo.setvar" && op->operands.size() == 1) {
                const std::string id(op->attrStr("id"));
                Op* rhs = op->operands[0].op;
                uint64_t bits;
                if (rhs && rhs->name == "xyo.const" && constBits(rhs, &bits))
                    known[id] = {bits, op->attrStr("name")};
                else
                    known.erase(id);
                ++i;
                continue;
            }
            if ((op->name != "xyo.repeat" && op->name != "xyo.while") ||
                !op->resultTypes.empty() || !staticallyWarpLoop(*op)) {
                if (!isPure(op->name) && !isReadOnly(op->name)) known.clear();
                ++i;
                continue;
            }
            Block trial;
            trial.ops.push_back(op);
            std::unordered_set<std::string> reads, writes;
            std::unordered_map<std::string, Op*> refs;
            ConstInterp in;
            if (!scanInterpBody(trial, &reads, &writes, 0, &refs) || writes.empty()) {
                known.clear();
                ++i;
                continue;
            }
            for (const auto& id : reads) {
                auto it = known.find(id);
                if (it != known.end() && it->second.name == refs.at(id)->attrStr("name"))
                    in.set(id, it->second.bits);
            }
            const uint64_t limit = std::min<uint64_t>(remaining, 500000);
            uint64_t budget = limit;
            in.runBlock(trial, &budget);
            remaining -= limit - budget;
            std::vector<Op*> replacement;
            if (in.ok) {
                for (const auto& id : writes) {
                    auto it = in.vars.find(id);
                    if (it == in.vars.end()) continue; // zero trips or untaken branch
                    const auto bits = it->second;
                    if (!isNumericBits(bits) && !xyo::mir::val::isBoolBits(bits) &&
                        !canPinHeapString(bits)) {
                        in.ok = false;
                        break;
                    }
                }
            }
            if (!in.ok) {
                known.clear();
                ++i;
                continue;
            }
            for (const auto& id : writes) {
                auto it = in.vars.find(id);
                if (it == in.vars.end()) continue;
                const auto bits = it->second;
                auto* ref = refs.at(id);
                if (canPinHeapString(bits)) m.pinnedStrings.push_back(heapStringPtr(bits));
                auto* c = m.create("xyo.const", {}, {Type::value()},
                                   {{"bits", Attr::integer(static_cast<int64_t>(bits))}});
                auto* store = m.create("xyo.setvar", {c->result()}, {}, ref->attrs);
                c->parent = store->parent = &block;
                replacement.push_back(c);
                replacement.push_back(store);
                known[id] = {bits, ref->attrStr("name")};
            }
            if (foldDebug())
                std::fprintf(stderr, "[fold] early %s work=%llu stores=%zu\n",
                             op->name.c_str(), (unsigned long long)(limit-budget),
                             replacement.size()/2);
            auto pos = block.ops.erase(block.ops.begin() + i);
            block.ops.insert(pos, replacement.begin(), replacement.end());
            i += replacement.size();
            ++folded;
        }
    });
    return folded;
}

uint64_t foldConstantRepeatLoops(Module& m) {
    uint64_t folded = 0;
    walkBlocks(m, [&](Block& top) {
        std::unordered_map<std::string, uint64_t> known;
        for (size_t i = 0; i < top.ops.size();) {
            Op* op = top.ops[i];
            if (op->name == "xyo.setvar" && !op->operands.empty()) {
                const std::string id(op->attrStr("id"));
                uint64_t bits = 0;
                // 文字列定数も実行時と同じ数値化で扱えるので記録する
                // （fractch 由来の数値は文字列で来る）。SStr は pinner が
                // 保持しており、コンパイル時参照は安全。
                if (op->operands[0].op &&
                    op->operands[0].op->name == "xyo.const" &&
                    constBits(op->operands[0].op, &bits))
                    known[id] = bits;
                else
                    known.erase(id);
                ++i;
                continue;
            }
            // scratch_build の matpow ラッパ:
            //   %t = xyo.matpow.try(args...)
            //   xyo.if(%t) { empty } else { 元の逐次ループ }
            // コンパイル時評価では matpow 未適用（false）を選び、else 側の
            // 逐次ループを現在の known で畳み込む。畳めるなら matpow 呼び出し
            // ごと定数代入へ置換し、畳めない（状態が動的）なら残して
            // ランタイムの matpow に任せる。
            if (op->name == "xyo.matpow.try" && i + 1 < top.ops.size() &&
                top.ops[i + 1]->name == "xyo.if") {
                Op* ifop = top.ops[i + 1];
                Block* th = nullptr;
                Block* el = nullptr;
                if (ifop->regions.size() == 2 && ifop->region(0) &&
                    ifop->region(1) &&
                    ifop->region(0)->entry() && ifop->region(1)->entry()) {
                    th = ifop->region(0)->entry();
                    el = ifop->region(1)->entry();
                }
                bool thenEmpty = th != nullptr;
                if (th) {
                    for (Op* o : th->ops) {
                        if (o->name != "xyo.yield" &&
                            o->name != "xyo.condition" &&
                            o->name != "func.return") {
                            thenEmpty = false;
                            break;
                        }
                    }
                }
                const bool consumesTry =
                    ifop->operands.size() >= 1 &&
                    ifop->operands[0].op == op;
                if (el && thenEmpty && consumesTry) {
                    std::unordered_set<std::string> wreads, writes;
                    if (scanInterpBody(*el, &wreads, &writes)) {
                        bool allKnown = true;
                        for (const std::string& id : wreads)
                            if (!known.count(id)) {
                                allKnown = false;
                                break;
                            }
                        if (allKnown) {
                            ConstInterp win;
                            win.vars = known;
                            uint64_t wbudget = 4000000;
                            win.runBlock(*el, &wbudget);
                            bool emitOk = win.ok;
                            if (emitOk) {
                                for (const std::string& id : writes) {
                                    auto it = win.vars.find(id);
                                    if (it == win.vars.end()) continue;
                                    const uint64_t vb = it->second;
                                    if (xyo::mir::val::isNumberBits(vb) ||
                                        xyo::mir::val::isBoolBits(vb))
                                        continue;
                                    if (canPinHeapString(vb)) continue;
                                    emitOk = false;
                                    break;
                                }
                            }
                            if (emitOk) {
                                std::vector<Op*> repl;
                                for (const std::string& id : writes) {
                                    auto it = win.vars.find(id);
                                    if (it == win.vars.end()) continue;
                                    const uint64_t cvb = it->second;
                                    if (canPinHeapString(cvb))
                                        m.pinnedStrings.push_back(heapStringPtr(cvb));
                                    Op* c = m.create(
                                        "xyo.const", {}, {Type::value()},
                                        {{"bits", Attr::integer(
                                              static_cast<int64_t>(it->second))}});
                                    c->parent = &top;
                                    Op* st = m.create(
                                        "xyo.setvar", {c->result(0)}, {},
                                        {{"id", Attr::str(id)},
                                         {"name", Attr::str(id)}});
                                    st->parent = &top;
                                    repl.push_back(c);
                                    repl.push_back(st);
                                    known[id] = it->second;
                                }
                                top.ops.erase(top.ops.begin() +
                                              static_cast<ptrdiff_t>(i),
                                              top.ops.begin() +
                                              static_cast<ptrdiff_t>(i + 2));
                                for (size_t k = 0; k < repl.size(); ++k)
                                    top.ops.insert(
                                        top.ops.begin() +
                                            static_cast<ptrdiff_t>(i + k),
                                        repl[k]);
                                i += repl.size();
                                ++folded;
                                continue;
                            }
                        }
                    }
                    known.clear();
                    i += 2;
                    continue;
                }
            }
            const bool harmless = dialect::isPure(op->name) ||
                                  dialect::isReadOnly(op->name) ||
                                  op->name == "xyo.yield" ||
                                  op->name == "xyo.loop_yield" ||
                                  op->name == "xyo.warp_yield" ||
                                  op->name == "xyo.condition" ||
                                  op->name == "func.return";
            const bool isLoop = op->name == "xyo.repeat" ||
                                op->name == "xyo.while" ||
                                op->name == "xyo.for_each";
            if (!isLoop || !staticallyWarpLoop(*op) || op->regions.empty()) {
                if (!harmless) known.clear();
                ++i;
                continue;
            }
            Block* body =
                op->name == "xyo.repeat" || op->name == "xyo.for_each"
                    ? (op->region(0) ? op->region(0)->entry() : nullptr)
                    : (op->regions.size() > 1 && op->region(1)
                           ? op->region(1)->entry()
                           : nullptr);
            if (!body) {
                known.clear();
                ++i;
                continue;
            }
            std::unordered_set<std::string> reads, writes;
            const bool scanOk = scanInterpBody(*body, &reads, &writes);
            // for_each の添字変数は各反復で値が決まるので既知扱いにする。
            // 本体で明示代入されなくてもループ自体が書く変数なので、畳んだ
            // 最終状態として必ず書き戻し対象へ入れる。
            if (op->name == "xyo.for_each") {
                const std::string indexId(op->attrStr("id"));
                reads.erase(indexId);
                if (!indexId.empty()) writes.insert(indexId);
            }
            if (foldDebug())
                std::fprintf(stderr,
                             "[fold] loop %s scan=%d reads=%zu writes=%zu known=%zu\n",
                             op->name.c_str(), (int)scanOk, reads.size(),
                             writes.size(), known.size());
            if (!scanOk) {
                known.clear();
                ++i;
                continue;
            }
            if (op->name == "xyo.while") {
                // 条件領域も解釈できることが前提。
                Block* cond = op->region(0) ? op->region(0)->entry()
                                            : nullptr;
                if (!cond || !scanInterpBody(*cond, &reads, &writes)) {
                    known.clear();
                    ++i;
                    continue;
                }
            }
            bool allKnown = true;
            for (const std::string& id : reads)
                if (!known.count(id)) allKnown = false;
            if (!allKnown) {
                if (foldDebug()) {
                    std::string miss;
                    for (const std::string& id : reads)
                        if (!known.count(id)) miss += id + " ";
                    std::fprintf(stderr, "[fold]   unknown: %s\n",
                                 miss.c_str());
                }
                known.clear();
                ++i;
                continue;
            }
            if (foldDebug()) {
                std::string bodyOps;
                for (Op* o : body->ops) bodyOps += o->name + " ";
                std::fprintf(stderr, "[fold]   body: %s\n", bodyOps.c_str());
            }
            ConstInterp in;
            in.vars = known;
            uint64_t budget = 4000000;
            if (op->name == "xyo.for_each") {
                double count = 0;
                if (!interpFiniteConst(op->operands[0], &count)) {
                    known.clear();
                    ++i;
                    continue;
                }
                const double lim = std::ceil(count);
                if (lim < 0 || lim > 200000 ||
                    static_cast<uint64_t>(lim) * (body->ops.size() + 1) >
                        2000000ULL) {
                    known.clear();
                    ++i;
                    continue;
                }
                const std::string vid(op->attrStr("id"));
                for (double t = 1; t <= lim && in.ok; t += 1.0) {
                    in.set(vid, xyo_num(t));
                    in.runBlock(*body, &budget);
                }
            } else if (op->name == "xyo.repeat") {
                double count = 0;
                if (!interpFiniteConst(op->operands[0], &count)) {
                    known.clear();
                    ++i;
                    continue;
                }
                const int64_t trip = repeatTripCount(count);
                if (trip < 0 || trip > 200000 ||
                    static_cast<uint64_t>(trip) * (body->ops.size() + 1) >
                        2000000ULL) {
                    known.clear();
                    ++i;
                    continue;
                }
                for (int64_t t = 0; t < trip && in.ok; ++t)
                    in.runBlock(*body, &budget);
            } else {
                in.runBlock(*op->region(1)->entry(), &budget);
                // while は条件評価を含めて解釈する（runBlock 内で処理）。
                Block* cond = op->region(0)->entry();
                Block* bodyB = op->region(1)->entry();
                // 上の runBlock(body) は 1 回だけなので、正しくは
                // while 全体を評価する必要がある。やり直す。
                in.vars = known;
                in.ok = true;
                for (;;) {
                    in.runBlock(*cond, &budget);
                    if (!in.ok) break;
                    Op* term = cond->lastOp();
                    if (!term || term->name != "xyo.condition" ||
                        term->operands.empty() || !term->operands[0].op) {
                        in.ok = false;
                        break;
                    }
                    const bool go =
                        in.valueOf(*term->operands[0].op) == xyo::mir::val::kTrue;
                    if (!in.ok) break;
                    if (!go) break;
                    in.runBlock(*bodyB, &budget);
                }
            }
            if (foldDebug()) {
                std::string vals;
                for (const std::string& id : writes) {
                    auto it = in.vars.find(id);
                    vals += id + "=" +
                            (it == in.vars.end()
                                 ? std::string("?")
                                 : std::to_string(xyo_to_num(it->second))) +
                            " ";
                }
                std::fprintf(stderr, "[fold]   interp ok=%d budget=%llu %s\n",
                             (int)in.ok, (unsigned long long)budget,
                             vals.c_str());
            }
            if (!in.ok) {
                known.clear();
                ++i;
                continue;
            }
            bool emitOk = true;
            for (const std::string& id : writes) {
                auto it = in.vars.find(id);
                if (it == in.vars.end()) continue;
                const uint64_t vb = it->second;
                if (xyo::mir::val::isNumberBits(vb) ||
                    xyo::mir::val::isBoolBits(vb))
                    continue;
                if (canPinHeapString(vb)) continue;
                emitOk = false;
            }
            if (!emitOk) {
                known.clear();
                ++i;
                continue;
            }
            std::vector<Op*> repl;
            for (const std::string& id : writes) {
                auto it = in.vars.find(id);
                if (it == in.vars.end()) continue;
                const uint64_t cvb = it->second;
                if (canPinHeapString(cvb))
                    m.pinnedStrings.push_back(heapStringPtr(cvb));
                Op* c = m.create("xyo.const", {}, {Type::value()},
                                 {{"bits", Attr::integer(
                                       static_cast<int64_t>(it->second))}});
                c->parent = &top;
                Op* st = m.create("xyo.setvar", {c->result(0)}, {},
                                  {{"id", Attr::str(id)},
                                   {"name", Attr::str(id)}});
                st->parent = &top;
                repl.push_back(c);
                repl.push_back(st);
                known[id] = it->second;
            }
            top.ops.erase(top.ops.begin() + static_cast<ptrdiff_t>(i));
            for (size_t k = 0; k < repl.size(); ++k)
                top.ops.insert(top.ops.begin() +
                                   static_cast<ptrdiff_t>(i + k), repl[k]);
            i += repl.size();
            ++folded;
        }
    });
    return folded;
}


/// transactional backend 向けの小さい LICM: ループ内でリストを書かず、
/// needle も loop invariant と証明できる list search を直前へ移す。
/// scratch-bench の `contains(list, 1001)` のような不変 full scan が
/// inner repeat の反復ごとに走るのを防ぐ。search 自体は副作用を持たない
/// ため 0-trip への移動は観測できないが、他 thread による書き込みと
/// 交錯しないことは atomic loop backend の契約に依存する。
uint64_t hoistInvariantListSearch(Module& m) {
    if (!m.atomicLoopBackend) return 0;

    auto isLoop = [](const std::string& n) {
        return n == "xyo.repeat" || n == "xyo.while" ||
               n == "xyo.repeat_until" || n == "xyo.until" ||
               n == "xyo.for_each";
    };
    auto isSearch = [](const std::string& n) {
        return n == "xyo.list.contains" || n == "xyo.list.itemnum" ||
               n == "xyo.list.itemnum.i";
    };
    auto isWrite = [](const std::string& n) {
        return n == "xyo.list.replace" || n == "xyo.list.replace.i" ||
               n == "xyo.list.add" || n == "xyo.list.insert" ||
               n == "xyo.list.delete" || n == "xyo.list.deleteall";
    };
    auto listId = [](const Value& v) -> std::string {
        if (!v.op || v.op->name != "xyo.list.ptr") return std::string();
        // SB3 の参照では id が本体で、name は表示用のスナップショットに
        // すぎない。rename 後の古い name が残っていても同じ list として
        // 衝突判定しなければ、書き込みをまたいだ hoist で古い結果を使う。
        return std::string(v.op->attrStr("id"));
    };

    std::vector<Op*> loops;
    walkBlocks(m, [&](Block& b) {
        for (Op* op : b.ops)
            if (isLoop(op->name)) loops.push_back(op);
    });

    uint64_t hoisted = 0;
    // walkBlocks は outer → inner の順なので、逆順にすると innermost から
    // outer へ段階的に出せる。
    for (auto li = loops.rbegin(); li != loops.rend(); ++li) {
        Op* loop = *li;
        Block* parent = loop->parent;
        if (!parent) continue;

        std::unordered_set<Op*> inside;
        std::vector<Op*> searches;
        std::unordered_set<std::string> writtenLists;
        bool unknownListWrite = false;
        bool unknownEffect = false;
        std::function<void(Block&)> scan = [&](Block& blk) {
            for (Op* op : blk.ops) {
                inside.insert(op);
                const OpName& n = op->name;
                if (isSearch(n) && op->operands.size() >= 2 &&
                    op->resultTypes.size() == 1)
                    searches.push_back(op);
                if (isWrite(n)) {
                    if (!op->operands.empty()) {
                        const std::string id = listId(op->operands[0]);
                        if (id.empty()) unknownListWrite = true;
                        else writtenLists.insert(id);
                    } else {
                        unknownListWrite = true;
                    }
                }
                // 手続き・host escape はリストを書き得るため保守的に止める。
                if (n == "xyo.call" || n == "xyo.compat.call" ||
                    n == "xyo.compat.get" || n == "xyo.direct" ||
                    n == "xyo.direct.get" || n == "xyo.parfor.try")
                    unknownEffect = true;
                for (auto& r : op->regions)
                    if (r)
                        for (auto& child : r->blocks) scan(*child);
            }
        };
        for (auto& r : loop->regions)
            if (r)
                for (auto& child : r->blocks) scan(*child);
        if (unknownEffect || unknownListWrite || searches.empty()) continue;

        auto loopIndex = [&] {
            auto it = std::find(parent->ops.begin(), parent->ops.end(), loop);
            return size_t(it - parent->ops.begin());
        };
        std::unordered_map<Op*, Value> remat;
        std::function<Value(const Value&)> materialize =
            [&](const Value& v) -> Value {
                if (!v.op) return Value{};
                if (!inside.count(v.op)) return v;
                if (auto it = remat.find(v.op); it != remat.end())
                    return it->second;
                const OpName& n = v.op->name;
                const bool cloneable =
                    n == "xyo.list.ptr" || cseEligible(*v.op) ||
                    n == "xyo.cmp.f" || n == "xyo.cmp.guarded" ||
                    n == "xyo.box.f";
                if (!cloneable || !v.op->regions.empty()) return Value{};
                std::vector<Value> operands;
                operands.reserve(v.op->operands.size());
                for (const Value& operand : v.op->operands) {
                    Value rv = materialize(operand);
                    if (!rv) return Value{};
                    operands.push_back(rv);
                }
                Op* cloned = m.create(n, operands, v.op->resultTypes,
                                      v.op->attrs);
                insertBefore(m, *parent, loopIndex(), cloned);
                Value out = cloned->result(v.index);
                remat[v.op] = out;
                return out;
            };

        for (Op* search : searches) {
            if (writtenLists.count(listId(search->operands[0]))) continue;
            Value ptr = materialize(search->operands[0]);
            Value needle = materialize(search->operands[1]);
            if (!ptr || !needle) continue;
            Op* clone = m.create(search->name, {ptr, needle},
                                 search->resultTypes, search->attrs);
            insertBefore(m, *parent, loopIndex(), clone);
            replaceAllUses(m, search, 0, clone->result(0));
            if (search->parent) eraseFromBlock(*search->parent, search);
            ++hoisted;
        }
    }
    return hoisted;
}

/// `to_num(list.item.i(ptr, idx))` が数値リストの読みなら、数値として直接
/// 読む `xyo.list.item.num.i` に融合する（タグ検査を消し、読みを 1 回にする）。
uint64_t fuseNumericListToNum(Module& m) {
    static const bool off = [] {
        const char* e = std::getenv("XYO_MLIR_NOFUSENUM");
        return e && e[0] == '1';
    }();
    if (off) return 0;
    const UseCounts uses(m);
    uint64_t fused = 0;
    std::vector<Op*> toErase;
    std::function<void(Block&)> scan = [&](Block& b) {
        for (Op* op : b.ops) {
            for (auto& r : op->regions)
                if (r)
                    for (auto& cb : r->blocks) scan(*cb);
            if (op->name != "xyo.to_num" || op->operands.size() != 1) continue;
            Op* src = op->operands[0].op;
            const bool intIdx = src && src->name == "xyo.list.item.i";
            const bool valIdx = src && src->name == "xyo.list.item";
            if (!src || (!intIdx && !valIdx) || src->operands.size() != 2 ||
                uses[src] != 1)
                continue;
            Op* lp = src->operands[0].op;
            if (!lp || lp->name != "xyo.list.ptr" || lp->attrInt("numeric") == 0)
                continue;
            op->name = intIdx ? "xyo.list.item.num.i" : "xyo.list.item.num";
            op->operands = src->operands;
            op->resultTypes = {Type::f64()};
            toErase.push_back(src);
            ++fused;
        }
    };
    for (auto& f : m.functions())
        if (f.body) scan(*f.body);
    if (!toErase.empty()) {
        std::unordered_set<Op*> dead(toErase.begin(), toErase.end());
        std::function<void(Block&)> remove = [&](Block& b) {
            for (size_t i = b.ops.size(); i-- > 0;) {
                if (dead.count(b.ops[i])) {
                    b.ops[i]->parent = nullptr;
                    b.ops.erase(b.ops.begin() + static_cast<ptrdiff_t>(i));
                    continue;
                }
                for (auto& r : b.ops[i]->regions)
                    if (r)
                        for (auto& cb : r->blocks) remove(*cb);
            }
        };
        for (auto& f : m.functions())
            if (f.body) remove(*f.body);
    }
    return fused;
}

/// Value 算術・比較のオペランドを数値（f64）へ昇格する。
/// 昇格ループの外（非昇格ループや直線コード）でも toNumber のタグ検査を
/// まとめて消す。数値と証明できた値だけを対象にし、失敗したら何もしない。
uint64_t promoteNumericArith(Module& m) {
    const UseCounts uses(m);
    auto numericListPtr = [&](const Value& v) {
        return v.op && v.op->name == "xyo.list.ptr" &&
               v.op->attrInt("numeric") != 0;
    };
    uint64_t rewritten = 0;
    std::function<void(Block&)> run = [&](Block& blk) {
        std::unordered_map<Op*, Value> f64Of;
        std::vector<Op*> out;
        for (Op* op : blk.ops) {
            for (auto& r : op->regions)
                if (r)
                    for (auto& cb : r->blocks) run(*cb);
            // オペランドを f64 へ。
            auto toF64 = [&](const Value& v, Value* outv) -> bool {
                if (!v.op) return false;
                if (v.type == Type::f64()) {
                    *outv = v;
                    return true;
                }
                auto mit = f64Of.find(v.op);
                if (mit != f64Of.end()) {
                    *outv = mit->second;
                    return true;
                }
                Op* o = v.op;
                if (o->name == "xyo.box.f" && !o->operands.empty()) {
                    *outv = o->operands[0];
                    return true;
                }
                if (o->name == "xyo.to_num") {
                    *outv = o->result(0);
                    return true;
                }
                double d = 0;
                if (o->name == "xyo.const") {
                    const Attr* a = o->attr("bits");
                    if (!a || !a->isInt()) return false;
                    const uint64_t cvBits =
                        static_cast<uint64_t>(a->i);
                    if (!xyo::mir::val::isNumberBits(cvBits)) return false;
                    d = xyo::mir::val::bitsToDoubleUnchecked(cvBits);
                } else if (o->name == "xyo.getvar" && m.numericVars.count(
                               std::string(o->attrStr("id")))) {
                    Op* t = m.create("xyo.to_num", {v}, {Type::f64()});
                    t->parent = &blk;
                    out.push_back(t);
                    *outv = t->result(0);
                    return true;
                } else if ((o->name == "xyo.list.item" ||
                            o->name == "xyo.list.item.i") &&
                           o->operands.size() == 2 &&
                           numericListPtr(o->operands[0]) && uses[o] == 1) {
                    o->name = o->name == "xyo.list.item.i"
                                  ? "xyo.list.item.num.i"
                                  : "xyo.list.item.num";
                    o->resultTypes = {Type::f64()};
                    *outv = o->result(0);
                    return true;
                } else {
                    return false;
                }
                Op* c = m.create("xyo.const.f64", {}, {Type::f64()},
                                 {{"d", Attr::real(d)}});
                c->parent = &blk;
                out.push_back(c);
                *outv = c->result(0);
                return true;
            };
            if (op->name == "xyo.add" || op->name == "xyo.sub" ||
                op->name == "xyo.mul" || op->name == "xyo.div" ||
                op->name == "xyo.mod") {
                if (op->operands.size() == 2) {
                    Value a, c;
                    const size_t mark = out.size();
                    if (toF64(op->operands[0], &a) &&
                        toF64(op->operands[1], &c)) {
                        Op* f = m.create(op->name + ".f", {a, c}, {Type::f64()});
                        f->parent = &blk;
                        out.push_back(f);
                        f64Of[op] = f->result(0);
                        op->name = "xyo.box.f";
                        op->operands = {f->result(0)};
                        op->resultTypes = {Type::value()};
                        op->attrs.clear();
                        ++rewritten;
                        out.push_back(op);
                        continue;
                    }
                    out.resize(mark);
                }
            }
            if (op->name == "xyo.cmp.guarded" &&
                op->operands.size() >= 4) {
                Value a, c;
                const size_t mark = out.size();
                if (toF64(op->operands[0], &a) &&
                    toF64(op->operands[1], &c)) {
                    op->name = "xyo.cmp.f";
                    op->operands = {a, c};
                    op->resultTypes = {Type::boolean()};
                    out.push_back(op);
                    ++rewritten;
                    continue;
                }
                out.resize(mark);
            }
            // ボックス比較の両辺が数値化できる場合はガード付き比較へ
            // 書き換える（既定 OFF の実験的パス。XYO_MLIR_CMPGUARD=1 で有効化）。
            // bubble 系ベンチで fixpoint（numericLists）と組み合わせると
            // 誤コンパイルするため既定では boxed のまま残す。A/B 用の
            // 旧フラグ XYO_MLIR_NOCMPGUARD=1 も無効化として残す。
            if ((op->name == "xyo.lt" || op->name == "xyo.gt" ||
                 op->name == "xyo.eq") &&
                op->operands.size() == 2) {
                static const bool enableCmpGuard = [] {
                    if (const char* e = std::getenv("XYO_MLIR_CMPGUARD"))
                        return e[0] == '1';
                    if (const char* e = std::getenv("XYO_MLIR_NOCMPGUARD"))
                        return !(e[0] == '1');
                    return false;
                }();
                if (enableCmpGuard) {
                    Value a, c;
                    const size_t mark = out.size();
                    if (toF64(op->operands[0], &a) &&
                        toF64(op->operands[1], &c)) {
                        // f64 化で producer を書き換えた場合
                        // （item→item.num）は box.f で bits を用意する
                        // （lowering は slow 側でのみ materialize する）。
                        // それ以外は元の boxed 値をそのまま使う。
                        auto bitsFor = [&](const Value& orig,
                                           const Value& fv) -> Value {
                            bool needBox = orig.type != Type::value();
                            if (!needBox && orig.op &&
                                !orig.op->resultTypes.empty() &&
                                orig.op->resultTypes[0] !=
                                    Type::value())
                                needBox = true;
                            if (needBox) {
                                Op* bx = m.create("xyo.box.f", {fv},
                                                  {Type::value()});
                                bx->parent = &blk;
                                out.push_back(bx);
                                return bx->result(0);
                            }
                            return orig;
                        };
                        Value ab = bitsFor(op->operands[0], a);
                        Value cb = bitsFor(op->operands[1], c);
                        const int64_t pred = op->name == "xyo.lt" ? 0
                                           : op->name == "xyo.gt" ? 1 : 4;
                        op->name = "xyo.cmp.guarded";
                        op->operands = {ab, cb, a, c};
                        op->attrs["pred"] = Attr::integer(pred);
                        out.push_back(op);
                        ++rewritten;
                        continue;
                    }
                    out.resize(mark);
                }
            }
            out.push_back(op);
        }
        blk.ops = std::move(out);
    };
    for (auto& f : m.functions())
        if (f.body) run(*f.body);
    return rewritten;
}

void runStandardPipeline(Module& m, PassStats* stats) {
    canonicalize(m, stats);
    cse(m, stats);
    dce(m, stats);
    // 定数 warp ループのコンパイル時評価（閉形式化）。昇格より先に。
    static const bool foldLoops = [] {
        const char* e = std::getenv("XYO_MLIR_NOCONSTLOOP");
        return !(e && e[0] == '1');
    }();
    if (foldLoops) {
        // 内側から順に畳めるよう、変化が無くなるまで繰り返す。
        uint64_t folded = 0;
        for (int round = 0; round < 4; ++round) {
            const uint64_t f = foldConstantRepeatLoops(m);
            folded += f;
            if (!f) break;
            canonicalize(m, stats);
            cse(m, stats);
            dce(m, stats);
        }
        if (stats) stats->folded += folded;
    }
    // デバッグ用の非常口（A/B 用）: XYO_MLIR_NOPROMOTE=1 で昇格を止める。
    const char* noPromote = std::getenv("XYO_MLIR_NOPROMOTE");
    if (!noPromote || noPromote[0] != '1')
        promoteNumericLoopVars(m, stats);
    fuseNumericListToNum(m);
    promoteNumericArith(m);
    hoistInvariantListSearch(m);
    // if 領域内の重複純粋式を親へ統合（昇格で生じた重複読み・再計算の除去）。
    // XYO_MLIR_NOHOIST=1 で無効化（A/B 用）。
    static const bool noHoist = [] {
        const char* e = std::getenv("XYO_MLIR_NOHOIST");
        return e && e[0] == '1';
    }();
    if (!noHoist) hoistIfDuplicates(m, stats);
    canonicalize(m, stats);
    // hoist 後に現れる直鎖の重複を除去（box 版の複製等）。
    // XYO_MLIR_NOPOSTCSE=1 で無効化（A/B 用）。
    static const bool noPostCse = [] {
        const char* e = std::getenv("XYO_MLIR_NOPOSTCSE");
        return e && e[0] == '1';
    }();
    if (!noPostCse) cse(m, stats);
    dce(m, stats);
}

} // namespace xyo::mir::dialect
