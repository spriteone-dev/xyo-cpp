// xyo-mir: 定数トリップの CtrlRepeat ループをコンパイル時に評価して畳むパス。
// Rust `src/opt/const_loop.rs` の移植。
#include "xyo_mir/opt.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xyo_mir/cast.hpp"

namespace xyo::mir::opt {
namespace {

constexpr double kMaxTrips = 10000.0;

struct ConstVal {
    enum class Kind { F64, I64, Bool };

    Kind kind = Kind::F64;
    double f = 0.0;
    int64_t i = 0;
    bool b = false;

    static ConstVal fromF64(double v) {
        ConstVal c;
        c.kind = Kind::F64;
        c.f = v;
        return c;
    }
    static ConstVal fromI64(int64_t v) {
        ConstVal c;
        c.kind = Kind::I64;
        c.i = v;
        return c;
    }
    static ConstVal fromBool(bool v) {
        ConstVal c;
        c.kind = Kind::Bool;
        c.b = v;
        return c;
    }

    bool matchesTy(ValType ty) const {
        return (kind == Kind::F64 && ty == ValType::F64) ||
               (kind == Kind::I64 && ty == ValType::I64) ||
               (kind == Kind::Bool && ty == ValType::Bool);
    }
};

double scratchRound(double x) {
    if (!std::isfinite(x)) return x;
    return std::floor(x + 0.5);
}

std::optional<int64_t> tripCount(const ConstVal& count) {
    switch (count.kind) {
        case ConstVal::Kind::F64: {
            const double trips = scratchRound(count.f);
            if (!std::isfinite(trips) || trips < 0.0 || trips > kMaxTrips) {
                return std::nullopt;
            }
            return static_cast<int64_t>(trips);
        }
        case ConstVal::Kind::I64:
            if (count.i < 0 || count.i > 10000) return std::nullopt;
            return count.i;
        case ConstVal::Kind::Bool:
            return std::nullopt;
    }
    return std::nullopt;
}

bool define(const OpNode& node, const ConstVal& val,
            std::unordered_map<ValueId, ConstVal>& env) {
    if (node.results.empty()) return false;
    env[node.results.front().id] = val;
    return true;
}

bool lookupF(const std::unordered_map<ValueId, ConstVal>& env, ValueId id, double& out) {
    const auto it = env.find(id);
    if (it == env.end() || it->second.kind != ConstVal::Kind::F64) return false;
    out = it->second.f;
    return true;
}

bool lookupI(const std::unordered_map<ValueId, ConstVal>& env, ValueId id, int64_t& out) {
    const auto it = env.find(id);
    if (it == env.end() || it->second.kind != ConstVal::Kind::I64) return false;
    out = it->second.i;
    return true;
}

bool lookupB(const std::unordered_map<ValueId, ConstVal>& env, ValueId id, bool& out) {
    const auto it = env.find(id);
    if (it == env.end() || it->second.kind != ConstVal::Kind::Bool) return false;
    out = it->second.b;
    return true;
}

// Rust の `f64 as i64`（飽和トランケーション、NaN は 0）。
int64_t f64ToI64Saturating(double x) {
    if (std::isnan(x)) return 0;
    if (x >= 9223372036854775808.0) return std::numeric_limits<int64_t>::max();
    if (x <= -9223372036854775809.0) return std::numeric_limits<int64_t>::min();
    return static_cast<int64_t>(x);
}

int64_t wrappingAdd(int64_t x, int64_t y) {
    return static_cast<int64_t>(static_cast<uint64_t>(x) + static_cast<uint64_t>(y));
}
int64_t wrappingSub(int64_t x, int64_t y) {
    return static_cast<int64_t>(static_cast<uint64_t>(x) - static_cast<uint64_t>(y));
}
int64_t wrappingMul(int64_t x, int64_t y) {
    return static_cast<int64_t>(static_cast<uint64_t>(x) * static_cast<uint64_t>(y));
}

std::optional<std::vector<ConstVal>> evalLoop(
    const Region& body, int64_t trips, const std::vector<ConstVal>& init,
    const std::unordered_map<ValueId, ConstVal>& outer) {
    if (body.params.size() != init.size()) return std::nullopt;
    if (!body.params.empty()) {
        if (body.ops.empty()) return std::nullopt;
        const Op& last = body.ops.back().op;
        if (last.kind != OpKind::CtrlContinue || last.values.size() != body.params.size()) {
            return std::nullopt;
        }
    }
    std::vector<ConstVal> carried = init;
    for (int64_t t = 0; t < trips; ++t) {
        std::unordered_map<ValueId, ConstVal> env = outer;
        for (size_t k = 0; k < body.params.size(); ++k) {
            env[body.params[k].id] = carried[k];
        }
        std::optional<std::vector<ConstVal>> next;
        for (const OpNode& node : body.ops) {
            const Op& op = node.op;
            double x = 0.0;
            double y = 0.0;
            int64_t xi = 0;
            int64_t yi = 0;
            bool xb = false;
            bool yb = false;
            switch (op.kind) {
                case OpKind::ConstF64:
                    if (!define(node, ConstVal::fromF64(op.f64Value), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::ConstI64:
                    if (!define(node, ConstVal::fromI64(op.i64Value), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::ConstBool:
                    if (!define(node, ConstVal::fromBool(op.boolValue), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Add:
                    if (!lookupF(env, op.a, x) || !lookupF(env, op.b, y) ||
                        !define(node, ConstVal::fromF64(x + y), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Sub:
                    if (!lookupF(env, op.a, x) || !lookupF(env, op.b, y) ||
                        !define(node, ConstVal::fromF64(x - y), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Mul:
                    if (!lookupF(env, op.a, x) || !lookupF(env, op.b, y) ||
                        !define(node, ConstVal::fromF64(x * y), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Div:
                    if (!lookupF(env, op.a, x) || !lookupF(env, op.b, y) ||
                        !define(node, ConstVal::fromF64(x / y), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Mod:
                    if (!lookupF(env, op.a, x) || !lookupF(env, op.b, y) ||
                        !define(node, ConstVal::fromF64(cast::scratchMod(x, y)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Neg:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(-x), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Abs:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(std::fabs(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Floor:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(std::floor(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Ceil:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(std::ceil(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Round:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(scratchRound(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Sqrt:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(std::sqrt(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Sin:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(cast::scratchSin(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Cos:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(cast::scratchCos(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64Tan:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromF64(cast::scratchTan(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64Add:
                    if (!lookupI(env, op.a, xi) || !lookupI(env, op.b, yi) ||
                        !define(node, ConstVal::fromI64(wrappingAdd(xi, yi)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64Sub:
                    if (!lookupI(env, op.a, xi) || !lookupI(env, op.b, yi) ||
                        !define(node, ConstVal::fromI64(wrappingSub(xi, yi)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64Mul:
                    if (!lookupI(env, op.a, xi) || !lookupI(env, op.b, yi) ||
                        !define(node, ConstVal::fromI64(wrappingMul(xi, yi)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64Eq:
                    if (!lookupI(env, op.a, xi) || !lookupI(env, op.b, yi) ||
                        !define(node, ConstVal::fromBool(xi == yi), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64Lt:
                    if (!lookupI(env, op.a, xi) || !lookupI(env, op.b, yi) ||
                        !define(node, ConstVal::fromBool(xi < yi), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64Gt:
                    if (!lookupI(env, op.a, xi) || !lookupI(env, op.b, yi) ||
                        !define(node, ConstVal::fromBool(xi > yi), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::I64ToF64:
                    if (!lookupI(env, op.a, xi) ||
                        !define(node, ConstVal::fromF64(static_cast<double>(xi)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::F64ToI64:
                    if (!lookupF(env, op.a, x) ||
                        !define(node, ConstVal::fromI64(f64ToI64Saturating(x)), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::BoolNot:
                    if (!lookupB(env, op.a, xb) ||
                        !define(node, ConstVal::fromBool(!xb), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::BoolAnd:
                    if (!lookupB(env, op.a, xb) || !lookupB(env, op.b, yb) ||
                        !define(node, ConstVal::fromBool(xb && yb), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::BoolOr:
                    if (!lookupB(env, op.a, xb) || !lookupB(env, op.b, yb) ||
                        !define(node, ConstVal::fromBool(xb || yb), env)) {
                        return std::nullopt;
                    }
                    break;
                case OpKind::CtrlContinue: {
                    std::vector<ConstVal> nv;
                    nv.reserve(op.values.size());
                    for (const ValueId v : op.values) {
                        const auto it = env.find(v);
                        if (it == env.end()) return std::nullopt;
                        nv.push_back(it->second);
                    }
                    next = std::move(nv);
                    goto nextIteration;
                }
                default:
                    return std::nullopt;
            }
        }
    nextIteration:
        if (body.params.empty()) continue;
        if (!next.has_value()) return std::nullopt;
        carried = std::move(*next);
    }
    return carried;
}

std::pair<Op, TypeMask> constOp(const ConstVal& val) {
    switch (val.kind) {
        case ConstVal::Kind::F64:
            return {Op::constF64(val.f), TypeMask::fromF64(val.f)};
        case ConstVal::Kind::I64:
            return {Op::constI64(val.i), TypeMask::NUMBER_INT};
        case ConstVal::Kind::Bool:
            return {Op::constBool(val.b), TypeMask::BOOLEAN};
    }
    return {Op::constF64(0.0), TypeMask::NUMBER_INT};
}

using Replacement = std::vector<std::pair<OpNode, ConstVal>>;

std::optional<Replacement> tryFoldLoop(
    const OpNode& node, const std::unordered_map<ValueId, ConstVal>& consts) {
    if (node.op.kind != OpKind::CtrlRepeat) return std::nullopt;
    const Op& op = node.op;
    const Region& body = *op.body;
    const auto countIt = consts.find(op.count);
    if (countIt == consts.end()) return std::nullopt;
    const std::optional<int64_t> trips = tripCount(countIt->second);
    if (!trips.has_value()) return std::nullopt;
    if (op.initArgs.size() != body.params.size() ||
        node.results.size() != body.params.size()) {
        return std::nullopt;
    }
    for (size_t k = 0; k < node.results.size(); ++k) {
        if (node.results[k].ty != body.params[k].ty) return std::nullopt;
    }
    std::vector<ConstVal> carried;
    carried.reserve(op.initArgs.size());
    for (size_t k = 0; k < op.initArgs.size(); ++k) {
        const auto it = consts.find(op.initArgs[k]);
        if (it == consts.end()) return std::nullopt;
        if (!it->second.matchesTy(body.params[k].ty)) return std::nullopt;
        carried.push_back(it->second);
    }
    if (!regionEffects(body).isPure()) return std::nullopt;
    const std::optional<std::vector<ConstVal>> finals =
        evalLoop(body, *trips, carried, consts);
    if (!finals.has_value()) return std::nullopt;
    Replacement out;
    out.reserve(node.results.size());
    for (size_t k = 0; k < node.results.size(); ++k) {
        const ConstVal val = (*finals)[k];
        if (!val.matchesTy(node.results[k].ty)) return std::nullopt;
        const std::pair<Op, TypeMask> cm = constOp(val);
        out.emplace_back(
            OpNode::single(cm.first, node.results[k].id, node.results[k].ty, cm.second),
            val);
    }
    return out;
}

void recordIfConst(const OpNode& node,
                   std::unordered_map<ValueId, ConstVal>& consts) {
    if (node.results.empty()) return;
    const ValueId id = node.results.front().id;
    switch (node.op.kind) {
        case OpKind::ConstF64:
            consts[id] = ConstVal::fromF64(node.op.f64Value);
            break;
        case OpKind::ConstI64:
            consts[id] = ConstVal::fromI64(node.op.i64Value);
            break;
        case OpKind::ConstBool:
            consts[id] = ConstVal::fromBool(node.op.boolValue);
            break;
        default:
            break;
    }
}

size_t foldRegion(Region& region,
                  const std::unordered_map<ValueId, ConstVal>& seed);
size_t foldChildren(Op& op, const std::unordered_map<ValueId, ConstVal>& consts) {
    switch (op.kind) {
        case OpKind::CtrlIf: {
            size_t n = foldRegion(*op.thenRegion, consts);
            if (op.elseRegion.has_value()) n += foldRegion(**op.elseRegion, consts);
            return n;
        }
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            return foldRegion(*op.body, consts);
        case OpKind::CtrlWhile: {
            const size_t n = foldRegion(*op.condRegion, consts);
            return n + foldRegion(*op.bodyRegion, consts);
        }
        default:
            return 0;
    }
}

size_t foldRegion(Region& region,
                  const std::unordered_map<ValueId, ConstVal>& seed) {
    std::unordered_map<ValueId, ConstVal> consts = seed;
    for (const BlockParam& p : region.params) consts.erase(p.id);
    size_t folded = 0;
    size_t i = 0;
    while (i < region.ops.size()) {
        folded += foldChildren(region.ops[i].op, consts);
        std::optional<Replacement> replacement = tryFoldLoop(region.ops[i], consts);
        if (replacement.has_value()) {
            OpNode node = std::move(region.ops[i]);
            const std::optional<SourceRef> source = node.source;
            region.ops.erase(region.ops.begin() + static_cast<std::ptrdiff_t>(i));
            const size_t nNew = replacement->size();
            for (size_t k = 0; k < replacement->size(); ++k) {
                OpNode& newNode = (*replacement)[k].first;
                const ConstVal val = (*replacement)[k].second;
                newNode.source = (k == 0) ? source : std::nullopt;
                if (!newNode.results.empty()) {
                    consts[newNode.results.front().id] = val;
                }
                region.ops.insert(region.ops.begin() +
                                      static_cast<std::ptrdiff_t>(i + k),
                                  std::move(newNode));
            }
            folded += 1;
            if (nNew > 0) i += nNew;
        } else {
            recordIfConst(region.ops[i], consts);
            ++i;
        }
    }
    return folded;
}

} // namespace

size_t runConstLoopFold(Module& module) {
    size_t total = 0;
    const std::unordered_map<ValueId, ConstVal> empty;
    for (int round = 0; round < 4; ++round) {
        size_t changed = 0;
        for (Target& target : module.targets) {
            for (Procedure& proc : target.procedures) {
                changed += foldRegion(proc.body, empty);
            }
            for (Script& script : target.scripts) {
                changed += foldRegion(script.body, empty);
            }
        }
        total += changed;
        if (changed == 0) break;
    }
    return total;
}

} // namespace xyo::mir::opt
