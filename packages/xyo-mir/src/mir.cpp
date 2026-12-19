// xyo-mir: IR モデル実装（効果計算・使用走査・Schema v2 JSON ラウンドトリップ）。
// Rust `src/ir/model.rs` の serde 形式に厳密準拠する:
//   Op は adjacently tagged {"op": <snake>, "data": <payload>}（tuple は配列、新type は素値、
//   struct はオブジェクト）。HatKind は {"kind": ..., "value": ...}。YieldKind は外部タグ形式。
#include "xyo_mir/mir.hpp"

#include <array>
#include <cmath>
#include <limits>

namespace xyo::mir {

namespace {

const std::array<const char*, 89> kOpNames = {{
    "const_f64", "const_i64", "const_bool", "const_str",
    "cast_to_num", "cast_to_num_or_nan", "cast_to_bool", "cast_to_str", "cast_box",
    "sc_add", "sc_sub", "sc_mul", "sc_div", "sc_mod", "sc_eq", "sc_lt", "sc_gt",
    "sc_join", "sc_letter_of", "sc_str_len", "sc_str_contains", "sc_random",
    "f64_add", "f64_sub", "f64_mul", "f64_div", "f64_mod", "f64_neg", "f64_abs",
    "f64_floor", "f64_ceil", "f64_round", "f64_sqrt", "f64_sin", "f64_cos",
    "f64_tan", "f64_asin", "f64_acos", "f64_atan", "f64_ln", "f64_log10",
    "f64_exp", "f64_pow10", "f64_eq", "f64_lt", "f64_gt",
    "i64_add", "i64_sub", "i64_mul", "i64_eq", "i64_lt", "i64_gt", "i64_to_f64",
    "f64_to_i64",
    "bool_not", "bool_and", "bool_or",
    "var_get", "var_set", "var_get_f64", "var_set_f64",
    "list_get", "list_get_f64", "list_replace", "list_replace_f64", "list_push",
    "list_insert", "list_delete", "list_delete_all", "list_len", "list_index_of",
    "list_contains", "list_contents",
    "list_zip", "list_map_scalar",
    "ctrl_if", "ctrl_repeat", "ctrl_for_each", "ctrl_while", "ctrl_forever",
    "ctrl_yield_values", "ctrl_continue", "ctrl_call", "ctrl_return", "ctrl_stop",
    "yield", "host", "ext_call", "host_call",
}};

EffectMask regionEffectsBox(const Box<Region>& b) { return regionEffects(*b); }

void appendUses(const std::vector<ValueId>& v, std::vector<ValueId>& out) {
    out.insert(out.end(), v.begin(), v.end());
}

void collectNestedUses(const Op& op, std::vector<ValueId>& out) {
    switch (op.kind) {
        case OpKind::CtrlIf:
            appendUses(regionUses(*op.thenRegion), out);
            if (op.elseRegion) appendUses(regionUses(**op.elseRegion), out);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            appendUses(regionUses(*op.body), out);
            break;
        case OpKind::CtrlWhile:
            appendUses(regionUses(*op.condRegion), out);
            appendUses(regionUses(*op.bodyRegion), out);
            break;
        default:
            break;
    }
}

template <typename F>
void remapDirect(Op& op, const F& f) {
    auto m = [&f](ValueId& v) { v = f(v); };
    switch (op.kind) {
        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
        case OpKind::CastToBool:
        case OpKind::CastToStr:
        case OpKind::CastBox:
        case OpKind::ScStrLen:
        case OpKind::F64Neg:
        case OpKind::F64Abs:
        case OpKind::F64Floor:
        case OpKind::F64Ceil:
        case OpKind::F64Round:
        case OpKind::F64Sqrt:
        case OpKind::F64Sin:
        case OpKind::F64Cos:
        case OpKind::F64Tan:
        case OpKind::F64Asin:
        case OpKind::F64Acos:
        case OpKind::F64Atan:
        case OpKind::F64Ln:
        case OpKind::F64Log10:
        case OpKind::F64Exp:
        case OpKind::F64Pow10:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::BoolNot:
            m(op.a);
            break;
        case OpKind::ScAdd:
        case OpKind::ScSub:
        case OpKind::ScMul:
        case OpKind::ScDiv:
        case OpKind::ScMod:
        case OpKind::ScEq:
        case OpKind::ScLt:
        case OpKind::ScGt:
        case OpKind::ScJoin:
        case OpKind::ScLetterOf:
        case OpKind::ScStrContains:
        case OpKind::ScRandom:
        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
            m(op.a); m(op.b);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
        case OpKind::ListPush:
            m(op.value);
            break;
        case OpKind::ListGet:
        case OpKind::ListGetF64:
        case OpKind::ListDelete:
            m(op.index);
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
        case OpKind::ListInsert:
            m(op.index); m(op.value);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            m(op.item);
            break;
        case OpKind::ListZip:
            m(op.len);
            break;
        case OpKind::ListMapScalar:
            m(op.scalar); m(op.len);
            break;
        case OpKind::CtrlIf:
            m(op.cond);
            break;
        case OpKind::CtrlRepeat:
            m(op.count);
            for (ValueId& v : op.initArgs) m(v);
            break;
        case OpKind::CtrlForEach:
            m(op.count);
            for (ValueId& v : op.initArgs) m(v);
            break;
        case OpKind::CtrlWhile:
        case OpKind::CtrlForever:
            for (ValueId& v : op.initArgs) m(v);
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            for (ValueId& v : op.values) m(v);
            break;
        case OpKind::CtrlCall:
        case OpKind::Host:
        case OpKind::ExtCall:
        case OpKind::HostCall:
            for (ValueId& v : op.args) m(v);
            break;
        case OpKind::CtrlReturn:
            if (op.returnValue) m(*op.returnValue);
            break;
        default:
            break;
    }
}

template <typename F>
void remapNested(Op& op, const F& f) {
    switch (op.kind) {
        case OpKind::CtrlIf:
            remapRegionUses(*op.thenRegion, f);
            if (op.elseRegion) remapRegionUses(**op.elseRegion, f);
            break;
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
        case OpKind::CtrlForEach:
            remapRegionUses(*op.body, f);
            break;
        case OpKind::CtrlWhile:
            remapRegionUses(*op.condRegion, f);
            remapRegionUses(*op.bodyRegion, f);
            break;
        default:
            break;
    }
}

// ---------------- JSON エンコード ----------------

JsonValue jU32(uint32_t v) { return JsonValue(static_cast<double>(v)); }
JsonValue jMask(TypeMask m) { return JsonValue(static_cast<double>(m.bits)); }
JsonValue jEffect(EffectMask m) { return JsonValue(static_cast<double>(m.bits)); }
JsonValue jValType(ValType t) { return JsonValue(std::string(valTypeName(t))); }

JsonValue jValueIds(const std::vector<ValueId>& ids) {
    JsonArray arr;
    arr.reserve(ids.size());
    for (ValueId id : ids) arr.push_back(jU32(id));
    return JsonValue(std::move(arr));
}

JsonValue sourceToJson(const SourceRef& s) {
    JsonObject o;
    o["target"] = JsonValue(s.target);
    o["block_id"] = JsonValue(s.blockId);
    o["opcode"] = JsonValue(s.opcode);
    return JsonValue(std::move(o));
}

JsonValue valFactsToJson(const VarFacts& f) {
    JsonObject o;
    o["type_mask"] = jMask(f.typeMask);
    if (f.intRange) {
        JsonArray a;
        a.push_back(JsonValue(static_cast<double>(f.intRange->min)));
        a.push_back(JsonValue(static_cast<double>(f.intRange->max)));
        o["int_range"] = JsonValue(std::move(a));
    }
    o["is_cloud"] = JsonValue(f.isCloud);
    o["is_monitored_slider"] = JsonValue(f.isMonitoredSlider);
    return JsonValue(std::move(o));
}

JsonValue listFactsToJson(const ListFacts& f) {
    JsonObject o;
    o["elem_mask"] = jMask(f.elemMask);
    if (f.elemIntRange) {
        JsonArray a;
        a.push_back(JsonValue(static_cast<double>(f.elemIntRange->min)));
        a.push_back(JsonValue(static_cast<double>(f.elemIntRange->max)));
        o["elem_int_range"] = JsonValue(std::move(a));
    }
    if (f.fixedLength) o["fixed_length"] = jU32(*f.fixedLength);
    o["dense_numeric"] = JsonValue(f.denseNumeric);
    return JsonValue(std::move(o));
}

JsonValue blockParamToJson(const BlockParam& p) {
    JsonObject o;
    o["id"] = jU32(p.id);
    o["ty"] = jValType(p.ty);
    o["mask"] = jMask(p.mask);
    return JsonValue(std::move(o));
}

JsonValue opResultToJson(const OpResult& r) {
    JsonObject o;
    o["id"] = jU32(r.id);
    o["ty"] = jValType(r.ty);
    o["mask"] = jMask(r.mask);
    return JsonValue(std::move(o));
}

JsonValue regionToJson(const Region& region);
JsonValue opToJson(const Op& op);

JsonValue opNodeToJson(const OpNode& node) {
    JsonObject o;
    o["op"] = opToJson(node.op);
    if (!node.results.empty()) {
        JsonArray arr;
        for (const OpResult& r : node.results) arr.push_back(opResultToJson(r));
        o["results"] = JsonValue(std::move(arr));
    }
    o["effects"] = jEffect(node.effects);
    if (node.source) o["source"] = sourceToJson(*node.source);
    return JsonValue(std::move(o));
}

JsonValue regionToJson(const Region& region) {
    JsonObject o;
    if (!region.params.empty()) {
        JsonArray arr;
        for (const BlockParam& p : region.params) arr.push_back(blockParamToJson(p));
        o["params"] = JsonValue(std::move(arr));
    }
    JsonArray ops;
    ops.reserve(region.ops.size());
    for (const OpNode& n : region.ops) ops.push_back(opNodeToJson(n));
    o["ops"] = JsonValue(std::move(ops));
    return JsonValue(std::move(o));
}

JsonValue yieldKindToJson(const YieldKind& y) {
    if (y.kind == YieldKind::Kind::WaitPoll) {
        JsonObject o;
        o["wait_poll"] = JsonValue(std::string(pollOpName(y.poll)));
        return JsonValue(std::move(o));
    }
    return JsonValue(std::string(yieldKindName(y.kind)));
}

JsonValue opToJson(const Op& op) {
    JsonObject out;
    out["op"] = JsonValue(std::string(opKindSerdeName(op.kind)));
    JsonValue data;
    auto unaryData = [&]() { data = jU32(op.a); };
    auto binaryData = [&]() {
        JsonArray a;
        a.push_back(jU32(op.a));
        a.push_back(jU32(op.b));
        data = JsonValue(std::move(a));
    };

    switch (op.kind) {
        case OpKind::ConstF64: data = JsonValue(op.f64Value); break;
        case OpKind::ConstI64: data = JsonValue(static_cast<double>(op.i64Value)); break;
        case OpKind::ConstBool: data = JsonValue(op.boolValue); break;
        case OpKind::ConstStr: data = jU32(op.strValue); break;
        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
        case OpKind::CastToBool:
        case OpKind::CastToStr:
        case OpKind::CastBox:
        case OpKind::ScStrLen:
        case OpKind::F64Neg:
        case OpKind::F64Abs:
        case OpKind::F64Floor:
        case OpKind::F64Ceil:
        case OpKind::F64Round:
        case OpKind::F64Sqrt:
        case OpKind::F64Sin:
        case OpKind::F64Cos:
        case OpKind::F64Tan:
        case OpKind::F64Asin:
        case OpKind::F64Acos:
        case OpKind::F64Atan:
        case OpKind::F64Ln:
        case OpKind::F64Log10:
        case OpKind::F64Exp:
        case OpKind::F64Pow10:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::BoolNot:
            unaryData();
            break;
        case OpKind::ScAdd:
        case OpKind::ScSub:
        case OpKind::ScMul:
        case OpKind::ScDiv:
        case OpKind::ScMod:
        case OpKind::ScEq:
        case OpKind::ScLt:
        case OpKind::ScGt:
        case OpKind::ScJoin:
        case OpKind::ScLetterOf:
        case OpKind::ScStrContains:
        case OpKind::ScRandom:
        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
            binaryData();
            break;
        case OpKind::VarGet:
        case OpKind::VarGetF64:
            data = jU32(op.var);
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64: {
            JsonObject d;
            d["var"] = jU32(op.var);
            d["value"] = jU32(op.value);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListGet:
        case OpKind::ListGetF64: {
            JsonObject d;
            d["list"] = jU32(op.list);
            d["index"] = jU32(op.index);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64: {
            JsonObject d;
            d["list"] = jU32(op.list);
            d["index"] = jU32(op.index);
            d["value"] = jU32(op.value);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListPush: {
            JsonObject d;
            d["list"] = jU32(op.list);
            d["value"] = jU32(op.value);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListInsert: {
            JsonObject d;
            d["list"] = jU32(op.list);
            d["index"] = jU32(op.index);
            d["value"] = jU32(op.value);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListDelete: {
            JsonObject d;
            d["list"] = jU32(op.list);
            d["index"] = jU32(op.index);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListDeleteAll: {
            JsonObject d;
            d["list"] = jU32(op.list);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListLen:
        case OpKind::ListContents:
            // Rust では tuple(newtype) バリアントのため data は素の数値。
            data = jU32(op.list);
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains: {
            JsonObject d;
            d["list"] = jU32(op.list);
            d["item"] = jU32(op.item);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListZip: {
            JsonObject d;
            d["dst"] = jU32(op.dst);
            d["lhs"] = jU32(op.lhs);
            d["rhs"] = jU32(op.rhs);
            d["op"] = JsonValue(std::string(listBinOpName(op.listBinOp)));
            d["len"] = jU32(op.len);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ListMapScalar: {
            JsonObject d;
            d["dst"] = jU32(op.dst);
            d["src"] = jU32(op.src);
            d["scalar"] = jU32(op.scalar);
            d["op"] = JsonValue(std::string(listBinOpName(op.listBinOp)));
            d["len"] = jU32(op.len);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlIf: {
            JsonObject d;
            d["cond"] = jU32(op.cond);
            d["then_region"] = regionToJson(*op.thenRegion);
            d["else_region"] = op.elseRegion ? regionToJson(**op.elseRegion) : JsonValue(nullptr);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlRepeat: {
            JsonObject d;
            d["count"] = jU32(op.count);
            d["init_args"] = jValueIds(op.initArgs);
            d["body"] = regionToJson(*op.body);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlForEach: {
            JsonObject d;
            d["var"] = jU32(op.var);
            d["count"] = jU32(op.count);
            d["init_args"] = jValueIds(op.initArgs);
            d["body"] = regionToJson(*op.body);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlWhile: {
            JsonObject d;
            d["init_args"] = jValueIds(op.initArgs);
            d["cond_region"] = regionToJson(*op.condRegion);
            d["body_region"] = regionToJson(*op.bodyRegion);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlForever: {
            JsonObject d;
            d["init_args"] = jValueIds(op.initArgs);
            d["body"] = regionToJson(*op.body);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            data = jValueIds(op.values);
            break;
        case OpKind::CtrlCall: {
            JsonObject d;
            d["proc_id"] = jU32(op.procId);
            d["args"] = jValueIds(op.args);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::CtrlReturn:
            data = op.returnValue ? jU32(*op.returnValue) : JsonValue(nullptr);
            break;
        case OpKind::CtrlStop:
            data = JsonValue(std::string(stopKindName(op.stopKind)));
            break;
        case OpKind::Yield:
            data = yieldKindToJson(op.yieldKind);
            break;
        case OpKind::Host: {
            JsonObject d;
            d["op"] = JsonValue(std::string(hostOpSerdeName(op.hostOp)));
            d["args"] = jValueIds(op.args);
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::ExtCall: {
            JsonObject d;
            d["opcode"] = jU32(op.opcode);
            d["args"] = jValueIds(op.args);
            if (!op.fields.empty()) {
                JsonArray arr;
                for (const auto& pr : op.fields) {
                    JsonArray item;
                    item.push_back(jU32(pr.first));
                    item.push_back(jU32(pr.second));
                    arr.push_back(JsonValue(std::move(item)));
                }
                d["fields"] = JsonValue(std::move(arr));
            }
            data = JsonValue(std::move(d));
            break;
        }
        case OpKind::HostCall: {
            JsonObject d;
            d["name"] = jU32(op.nameId);
            d["args"] = jValueIds(op.args);
            data = JsonValue(std::move(d));
            break;
        }
    }
    out["data"] = std::move(data);
    return JsonValue(std::move(out));
}

JsonValue hatToJson(const HatKind& hat) {
    JsonObject o;
    o["kind"] = JsonValue(std::string(hatKindName(hat.kind)));
    if (hat.hasValue()) o["value"] = JsonValue(hat.value);
    return JsonValue(std::move(o));
}

// ---------------- JSON デコード ----------------

struct Ctx {
    std::string* err = nullptr;
    bool failed = false;
    bool fail(const std::string& msg) {
        if (err && err->empty()) *err = msg;
        failed = true;
        return false;
    }
};

const JsonValue* fieldOf(const JsonValue& obj, const char* snake, const char* camel = nullptr) {
    if (!obj.isObject()) return nullptr;
    if (obj.has(snake)) return &obj.get(snake);
    if (camel && obj.has(camel)) return &obj.get(camel);
    return nullptr;
}
const JsonValue* fieldOf2(const JsonValue& obj, std::string_view snake, std::string_view camel) {
    if (!obj.isObject()) return nullptr;
    std::string s(snake);
    if (obj.has(s)) return &obj.get(s);
    std::string c(camel);
    if (obj.has(c)) return &obj.get(c);
    return nullptr;
}

bool decU32(Ctx& ctx, const JsonValue& v, uint32_t& out) {
    if (!v.isNumber()) return ctx.fail("expected number");
    double d = v.asNumber();
    if (d < 0.0 || d > 4294967295.0 || std::trunc(d) != d) return ctx.fail("u32 out of range");
    out = static_cast<uint32_t>(d);
    return true;
}
bool decI64(Ctx& ctx, const JsonValue& v, int64_t& out) {
    if (!v.isNumber()) return ctx.fail("expected number");
    double d = v.asNumber();
    if (d < -9223372036854775808.0 || d > 9223372036854775807.0 || std::trunc(d) != d)
        return ctx.fail("i64 out of range");
    out = static_cast<int64_t>(d);
    return true;
}
bool decF64(Ctx& ctx, const JsonValue& v, double& out) {
    if (!v.isNumber()) return ctx.fail("expected number");
    out = v.asNumber();
    return true;
}
bool decBool(Ctx& ctx, const JsonValue& v, bool& out) {
    if (!v.isBool()) return ctx.fail("expected bool");
    out = v.asBool();
    return true;
}
bool decStr(Ctx& ctx, const JsonValue& v, std::string& out) {
    if (!v.isString()) return ctx.fail("expected string");
    out = v.asString();
    return true;
}
bool decValType(Ctx& ctx, const JsonValue& v, ValType& out) {
    std::string s;
    if (!decStr(ctx, v, s)) return false;
    auto t = valTypeFromName(s);
    if (!t) return ctx.fail("unknown val type: " + s);
    out = *t;
    return true;
}
bool decMask(Ctx& ctx, const JsonValue& v, TypeMask& out) {
    uint32_t n = 0;
    if (!decU32(ctx, v, n)) return false;
    out = TypeMask(static_cast<uint16_t>(n & 0xFFFFu));
    return true;
}
bool decEffect(Ctx& ctx, const JsonValue& v, EffectMask& out) {
    uint32_t n = 0;
    if (!decU32(ctx, v, n)) return false;
    out = EffectMask(static_cast<uint16_t>(n & 0xFFFFu));
    return true;
}
bool decU32Arr(Ctx& ctx, const JsonValue& v, std::vector<ValueId>& out) {
    if (!v.isArray()) return ctx.fail("expected array");
    out.clear();
    for (const JsonValue& e : v.asArray()) {
        uint32_t n = 0;
        if (!decU32(ctx, e, n)) return false;
        out.push_back(n);
    }
    return true;
}
bool decIntRange(Ctx& ctx, const JsonValue& v, IntRange& out) {
    if (v.isNull()) return ctx.fail("expected [min,max]");
    if (!v.isArray() || v.asArray().size() != 2) return ctx.fail("expected [min,max]");
    int64_t lo = 0, hi = 0;
    if (!decI64(ctx, v.at(0), lo) || !decI64(ctx, v.at(1), hi)) return false;
    out = IntRange(lo, hi);
    return true;
}

bool decSource(Ctx& ctx, const JsonValue& v, SourceRef& out) {
    if (!v.isObject()) return ctx.fail("source must be object");
    if (const JsonValue* f = fieldOf(v, "target"))
        if (!decStr(ctx, *f, out.target)) return false;
    if (const JsonValue* f = fieldOf(v, "block_id", "blockId"))
        if (!decStr(ctx, *f, out.blockId)) return false;
    if (const JsonValue* f = fieldOf(v, "opcode"))
        if (!decStr(ctx, *f, out.opcode)) return false;
    return true;
}

bool decVarFacts(Ctx& ctx, const JsonValue& v, VarFacts& out) {
    if (!v.isObject()) return ctx.fail("var facts must be object");
    if (const JsonValue* f = fieldOf(v, "type_mask", "typeMask"))
        if (!decMask(ctx, *f, out.typeMask)) return false;
    if (const JsonValue* f = fieldOf(v, "int_range", "intRange")) {
        if (!f->isNull()) {
            IntRange r;
            if (!decIntRange(ctx, *f, r)) return false;
            out.intRange = r;
        }
    }
    if (const JsonValue* f = fieldOf(v, "is_cloud", "isCloud"))
        if (!decBool(ctx, *f, out.isCloud)) return false;
    if (const JsonValue* f = fieldOf(v, "is_monitored_slider", "isMonitoredSlider"))
        if (!decBool(ctx, *f, out.isMonitoredSlider)) return false;
    return true;
}

bool decListFacts(Ctx& ctx, const JsonValue& v, ListFacts& out) {
    if (!v.isObject()) return ctx.fail("list facts must be object");
    if (const JsonValue* f = fieldOf(v, "elem_mask", "elemMask"))
        if (!decMask(ctx, *f, out.elemMask)) return false;
    if (const JsonValue* f = fieldOf(v, "elem_int_range", "elemIntRange")) {
        if (!f->isNull()) {
            IntRange r;
            if (!decIntRange(ctx, *f, r)) return false;
            out.elemIntRange = r;
        }
    }
    if (const JsonValue* f = fieldOf(v, "fixed_length", "fixedLength")) {
        if (!f->isNull()) {
            uint32_t n = 0;
            if (!decU32(ctx, *f, n)) return false;
            out.fixedLength = n;
        }
    }
    if (const JsonValue* f = fieldOf(v, "dense_numeric", "denseNumeric"))
        if (!decBool(ctx, *f, out.denseNumeric)) return false;
    return true;
}

bool decBlockParam(Ctx& ctx, const JsonValue& v, BlockParam& out) {
    if (!v.isObject()) return ctx.fail("block param must be object");
    if (const JsonValue* f = fieldOf(v, "id"))
        if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "ty"))
        if (!decValType(ctx, *f, out.ty)) return false;
    if (const JsonValue* f = fieldOf(v, "mask"))
        if (!decMask(ctx, *f, out.mask)) return false;
    return true;
}

bool decOpResult(Ctx& ctx, const JsonValue& v, OpResult& out) {
    if (!v.isObject()) return ctx.fail("op result must be object");
    if (const JsonValue* f = fieldOf(v, "id"))
        if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "ty"))
        if (!decValType(ctx, *f, out.ty)) return false;
    if (const JsonValue* f = fieldOf(v, "mask"))
        if (!decMask(ctx, *f, out.mask)) return false;
    return true;
}

bool decHat(Ctx& ctx, const JsonValue& v, HatKind& out);
bool decRegion(Ctx& ctx, const JsonValue& v, Region& out);
bool decOp(Ctx& ctx, const JsonValue& v, Op& out);
bool decOpNode(Ctx& ctx, const JsonValue& v, OpNode& out);

bool decHat(Ctx& ctx, const JsonValue& v, HatKind& out) {
    if (v.isString()) {
        auto k = hatKindFromName(v.asString());
        if (!k) return ctx.fail("unknown hat kind: " + v.asString());
        out = HatKind(*k);
        return true;
    }
    if (!v.isObject()) return ctx.fail("hat must be object|string");
    if (v.has("kind")) {
        std::string ks;
        if (!decStr(ctx, v.get("kind"), ks)) return false;
        auto k = hatKindFromName(ks);
        if (!k) return ctx.fail("unknown hat kind: " + ks);
        out = HatKind(*k);
        if (v.has("value")) {
            if (!decStr(ctx, v.get("value"), out.value)) return false;
        }
        return true;
    }
    if (v.size() == 1) {
        const auto& o = v.asObject();
        auto it = o.begin();
        auto k = hatKindFromName(it->first);
        if (!k) return ctx.fail("unknown hat kind");
        out = HatKind(*k);
        if (!it->second.isNull()) {
            if (!decStr(ctx, it->second, out.value)) return false;
        }
        return true;
    }
    return ctx.fail("invalid hat");
}

bool decYieldKind(Ctx& ctx, const JsonValue& v, YieldKind& out) {
    if (v.isString()) {
        const std::string& s = v.asString();
        if (s == "loop") out = YieldKind::loop();
        else if (s == "warp_check") out = YieldKind::warpCheck();
        else if (s == "tick") out = YieldKind::tick();
        else if (s == "recursive_call") out = YieldKind::recursiveCall();
        else return ctx.fail("unknown yield kind: " + s);
        return true;
    }
    if (v.isObject() && v.has("wait_poll")) {
        std::string ps;
        if (!decStr(ctx, v.get("wait_poll"), ps)) return false;
        auto p = pollOpFromName(ps);
        if (!p) return ctx.fail("unknown poll op: " + ps);
        out = YieldKind::waitPoll(*p);
        return true;
    }
    if (v.isObject() && v.has("kind")) {
        // 寛容: {"kind":"wait_poll","poll":"glide"} など
        std::string ks;
        if (!decStr(ctx, v.get("kind"), ks)) return false;
        if (ks == "wait_poll") {
            const JsonValue* pf = fieldOf2(v, "poll", "value");
            PollOp p = PollOp::WaitSecs;
            if (pf) {
                std::string ps;
                if (!decStr(ctx, *pf, ps)) return false;
                auto parsed = pollOpFromName(ps);
                if (!parsed) return ctx.fail("unknown poll op: " + ps);
                p = *parsed;
            }
            out = YieldKind::waitPoll(p);
            return true;
        }
        return decYieldKind(ctx, JsonValue(ks), out);
    }
    return ctx.fail("invalid yield kind");
}

bool decRegion(Ctx& ctx, const JsonValue& v, Region& out) {
    if (!v.isObject()) return ctx.fail("region must be object");
    out.params.clear();
    out.ops.clear();
    if (const JsonValue* f = fieldOf(v, "params")) {
        if (!f->isArray()) return ctx.fail("region.params must be array");
        for (const JsonValue& e : f->asArray()) {
            BlockParam p;
            if (!decBlockParam(ctx, e, p)) return false;
            out.params.push_back(p);
        }
    }
    if (const JsonValue* f = fieldOf(v, "ops")) {
        if (!f->isArray()) return ctx.fail("region.ops must be array");
        for (const JsonValue& e : f->asArray()) {
            OpNode n;
            if (!decOpNode(ctx, e, n)) return false;
            out.ops.push_back(std::move(n));
        }
    }
    return true;
}

bool decRegionBox(Ctx& ctx, const JsonValue& v, Box<Region>& out) {
    Region r;
    if (!decRegion(ctx, v, r)) return false;
    out = Box<Region>(std::move(r));
    return true;
}

bool decOp(Ctx& ctx, const JsonValue& v, Op& out) {
    if (!v.isObject()) return ctx.fail("op must be object");
    std::string name;
    const JsonValue* dataPtr = nullptr;
    JsonValue empty;
    if (v.has("op")) {
        if (!decStr(ctx, v.get("op"), name)) return false;
        dataPtr = v.has("data") ? &v.get("data") : &empty;
    } else if (v.size() == 1) {
        const auto& o = v.asObject();
        name = o.begin()->first;
        dataPtr = &o.begin()->second;
    } else {
        return ctx.fail("op must have \"op\" tag");
    }
    auto kindOpt = opKindFromSerdeName(name);
    if (!kindOpt) return ctx.fail("unknown op: " + name);
    OpKind kind = *kindOpt;
    const JsonValue& data = *dataPtr;
    Op op(kind);

    auto needObj = [&]() -> bool {
        if (!data.isObject()) return ctx.fail("op data must be object for " + name);
        return true;
    };
    auto getU32 = [&](const char* key, uint32_t& dst) -> bool {
        const JsonValue* f = fieldOf(data, key);
        if (!f) return ctx.fail(std::string("missing field ") + key + " in " + name);
        return decU32(ctx, *f, dst);
    };
    auto getU32Arr = [&](const char* key, std::vector<ValueId>& dst) -> bool {
        const JsonValue* f = fieldOf(data, key);
        if (!f) { dst.clear(); return true; }
        return decU32Arr(ctx, *f, dst);
    };
    auto getRegion = [&](const char* key, Box<Region>& dst) -> bool {
        const JsonValue* f = fieldOf(data, key);
        if (!f) return ctx.fail(std::string("missing region ") + key + " in " + name);
        return decRegionBox(ctx, *f, dst);
    };

    switch (kind) {
        case OpKind::ConstF64:
            if (!decF64(ctx, data, op.f64Value)) return false;
            break;
        case OpKind::ConstI64:
            if (!decI64(ctx, data, op.i64Value)) return false;
            break;
        case OpKind::ConstBool:
            if (!decBool(ctx, data, op.boolValue)) return false;
            break;
        case OpKind::ConstStr:
            if (!decU32(ctx, data, op.strValue)) return false;
            break;
        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
        case OpKind::CastToBool:
        case OpKind::CastToStr:
        case OpKind::CastBox:
        case OpKind::ScStrLen:
        case OpKind::F64Neg:
        case OpKind::F64Abs:
        case OpKind::F64Floor:
        case OpKind::F64Ceil:
        case OpKind::F64Round:
        case OpKind::F64Sqrt:
        case OpKind::F64Sin:
        case OpKind::F64Cos:
        case OpKind::F64Tan:
        case OpKind::F64Asin:
        case OpKind::F64Acos:
        case OpKind::F64Atan:
        case OpKind::F64Ln:
        case OpKind::F64Log10:
        case OpKind::F64Exp:
        case OpKind::F64Pow10:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::BoolNot:
            if (data.isArray()) {
                if (data.asArray().size() != 1 || !decU32(ctx, data.at(0), op.a)) return false;
            } else if (!decU32(ctx, data, op.a)) return false;
            break;
        case OpKind::ScAdd:
        case OpKind::ScSub:
        case OpKind::ScMul:
        case OpKind::ScDiv:
        case OpKind::ScMod:
        case OpKind::ScEq:
        case OpKind::ScLt:
        case OpKind::ScGt:
        case OpKind::ScJoin:
        case OpKind::ScLetterOf:
        case OpKind::ScStrContains:
        case OpKind::ScRandom:
        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
            if (!data.isArray() || data.asArray().size() != 2)
                return ctx.fail("binary op data must be [a,b] for " + name);
            if (!decU32(ctx, data.at(0), op.a) || !decU32(ctx, data.at(1), op.b)) return false;
            break;
        case OpKind::VarGet:
        case OpKind::VarGetF64:
            if (!decU32(ctx, data, op.var)) return false;
            break;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
            if (!needObj() || !getU32("var", op.var) || !getU32("value", op.value)) return false;
            break;
        case OpKind::ListGet:
        case OpKind::ListGetF64:
            if (!needObj() || !getU32("list", op.list) || !getU32("index", op.index)) return false;
            break;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
            if (!needObj() || !getU32("list", op.list) || !getU32("index", op.index) ||
                !getU32("value", op.value)) return false;
            break;
        case OpKind::ListPush:
            if (!needObj() || !getU32("list", op.list) || !getU32("value", op.value)) return false;
            break;
        case OpKind::ListInsert:
            if (!needObj() || !getU32("list", op.list) || !getU32("index", op.index) ||
                !getU32("value", op.value)) return false;
            break;
        case OpKind::ListDelete:
            if (!needObj() || !getU32("list", op.list) || !getU32("index", op.index)) return false;
            break;
        case OpKind::ListDeleteAll:
        case OpKind::ListLen:
        case OpKind::ListContents:
            // Rust では {list: id} の struct 形式。素数値も寛容に受理。
            if (data.isNumber()) {
                if (!decU32(ctx, data, op.list)) return false;
            } else {
                if (!needObj() || !getU32("list", op.list)) return false;
            }
            break;
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
            if (!needObj() || !getU32("list", op.list) || !getU32("item", op.item)) return false;
            break;
        case OpKind::ListZip: {
            if (!needObj()) return false;
            ListBinOp bop = ListBinOp::Add;
            if (const JsonValue* f = fieldOf(data, "op")) {
                std::string s;
                if (!decStr(ctx, *f, s)) return false;
                auto parsed = listBinOpFromName(s);
                if (!parsed) return ctx.fail("unknown list binop: " + s);
                bop = *parsed;
            }
            if (!getU32("dst", op.dst) || !getU32("lhs", op.lhs) || !getU32("rhs", op.rhs) ||
                !getU32("len", op.len)) return false;
            op.listBinOp = bop;
            break;
        }
        case OpKind::ListMapScalar: {
            if (!needObj()) return false;
            ListBinOp bop = ListBinOp::Add;
            if (const JsonValue* f = fieldOf(data, "op")) {
                std::string s;
                if (!decStr(ctx, *f, s)) return false;
                auto parsed = listBinOpFromName(s);
                if (!parsed) return ctx.fail("unknown list binop: " + s);
                bop = *parsed;
            }
            if (!getU32("dst", op.dst) || !getU32("src", op.src) ||
                !getU32("scalar", op.scalar) || !getU32("len", op.len)) return false;
            op.listBinOp = bop;
            break;
        }
        case OpKind::CtrlIf: {
            if (!needObj() || !getU32("cond", op.cond)) return false;
            if (!getRegion("then_region", op.thenRegion)) return false;
            if (const JsonValue* f = fieldOf(data, "else_region")) {
                if (!f->isNull()) {
                    Box<Region> b;
                    if (!decRegionBox(ctx, *f, b)) return false;
                    op.elseRegion = std::move(b);
                }
            }
            break;
        }
        case OpKind::CtrlRepeat:
            if (!needObj() || !getU32("count", op.count) || !getU32Arr("init_args", op.initArgs) ||
                !getRegion("body", op.body)) return false;
            break;
        case OpKind::CtrlForEach:
            if (!needObj() || !getU32("var", op.var) || !getU32("count", op.count) ||
                !getU32Arr("init_args", op.initArgs) || !getRegion("body", op.body)) return false;
            break;
        case OpKind::CtrlWhile:
            if (!needObj() || !getU32Arr("init_args", op.initArgs) ||
                !getRegion("cond_region", op.condRegion) ||
                !getRegion("body_region", op.bodyRegion)) return false;
            break;
        case OpKind::CtrlForever:
            if (!needObj() || !getU32Arr("init_args", op.initArgs) ||
                !getRegion("body", op.body)) return false;
            break;
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
            if (!decU32Arr(ctx, data, op.values)) return false;
            break;
        case OpKind::CtrlCall:
            if (!needObj() || !getU32("proc_id", op.procId) || !getU32Arr("args", op.args)) return false;
            break;
        case OpKind::CtrlReturn:
            if (!data.isNull()) {
                uint32_t v = 0;
                if (!decU32(ctx, data, v)) return false;
                op.returnValue = v;
            }
            break;
        case OpKind::CtrlStop: {
            std::string s;
            if (!decStr(ctx, data, s)) return false;
            auto sk = stopKindFromName(s);
            if (!sk) return ctx.fail("unknown stop kind: " + s);
            op.stopKind = *sk;
            break;
        }
        case OpKind::Yield:
            if (!decYieldKind(ctx, data, op.yieldKind)) return false;
            break;
        case OpKind::Host: {
            if (!needObj()) return false;
            const JsonValue* f = fieldOf(data, "op");
            if (!f) return ctx.fail("host op missing \"op\"");
            std::string s;
            if (!decStr(ctx, *f, s)) return false;
            auto h = hostOpFromName(s);
            if (!h) return ctx.fail("unknown host op: " + s);
            op.hostOp = *h;
            if (!getU32Arr("args", op.args)) return false;
            break;
        }
        case OpKind::ExtCall: {
            if (!needObj() || !getU32("opcode", op.opcode) || !getU32Arr("args", op.args)) return false;
            if (const JsonValue* f = fieldOf(data, "fields")) {
                if (!f->isArray()) return ctx.fail("ext fields must be array");
                for (const JsonValue& e : f->asArray()) {
                    if (!e.isArray() || e.asArray().size() != 2)
                        return ctx.fail("ext field must be [k,v]");
                    uint32_t k1 = 0, v1 = 0;
                    if (!decU32(ctx, e.at(0), k1) || !decU32(ctx, e.at(1), v1)) return false;
                    op.fields.emplace_back(k1, v1);
                }
            }
            break;
        }
        case OpKind::HostCall:
            if (!needObj() || !getU32("name", op.nameId) || !getU32Arr("args", op.args)) return false;
            break;
    }
    out = std::move(op);
    return true;
}

bool decOpNode(Ctx& ctx, const JsonValue& v, OpNode& out) {
    if (!v.isObject()) return ctx.fail("op node must be object");
    const JsonValue* f = fieldOf(v, "op");
    if (!f) return ctx.fail("op node missing \"op\"");
    Op op;
    if (!decOp(ctx, *f, op)) return false;
    out.op = std::move(op);
    out.results.clear();
    if (const JsonValue* r = fieldOf(v, "results")) {
        if (!r->isArray()) return ctx.fail("results must be array");
        for (const JsonValue& e : r->asArray()) {
            OpResult res;
            if (!decOpResult(ctx, e, res)) return false;
            out.results.push_back(res);
        }
    }
    out.effects = EffectMask::PURE;
    if (const JsonValue* e = fieldOf(v, "effects")) {
        if (!e->isNull() && !decEffect(ctx, *e, out.effects)) return false;
    }
    out.source.reset();
    if (const JsonValue* s = fieldOf(v, "source")) {
        if (!s->isNull()) {
            SourceRef src;
            if (!decSource(ctx, *s, src)) return false;
            out.source = src;
        }
    }
    return true;
}

bool decVarDecl(Ctx& ctx, const JsonValue& v, VarDecl& out) {
    if (!v.isObject()) return ctx.fail("var decl must be object");
    if (const JsonValue* f = fieldOf(v, "id")) if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "scratch_id", "scratchId")) if (!decStr(ctx, *f, out.scratchId)) return false;
    if (const JsonValue* f = fieldOf(v, "name")) if (!decStr(ctx, *f, out.name)) return false;
    if (const JsonValue* f = fieldOf(v, "scope")) {
        std::string s;
        if (!decStr(ctx, *f, s)) return false;
        auto sc = variableScopeFromName(s);
        if (!sc) return ctx.fail("unknown scope: " + s);
        out.scope = *sc;
    }
    if (const JsonValue* f = fieldOf(v, "initial_number", "initialNumber")) if (!decF64(ctx, *f, out.initialNumber)) return false;
    if (const JsonValue* f = fieldOf(v, "facts")) if (!decVarFacts(ctx, *f, out.facts)) return false;
    return true;
}

bool decListDecl(Ctx& ctx, const JsonValue& v, ListDecl& out) {
    if (!v.isObject()) return ctx.fail("list decl must be object");
    if (const JsonValue* f = fieldOf(v, "id")) if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "scratch_id", "scratchId")) if (!decStr(ctx, *f, out.scratchId)) return false;
    if (const JsonValue* f = fieldOf(v, "name")) if (!decStr(ctx, *f, out.name)) return false;
    if (const JsonValue* f = fieldOf(v, "scope")) {
        std::string s;
        if (!decStr(ctx, *f, s)) return false;
        auto sc = variableScopeFromName(s);
        if (!sc) return ctx.fail("unknown scope: " + s);
        out.scope = *sc;
    }
    if (const JsonValue* f = fieldOf(v, "initial_numbers", "initialNumbers")) {
        if (!f->isArray()) return ctx.fail("initial_numbers must be array");
        out.initialNumbers.clear();
        for (const JsonValue& e : f->asArray()) {
            double d = 0;
            if (!decF64(ctx, e, d)) return false;
            out.initialNumbers.push_back(d);
        }
    }
    if (const JsonValue* f = fieldOf(v, "facts")) if (!decListFacts(ctx, *f, out.facts)) return false;
    return true;
}

bool decScript(Ctx& ctx, const JsonValue& v, Script& out) {
    if (!v.isObject()) return ctx.fail("script must be object");
    if (const JsonValue* f = fieldOf(v, "id")) if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "hat")) if (!decHat(ctx, *f, out.hat)) return false;
    if (const JsonValue* f = fieldOf(v, "restart_existing", "restartExisting")) if (!decBool(ctx, *f, out.restartExisting)) return false;
    if (const JsonValue* f = fieldOf(v, "edge_activated", "edgeActivated")) if (!decBool(ctx, *f, out.edgeActivated)) return false;
    if (const JsonValue* f = fieldOf(v, "single_spawn", "singleSpawn")) if (!decBool(ctx, *f, out.singleSpawn)) return false;
    if (const JsonValue* f = fieldOf(v, "warp")) if (!decBool(ctx, *f, out.warp)) return false;
    if (const JsonValue* f = fieldOf(v, "may_yield", "mayYield")) if (!decBool(ctx, *f, out.mayYield)) return false;
    if (const JsonValue* f = fieldOf(v, "body")) if (!decRegion(ctx, *f, out.body)) return false;
    out.source.reset();
    if (const JsonValue* f = fieldOf(v, "source")) {
        if (!f->isNull()) {
            SourceRef s;
            if (!decSource(ctx, *f, s)) return false;
            out.source = s;
        }
    }
    return true;
}

bool decProcedure(Ctx& ctx, const JsonValue& v, Procedure& out) {
    if (!v.isObject()) return ctx.fail("procedure must be object");
    if (const JsonValue* f = fieldOf(v, "id")) if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "proccode")) if (!decU32(ctx, *f, out.proccode)) return false;
    if (const JsonValue* f = fieldOf(v, "warp")) if (!decBool(ctx, *f, out.warp)) return false;
    if (const JsonValue* f = fieldOf(v, "may_yield", "mayYield")) if (!decBool(ctx, *f, out.mayYield)) return false;
    if (const JsonValue* f = fieldOf(v, "is_recursive", "isRecursive")) if (!decBool(ctx, *f, out.isRecursive)) return false;
    if (const JsonValue* f = fieldOf(v, "params")) {
        if (!f->isArray()) return ctx.fail("procedure.params must be array");
        out.params.clear();
        for (const JsonValue& e : f->asArray()) {
            BlockParam p;
            if (!decBlockParam(ctx, e, p)) return false;
            out.params.push_back(p);
        }
    }
    out.returnType.reset();
    if (const JsonValue* f = fieldOf(v, "return_type", "returnType")) {
        if (!f->isNull()) {
            ValType t;
            if (!decValType(ctx, *f, t)) return false;
            out.returnType = t;
        }
    }
    if (const JsonValue* f = fieldOf(v, "effects")) if (!decEffect(ctx, *f, out.effects)) return false;
    if (const JsonValue* f = fieldOf(v, "body")) if (!decRegion(ctx, *f, out.body)) return false;
    return true;
}

bool decTarget(Ctx& ctx, const JsonValue& v, Target& out) {
    if (!v.isObject()) return ctx.fail("target must be object");
    if (const JsonValue* f = fieldOf(v, "id")) if (!decU32(ctx, *f, out.id)) return false;
    if (const JsonValue* f = fieldOf(v, "kind")) {
        std::string s;
        if (!decStr(ctx, *f, s)) return false;
        auto k = targetKindFromName(s);
        if (!k) return ctx.fail("unknown target kind: " + s);
        out.kind = *k;
    }
    if (const JsonValue* f = fieldOf(v, "name")) if (!decStr(ctx, *f, out.name)) return false;
    if (const JsonValue* f = fieldOf(v, "variables")) {
        if (!f->isArray()) return ctx.fail("variables must be array");
        out.variables.clear();
        for (const JsonValue& e : f->asArray()) {
            VarDecl d;
            if (!decVarDecl(ctx, e, d)) return false;
            out.variables.push_back(std::move(d));
        }
    }
    if (const JsonValue* f = fieldOf(v, "lists")) {
        if (!f->isArray()) return ctx.fail("lists must be array");
        out.lists.clear();
        for (const JsonValue& e : f->asArray()) {
            ListDecl d;
            if (!decListDecl(ctx, e, d)) return false;
            out.lists.push_back(std::move(d));
        }
    }
    if (const JsonValue* f = fieldOf(v, "procedures")) {
        if (!f->isArray()) return ctx.fail("procedures must be array");
        out.procedures.clear();
        for (const JsonValue& e : f->asArray()) {
            Procedure p;
            if (!decProcedure(ctx, e, p)) return false;
            out.procedures.push_back(std::move(p));
        }
    }
    if (const JsonValue* f = fieldOf(v, "scripts")) {
        if (!f->isArray()) return ctx.fail("scripts must be array");
        out.scripts.clear();
        for (const JsonValue& e : f->asArray()) {
            Script s;
            if (!decScript(ctx, e, s)) return false;
            out.scripts.push_back(std::move(s));
        }
    }
    return true;
}

} // namespace

const char* opKindSerdeName(OpKind kind) {
    const auto idx = static_cast<size_t>(kind);
    if (idx >= kOpNames.size()) return "";
    return kOpNames[idx];
}

std::optional<OpKind> opKindFromSerdeName(std::string_view name) {
    for (size_t i = 0; i < kOpNames.size(); ++i) {
        if (name == kOpNames[i]) return static_cast<OpKind>(i);
    }
    return std::nullopt;
}

EffectMask Op::defaultEffects() const { return opDefaultEffects(*this); }
std::vector<ValueId> Op::uses() const { return opUses(*this); }
std::vector<ValueId> Op::directUses() const { return opDirectUses(*this); }

EffectMask opDefaultEffects(const Op& op) {
    switch (op.kind) {
        case OpKind::ConstF64:
        case OpKind::ConstI64:
        case OpKind::ConstBool:
        case OpKind::ConstStr:
        case OpKind::CastToNum:
        case OpKind::CastToNumOrNan:
        case OpKind::CastToBool:
        case OpKind::CastToStr:
        case OpKind::CastBox:
        case OpKind::ScAdd:
        case OpKind::ScSub:
        case OpKind::ScMul:
        case OpKind::ScDiv:
        case OpKind::ScMod:
        case OpKind::ScEq:
        case OpKind::ScLt:
        case OpKind::ScGt:
        case OpKind::ScJoin:
        case OpKind::ScLetterOf:
        case OpKind::ScStrLen:
        case OpKind::ScStrContains:
        case OpKind::F64Add:
        case OpKind::F64Sub:
        case OpKind::F64Mul:
        case OpKind::F64Div:
        case OpKind::F64Mod:
        case OpKind::F64Neg:
        case OpKind::F64Abs:
        case OpKind::F64Floor:
        case OpKind::F64Ceil:
        case OpKind::F64Round:
        case OpKind::F64Sqrt:
        case OpKind::F64Sin:
        case OpKind::F64Cos:
        case OpKind::F64Tan:
        case OpKind::F64Asin:
        case OpKind::F64Acos:
        case OpKind::F64Atan:
        case OpKind::F64Ln:
        case OpKind::F64Log10:
        case OpKind::F64Exp:
        case OpKind::F64Pow10:
        case OpKind::F64Eq:
        case OpKind::F64Lt:
        case OpKind::F64Gt:
        case OpKind::I64Add:
        case OpKind::I64Sub:
        case OpKind::I64Mul:
        case OpKind::I64Eq:
        case OpKind::I64Lt:
        case OpKind::I64Gt:
        case OpKind::I64ToF64:
        case OpKind::F64ToI64:
        case OpKind::BoolNot:
        case OpKind::BoolAnd:
        case OpKind::BoolOr:
        case OpKind::CtrlYieldValues:
        case OpKind::CtrlContinue:
        case OpKind::CtrlReturn:
            return EffectMask::PURE;
        case OpKind::ScRandom:
            return EffectMask::READS_HOST;
        case OpKind::VarGet:
        case OpKind::VarGetF64:
            return EffectMask::READS_VAR;
        case OpKind::VarSet:
        case OpKind::VarSetF64:
            return EffectMask::WRITES_VAR;
        case OpKind::ListGet:
        case OpKind::ListGetF64:
        case OpKind::ListLen:
        case OpKind::ListIndexOf:
        case OpKind::ListContains:
        case OpKind::ListContents:
            return EffectMask::READS_LIST;
        case OpKind::ListReplace:
        case OpKind::ListReplaceF64:
        case OpKind::ListPush:
        case OpKind::ListInsert:
        case OpKind::ListDelete:
        case OpKind::ListDeleteAll:
            return EffectMask::WRITES_LIST;
        case OpKind::ListZip:
        case OpKind::ListMapScalar:
            return EffectMask::READS_LIST | EffectMask::WRITES_LIST;
        case OpKind::Yield:
            return EffectMask::MAY_YIELD;
        case OpKind::CtrlStop:
            return EffectMask::SPAWNS_OR_STOPS;
        case OpKind::Host:
            return hostOpEffects(op.hostOp);
        case OpKind::CtrlIf: {
            EffectMask e = regionEffectsBox(op.thenRegion);
            if (op.elseRegion) e |= regionEffectsBox(*op.elseRegion);
            return e;
        }
        case OpKind::CtrlRepeat:
        case OpKind::CtrlForever:
            return regionEffectsBox(op.body);
        case OpKind::CtrlForEach:
            return EffectMask::WRITES_VAR | regionEffectsBox(op.body);
        case OpKind::CtrlWhile:
            return regionEffectsBox(op.condRegion) | regionEffectsBox(op.bodyRegion);
        case OpKind::CtrlCall:
        case OpKind::ExtCall:
        case OpKind::HostCall:
            return EffectMask::ALL;
    }
    return EffectMask::ALL;
}

EffectMask regionEffects(const Region& region) {
    EffectMask mask = EffectMask::PURE;
    for (const OpNode& node : region.ops) mask |= node.effects;
    return mask;
}

EffectMask regionEffects(const Box<Region>& region) { return regionEffects(*region); }

std::vector<ValueId> opDirectUses(const Op& op) {
    std::vector<ValueId> out;
    remapDirect(const_cast<Op&>(op), [&out](ValueId v) {
        out.push_back(v);
        return v;
    });
    return out;
}

std::vector<ValueId> opUses(const Op& op) {
    std::vector<ValueId> out = opDirectUses(op);
    collectNestedUses(op, out);
    return out;
}

std::vector<ValueId> regionUses(const Region& region) {
    std::vector<ValueId> out;
    for (const OpNode& node : region.ops) {
        std::vector<ValueId> u = opUses(node.op);
        out.insert(out.end(), u.begin(), u.end());
    }
    return out;
}

void remapOpUses(Op& op, const std::function<ValueId(ValueId)>& f) {
    remapDirect(op, f);
    remapNested(op, f);
}

void remapOpUses(Op& op, const std::unordered_map<ValueId, ValueId>& mapping) {
    remapOpUses(op, [&mapping](ValueId v) {
        auto it = mapping.find(v);
        return it == mapping.end() ? v : it->second;
    });
}

void remapRegionUses(Region& region, const std::function<ValueId(ValueId)>& f) {
    for (OpNode& node : region.ops) remapOpUses(node.op, f);
}

// ---------------- モジュール JSON ----------------

JsonValue moduleToJson(const Module& module) {
    JsonObject o;
    o["schema_version"] = jU32(module.schemaVersion);
    o["name"] = JsonValue(module.name);
    if (!module.features.empty()) {
        JsonArray arr;
        for (const std::string& s : module.features) arr.push_back(JsonValue(s));
        o["features"] = JsonValue(std::move(arr));
    }
    {
        JsonArray arr;
        for (const std::string& s : module.strings) arr.push_back(JsonValue(s));
        o["strings"] = JsonValue(std::move(arr));
    }
    if (!module.broadcasts.empty()) {
        JsonArray arr;
        for (const BroadcastDecl& b : module.broadcasts) {
            JsonObject bo;
            bo["id"] = jU32(b.id);
            bo["name"] = jU32(b.name);
            arr.push_back(JsonValue(std::move(bo)));
        }
        o["broadcasts"] = JsonValue(std::move(arr));
    }
    {
        JsonArray arr;
        for (const Target& t : module.targets) {
            JsonObject to;
            to["id"] = jU32(t.id);
            to["kind"] = JsonValue(std::string(targetKindName(t.kind)));
            to["name"] = JsonValue(t.name);
            {
                JsonArray vars;
                for (const VarDecl& v : t.variables) {
                    JsonObject vo;
                    vo["id"] = jU32(v.id);
                    vo["scratch_id"] = JsonValue(v.scratchId);
                    vo["name"] = JsonValue(v.name);
                    vo["scope"] = JsonValue(std::string(variableScopeName(v.scope)));
                    vo["initial_number"] = JsonValue(v.initialNumber);
                    vo["facts"] = valFactsToJson(v.facts);
                    vars.push_back(JsonValue(std::move(vo)));
                }
                to["variables"] = JsonValue(std::move(vars));
            }
            {
                JsonArray lists;
                for (const ListDecl& l : t.lists) {
                    JsonObject lo;
                    lo["id"] = jU32(l.id);
                    lo["scratch_id"] = JsonValue(l.scratchId);
                    lo["name"] = JsonValue(l.name);
                    lo["scope"] = JsonValue(std::string(variableScopeName(l.scope)));
                    JsonArray nums;
                    for (double d : l.initialNumbers) nums.push_back(JsonValue(d));
                    lo["initial_numbers"] = JsonValue(std::move(nums));
                    lo["facts"] = listFactsToJson(l.facts);
                    lists.push_back(JsonValue(std::move(lo)));
                }
                to["lists"] = JsonValue(std::move(lists));
            }
            if (!t.procedures.empty()) {
                JsonArray procs;
                for (const Procedure& p : t.procedures) {
                    JsonObject po;
                    po["id"] = jU32(p.id);
                    po["proccode"] = jU32(p.proccode);
                    po["warp"] = JsonValue(p.warp);
                    po["may_yield"] = JsonValue(p.mayYield);
                    po["is_recursive"] = JsonValue(p.isRecursive);
                    JsonArray params;
                    for (const BlockParam& bp : p.params) params.push_back(blockParamToJson(bp));
                    po["params"] = JsonValue(std::move(params));
                    if (p.returnType) po["return_type"] = jValType(*p.returnType);
                    po["effects"] = jEffect(p.effects);
                    po["body"] = regionToJson(p.body);
                    procs.push_back(JsonValue(std::move(po)));
                }
                to["procedures"] = JsonValue(std::move(procs));
            }
            {
                JsonArray scripts;
                for (const Script& s : t.scripts) {
                    JsonObject so;
                    so["id"] = jU32(s.id);
                    so["hat"] = hatToJson(s.hat);
                    so["restart_existing"] = JsonValue(s.restartExisting);
                    so["edge_activated"] = JsonValue(s.edgeActivated);
                    so["single_spawn"] = JsonValue(s.singleSpawn);
                    so["warp"] = JsonValue(s.warp);
                    so["may_yield"] = JsonValue(s.mayYield);
                    so["body"] = regionToJson(s.body);
                    if (s.source) so["source"] = sourceToJson(*s.source);
                    scripts.push_back(JsonValue(std::move(so)));
                }
                to["scripts"] = JsonValue(std::move(scripts));
            }
            arr.push_back(JsonValue(std::move(to)));
        }
        o["targets"] = JsonValue(std::move(arr));
    }
    if (module.scratchMeta) {
        JsonObject mo;
        if (!module.scratchMeta->monitors.empty())
            mo["monitors"] = JsonValue(module.scratchMeta->monitors);
        if (!module.scratchMeta->extensions.empty()) {
            JsonArray arr;
            for (const std::string& s : module.scratchMeta->extensions)
                arr.push_back(JsonValue(s));
            mo["extensions"] = JsonValue(std::move(arr));
        }
        if (!module.scratchMeta->meta.isNull())
            mo["meta"] = module.scratchMeta->meta;
        o["scratch_meta"] = JsonValue(std::move(mo));
    }
    return JsonValue(std::move(o));
}

bool moduleFromJson(const JsonValue& json, Module& out, std::string* err) {
    Ctx ctx;
    ctx.err = err;
    if (err) err->clear();
    if (!json.isObject()) {
        ctx.fail("module must be object");
        return false;
    }
    Module m;
    if (const JsonValue* f = fieldOf(json, "schema_version", "schemaVersion")) {
        if (!decU32(ctx, *f, m.schemaVersion)) return false;
    }
    if (const JsonValue* f = fieldOf(json, "name")) {
        if (!decStr(ctx, *f, m.name)) return false;
    }
    if (const JsonValue* f = fieldOf(json, "features")) {
        if (!f->isArray()) { ctx.fail("features must be array"); return false; }
        for (const JsonValue& e : f->asArray()) {
            std::string s;
            if (!decStr(ctx, e, s)) return false;
            m.features.push_back(std::move(s));
        }
    }
    if (const JsonValue* f = fieldOf(json, "strings")) {
        if (!f->isArray()) { ctx.fail("strings must be array"); return false; }
        for (const JsonValue& e : f->asArray()) {
            std::string s;
            if (!decStr(ctx, e, s)) return false;
            m.strings.push_back(std::move(s));
        }
    }
    if (const JsonValue* f = fieldOf(json, "broadcasts")) {
        if (!f->isArray()) { ctx.fail("broadcasts must be array"); return false; }
        for (const JsonValue& e : f->asArray()) {
            if (!e.isObject()) { ctx.fail("broadcast must be object"); return false; }
            BroadcastDecl b;
            if (const JsonValue* bf = fieldOf(e, "id")) if (!decU32(ctx, *bf, b.id)) return false;
            if (const JsonValue* bf = fieldOf(e, "name")) if (!decU32(ctx, *bf, b.name)) return false;
            m.broadcasts.push_back(b);
        }
    }
    if (const JsonValue* f = fieldOf(json, "targets")) {
        if (!f->isArray()) { ctx.fail("targets must be array"); return false; }
        for (const JsonValue& e : f->asArray()) {
            Target t;
            if (!decTarget(ctx, e, t)) return false;
            m.targets.push_back(std::move(t));
        }
    }
    if (const JsonValue* f = fieldOf(json, "scratch_meta", "scratchMeta")) {
        if (!f->isNull()) {
            if (!f->isObject()) { ctx.fail("scratch_meta must be object"); return false; }
            ScratchMetadata meta;
            if (const JsonValue* mf = fieldOf(*f, "monitors")) {
                if (!mf->isArray()) { ctx.fail("monitors must be array"); return false; }
                meta.monitors = mf->asArray();
            }
            if (const JsonValue* mf = fieldOf(*f, "extensions")) {
                if (!mf->isArray()) { ctx.fail("extensions must be array"); return false; }
                for (const JsonValue& e : mf->asArray()) {
                    std::string s;
                    if (!decStr(ctx, e, s)) return false;
                    meta.extensions.push_back(std::move(s));
                }
            }
            if (const JsonValue* mf = fieldOf(*f, "meta")) meta.meta = *mf;
            m.scratchMeta = std::move(meta);
        }
    }
    out = std::move(m);
    return true;
}

std::optional<Module> moduleFromJson(const JsonValue& json, std::string* err) {
    Module out;
    if (!moduleFromJson(json, out, err)) return std::nullopt;
    return out;
}

} // namespace xyo::mir
