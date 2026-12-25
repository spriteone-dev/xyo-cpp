// xyo-mir: LLVM の前段に置く Scratch 用の MLIR 風 IR (xyo dialect)。
//
// 環境に MLIR ライブラリが無いため、MLIR の設計（dialect/op/region/
// block-argument による SSA・verifier・pass pipeline・LLVM への lowering）
// を最小限に自前実装したもの。形状は MLIR の generic op 記法に合わせて
// あり、`print()` の出力はそのまま MLIR の generic syntax として読める。
//
// この層が担うこと:
//   * Scratch ブロック木 → SSA IR（`xyo` dialect）への変換
//   * 構造化制御フロー（`xyo.if` / `xyo.while` / `xyo.repeat` /
//     `xyo.forever`）の region と block argument
//   * verifier / canonicalize / CSE / DCE / 数値 SSA 昇格の pass
//   * LLVM IR への lowering（JitCtx* を受ける `void(ptr)` 関数）
//
// 本ヘッダはランタイム / GC / LLVM 非依存である。旧ランタイム文字列型への
// 依存は `void*` に、定数畳み込み用のランタイムヘルパ依存は
// `EvalHooks`（関数ポインタ表）に切り離した。ホスト（xyo-cpp 等）が
// `setEvalHooks` で実ランタイムの評価器を登録することで、ヒープ文字列
// を含む値も正確に畳み込める。未登録時は純粋な既定実装が使われる
// （数値・真偽値・空文字列のみを扱い、ヒープ文字列タグは保守的に扱う）。
//
// 型:
//   !xyo.value  — NaN-boxed Value のビット列（i64）
//   !xyo.f64    — 数値 SSA（昇格後のみ）
//   !xyo.bool   — i1（比較・条件）
//   !xyo.ctx    — JitCtx*（関数引数のみ）
#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::mir::dialect {

// ================================================================ 型 ====

enum class TypeKind : uint8_t { None, Value, F64, Bool, I64, I32, Ptr, Ctx };

struct Type {
    TypeKind kind = TypeKind::None;
    constexpr Type() = default;
    explicit constexpr Type(TypeKind k) : kind(k) {}

    static constexpr Type value() { return Type(TypeKind::Value); }
    static constexpr Type f64() { return Type(TypeKind::F64); }
    static constexpr Type boolean() { return Type(TypeKind::Bool); }
    static constexpr Type i64() { return Type(TypeKind::I64); }
    static constexpr Type i32() { return Type(TypeKind::I32); }
    static constexpr Type ptr() { return Type(TypeKind::Ptr); }
    static constexpr Type ctx() { return Type(TypeKind::Ctx); }

    bool operator==(const Type& o) const { return kind == o.kind; }
    bool operator!=(const Type& o) const { return kind != o.kind; }
    bool valid() const { return kind != TypeKind::None; }
    std::string_view name() const;
};

// ============================================================== 属性 ====

struct Attr {
    enum class Kind : uint8_t { None, Int, Double, Str };
    Kind kind = Kind::None;
    int64_t i = 0;
    double d = 0.0;
    std::string s;

    static Attr integer(int64_t v);
    static Attr real(double v);
    static Attr str(std::string v);

    bool isInt() const { return kind == Kind::Int; }
    bool isDouble() const { return kind == Kind::Double; }
    bool isStr() const { return kind == Kind::Str; }
    int64_t asInt(int64_t fallback = 0) const {
        return kind == Kind::Int ? i : fallback;
    }
    double asDouble(double fallback = 0.0) const {
        return kind == Kind::Double ? d : fallback;
    }
    const std::string& asStr() const;
};

// 透過比較にして、文字列リテラルでの検索で std::string を作らない。
using AttrMap = std::map<std::string, Attr, std::less<>>;

// ======================================================== 値と操作 ====

struct Op;
struct Block;
struct Region;
struct Module;

/// SSA 値。op の結果か、region の block argument のどちらか。
struct Value {
    Op* op = nullptr;      // 結果を持つ op（block argument なら null）
    uint32_t index = 0;    // 結果番号
    Block* block = nullptr;  // block argument の持ち主
    uint32_t argIndex = 0;
    Type type;

    bool valid() const { return op != nullptr || block != nullptr; }
    bool isBlockArg() const { return block != nullptr; }
    explicit operator bool() const { return valid(); }
};

struct Block {
    std::vector<Value> args;
    std::vector<Op*> ops;
    Region* parent = nullptr;
    uint32_t index = 0;

    Op* lastOp() const { return ops.empty() ? nullptr : ops.back(); }
    bool empty() const { return ops.empty(); }
};

struct Region {
    std::vector<std::unique_ptr<Block>> blocks;
    Op* owner = nullptr;

    Block* entry() const {
        return blocks.empty() ? nullptr : blocks.front().get();
    }
    Block* addBlock() {
        blocks.push_back(std::make_unique<Block>());
        Block* b = blocks.back().get();
        b->parent = this;
        b->index = static_cast<uint32_t>(blocks.size() - 1);
        return b;
    }
};

/// op 名。中身はただの std::string だが、文字列リテラルとの比較だけは長さを
/// 先に見る形でその場に展開する。pass も lowering も `op->name == "xyo.…"` の
/// 連鎖で分岐するため、比較のたびに strlen 付きの関数呼出しになると
/// コンパイル時間の 2 割近くを占める。
struct OpName : std::string {
    using std::string::string;
    OpName() = default;
    OpName(const std::string& s) : std::string(s) {}
    OpName(std::string&& s) noexcept : std::string(std::move(s)) {}

    template <size_t N>
    friend inline bool operator==(const OpName& a, const char (&b)[N]) {
        return a.size() == N - 1 && std::memcmp(a.data(), b, N - 1) == 0;
    }
};

struct Op {
    OpName name;
    std::vector<Value> operands;
    std::vector<Type> resultTypes;
    AttrMap attrs;
    std::vector<std::unique_ptr<Region>> regions;
    Block* parent = nullptr;
    int64_t debugId = 0;

    Region* addRegion();
    Region* region(size_t i) const {
        return i < regions.size() ? regions[i].get() : nullptr;
    }
    bool hasAttr(std::string_view key) const {
        return attrs.find(key) != attrs.end();
    }
    const Attr* attr(std::string_view key) const {
        auto it = attrs.find(key);
        return it == attrs.end() ? nullptr : &it->second;
    }
    std::string_view attrStr(std::string_view key) const {
        const Attr* a = attr(key);
        return a && a->isStr() ? std::string_view(a->s) : std::string_view();
    }
    int64_t attrInt(std::string_view key, int64_t fallback = 0) const {
        const Attr* a = attr(key);
        return a && a->isInt() ? a->i : fallback;
    }
    Value result(size_t i = 0) const {
        Value v;
        v.op = const_cast<Op*>(this);
        v.index = static_cast<uint32_t>(i);
        v.type = i < resultTypes.size() ? resultTypes[i] : Type{};
        return v;
    }
};

/// `xyo` dialect の知識。op 名だけから性質を引く（dialect registry の
/// 最小版）。未知の op は保守的に「副作用あり・pure でない」とみなす。
///
/// これらの関数はこの namespace（`xyo::mir::dialect`）直下にあるため、
/// この namespace 内では `dialect::isPure(...)` と書いても解決できる
/// （`dialect` が包囲 namespace 名として見えるため）。
bool isTerminator(std::string_view name);
bool isPure(std::string_view name);       // 未使用なら DCE 可能
bool isReadOnly(std::string_view name);   // メモリ読みだが書きはしない
bool isRegionOp(std::string_view name);
size_t regionCount(std::string_view name);  // 期待する region 数（0 = 非対応）

/// op 性質述語の別名空間（`opinfo::isPure` 等でも引けるようにする）。
namespace opinfo {
using ::xyo::mir::dialect::isPure;
using ::xyo::mir::dialect::isReadOnly;
using ::xyo::mir::dialect::isRegionOp;
using ::xyo::mir::dialect::isTerminator;
using ::xyo::mir::dialect::regionCount;
} // namespace opinfo

// ============================================================== Module ====

class Module {
public:
    Module();
    ~Module();

    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    /// op を arena へ確保する（ポインタは Module の寿命まで安定）。
    Op* alloc();
    Op* create(std::string name, std::vector<Value> operands = {},
               std::vector<Type> resultTypes = {}, AttrMap attrs = {});

    struct Function {
        Op* op = nullptr;
        std::string name;
        Block* body = nullptr;
        std::vector<Type> argTypes;
        /// true: 手続き定義の mutation が warp="true"。
        bool warp() const { return op && op->attrInt("warp") != 0; }
    };
    Function* createFunction(std::string name, std::vector<Type> argTypes,
                             AttrMap attrs = {});
    const std::deque<Function>& functions() const { return functions_; }
    std::deque<Function>& functions() { return functions_; }
    Function* function(std::string_view name);

    /// 全 op（関数・region 内を問わず）を生成順に列挙する。
    void forEachOp(const std::function<void(Op&)>& fn) const;
    void forEachOp(const std::function<void(Op&)>& fn);
    size_t opCount() const;
    /// これまでに確保した op の debugId の上限（排他的）。debugId は Module
    /// 内で一意な連番なので、pass が op ごとの表を配列で持つのに使える。
    size_t opIdLimit() const { return static_cast<size_t>(nextDebugId_); }

    /// 整数プロモーションの適格変数 id 集合（frontend が設定）。
    /// target-local・非 cloud・slider 非監視・全書き込みが整数値である
    /// ことが静的に分かっている変数だけが入る。空なら整数化しない。
    std::unordered_set<std::string> intEligibleVars;
    /// 変数 id → 非リテラル書き込み（定数でない値の代入）の個数
    /// （frontend が全ブロック走査で数える）。promoter がループ内訳と
    /// 突き合わせて、ループ外の非整数書き込みを検出する。
    /// clean fixpoint で残った変数 id 集合も保持する（数え方と解析の
    /// 証明を一致させるために promoter が参照する）。
    std::unordered_map<std::string, int> intNonLiteralWrites;
    /// 変数 id → 非整数になり得る書き込みを含むスクリプトルート
    /// （topLevel ブロック id）の集合（frontend が設定）。box-repeat は
    /// ループを含むスクリプト以外からの書き込みを持つ変数を整数化しない
    /// （yield 中に他スレッドが小数や文字列を書き込めるため）。
    std::unordered_map<std::string, std::unordered_set<std::string>>
        intNonLiteralWriteRoots;
    /// このモジュールがコンパイルするスクリプトのルートブロック id。
    std::string scriptRootId;
    std::unordered_set<std::string> intCleanVars;
    /// 要素が全て整数と証明できたリスト id → 値の区間（frontend が設定）。
    /// 要素読み（xyo.list.item）の整数証明に使う。範囲外読みは ""→0
    /// になるので区間は 0 で広げてある。
    std::unordered_map<std::string, std::pair<int64_t, int64_t>> intListRanges;
    /// 要素が全て整数と証明できたリスト id 集合（範囲は問わない）。
    /// NaN チェック省略に使う（整数は NaN にならない）。
    /// intListRanges より緩い：変数 append も許す（clean なら）。
    std::unordered_set<std::string> intValuedLists;
    /// コンパイル時に畳み込んだ文字列の不透明ポインタ。
    /// ランタイム非依存のため `void*` で保持し、所有はホスト側にある
    /// （frontend が JitPinned へ移して GC から守る）。
    std::vector<void*> pinnedStrings;
    /// 常に数値（素の double）を持つと証明できた変数/リスト。
    /// 変数読み・リスト読みの toNumber からタグ検査を省くために使う。
    std::unordered_set<std::string> numericVars;
    std::unordered_set<std::string> numericLists;
    /// true: この Module が単一スポーンのハット（green flag）から来た。
    /// 同一スレッド逐次実行が保証されるため、入口ガード版の解析では
    /// 同一関数内の外書きを入口ガードのカバー範囲とみなせる。
    /// broadcast/clone/key 等（多重起動し得る）は false のまま。
    bool singleSpawn = false;
    /// true: この Module の生成コードは warp 実行を transaction として
    /// 行い、成功した生成コード区間では他 Scratch thread と交錯しない。
    /// generated WASM HotCode は budget/yield 境界をまたいで commit せず、
    /// 完走できない場合は speculative slice 全体を rollback して interpreter
    /// が exact にやり直すため、ループ外の書き込みは入口値へ影響しても
    /// ループ実行中には交錯しない。resumable な WASM AOT では false のまま。
    bool atomicLoopBackend = false;
    /// i32 昇格が証明できたループ op → そのループが運ぶ変数 id → 値の
    /// 区間。入れ子ループが外側の i32 変数を「ループ不変の整数」として
    /// 読めるよう、字句スコープ（祖先ループ）でだけ参照する。
    /// promoteNumericLoopVars が各ループの analyzeIntLoop 成功後に埋める。
    std::unordered_map<const Op*,
                       std::unordered_map<std::string,
                                          std::pair<int64_t, int64_t>>>
        loopIntRanges;
    /// 入れ子ループ op の位置で外側の昇格 repeat が運んでいる値。
    /// {bits, i32 iv}（無い側は invalid）。内側ループの入口を SSA から
    /// 直接 materialize する（外側で既に i32 になっている値を to_int
    /// し直さない）ために使う。字句スコープは祖先 repeat に限る。
    std::unordered_map<const Op*,
                       std::unordered_map<std::string,
                                          std::pair<Value, Value>>>
        loopNestedVals;
    /// 昇格ループが運ぶ block 引数 (Block*, argIndex) → 変数 id。
    /// spill/reload が書く setvar の被演算子が「同じ変数の運搬値」かを
    /// 判定し、値を変えない spill を「実書き込み」から除外するために使う。
    /// noteArgRanges が各ループについて追記する（block は一意なので
    /// 全ループ分をひとつの map に併合してよい）。
    std::map<std::pair<const Block*, uint32_t>, std::string> blockArgVar;

    /// MLIR generic syntax 風のテキスト。
    std::string print() const;

private:
    std::deque<std::unique_ptr<Op>> ops_;
    std::deque<Function> functions_;
    int64_t nextDebugId_ = 1;
};

// ============================================================= Builder ====

class Builder {
public:
    explicit Builder(Module& m) : m_(m) {}

    void setBlock(Block* b) { b_ = b; }
    Block* block() const { return b_; }

    Op* create(std::string name, std::vector<Value> operands,
               std::vector<Type> resultTypes, AttrMap attrs = {});
    Op* createTerminator(std::string name, std::vector<Value> operands,
                         AttrMap attrs = {});

    /// 現在の block の末尾に、結果 1 個の op を作る。
    Value unary(std::string name, Value a, Type result,
                AttrMap attrs = {});
    Value binary(std::string name, Value a, Value b, Type result,
                 AttrMap attrs = {});

    // --- 定数 ---
    Value cst(uint64_t bits);              // !xyo.value（NaN-boxed）
    Value cstNum(double d);                // 数値の boxed 定数
    Value cstF64(double d);                // !xyo.f64

    // --- 変数 ---
    Value getVar(const std::string& id, const std::string& name);
    void setVar(const std::string& id, const std::string& name, Value v);

    // --- 算術 ---
    Value add(Value a, Value b) { return binary("xyo.add", a, b, Type::value()); }
    Value sub(Value a, Value b) { return binary("xyo.sub", a, b, Type::value()); }
    Value mul(Value a, Value b) { return binary("xyo.mul", a, b, Type::value()); }
    Value div(Value a, Value b) { return binary("xyo.div", a, b, Type::value()); }
    Value mod(Value a, Value b) { return binary("xyo.mod", a, b, Type::value()); }
    Value lt(Value a, Value b) { return binary("xyo.lt", a, b, Type::boolean()); }
    Value gt(Value a, Value b) { return binary("xyo.gt", a, b, Type::boolean()); }
    Value eq(Value a, Value b) { return binary("xyo.eq", a, b, Type::boolean()); }
    Value truthy(Value a) {
        // boolean への truthy は恒等写像（Scratch の真偽値は
        // そのまま真偽）。ランタイム呼び出しを出さない。
        if (a.type == Type::boolean()) return a;
        // boolval で箱詰めした直後なら開けて返す（box/unbox の往復）。
        if (a.op && a.op->name == "xyo.boolval" &&
            !a.op->operands.empty())
            return a.op->operands[0];
        return unary("xyo.truthy", a, Type::boolean());
    }
    Value toNum(Value a) { return unary("xyo.to_num", a, Type::f64()); }

private:
    Module& m_;
    Block* b_ = nullptr;
};

// =========================================================== verifier ====

struct Diagnostic {
    std::string message;
    Op* op = nullptr;
};

/// `verify(Module&, VerifyResult&)` の結果をまとめる形。
/// 従来の `verify(Module&, std::vector<Diagnostic>*)` も引き続き使える。
struct VerifyResult {
    bool ok = true;
    std::vector<Diagnostic> errors;
    explicit operator bool() const { return ok; }
};

/// SSA の定義順・region の入れ子・終端命令・型の整合を検査する。
/// `canonicalize` などの破壊的 pass の前後で使う。
bool verify(Module& m, std::vector<Diagnostic>* errors = nullptr);
bool verify(Module& m, VerifyResult& out);

// ==================================================== 評価フック（脱結合） ====

/// 定数畳み込みに使うランタイム評価器のフック表。
/// 既定（未登録）では `dialect_ir.cpp` の純粋実装が入る。数値・真偽値・
/// 空文字列については正確だが、ヒープ文字列タグ（kTagStr）を含む値の
/// 文字列畳み込みや文字列数値解析は保守的に扱う（下記 `join` 参照）。
/// ホスト側は実ランタイムのヘルパを登録して正確な畳み込みを有効にする。
struct EvalHooks {
    uint64_t (*add)(uint64_t, uint64_t) = nullptr;
    uint64_t (*sub)(uint64_t, uint64_t) = nullptr;
    uint64_t (*mul)(uint64_t, uint64_t) = nullptr;
    uint64_t (*div)(uint64_t, uint64_t) = nullptr;
    uint64_t (*mod)(uint64_t, uint64_t) = nullptr;
    int32_t  (*lt)(uint64_t, uint64_t) = nullptr;
    int32_t  (*gt)(uint64_t, uint64_t) = nullptr;
    int32_t  (*eq)(uint64_t, uint64_t) = nullptr;
    int32_t  (*truthy)(uint64_t) = nullptr;
    double   (*to_num)(uint64_t) = nullptr;
    int32_t  (*int_exact_ok)(uint64_t, int32_t) = nullptr;
    uint64_t (*num)(double) = nullptr;
    double   (*round)(double) = nullptr;
    /// 文字列連結の畳み込み。純粋既定実装は結果が空文字列の場合のみ
    /// `kEmptyStr` を返し、それ以外（非空結果・ヒープ文字列入力）は
    /// 確保できないため `kUndefined` を「畳み込み不可」の番兵として返す。
    /// 呼び出し側は番兵を見たら畳み込みを諦めること。
    uint64_t (*join)(uint64_t, uint64_t) = nullptr;
    bool     (*int_literal_bits)(uint64_t bits, int64_t* out) = nullptr;
};

/// 評価フック表を差し替える（通常は起動時に一度だけ呼ぶ）。
void setEvalHooks(const EvalHooks& hooks);
/// 現在の評価フック表を返す（既定は純粋実装で埋まっている）。
const EvalHooks& getEvalHooks();

/// バックエンド機能フラグ: `xyo.warp_yield` の kinds='p'（bits+i32 の
/// 対運搬）を lowering できるか。native バックエンドだけが true にする
/// （LLVM lowering は 'p' を持たない）。xfail-safe のため既定は false。
inline bool& pairKindsCapability() {
    static bool enabled = false;
    return enabled;
}
inline void setPairKindsSupported(bool enabled) {
    pairKindsCapability() = enabled;
}
inline bool pairKindsSupported() { return pairKindsCapability(); }

// ============================================================== passes ====

struct PassStats {
    uint64_t folded = 0;
    uint64_t cse = 0;
    uint64_t dce = 0;
    uint64_t promotedVars = 0;
    uint64_t promotedLoops = 0;
    uint64_t guardedLoops = 0;  // 入口ガード付き複製ループ数
    uint64_t intLoops = 0;      // 整数昇格したループ数
};

/// 定数ビットが i32 範囲の整数値を表すか。素の double はそのまま、
/// 文字列は数値として整数かつエンジンの印字と一致（正準形）のときだけ
/// 真（"1" は可、"1.0"/" 1"/"007" は不可。文字列読みでの観測を変えない
/// ため）。整数プロモーションの入口・書き込み判定が共有する。
/// 登録済みフックがあればそれへ委譲し、無ければ純粋な double 検査
/// （整数・範囲内・タグ域外）を使う。文字列の正準形検査はランタイム
/// フック側の責務であり、純粋既定実装は文字列ビットを常に false にする。
bool intLiteralBits(uint64_t bits, int64_t* out);

/// Evaluate closed numeric warp loops before backend region selection.
uint64_t foldNumericWarpLoops(Module& m);

/// 定数畳み込み・自明な簡約（`truthy(const)` 等）。
void canonicalize(Module& m, PassStats* stats = nullptr);
/// block 内 CSE（副作用 op を境界に表をクリアする）。
void cse(Module& m, PassStats* stats = nullptr);
/// if 領域内の重複した純粋式を親ブロックの同一計算へ統合する（領域またぎ CSE）。
void hoistIfDuplicates(Module& m, PassStats* stats = nullptr);
/// 未使用の pure op を除去する。
void dce(Module& m, PassStats* stats = nullptr);

/// `xyo.repeat` 本体の直鎖で、数値としてしか触られない変数を f64 の
/// loop-carried SSA に昇格する。yield の前後では実メモリへ spill/reload
/// するため、他のスクリプト・モニタから見える値は逐次実行と一致する。
void promoteNumericLoopVars(Module& m, PassStats* stats = nullptr);

/// canonicalize → cse → dce → numeric promotion → canonicalize の
/// 標準パイプライン。
void runStandardPipeline(Module& m, PassStats* stats = nullptr);

/// 小さく純粋な非再帰手続き（平坦・yield/compat/direct/call なし・
/// 非 reporter）を呼出し側へ inline する。native backend 用 —
/// LLVM 経路は InlineFunction が別途行う。インライン化した call の
/// 個数を返す。
uint64_t inlineSmallProcedures(Module& m);

} // namespace xyo::mir::dialect
