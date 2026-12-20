// xyo-mir: MLIR 風 IR のコア実装（Module / Builder / verifier / printer）。
// ランタイム・GC・LLVM 非依存。定数評価は EvalHooks の純粋既定実装を使う。
#include "xyo_mir/dialect_ir.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sstream>
#include <unordered_set>

#include "xyo_mir/cast.hpp"
#include "xyo_mir/value_bits.hpp"

namespace xyo::mir::dialect {

// ================================================================ 型 ====

std::string_view Type::name() const {
    switch (kind) {
    case TypeKind::Value: return "!xyo.value";
    case TypeKind::F64: return "!xyo.f64";
    case TypeKind::Bool: return "!xyo.bool";
    case TypeKind::I64: return "!xyo.i64";
    case TypeKind::I32: return "!xyo.i32";
    case TypeKind::Ptr: return "!xyo.ptr";
    case TypeKind::Ctx: return "!xyo.ctx";
    default: return "<none>";
    }
}

// ============================================================== 属性 ====

Attr Attr::integer(int64_t v) {
    Attr a;
    a.kind = Kind::Int;
    a.i = v;
    return a;
}
Attr Attr::real(double v) {
    Attr a;
    a.kind = Kind::Double;
    a.d = v;
    return a;
}
Attr Attr::str(std::string v) {
    Attr a;
    a.kind = Kind::Str;
    a.s = std::move(v);
    return a;
}
const std::string& Attr::asStr() const {
    static const std::string kEmpty;
    return kind == Kind::Str ? s : kEmpty;
}

// ============================================================ dialect ====

bool isTerminator(std::string_view name) {
    return name == "xyo.yield" || name == "xyo.condition" ||
           name == "func.return";
}

bool isPure(std::string_view name) {
    // メモリにも観測可能な状態にも触れない op。DCE/畳み込みの対象。
    static const std::unordered_set<std::string_view> kPure = {
        "xyo.const",    "xyo.const.f64", "xyo.add",   "xyo.sub",
        "xyo.mul",      "xyo.div",       "xyo.mod",   "xyo.add.f",
        "xyo.sub.f",    "xyo.mul.f",     "xyo.div.f", "xyo.mod.f",
        "xyo.round",    "xyo.round.f",   "xyo.mathop", "xyo.mathop.f",
        "xyo.lt",       "xyo.gt",        "xyo.eq",    "xyo.truthy",
        "xyo.arg",      "xyo.and",       "xyo.or",    "xyo.not",
        "xyo.select",   "xyo.cmp.f",     "xyo.to_num",
        "xyo.from_num", "xyo.join",      "xyo.letterof", "xyo.strlen",
        "xyo.strcontains", "xyo.band",   "xyo.bor",   "xyo.bnot",
        "xyo.boolval",  "xyo.num_ok",     "xyo.box.f",  "xyo.cmp.guarded",
        // 整数 SSA（xyo.const.i / *.i / 変換）。副作用なし。
        "xyo.const.i",  "xyo.add.i",     "xyo.sub.i", "xyo.mul.i",
        "xyo.mod.i",    "xyo.div.i",     "xyo.cmp.i",     "xyo.from_int",
        "xyo.to_int",
        "xyo.int_exact_ok",
        // 時計読みは副作用なし（未使用なら DCE 可）。時間で変わるため
        // CSE 対象（cseEligible）には入れない。
        "xyo.days2000", "xyo.days2000.f64",
    };
    return kPure.count(name) != 0;
}

bool isReadOnly(std::string_view name) {
    // メモリを読むが書かない op。CSE は不可（yield で値が変わる）だが、
    // 観測可能な副作用は無い。
    return name == "xyo.getvar" || name == "xyo.list.ptr";
}

bool isRegionOp(std::string_view name) {
    return name == "xyo.if" || name == "xyo.while" || name == "xyo.repeat" ||
           name == "xyo.forever" || name == "xyo.parfor.try" ||
           name == "func.func";
}

size_t regionCount(std::string_view name) {
    if (name == "xyo.if" || name == "xyo.while") return 2;
    if (name == "xyo.repeat" || name == "xyo.forever" ||
        name == "xyo.all_at_once" || name == "xyo.for_each" ||
        name == "xyo.wait_until" || name == "xyo.parfor.try" ||
        name == "func.func")
        return 1;
    return 0;
}

// ==================================================== 評価フック（純粋既定） ====

namespace {

// ヒープ文字列（kTagStr）かどうか。空文字列シングルトン
// （kTagBase | 3）はヒープではないため含まない。
bool isHeapStringBits(uint64_t bits) {
    return (bits >> 48) == (val::kTagStr >> 48);
}

// NaN-boxed ビットを純粋に解釈できる場合だけ ScratchVal へ変換する。
// 解釈できない場合（内容不明のヒープ文字列、未知のタグ）は nullopt。
// 色は Scratch の文字列表現 "r,g,b" として扱う（数値化は NaN→0）。
std::optional<cast::ScratchVal> pureVal(uint64_t bits) {
    if (bits == val::kEmptyStr)
        return cast::ScratchVal::string(std::string());
    if (bits == val::kUndefined)
        return cast::ScratchVal::string("undefined");
    if (val::isBoolBits(bits))
        return cast::ScratchVal::boolean(bits == val::kTrue);
    if (val::isNumberBits(bits))
        return cast::ScratchVal::number(val::bitsToDoubleUnchecked(bits));
    if (val::isColorBits(bits)) {
        const uint64_t rgb = bits & 0xFFFFFFull;
        char buf[24];
        const int len = std::snprintf(
            buf, sizeof(buf), "%u,%u,%u",
            static_cast<unsigned>((rgb >> 16) & 0xFF),
            static_cast<unsigned>((rgb >> 8) & 0xFF),
            static_cast<unsigned>(rgb & 0xFF));
        return cast::ScratchVal::string(
            std::string(buf, len > 0 ? static_cast<size_t>(len) : 0));
    }
    if (isHeapStringBits(bits)) {
        // nullptr ポインタの文字列は空文字列として扱う（旧ランタイム準拠）。
        // それ以外は内容不明なため解釈しない。
        if ((bits & val::kPtrMask) == 0)
            return cast::ScratchVal::string(std::string());
        return std::nullopt;
    }
    return std::nullopt;
}

// Scratch の数値変換（NaN は 0 に潰す）。解釈できない入力は 0（保守的）。
double pureToNumber(uint64_t bits) {
    const auto v = pureVal(bits);
    return v ? cast::toNumber(*v) : 0.0;
}

uint64_t pureNum(double d) { return val::numCanonicalBits(d); }

uint64_t pureAdd(uint64_t a, uint64_t b) {
    return pureNum(pureToNumber(a) + pureToNumber(b));
}
uint64_t pureSub(uint64_t a, uint64_t b) {
    return pureNum(pureToNumber(a) - pureToNumber(b));
}
uint64_t pureMul(uint64_t a, uint64_t b) {
    return pureNum(pureToNumber(a) * pureToNumber(b));
}
uint64_t pureDiv(uint64_t a, uint64_t b) {
    return pureNum(pureToNumber(a) / pureToNumber(b));
}
uint64_t pureMod(uint64_t a, uint64_t b) {
    return pureNum(cast::scratchMod(pureToNumber(a), pureToNumber(b)));
}

// 0 = 未満でない / 1 = 未満、の形でなく符号付き順序を返す内部用。
// 解釈できないペアは 0（等しい扱い）— ただし同一 bits は常に等値。
int pureCompare(uint64_t a, uint64_t b) {
    if (a == b) return 0;
    const auto va = pureVal(a);
    const auto vb = pureVal(b);
    if (!va || !vb) return 0;
    return cast::compare(*va, *vb);
}

int32_t pureLt(uint64_t a, uint64_t b) { return pureCompare(a, b) < 0 ? 1 : 0; }
int32_t pureGt(uint64_t a, uint64_t b) { return pureCompare(a, b) > 0 ? 1 : 0; }
int32_t pureEq(uint64_t a, uint64_t b) {
    if (a == b) return 1;
    return pureCompare(a, b) == 0 && (pureVal(a).has_value() &&
                                      pureVal(b).has_value())
               ? 1
               : 0;
}

int32_t pureTruthy(uint64_t bits) {
    if (bits == val::kUndefined) return 0;
    // 内容不明のヒープ文字列は空でないと仮定する（空文字列は通常
    // kEmptyStr シングルトンで表されるため）。
    if (isHeapStringBits(bits) && (bits & val::kPtrMask) != 0) return 1;
    const auto v = pureVal(bits);
    return v && cast::toBoolean(*v) ? 1 : 0;
}

double pureToNum(uint64_t bits) { return pureToNumber(bits); }

int32_t pureIntExactOk(uint64_t bits, int32_t nonneg) {
    // 文字列・真偽値・色・undefined・内容不明な入力は保守的に弾く
    // （正準形の整数文字列の受理はランタイムフックの責務）。
    if (!val::isNumberBits(bits)) return 0;
    const double number = val::bitsToDoubleUnchecked(bits);
    if (!std::isfinite(number) || number != std::trunc(number)) return 0;
    // -0.0 は数値への暗黙変換で観測が変わるため弾く。
    if (number == 0.0 && std::signbit(number)) return 0;
    constexpr double kBound = 1073741824.0; // 2^30
    return nonneg ? (number >= 0.0 && number <= kBound ? 1 : 0)
                  : (std::fabs(number) <= kBound ? 1 : 0);
}

double pureRound(double x) { return cast::jsRound(x); }

uint64_t pureJoin(uint64_t a, uint64_t b) {
    const auto va = pureVal(a);
    const auto vb = pureVal(b);
    if (!va || !vb) return val::kUndefined; // 畳み込み不可の番兵
    const std::string s = cast::toString(*va) + cast::toString(*vb);
    if (s.empty()) return val::kEmptyStr;
    // 非空の結果はヒープ文字列として確保できないため畳み込まない。
    return val::kUndefined;
}

// 純粋な整数リテラル検査: 素の double で、有限・整数・i32 範囲のときだけ真。
// 符号付き順序でタグ域（>= kNan）を弾くため、負の普通の double も入る
// （文字列ビットはタグ域にあるため常に false）。
bool pureIntLiteralBits(uint64_t bits, int64_t* out) {
    if (!out) return false;
    if (static_cast<int64_t>(bits) >= static_cast<int64_t>(val::kNan))
        return false;
    double d = 0.0;
    std::memcpy(&d, &bits, sizeof(d));
    if (d != d || d < -2147483648.0 || d > 2147483647.0) return false;
    if (std::trunc(d) != d) return false;
    *out = static_cast<int64_t>(d);
    return true;
}

EvalHooks g_hooks = {
    .add = &pureAdd,
    .sub = &pureSub,
    .mul = &pureMul,
    .div = &pureDiv,
    .mod = &pureMod,
    .lt = &pureLt,
    .gt = &pureGt,
    .eq = &pureEq,
    .truthy = &pureTruthy,
    .to_num = &pureToNum,
    .int_exact_ok = &pureIntExactOk,
    .num = &pureNum,
    .round = &pureRound,
    .join = &pureJoin,
    .int_literal_bits = &pureIntLiteralBits,
};

} // namespace

void setEvalHooks(const EvalHooks& hooks) { g_hooks = hooks; }

const EvalHooks& getEvalHooks() { return g_hooks; }

bool intLiteralBits(uint64_t bits, int64_t* out) {
    const EvalHooks& hooks = getEvalHooks();
    if (hooks.int_literal_bits)
        return hooks.int_literal_bits(bits, out);
    return pureIntLiteralBits(bits, out);
}

// ============================================================== Module ====

Module::Module() = default;
Module::~Module() = default;

Op* Module::alloc() {
    ops_.push_back(std::make_unique<Op>());
    Op* op = ops_.back().get();
    op->debugId = nextDebugId_++;
    return op;
}

Op* Module::create(std::string name, std::vector<Value> operands,
                   std::vector<Type> resultTypes, AttrMap attrs) {
    Op* op = alloc();
    op->name = std::move(name);
    op->operands = std::move(operands);
    op->resultTypes = std::move(resultTypes);
    op->attrs = std::move(attrs);
    return op;
}

Region* Op::addRegion() {
    regions.push_back(std::make_unique<Region>());
    Region* r = regions.back().get();
    r->owner = this;
    return r;
}

Module::Function* Module::createFunction(std::string name,
                                         std::vector<Type> argTypes,
                                         AttrMap attrs) {
    AttrMap all = std::move(attrs);
    all["sym_name"] = Attr::str(name);
    Op* fn = create("func.func", {}, {}, std::move(all));
    Region* body = fn->addRegion();
    Block* entry = body->addBlock();
    for (size_t i = 0; i < argTypes.size(); ++i) {
        Value v;
        v.block = entry;
        v.argIndex = static_cast<uint32_t>(i);
        v.type = argTypes[i];
        entry->args.push_back(v);
    }
    Function f;
    f.op = fn;
    f.name = std::move(name);
    f.body = entry;
    f.argTypes = std::move(argTypes);
    functions_.push_back(std::move(f));
    return &functions_.back();
}

Module::Function* Module::function(std::string_view name) {
    for (auto& f : functions_)
        if (f.name == name) return &f;
    return nullptr;
}

void Module::forEachOp(const std::function<void(Op&)>& fn) {
    std::function<void(Block&)> walkBlock = [&](Block& b) {
        for (Op* op : b.ops) {
            fn(*op);
            for (auto& r : op->regions)
                for (auto& child : r->blocks) walkBlock(*child);
        }
    };
    for (auto& f : functions_) walkBlock(*f.body);
}

void Module::forEachOp(const std::function<void(Op&)>& fn) const {
    const_cast<Module*>(this)->forEachOp(fn);
}

size_t Module::opCount() const {
    size_t n = 0;
    const_cast<Module*>(this)->forEachOp([&](Op&) { ++n; });
    return n;
}

// ============================================================= Builder ====

Op* Builder::create(std::string name, std::vector<Value> operands,
                    std::vector<Type> resultTypes, AttrMap attrs) {
    Op* op = m_.create(std::move(name), std::move(operands),
                       std::move(resultTypes), std::move(attrs));
    op->parent = b_;
    if (b_) b_->ops.push_back(op);
    return op;
}

Op* Builder::createTerminator(std::string name, std::vector<Value> operands,
                              AttrMap attrs) {
    return create(std::move(name), std::move(operands), {}, std::move(attrs));
}

Value Builder::unary(std::string name, Value a, Type result, AttrMap attrs) {
    Op* op = create(std::move(name), {a}, {result}, std::move(attrs));
    return op->result(0);
}

Value Builder::binary(std::string name, Value a, Value b, Type result,
                      AttrMap attrs) {
    Op* op = create(std::move(name), {a, b}, {result}, std::move(attrs));
    return op->result(0);
}

Value Builder::cst(uint64_t bits) {
    Op* op = create("xyo.const", {}, {Type::value()},
                    {{"bits", Attr::integer(static_cast<int64_t>(bits))}});
    return op->result(0);
}

Value Builder::cstNum(double d) {
    return cst(val::numCanonicalBits(d));
}

Value Builder::cstF64(double d) {
    Op* op = create("xyo.const.f64", {}, {Type::f64()}, {{"d", Attr::real(d)}});
    return op->result(0);
}

Value Builder::getVar(const std::string& id, const std::string& name) {
    Op* op = create("xyo.getvar", {}, {Type::value()},
                    {{"id", Attr::str(id)}, {"name", Attr::str(name)}});
    return op->result(0);
}

void Builder::setVar(const std::string& id, const std::string& name, Value v) {
    create("xyo.setvar", {v}, {},
           {{"id", Attr::str(id)}, {"name", Attr::str(name)}});
}

// =========================================================== verifier ====

namespace {

struct Verifier {
    std::vector<Diagnostic>* errors;
    uint64_t count = 0;

    void fail(Op* op, std::string msg) {
        ++count;
        if (errors) errors->push_back({std::move(msg), op});
    }

    static bool contains(const Block* ancestor, const Block* block) {
        const Block* b = block;
        while (b) {
            if (b == ancestor) return true;
            if (!b->parent) return false;
            Op* owner = b->parent->owner;
            b = owner ? owner->parent : nullptr;
        }
        return false;
    }

    static std::optional<size_t> opIndex(const Block* b, const Op* op) {
        for (size_t i = 0; i < b->ops.size(); ++i)
            if (b->ops[i] == op) return i;
        return std::nullopt;
    }

    bool visible(const Value& v, const Block* cur, size_t curIndex,
                 Op* user) {
        if (!v.valid()) {
            std::string ctx;
            const Block* pb = cur;
            for (int d = 0; d < 3 && pb; ++d) {
                Op* ow = pb->parent ? pb->parent->owner : nullptr;
                ctx += ow ? " <" + ow->name + ">" : " <top>";
                pb = ow ? ow->parent : nullptr;
            }
            fail(user, "operand is empty for " + user->name + " idx=" +
                     std::to_string(user->operands.size()) + " ctx:" + ctx);
            return false;
        }
        if (!v.type.valid()) {
            fail(user, "operand has no type");
            return false;
        }
        if (v.isBlockArg()) {
            if (!contains(v.block, cur)) {
                fail(user, "block argument used outside its region");
                return false;
            }
            return true;
        }
        if (!v.op->parent) {
            fail(user, "operand result has no parent block");
            return false;
        }
        if (v.index >= v.op->resultTypes.size()) {
            fail(user, "operand result index out of range");
            return false;
        }
        if (v.op->parent == cur) {
            auto idx = opIndex(cur, v.op);
            if (!idx || *idx >= curIndex) {
                if (std::getenv("XYO_MLIR_VDBG"))
                    std::fprintf(stderr, "[verify] %s uses %s (%d) at %zu\n",
                                 user ? user->name.c_str() : "?",
                                 v.op ? v.op->name.c_str() : "?",
                                 idx ? (int)*idx : -1, curIndex);
                fail(user, "use before definition in block");
                return false;
            }
            return true;
        }
        if (!contains(v.op->parent, cur)) {
            if (std::getenv("XYO_MLIR_VDBG"))
                std::fprintf(stderr, "[verify] %s uses %s in sibling\n",
                             user ? user->name.c_str() : "?",
                             v.op ? v.op->name.c_str() : "?");
            fail(user, "value defined in a sibling/dead region");
            return false;
        }
        return true;
    }

    void block(Block& b, bool isFunctionEntry) {
        for (size_t i = 0; i < b.ops.size(); ++i) {
            Op& op = *b.ops[i];
            if (op.parent != &b) fail(&op, "op parent block mismatch");
            if (dialect::isTerminator(op.name) && i + 1 != b.ops.size())
                fail(&op, "terminator is not the last op");
            if (!dialect::isTerminator(op.name) && i + 1 == b.ops.size() &&
                !isFunctionEntry && !b.ops.empty())
                fail(&op, "region block has no terminator");
            const size_t expected = dialect::regionCount(op.name);
            if (expected != op.regions.size())
                fail(&op, "region count mismatch for " + op.name);
            for (size_t a = 0; a < op.operands.size(); ++a) {
                const Value& v = op.operands[a];
                visible(v, &b, i, &op);
                if (v.type != op.operands[a].type) {
                    fail(&op, "operand type changed while verifying");
                }
            }
            for (auto& r : op.regions) {
                if (r->blocks.empty()) {
                    fail(&op, "region has no block");
                    continue;
                }
                for (size_t bi = 0; bi < r->blocks.size(); ++bi) {
                    Block& child = *r->blocks[bi];
                    if (bi == 0 && op.name != "func.func" &&
                        !child.args.empty()) {
                        // 入口 block の引数は op の iter_args に対応する。
                    }
                    block(child, op.name == "func.func");
                }
            }
        }
    }
};

} // namespace

bool verify(Module& m, std::vector<Diagnostic>* errors) {
    Verifier v{errors};
    for (auto& f : m.functions()) {
        if (!f.op || f.op->regions.size() != 1) {
            v.fail(f.op, "function has no body region");
            continue;
        }
        if (!f.body) {
            v.fail(f.op, "function has no entry block");
            continue;
        }
        v.block(*f.body, /*isFunctionEntry=*/true);
        // 関数シグネチャと entry block 引数の一致。
        if (f.body->args.size() != f.argTypes.size())
            v.fail(f.op, "function signature/entry args mismatch");
    }
    return v.count == 0;
}

bool verify(Module& m, VerifyResult& out) {
    out.errors.clear();
    out.ok = verify(m, &out.errors);
    return out.ok;
}

// ============================================================= printer ====

namespace {

struct Key {
    const void* owner = nullptr;
    uint32_t index = 0;
    bool blockArg = false;
    bool operator<(const Key& o) const {
        if (owner != o.owner) return owner < o.owner;
        if (index != o.index) return index < o.index;
        return blockArg < o.blockArg;
    }
};

std::string attrsToString(const AttrMap& attrs) {
    if (attrs.empty()) return {};
    std::string out = " {";
    bool first = true;
    for (const auto& [k, a] : attrs) {
        if (!first) out += ", ";
        first = false;
        out += k;
        out += " = ";
        switch (a.kind) {
        case Attr::Kind::Int:
            out += std::to_string(a.i) + " : i64";
            break;
        case Attr::Kind::Double: {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.17g", a.d);
            out += buf;
            out += " : f64";
            break;
        }
        case Attr::Kind::Str: {
            out += '"';
            for (char c : a.s) {
                if (c == '"' || c == '\\') out += '\\';
                out += c;
            }
            out += '"';
            break;
        }
        default: out += "none";
        }
    }
    out += "}";
    return out;
}

struct Printer {
    std::map<Key, std::string> names;
    uint64_t next = 0;
    std::string out;

    Key keyOf(const Value& v) {
        if (v.isBlockArg())
            return Key{v.block, v.argIndex, true};
        return Key{v.op, v.index, false};
    }

    std::string nameOf(const Value& v) {
        auto it = names.find(keyOf(v));
        if (it != names.end()) return it->second;
        return "%?";
    }

    void assignBlock(Block& b) {
        for (auto& arg : b.args) {
            names[keyOf(arg)] = "%" + std::to_string(next++);
        }
        for (Op* op : b.ops) assignOp(*op);
    }

    void assignOp(Op& op) {
        for (size_t i = 0; i < op.resultTypes.size(); ++i) {
            names[Key{&op, static_cast<uint32_t>(i), false}] =
                "%" + std::to_string(next++);
        }
        for (auto& r : op.regions)
            for (auto& b : r->blocks) assignBlock(*b);
    }

    void printOp(Op& op, int indent) {
        std::string pad(static_cast<size_t>(indent) * 2, ' ');
        out += pad;
        if (!op.resultTypes.empty()) {
            bool first = true;
            for (size_t i = 0; i < op.resultTypes.size(); ++i) {
                if (!first) out += ", ";
                first = false;
                Value v;
                v.op = &op;
                v.index = static_cast<uint32_t>(i);
                out += nameOf(v);
            }
            out += " = ";
        }
        out += '"' + op.name + '"';
        out += "(";
        for (size_t i = 0; i < op.operands.size(); ++i) {
            if (i) out += ", ";
            out += nameOf(op.operands[i]);
        }
        out += ")";
        out += attrsToString(op.attrs);
        if (!op.regions.empty()) {
            out += " (";
            for (size_t ri = 0; ri < op.regions.size(); ++ri) {
                if (ri) out += ", ";
                out += "{\n";
                for (auto& b : op.regions[ri]->blocks)
                    printBlock(*b, indent + 1);
                out += pad + "  }";
            }
            out += ")";
        }
        out += " : (";
        for (size_t i = 0; i < op.operands.size(); ++i) {
            if (i) out += ", ";
            out += std::string(op.operands[i].type.name());
        }
        out += ") -> (";
        for (size_t i = 0; i < op.resultTypes.size(); ++i) {
            if (i) out += ", ";
            out += std::string(op.resultTypes[i].name());
        }
        out += ")\n";
    }

    void printBlock(Block& b, int indent) {
        std::string pad(static_cast<size_t>(indent) * 2, ' ');
        out += pad + "^bb" + std::to_string(b.index) + "(";
        for (size_t i = 0; i < b.args.size(); ++i) {
            if (i) out += ", ";
            out += nameOf(b.args[i]) + ": " +
                   std::string(b.args[i].type.name());
        }
        out += "):\n";
        for (Op* op : b.ops) printOp(*op, indent + 1);
    }
};

} // namespace

std::string Module::print() const {
    Printer p;
    for (auto& f : functions_)
        if (f.op) p.assignOp(*f.op);
    for (auto& f : functions_) {
        p.out += "func.func @" + f.name + "(";
        for (size_t i = 0; i < f.body->args.size(); ++i) {
            if (i) p.out += ", ";
            p.out += p.nameOf(f.body->args[i]) + ": " +
                     std::string(f.body->args[i].type.name());
        }
        p.out += ") {\n";
        for (Op* op : f.body->ops) p.printOp(*op, 1);
        p.out += "}\n";
    }
    return p.out;
}

} // namespace xyo::mir::dialect
