// xyo-cpp: matpow.cpp — 線形漸化式ループの検出器。
//
// 本体の set/change を「拡大状態ベクトル [v;1] の affine 変換」として
// 順に合成し、整数行列 (M, b) を作る。全て int64 の厳密演算（途中は
// xyo_i128 で範囲検査）で、非整数係数・非 affine 形は拒否する。
//
// 構造:
//   pass 0  本体で使われる全変数を先に登録して行列次元 k を固定する
//           （後から変数が増えると中間行列の次元がずれるため）。
//   pass 1  文列を affine 合成 → (k+1)x(k+1) 行列と文ノルム積 stmtBound。
//
// stmtBound（実行時の範囲証明に使う保守的上界）:
//   * set/change 文では「係数絶対和 + |定数|」がその文の L1 増大率。
//   * 内側 repeat（定数 t 回）を畳むときは内側文ノルム積の t 乗。
//   逐次評価の任意の文中間値 ≤ stmtBound × (ループ反復中の値の上界)
//   で押さえられる（文は順に適用される積変換なので）。
#include "matpow.hpp"
#include "xyo_mir/int128_compat.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <unordered_map>

#include "../core/cast.hpp"
#include "../core/jsnum.hpp"
#include "../core/sstr.hpp"
#include "../core/value.hpp"
#include "../model/blocks.hpp"

namespace xyo::jit {
namespace {

using i128 = xyo_i128;

constexpr int64_t kCap = kMatPowCoeffLimit;        // 係数・行列要素の上限
constexpr int64_t kBoundCap = int64_t(1) << 60;    // stmtBound の蓄積上限
constexpr int kMaxDepth = 4;                       // 内側 repeat の畳み込み深さ
constexpr int kMaxStmts = 512;                     // 展開後の文数上限

bool literalShadowOpcode(const std::string& op) {
    return op == "math_number" || op == "math_integer" ||
           op == "math_whole_number" || op == "math_positive_number" ||
           op == "math_angle" || op == "text";
}

bool capCheck(i128 v) { return v >= -i128(kCap) && v <= i128(kCap); }

/// TIMES が数値リテラル定数なら、ctlRepeat と同じ丸め（jsRound）後の
/// 反復数を返す（キャッシュした plan の事前計算に使う）。
bool literalTrip(const Block* tb, int64_t& trip) {
    if (!tb) return false;
    const std::string& op = tb->opcode;
    if (op != "math_number" && op != "math_integer" &&
        op != "math_whole_number" && op != "math_positive_number" &&
        op != "math_angle")
        return false;
    auto fit = tb->fields.find("NUM");
    if (fit == tb->fields.end()) return false;
    const double n = cast::toNumber(fit->second.value);
    if (!std::isfinite(n)) return false;
    const double r = jsnum::jsRound(n);
    if (!std::isfinite(r) || r < 0.0 || r > 4.0e15) return false;
    if (r != std::floor(r)) return false;
    trip = r == 0.0 ? 0 : int64_t(r);
    return true;
}

struct Aff {
    std::vector<i128> c;  // 状態変数係数（k 個、変数登録後に resize する）
    i128 k = 0;           // 定数項
    // 式木の任意の部分式が取り得る L1 係数ノルムの最大。最終式が
    // 代数的に恒等へ畳めても、途中の乗算ではもっと大きな値を評価する。
    // その中間値が 2^53 を超えると逐次実行は丸められるので、範囲証明へ
    // 最終形だけでなくこの peak を渡す必要がある。
    i128 peak = 0;
};

struct Analyzer {
    Blocks& blocks;
    MatPowPlan plan;
    std::unordered_map<std::string, int> index;
    // pass 0 で見付けた「ループ本体のどこかで書かれる」変数。
    // pass 1 の written は処理位置までの union なので、動的内側 repeat の
    // 回数変数が後続文で書かれる場合を判定するには使えない。
    std::vector<char> anyWritten;
    i128 stmtBound = 1;
    std::string why;
    int depth = 0;
    /// pass 0 では新規変数を登録、pass 1 では未登録変数を拒否する。
    bool collect = true;
    /// control_for_each のループ変数の添字（-1 = 通常の repeat/until/while）。
    /// モデルでは「反復中に見える値 - 1」を状態として持ち、data_variable の
    /// 読みを +1 の affine 式として扱う。
    int forEachVar = -1;
    /// mod 還元付き affine ループの検出状態。本体は affine 更新の列のあとに
    /// `set v to v % M` の還元列が並ぶ。modBase != 0 なら condKind == 4 の
    /// インタプリタ専用プランになる。
    int64_t modBase = 0;
    bool modPhase = false;
    bool sawInnerLoop = false;
    std::vector<char> modReduced;
    std::vector<char> modAffineWritten;

    int k() const { return int(plan.vars.size()); }

    bool bad(const std::string& msg) {
        if (why.empty()) why = msg;
        return false;
    }
    bool growBound(i128 f) {
        if (f < 1) f = 1;
        stmtBound *= f;
        return stmtBound <= i128(kBoundCap);
    }

    /// 変数を状態ベクトルへ登録（collect 時）/ 既存 index を返す。
    /// -1 = 拒否（匿名・上限・collect 後の新規出現）。
    int varIndex(const BlockField& f) {
        if (f.id.empty()) return -1;
        auto it = index.find(f.id);
        if (it != index.end()) return it->second;
        if (!collect || int(plan.vars.size()) >= kMatPowMaxVars) return -1;
        const int i = int(plan.vars.size());
        index.emplace(f.id, i);
        plan.vars.push_back(&f);
        plan.written.push_back(0);
        anyWritten.push_back(0);
        plan.postSrc.push_back(int32_t(i));  // 初期値の型を引き継ぐ
        return i;
    }

    const Block* inputBlock(const BlockInput& in) {
        const std::string& id = !in.block.empty() ? in.block : in.shadow;
        if (id.empty()) return nullptr;
        return blocks.getBlock(id);
    }

    // --- pass 0: 変数収集 -------------------------------------------------

    /// reporter 木に出てくる data_variable を全て登録する。
    /// 文の TARGET/入力ツリー両方を見る（内側 repeat も再帰）。
    void collectInputs(const Block* b) {
        if (!b) return;
        for (const auto& [name, in] : b->inputs.items) {
            (void)name;
            collectReporter(inputBlock(in));
        }
    }
    void collectReporter(const Block* b) {
        if (!b) return;
        if (b->opcode == "data_variable") {
            auto it = b->fields.find("VARIABLE");
            if (it != b->fields.end()) (void)varIndex(it->second);
        }
        for (const auto& [name, in] : b->inputs.items) {
            (void)name;
            collectReporter(inputBlock(in));
        }
    }
    /// 文鎖を先読みして変数を全部登録する（内側 repeat の本体も潜る）。
    void collectChain(const Block* head) {
        for (const Block* s = head; s;) {
            const std::string& op = s->opcode;
            if (op == "data_setvariableto" ||
                op == "data_changevariableby") {
                auto it = s->fields.find("VARIABLE");
                if (it != s->fields.end()) {
                    const int vi = varIndex(it->second);
                    if (vi >= 0) anyWritten[size_t(vi)] = 1;
                }
            }
            collectInputs(s);
            // control_* の SUBSTACK も一応潜る（repeat 以外は pass 1 で
            // 拒否されるが、変数登録だけなら害は無い）。
            for (const auto& [name, in] : s->inputs.items) {
                if (name.rfind("SUBSTACK", 0) != 0) continue;
                if (const Block* sh = blocks.getBlock(in.block))
                    collectChain(sh);
            }
            if (!s->next.empty()) s = blocks.getBlock(s->next);
            else s = nullptr;
        }
    }

    // --- pass 1: affine 式の走査 -----------------------------------------

    /// 式の係数絶対和 + |定数|（文中間値の増大率として使う）
    static i128 l1(const Aff& a) {
        i128 s = a.k < 0 ? -a.k : a.k;
        for (i128 x : a.c) s += x < 0 ? -x : x;
        return s;
    }
    static void notePeak(Aff& a) {
        const i128 v = l1(a);
        if (v > a.peak) a.peak = v;
    }
    static i128 maxPeak(const Aff& a, const Aff& b) {
        return a.peak > b.peak ? a.peak : b.peak;
    }

    /// reporter 式を affine 形へ。整数係数・整数定数のみ受理。
    bool affine(const BlockInput& in, Aff& out) {
        if (in.block.empty() && in.shadow.empty())
            return bad("empty input");
        out.c.assign(size_t(k()), i128(0));
        out.k = 0;
        return affineExpr(inputBlock(in), out);
    }
    bool affineInput(const Block* b, const char* name, Aff& out) {
        const BlockInput* in = b->inputs.find(name);
        if (!in) return bad(std::string("missing ") + name);
        if (!affine(*in, out)) return false;
        return true;
    }

    /// `set v to v % M`（v は同じ変数、M は正の整数リテラル）なら true で
    /// modOut に M を入れる。mod 還元検出はトップレベル文専用。
    bool modReduction(const Block* vb, const BlockField& target,
                      int64_t& modOut) {
        if (!vb || vb->opcode != "operator_mod") return false;
        const BlockInput* n1 = vb->inputs.find("NUM1");
        const BlockInput* n2 = vb->inputs.find("NUM2");
        if (!n1 || !n2) return false;
        const Block* v1 = inputBlock(*n1);
        const Block* v2 = inputBlock(*n2);
        if (!v1 || !v2) return false;
        if (v1->opcode != "data_variable") return false;
        auto vit = v1->fields.find("VARIABLE");
        if (vit == v1->fields.end() || vit->second.id.empty() ||
            vit->second.id != target.id)
            return false;
        const std::string& op = v2->opcode;
        if (op != "math_number" && op != "math_integer" &&
            op != "math_whole_number" && op != "math_positive_number" &&
            op != "math_angle")
            return false;
        auto fit = v2->fields.find("NUM");
        if (fit == v2->fields.end()) return false;
        const double d = cast::toNumber(fit->second.value);
        // 実行時は int64 の mod 乗算で扱うので 2^30 以下に制限する。
        if (!std::isfinite(d) || d != std::floor(d) || d <= 0.0 ||
            d > 1073741824.0)
            return false;
        modOut = int64_t(d);
        return true;
    }

    bool affineExpr(const Block* b, Aff& out) {
        if (!b) return bad("missing reporter");
        const std::string& op = b->opcode;
        if (op == "math_number" || op == "math_integer" ||
            op == "math_whole_number" || op == "math_positive_number" ||
            op == "math_angle" || op == "text") {
            auto it = b->fields.find(op == "text" ? "TEXT" : "NUM");
            if (it == b->fields.end()) return bad("numeric shadow w/o field");
            const double d = cast::toNumber(it->second.value);
            // 整数でないリテラルは拒否（逐次の丸めは行列累乗で再現不可）。
            // text リテラルは型・比較・数値化の意味が数値と異なり得る。
            // 正準数値表記（"3" など）だけを数値として扱い、"bwah"/""/
            // "3.0"/" 1" のような文字列は拒否する（set x to "bwah" を
            // 数値 0 とみなす誤コンパイルを防ぐ）。
            if (op == "text") {
                SStr* ts = it->second.value.isString()
                               ? it->second.value.asStrPtr()
                               : nullptr;
                if (!ts) return bad("empty text literal");
                char* endp = nullptr;
                const std::string lit = SStr::toUtf8(ts->view());
                const double nd = std::strtod(lit.c_str(), &endp);
                if (!endp || endp == lit.c_str() || *endp != '\0' ||
                    !std::isfinite(nd))
                    return bad("non-numeric string literal");
                SStr* canon = cast::toString(Value::num(nd));
                const std::string can = canon ? SStr::toUtf8(canon->view())
                                              : std::string();
                if (can != lit)
                    return bad("non-canonical numeric text literal");
            }
            if (!std::isfinite(d) || d != std::floor(d) ||
                d > double(kCap) || d < -double(kCap))
                return bad("non-integer literal");
            out.c.assign(size_t(k()), i128(0));
            out.k = i128(int64_t(d));
            notePeak(out);
            return true;
        }
        if (op == "data_variable") {
            auto it = b->fields.find("VARIABLE");
            if (it == b->fields.end()) return bad("variable w/o field");
            const int i = varIndex(it->second);
            if (i < 0) return bad("unregistered variable");
            out.c.assign(size_t(k()), i128(0));
            out.c[size_t(i)] = 1;
            // for_each のループ変数はモデルでは「見える値 - 1」なので、
            // 本体から見た値は u + 1（反復 t で u = t-1 → 見える値 = t）。
            out.k = (i == forEachVar) ? i128(1) : i128(0);
            notePeak(out);
            return true;
        }
        if (op == "operator_add" || op == "operator_subtract") {
            Aff a, e;
            if (!affineInput(b, "NUM1", a) || !affineInput(b, "NUM2", e))
                return false;
            const i128 sgn = op == "operator_add" ? 1 : -1;
            out.c.assign(size_t(k()), i128(0));
            for (int i = 0; i < k(); ++i)
                out.c[size_t(i)] = a.c[size_t(i)] + sgn * e.c[size_t(i)];
            out.k = a.k + sgn * e.k;
            out.peak = maxPeak(a, e);
            notePeak(out);
            return checkAll(out) ? true : bad("coefficient overflow");
        }
        if (op == "operator_multiply") {
            Aff a, e;
            if (!affineInput(b, "NUM1", a) || !affineInput(b, "NUM2", e))
                return false;
            const bool aConst = isConst(a), eConst = isConst(e);
            out.c.assign(size_t(k()), i128(0));
            if (aConst && eConst) {
                out.k = a.k * e.k;
                // IEEE multiplication keeps a sign on zero. The integer
                // matrix cannot represent -0, so reject a constant product
                // that would produce it (mixed signs with a zero product).
                if (out.k == 0 && ((a.k < 0) != (e.k < 0)))
                    return bad("signed-zero multiply");
                out.peak = maxPeak(a, e);
                notePeak(out);
                return checkAll(out) ? true : bad("coefficient overflow");
            }
            if (!aConst && !eConst)
                return bad("nonlinear: var * var");
            const Aff& src = aConst ? e : a;
            const i128 f = aConst ? a.k : e.k;
            // A zero affine input multiplied by a non-positive constant can
            // become -0 in the sequential floating-point execution. Matpow's
            // integer state cannot represent that sign, so keep such loops on
            // the exact sequential path. Positive integer factors preserve
            // the sign of the +0 inputs accepted by the runtime domain check.
            if (f <= 0) return bad("signed-zero multiply");
            for (int i = 0; i < k(); ++i)
                out.c[size_t(i)] = src.c[size_t(i)] * f;
            out.k = src.k * f;
            out.peak = maxPeak(a, e);
            notePeak(out);
            return checkAll(out) ? true : bad("coefficient overflow");
        }
        if (op == "operator_divide") {
            Aff a, e;
            if (!affineInput(b, "NUM1", a) || !affineInput(b, "NUM2", e))
                return false;
            // 分母は非零定数、分子は定数 or 全係数が分母で割り切れる
            // affine 形のみ受理（x/2 のような逐次丸めは再現不可）。
            if (!isConst(e) || e.k == 0)
                return bad("non-affine divide");
            const i128 d = e.k;
            // Likewise, +0 divided by a negative divisor is -0 in the exact
            // sequential execution. Positive divisors are safe because the
            // runtime rejects an initial -0 and the accepted arithmetic
            // cannot create one.
            if (d < 0) return bad("signed-zero divide");
            for (int i = 0; i < k(); ++i)
                if (a.c[size_t(i)] % d != 0)
                    return bad("non-exact divide");
            if (a.k % d != 0) return bad("non-exact divide");
            out.c.assign(size_t(k()), i128(0));
            for (int i = 0; i < k(); ++i) out.c[size_t(i)] = a.c[size_t(i)] / d;
            out.k = a.k / d;
            out.peak = maxPeak(a, e);
            notePeak(out);
            return true;
        }
        if (op == "operator_mathop") {
            // floor/ceiling/round は整数値に対して恒等。範囲証明が全中間値
            // の整数性を保証するので、引数が affine なら同じ affine を返す。
            auto fit = b->fields.find("OPERATOR");
            if (fit == b->fields.end()) return bad("mathop without OPERATOR");
            const std::string fn =
                fit->second.value.isString() && fit->second.value.asStrPtr()
                    ? SStr::toUtf8(fit->second.value.asStrPtr()->view())
                    : std::string();
            if (fn != "floor" && fn != "ceiling" && fn != "round")
                return bad("non-affine mathop: " + fn);
            const BlockInput* in = b->inputs.find("NUM");
            if (!in) return bad("mathop without NUM");
            return affine(*in, out);
        }
        return bad("non-affine op: " + op);
    }

    static bool isConst(const Aff& a) {
        for (i128 x : a.c) if (x != 0) return false;
        return true;
    }
    static bool checkAll(const Aff& a) {
        if (!capCheck(a.k)) return false;
        for (i128 x : a.c) if (!capCheck(x)) return false;
        return true;
    }

    // --- (M,b): v_cur = M·v0 + b の合成（行列は k x k）-------------------

    /// 文 v_j := aff(v_cur) を合成へ適用:
    ///   M' の j 行 = Σ aff.c[r]·M[r]、b'_j = Σ aff.c[r]·b[r] + aff.k
    bool applyAssign(int j, const Aff& aff, std::vector<i128>& M,
                     std::vector<i128>& bv) {
        const int kv = k();
        for (int c = 0; c < kv; ++c) {
            i128 s = 0;
            for (int r = 0; r < kv; ++r)
                s += aff.c[size_t(r)] * M[size_t(r) * kv + c];
            if (!capCheck(s)) return bad("matrix entry overflow");
            M[size_t(j) * kv + c] = s;
        }
        i128 s = aff.k;
        for (int r = 0; r < kv; ++r) s += aff.c[size_t(r)] * bv[size_t(r)];
        if (!capCheck(s)) return bad("matrix entry overflow");
        bv[size_t(j)] = s;
        return true;
    }

    /// 合成 (A,a)∘(B,c) = (A·B, A·c + a)。|要素| ≤ 2^60 で検査。
    static bool compose(const std::vector<i128>& A,
                        const std::vector<i128>& a,
                        const std::vector<i128>& B,
                        const std::vector<i128>& c,
                        std::vector<i128>& M, std::vector<i128>& bv, int n) {
        const i128 lim = i128(1) << 60;
        M.assign(size_t(n) * n, 0);
        bv.assign(size_t(n), 0);
        for (int r = 0; r < n; ++r) {
            i128 s = a[size_t(r)];
            for (int c = 0; c < n; ++c) {
                i128 t = 0;
                for (int l = 0; l < n; ++l)
                    t += A[size_t(r) * n + l] * B[size_t(l) * n + c];
                if (t < -lim || t > lim) return false;
                M[size_t(r) * n + c] = t;
            }
            for (int l = 0; l < n; ++l)
                s += A[size_t(r) * n + l] * c[size_t(l)];
            if (s < -lim || s > lim) return false;
            bv[size_t(r)] = s;
        }
        return true;
    }

    /// (A,a)^t（binary exponentiation）。失敗 = 要素が 2^60 超。
    static bool applyPow(const std::vector<i128>& A,
                         const std::vector<i128>& a, int64_t t,
                         std::vector<i128>& M, std::vector<i128>& bv,
                         int n) {
        M.assign(size_t(n) * n, 0);
        bv.assign(size_t(n), 0);
        for (int i = 0; i < n; ++i) M[size_t(i) * n + i] = 1;
        std::vector<i128> cur = A, curb = a, tm, tb;
        int64_t e = t;
        while (e > 0) {
            if (e & 1) {
                if (!compose(cur, curb, M, bv, tm, tb, n)) return false;
                M.swap(tm);
                bv.swap(tb);
            }
            e >>= 1;
            if (e > 0) {
                if (!compose(cur, curb, cur, curb, tm, tb, n)) return false;
                cur.swap(tm);
                curb.swap(tb);
            }
        }
        return true;
    }

    /// 文列を走査して合成 (M,b) を作る。内側 repeat（定数回数）は
    /// 畳み込んで 1 文として扱う。M/bv は k x k / k。
    bool analyzeChain(const Block* head, std::vector<i128>& M,
                      std::vector<i128>& bv, int& nStmts) {
        const int kv = k();
        for (const Block* s = head; s;) {
            const std::string& op = s->opcode;
            if (++nStmts > kMaxStmts) return bad("too many statements");
            if (op == "data_setvariableto" ||
                op == "data_changevariableby") {
                auto it = s->fields.find("VARIABLE");
                if (it == s->fields.end())
                    return bad("set/change without VARIABLE");
                const int j = varIndex(it->second);
                if (j < 0) return bad("unregistered variable");
                if (j == forEachVar)
                    return bad("for_each writes its loop variable");
                const BlockInput* vin = s->inputs.find("VALUE");
                if (!vin) return bad("set/change without VALUE");
                // mod 還元: `set v to v % M`（v は自身、M は正の整数リテラル）。
                // 本体後半に全書き込み変数ぶん並ぶパターンを Z/MZ 上の線形
                // 漸化式として扱う。還元の後に affine 更新が来ると順序が
                // 変わるので拒否する。
                if (op == "data_setvariableto" && depth == 0) {
                    int64_t redMod = 0;
                    if (modReduction(inputBlock(*vin), it->second, redMod)) {
                        if (!modPhase) {
                            modPhase = true;
                            modBase = redMod;
                            modAffineWritten = plan.written;
                            modReduced.assign(size_t(kv), 0);
                        } else if (redMod != modBase) {
                            return bad("mod loop mixes moduli");
                        }
                        if (modReduced[size_t(j)])
                            return bad("mod loop reduces a variable twice");
                        modReduced[size_t(j)] = 1;
                        plan.written[size_t(j)] = 1;
                        plan.postSrc[size_t(j)] = -1;
                        s = s->next.empty() ? nullptr
                                            : blocks.getBlock(s->next);
                        continue;
                    }
                }
                if (modPhase)
                    return bad("affine statement after mod reduction");
                Aff aff;
                if (!affine(*vin, aff)) return false;
                if (op == "data_changevariableby") {
                    aff.c[size_t(j)] += 1;
                    notePeak(aff);
                    if (!capCheck(aff.c[size_t(j)]))
                        return bad("coefficient overflow");
                }
                // 型の出所: 構文上の裸のコピー `set v to w` だけが w の
                // 型を引き継ぐ。`x + 0` のような式は affine 値としては
                // コピーと同じでも、Scratch では算術結果なので数値に確定する。
                plan.written[size_t(j)] = 1;
                if (op == "data_setvariableto") {
                    int32_t src = -1;
                    const Block* valueBlock = inputBlock(*vin);
                    if (valueBlock && literalShadowOpcode(valueBlock->opcode)) {
                        // 数値 shadow の直接代入は算術結果ではなく raw bits
                        // （通常は文字列）を保存する。affine 上は定数でも型が
                        // 数値にならないので、定数 bits の書き戻しを持たない
                        // matpow では扱わず逐次へ任せる。
                        return bad("set stores a raw literal shadow");
                    }
                    if (valueBlock && valueBlock->opcode == "data_variable") {
                        // 内側ループでは postSrc が外側開始時点の写像なので、
                        // コピー型を内側反復数だけ正確に合成できない。算術だけ
                        // の内側ループは 1 回以上で数値確定と保守的に扱えるが、
                        // コピーは型を残すため最適化対象から外す。
                        if (depth > 0) return bad("nested repeat copies a variable type");
                        auto vit = valueBlock->fields.find("VARIABLE");
                        if (vit != valueBlock->fields.end()) {
                            const int copyOf = varIndex(vit->second);
                            if (copyOf >= 0)
                                src = plan.postSrc[size_t(copyOf)];
                        }
                    }
                    plan.postSrc[size_t(j)] = src;
                } else {
                    plan.postSrc[size_t(j)] = -1;
                }
                if (!applyAssign(j, aff, M, bv)) return false;
                // 最終 affine 形が恒等へ畳めても、部分式（例: x*3）は
                // もっと大きな中間値を取り得る。逐次の丸めを排除する範囲
                // 証明には式木全体の peak を使う。
                if (!growBound(aff.peak))
                    return bad("statement bound overflow");
            } else if (op == "control_repeat" && depth < kMaxDepth) {
                if (modPhase)
                    return bad("affine statement after mod reduction");
                sawInnerLoop = true;
                // 内側 repeat:
                //  * TIMES が数値定数 → 内側行列の t 乗を厳密に畳む。
                //  * TIMES が affine（状態依存）→ 本体が「定数加算だけ」なら
                //    A - I が定数列だけになるので A^t = I + t·(A-I) が成り立ち、
                //    t が affine のまま全体も affine に畳める（t ≥ 0 を要求）。
                const BlockInput* tin = s->inputs.find("TIMES");
                const Block* tb = tin ? inputBlock(*tin) : nullptr;
                if (!tb) return bad("inner repeat without TIMES");
                const bool constTimes =
                    tb->opcode == "math_number" ||
                    tb->opcode == "math_integer" ||
                    tb->opcode == "math_whole_number" ||
                    tb->opcode == "math_positive_number" ||
                    tb->opcode == "math_angle";
                double n = 0;
                Aff countAff;
                const bool dynamic = !constTimes;
                if (constTimes) {
                    auto fit = tb->fields.find("NUM");
                    if (fit == tb->fields.end())
                        return bad("inner repeat TIMES not constant");
                    n = cast::toNumber(fit->second.value);
                    if (!std::isfinite(n) || n < -9.0e15 || n > 9.0e15)
                        return bad("inner repeat TIMES out of range");
                } else {
                    if (!affine(*tin, countAff))
                        return bad("inner repeat TIMES not affine");
                    // 実行時に t ≥ 0 を保証する（係数・定数が非負で、
                    // かつ全状態変数 ≥ 0 のとき）。
                    if (countAff.k < 0)
                        return bad("inner repeat count may be negative");
                    for (i128 c : countAff.c)
                        if (c < 0)
                            return bad("inner repeat count may be negative");
                    // 初期値が非負でも、ループ本体で減らされる変数を回数に
                    // 使うと途中で負になり得る。Scratch の repeat は負を
                    // 0 回としてスキップするが、A^t = I + t(A-I) の畳込みは
                    // 負の t をそのまま加算してしまう。回数変数が本体で
                    // 書き換わる場合は exact に証明できないので畳まない。
                    for (int i = 0; i < kv; ++i)
                        if (countAff.c[size_t(i)] != 0 && anyWritten[size_t(i)])
                            return bad("inner repeat count is mutable");
                }
                const int64_t t = constTimes
                    ? (n < 0.0 ? 0 : int64_t(std::floor(n + 0.5)))
                    : 0;
                const BlockInput* sin = s->inputs.find("SUBSTACK");
                const Block* shead =
                    sin ? blocks.getBlock(sin->block) : nullptr;
                ++depth;
                const i128 savedBound = stmtBound;
                stmtBound = 1;
                const std::vector<char> savedWritten = plan.written;
                const std::vector<int32_t> savedPost = plan.postSrc;
                // 内側ループだけで書かれた変数を識別するため、written は
                // 内側用に空へ戻す。最終的には外側と union する。
                plan.written.assign(size_t(kv), 0);
                std::vector<i128> Mi(size_t(kv) * kv, i128(0)),
                    bi(size_t(kv), i128(0));
                for (int i = 0; i < kv; ++i) Mi[size_t(i) * kv + i] = 1;
                int innerStmts = 0;
                const bool ok =
                    !shead || analyzeChain(shead, Mi, bi, innerStmts);
                const std::vector<char> innerWritten = plan.written;
                const i128 innerBound = stmtBound;
                stmtBound = savedBound;
                --depth;
                if (!ok) return false;
                if (dynamic) {
                    // 定数加算ループか: 状態ブロックが恒等、つまり
                    // 各変数は「自分 + 定数」だけ増える。
                    for (int r = 0; r < kv; ++r)
                        for (int c = 0; c < kv; ++c) {
                            const i128 want = r == c ? 1 : 0;
                            if (Mi[size_t(r) * kv + c] != want)
                                return bad("inner repeat count is dynamic "
                                           "and body is not constant-add");
                        }
                    // v_out = v + t·s（s = bi）。t = a·v + c0（affine）。
                    // 現在の合成 (M,bv) に代入して affine のまま畳む:
                    //   M' = M + s·(a·M),  b' = bv + s·(a·bv + c0)
                    std::vector<i128> aM(size_t(kv), 0);
                    i128 aB = countAff.k;
                    for (int l = 0; l < kv; ++l) {
                        i128 sum = 0;
                        for (int j = 0; j < kv; ++j)
                            sum += countAff.c[size_t(j)] *
                                   M[size_t(j) * kv + l];
                        aM[size_t(l)] = sum;
                    }
                    for (int j = 0; j < kv; ++j)
                        aB += countAff.c[size_t(j)] * bv[size_t(j)];
                    std::vector<i128> M2 = M, b2 = bv;
                    for (int i = 0; i < kv; ++i) {
                        const i128 si = bi[size_t(i)];
                        if (si == 0) continue;
                        for (int l = 0; l < kv; ++l) {
                            M2[size_t(i) * kv + l] += si * aM[size_t(l)];
                            if (!capCheck(M2[size_t(i) * kv + l]))
                                return bad("inner affine compose overflow");
                        }
                        b2[size_t(i)] += si * aB;
                        if (!capCheck(b2[size_t(i)]))
                            return bad("inner affine compose overflow");
                    }
                    M.swap(M2);
                    bv.swap(b2);
                    // t == 0 なら内側は走らないので、型は「0 回なら以前の型、
                    // 1 回以上なら算術で数値」の union になる。以前の型が初期
                    // 文字列コピーなら実行時の trip 次第で型が変わるため、
                    // 単純なコピー元では表せず `-2 - source`（条件付き型）と
                    // して実行時に初期 source の実型で判定する。内側で書かれない
                    // 変数は以前の型のまま。
                    plan.postSrc = savedPost;
                    for (size_t i = 0; i < plan.postSrc.size(); ++i) {
                        if (!innerWritten[i]) continue;
                        if (savedPost[i] >= 0)
                            plan.postSrc[i] = -2 - savedPost[i];
                    }
                    for (size_t i = 0; i < plan.written.size(); ++i)
                        plan.written[i] =
                            char(savedWritten[i] || innerWritten[i]);
                    plan.needsNonnegState = true;
                    if (!growBound(innerBound < 1 ? 1 : innerBound))
                        return bad("statement bound overflow");
                } else {
                    std::vector<i128> Ti, ti, M2, b2;
                    if (t <= 0) {
                        plan.written = savedWritten;
                        plan.postSrc = savedPost;
                        Ti.assign(size_t(kv) * kv, 0);
                        ti.assign(size_t(kv), 0);
                        for (int i = 0; i < kv; ++i)
                            Ti[size_t(i) * kv + i] = 1;
                    } else {
                        if (!applyPow(Mi, bi, t, Ti, ti, kv))
                            return bad("inner matrix pow overflow");
                        for (i128 v : Ti)
                            if (!capCheck(v))
                                return bad("inner matrix entry overflow");
                        for (i128 v : ti)
                            if (!capCheck(v))
                                return bad("inner matrix entry overflow");
                    }
                    if (!compose(Ti, ti, M, bv, M2, b2, kv))
                        return bad("inner compose overflow");
                    M.swap(M2);
                    bv.swap(b2);
                    for (size_t i = 0; i < plan.written.size(); ++i)
                        plan.written[i] =
                            char(savedWritten[i] || innerWritten[i]);
                    // 文ノルム積: 内側ループ分は通常 innerBound の t 乗。
                    // ただし Mi == I（定数加算のみ）なら各変数は反復数に
                    // ついて線形かつ単調に動くだけで、中間状態は内側ループ
                    // 前後の状態の凸結合になる。両端は外側ループの境界状態
                    // なので実行時の Wmax で既に押さえられており、文ノルム
                    // 積は 1 回分（innerBound）で足りる。t 乗すると、
                    // `change v by 1` を 140 回繰り返すだけでも 2^140 に
                    // 飽和して範囲証明（stmtBound·Wmax < 2^52）を潰す。
                    bool innerConstAdd = true;
                    for (int r = 0; r < kv && innerConstAdd; ++r)
                        for (int c = 0; c < kv; ++c)
                            if (Mi[size_t(r) * kv + c] != (r == c ? 1 : 0))
                                innerConstAdd = false;
                    i128 f = innerBound < 1 ? 1 : innerBound;
                    if (!innerConstAdd) {
                        f = 1;
                        for (int64_t i = 0; i < t; ++i) {
                            f *= innerBound < 1 ? 1 : innerBound;
                            if (f > i128(kBoundCap)) {
                                f = i128(kBoundCap);
                                break;
                            }
                        }
                    }
                    if (!growBound(f)) return bad("statement bound overflow");
                }
            } else {
                return bad("statement op: " + op);
            }
            if (!s->next.empty()) s = blocks.getBlock(s->next);
            else s = nullptr;
        }
        return true;
    }
};

}  // namespace

std::optional<MatPowPlan> analyzeMatPow(Blocks& blocks, const Block* loop,
                                      std::string* why) {
    auto reject = [&](const std::string& msg) -> std::optional<MatPowPlan> {
        if (why) *why = msg;
        return std::nullopt;
    };
    if (!loop) return reject("no loop");
    const bool isRepeat = loop->opcode == "control_repeat";
    const bool isUntil = loop->opcode == "control_repeat_until";
    const bool isWhile = loop->opcode == "control_while";
    const bool isForEach = loop->opcode == "control_for_each";
    if (!isRepeat && !isUntil && !isWhile && !isForEach)
        return reject("not a counted/conditional repeat");
    const BlockInput* sub = loop->inputs.find("SUBSTACK");
    if (!sub || sub->block.empty()) return reject("empty body");
    const Block* head = blocks.getBlock(sub->block);
    if (!head) return reject("body head missing");

    Analyzer an{blocks, {}, {}, {}, 1, {}, 0, true};

    // for_each のループ変数は本体で参照されなくても常に状態変数として
    // 登録する（本体の読みは affine 式に +1 として織り込まれる）。
    if (isForEach) {
        auto vit = loop->fields.find("VARIABLE");
        if (vit == loop->fields.end())
            return reject("for_each without VARIABLE");
        an.forEachVar = an.varIndex(vit->second);
        if (an.forEachVar < 0)
            return reject("for_each variable unregistered");
    }

    // pass 0: 全変数を登録して k を固定
    an.collectChain(head);
    const int kv = an.k();
    if (kv == 0) return reject("no variables");

    // pass 1: 合成
    an.collect = false;
    std::vector<i128> M(size_t(kv) * kv, i128(0)),
        bv(size_t(kv), i128(0));
    for (int i = 0; i < kv; ++i) M[size_t(i) * kv + i] = 1;
    int nStmts = 0;
    if (!an.analyzeChain(head, M, bv, nStmts))
        return reject(an.why);

    // mod 還元プランは単純な回数付き repeat（condKind == 4）専用。
    // 条件付きループや for_each に還元文が混ざると、affine 行列から mod を
    // 落とした誤ったプランになるので必ず拒否する。
    if (an.modBase != 0 && !isRepeat)
        return reject("mod reduction outside a counted repeat");

    if (isForEach) {
        // ループ機構が反復ごとにループ変数を 1 ずつ進める。モデル変数 u は
        // 「その反復で本体から見える値 - 1」なので、移行は u' = u + 1。
        // 本体はループ変数を書かない（analyzeChain が拒否済み）。
        const int lv = an.forEachVar;
        for (int c = 0; c < kv; ++c)
            M[size_t(lv) * kv + c] = (c == lv ? 1 : 0);
        bv[size_t(lv)] = 1;
        // ループ終了後の実変数 = trip（数値）。0 反復（ret 2）なら未変更。
        an.plan.written[size_t(lv)] = 1;
        an.plan.postSrc[size_t(lv)] = -1;
    }

    // (kv)x(kv) + affine 列 → (kv+1)²（int64）
    const int dim = kv + 1;
    an.plan.loop = loop;
    an.plan.mat.assign(size_t(dim) * dim, 0);
    for (int r = 0; r < kv; ++r) {
        for (int c = 0; c < kv; ++c)
            an.plan.mat[size_t(r) * dim + c] =
                int64_t(M[size_t(r) * kv + c]);
        an.plan.mat[size_t(r) * dim + kv] = int64_t(bv[size_t(r)]);
    }
    an.plan.mat[size_t(kv) * dim + kv] = 1;
    an.plan.stmtBound = int64_t(an.stmtBound);

    if (isForEach) {
        an.plan.condKind = 3;
        an.plan.forEachVar = an.forEachVar;
    }

    // --- 条件付きループ: 条件が単調な affine 比較なら反復回数を二分探索 ---
    if (!isRepeat && !isForEach) {
        const BlockInput* cin = loop->inputs.find("CONDITION");
        const Block* cb =
            cin ? (!cin->block.empty() ? blocks.getBlock(cin->block)
                                       : blocks.getBlock(cin->shadow))
                : nullptr;
        if (!cb) return reject("missing CONDITION");
        // `x >= y` は SB3 では operator_not(operator_lt(x, y)) になる。
        // until/while の否定は、停止条件を反転させずに until↔while を
        // 入れ替えるのと同値: until not(C) ≡ while C、while not(C) ≡ until C。
        // 2 重否定もループで自然に畳める。
        bool effNegated = false;
        std::string cop;
        for (;;) {
            cop = cb->opcode;
            if (cop != "operator_not") break;
            const BlockInput* oin = cb->inputs.find("OPERAND");
            if (!oin) return reject("negation without OPERAND");
            const Block* ob = an.inputBlock(*oin);
            if (!ob) return reject("negation operand missing");
            cb = ob;
            effNegated = !effNegated;
        }
        if (cop != "operator_lt" && cop != "operator_gt")
            return reject("condition op: " + cop);
        const bool effUntil = effNegated ? isWhile : isUntil;
        Aff L, R;
        if (!an.affineInput(cb, "OPERAND1", L) ||
            !an.affineInput(cb, "OPERAND2", R))
            return reject(an.why.empty() ? "condition not affine" : an.why);
        if (an.k() != kv)
            return reject("condition uses new variables");
        const int dim = kv + 1;
        std::vector<i128> d(size_t(dim), 0);
        for (int j = 0; j < kv; ++j) d[size_t(j)] = L.c[size_t(j)] - R.c[size_t(j)];
        d[size_t(kv)] = L.k - R.k;
        // g = d·Ã - d。これが定数なら D(e) は厳密に単調、状態依存なら
        // 「v ≥ 0 かつ g の符号が一定」で単調（Ã ≥ 0 をコンパイル時に要求）。
        std::vector<i128> g(size_t(dim), 0);
        for (int c = 0; c < dim; ++c) {
            i128 sum = 0;
            for (int r = 0; r < dim; ++r)
                sum += d[size_t(r)] * i128(an.plan.mat[size_t(r) * dim + c]);
            g[size_t(c)] = sum - d[size_t(c)];
        }
        bool gStateZero = true;
        for (int j = 0; j < kv; ++j)
            if (g[size_t(j)] != 0) gStateZero = false;
        int mono = 0;
        if (gStateZero) {
            if (g[size_t(kv)] > 0) mono = 1;
            else if (g[size_t(kv)] < 0) mono = -1;
        } else {
            bool pos = g[size_t(kv)] >= 0, neg = g[size_t(kv)] <= 0;
            for (int j = 0; j < kv; ++j) {
                if (g[size_t(j)] < 0) pos = false;
                if (g[size_t(j)] > 0) neg = false;
            }
            if (pos && !neg) mono = 1;
            else if (neg && !pos) mono = -1;
            if (mono != 0) {
                // v ≥ 0 を反復中ずっと保つため Ã ≥ 0 を要求する。
                for (int64_t m : an.plan.mat)
                    if (m < 0)
                        return reject("condition needs nonneg matrix");
                an.plan.needsNonnegState = true;
            }
        }
        if (mono == 0) return reject("condition not monotone");
        // 停止条件: until は条件が真、while は偽になった最初の反復。
        //   until + <   → D が非増加
        //   until + >   → D が非減少
        //   while + <   → D が非減少
        //   while + >   → D が非増加
        const int want = effUntil ? (cop == "operator_lt" ? -1 : 1)
                                  : (cop == "operator_lt" ? 1 : -1);
        if (mono != want) return reject("condition monotonicity mismatch");
        an.plan.condKind = effUntil ? 1 : 2;
        an.plan.cmpKind = cop == "operator_lt" ? 0 : 1;
        an.plan.diff.resize(size_t(dim));
        for (int j = 0; j < dim; ++j)
            an.plan.diff[size_t(j)] = int64_t(d[size_t(j)]);
    }

    // --- インタプリタ専用の事前計算 -----------------------------------------
    // どちらもインタプリタ経路（blocks/core.cpp）だけが使う。mod は
    // condKind == 4 にして JIT 側が受理しないようにする。
    if (isRepeat && !isForEach) {
        if (an.modBase != 0) {
            const int64_t mm = an.modBase;
            const int dim2 = kv + 1;
            if (an.sawInnerLoop || an.plan.needsNonnegState)
                return reject("mod loop with inner repeat");
            for (int i = 0; i < kv; ++i)
                if (an.modAffineWritten[size_t(i)] &&
                    !an.modReduced[size_t(i)])
                    return reject("mod loop leaves a written variable unreduced");
            const BlockInput* tin = loop->inputs.find("TIMES");
            const Block* tb = tin ? an.inputBlock(*tin) : nullptr;
            int64_t trip = 0;
            if (!literalTrip(tb, trip))
                return reject("mod loop TIMES not a constant integer");
            // f64 で厳密に扱える中間値の上界: stmtBound·(M-1) < 2^52。
            if (i128(an.stmtBound) * i128(mm - 1) >= (i128(1) << 52))
                return reject("mod loop intermediate bound not exact");
            auto mulMod = [&](const std::vector<int64_t>& A,
                              const std::vector<int64_t>& B,
                              std::vector<int64_t>& C) {
                for (int r = 0; r < dim2; ++r)
                    for (int c = 0; c < dim2; ++c) {
                        i128 sum = 0;
                        for (int l = 0; l < dim2; ++l)
                            sum += i128(A[size_t(r) * dim2 + l]) *
                                   i128(B[size_t(l) * dim2 + c]);
                        sum %= i128(mm);
                        if (sum < 0) sum += i128(mm);
                        C[size_t(r) * dim2 + c] = int64_t(sum);
                    }
            };
            std::vector<int64_t> base(size_t(dim2) * dim2, 0);
            for (int r = 0; r < dim2; ++r)
                for (int c = 0; c < dim2; ++c) {
                    int64_t v = an.plan.mat[size_t(r) * dim2 + c] % mm;
                    if (v < 0) v += mm;
                    base[size_t(r) * dim2 + c] = v;
                }
            std::vector<int64_t> res(size_t(dim2) * dim2, 0);
            for (int i = 0; i < dim2; ++i) res[size_t(i) * dim2 + i] = 1;
            int64_t ee = trip;
            while (ee > 0) {
                if (ee & 1) {
                    std::vector<int64_t> t(size_t(dim2) * dim2, 0);
                    mulMod(res, base, t);
                    res.swap(t);
                }
                ee >>= 1;
                if (ee > 0) {
                    std::vector<int64_t> t(size_t(dim2) * dim2, 0);
                    mulMod(base, base, t);
                    base.swap(t);
                }
            }
            an.plan.modBase = mm;
            an.plan.modTrip = trip;
            an.plan.modF.assign(size_t(kv) * kv, 0);
            an.plan.modC.assign(size_t(kv), 0);
            for (int r = 0; r < kv; ++r) {
                for (int c = 0; c < kv; ++c)
                    an.plan.modF[size_t(r) * kv + c] =
                        res[size_t(r) * dim2 + c];
                an.plan.modC[size_t(r)] = res[size_t(r) * dim2 + kv];
            }
            an.plan.condKind = 4;
        } else {
            // 定数回数 repeat の affine 事前計算。
            const BlockInput* tin = loop->inputs.find("TIMES");
            const Block* tb = tin ? an.inputBlock(*tin) : nullptr;
            int64_t trip = 0;
            if (literalTrip(tb, trip)) {
                bool typeSimple = true;
                for (int i = 0; i < kv; ++i)
                    if (an.plan.postSrc[size_t(i)] < -1) {
                        typeSimple = false;
                        break;
                    }
                if (typeSimple) {
                    std::vector<int32_t> cur(size_t(kv), 0);
                    for (int i = 0; i < kv; ++i) cur[size_t(i)] = i;
                    int64_t steps = trip;
                    int guard = 0;
                    bool settled = false;
                    while (steps > 0) {
                        std::vector<int32_t> nxt(size_t(kv), 0);
                        for (int i = 0; i < kv; ++i) {
                            const int32_t src = an.plan.postSrc[size_t(i)];
                            nxt[size_t(i)] = src < 0 ? -1 : cur[size_t(src)];
                        }
                        if (nxt == cur) {
                            settled = true;
                            break;
                        }
                        cur.swap(nxt);
                        --steps;
                        if (++guard > kv + 2) break;
                    }
                    bool allNumeric = (steps == 0 || settled);
                    if (allNumeric)
                        for (int i = 0; i < kv; ++i)
                            if (an.plan.written[size_t(i)] &&
                                cur[size_t(i)] != -1)
                                allNumeric = false;
                    if (allNumeric) {
                        const i128 cap = i128(kCap);
                        const int dim2 = kv + 1;
                        auto mulCap = [&](const std::vector<i128>& A,
                                          const std::vector<i128>& B,
                                          std::vector<i128>& C) -> bool {
                            for (int r = 0; r < dim2; ++r)
                                for (int c = 0; c < dim2; ++c) {
                                    i128 sum = 0;
                                    for (int l = 0; l < dim2; ++l)
                                        sum += A[size_t(r) * dim2 + l] *
                                               B[size_t(l) * dim2 + c];
                                    if (sum < -cap || sum > cap) return false;
                                    C[size_t(r) * dim2 + c] = sum;
                                }
                            return true;
                        };
                        std::vector<i128> A(size_t(dim2) * dim2, 0);
                        for (int i = 0; i < dim2 * dim2; ++i)
                            A[size_t(i)] = i128(an.plan.mat[size_t(i)]);
                        std::vector<i128> F(size_t(dim2) * dim2, 0);
                        for (int i = 0; i < dim2; ++i)
                            F[size_t(i) * dim2 + i] = 1;
                        std::vector<i128> base = A;
                        int64_t ee = trip;
                        bool ok = true;
                        while (ee > 0 && ok) {
                            if (ee & 1) {
                                std::vector<i128> t(size_t(dim2) * dim2, 0);
                                if (!mulCap(F, base, t)) {
                                    ok = false;
                                    break;
                                }
                                F.swap(t);
                            }
                            ee >>= 1;
                            if (ee > 0) {
                                std::vector<i128> t(size_t(dim2) * dim2, 0);
                                if (!mulCap(base, base, t)) {
                                    ok = false;
                                    break;
                                }
                                base.swap(t);
                            }
                        }
                        if (ok) {
                            std::vector<i128> U(size_t(dim2) * dim2, 0);
                            std::vector<i128> P(size_t(dim2) * dim2, 0);
                            for (int i = 0; i < dim2; ++i) {
                                U[size_t(i) * dim2 + i] = 1;
                                P[size_t(i) * dim2 + i] = 1;
                            }
                            std::vector<i128> B(size_t(dim2) * dim2, 0);
                            for (int i = 0; i < dim2 * dim2; ++i)
                                B[size_t(i)] = A[size_t(i)] < 0
                                                   ? -A[size_t(i)]
                                                   : A[size_t(i)];
                            int msb = 0;
                            while (msb < 62 && (trip >> (msb + 1)) != 0)
                                ++msb;
                            for (int bit = msb; bit >= 0 && ok; --bit) {
                                std::vector<i128> PU(size_t(dim2) * dim2, 0);
                                if (!mulCap(P, U, PU)) {
                                    ok = false;
                                    break;
                                }
                                for (size_t i = 0; i < PU.size(); ++i)
                                    if (PU[i] > U[i]) U[i] = PU[i];
                                std::vector<i128> PP(size_t(dim2) * dim2, 0);
                                if (!mulCap(P, P, PP)) {
                                    ok = false;
                                    break;
                                }
                                P.swap(PP);
                                if ((trip >> bit) & 1) {
                                    std::vector<i128> PB(
                                        size_t(dim2) * dim2, 0);
                                    if (!mulCap(P, B, PB)) {
                                        ok = false;
                                        break;
                                    }
                                    for (size_t i = 0; i < PB.size(); ++i)
                                        if (PB[i] > U[i]) U[i] = PB[i];
                                    P.swap(PB);
                                }
                            }
                            if (ok) {
                                an.plan.fastAffine = true;
                                an.plan.fastTrip = trip;
                                an.plan.fastF.assign(size_t(kv) * kv, 0);
                                an.plan.fastC.assign(size_t(kv), 0);
                                for (int r = 0; r < kv; ++r) {
                                    for (int c = 0; c < kv; ++c)
                                        an.plan.fastF[size_t(r) * kv + c] =
                                            int64_t(F[size_t(r) * dim2 + c]);
                                    an.plan.fastC[size_t(r)] =
                                        int64_t(F[size_t(r) * dim2 + kv]);
                                }
                                an.plan.fastU.assign(size_t(dim2) * dim2, 0);
                                for (size_t i = 0; i < U.size(); ++i)
                                    an.plan.fastU[i] = int64_t(U[i]);
                            }
                        }
                    }
                }
            }
        }
    }

    if (why) why->clear();
    return an.plan;
}
}  // namespace xyo::jit
