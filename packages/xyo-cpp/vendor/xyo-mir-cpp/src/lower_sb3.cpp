// xyo-mir: SB3 (project.json AST) -> MIR lowering.
// Rust `src/lower/sb3_to_ir.rs` の完全な移植。
#include "xyo_mir/lower_sb3.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "xyo_mir/cast.hpp"

namespace xyo::mir {
namespace {

using Blocks = std::map<std::string, Sb3Block>;

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

double jsonToF64(const JsonValue& v) {
    if (v.isNumber()) return v.asNumber();
    if (v.isString()) return cast::parseEsNumber(v.asString());
    if (v.isBool()) return v.asBool() ? 1.0 : 0.0;
    return 0.0;
}

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool eqIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

bool startsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

std::string jsonNumberToString(const JsonValue& v) { return jsonStringify(v); }

const JsonArray* fieldArray(const Sb3Block& block, const std::string& key) {
    auto it = block.fields.find(key);
    if (it == block.fields.end() || !it->second.isArray()) return nullptr;
    return &it->second.asArray();
}

const JsonArray* fieldArrayC(const Sb3Block& block, const char* key) {
    const std::string k(key);
    return fieldArray(block, k);
}

std::optional<std::string> fieldStr(const Sb3Block& block, const char* key, size_t idx) {
    const JsonArray* arr = fieldArrayC(block, key);
    if (!arr || idx >= arr->size()) return std::nullopt;
    const JsonValue& v = (*arr)[idx];
    if (v.isString()) return v.asString();
    if (v.isNumber()) return jsonNumberToString(v);
    return std::nullopt;
}

std::optional<std::string> fieldId(const Sb3Block& block, const char* key) {
    const JsonArray* arr = fieldArrayC(block, key);
    if (!arr) return std::nullopt;
    if (arr->size() >= 2 && (*arr)[1].isString()) return (*arr)[1].asString();
    if (!arr->empty() && arr->front().isString()) return arr->front().asString();
    return std::nullopt;
}

const JsonArray* inputArray(const Sb3Block& block, const std::string& key) {
    auto it = block.inputs.find(key);
    if (it == block.inputs.end() || !it->second.isArray()) return nullptr;
    return &it->second.asArray();
}

const JsonArray* inputArrayC(const Sb3Block& block, const char* key) {
    const std::string k(key);
    return inputArray(block, k);
}

std::optional<std::string> substackId(const Sb3Block& block, const char* key) {
    const JsonArray* arr = inputArrayC(block, key);
    if (!arr || arr->size() < 2) return std::nullopt;
    const JsonValue& primary = (*arr)[1];
    if (!primary.isString()) return std::nullopt;
    const std::string& s = primary.asString();
    if (s.empty()) return std::nullopt;
    return s;
}

bool isHatOpcode(const std::string& op) {
    return op == "event_whenflagclicked" || op == "event_whenkeypressed" ||
           op == "event_whenthisspriteclicked" || op == "event_whenstageclicked" ||
           op == "event_whenbackdropswitchesto" || op == "event_whenbroadcastreceived" ||
           op == "event_whengreaterthan" || op == "control_start_as_clone";
}

bool isMenuOpcode(const std::string& op) {
    const std::string lower = toLowerAscii(op);
    if (endsWith(lower, "_menu") || endsWith(lower, "menu")) return true;
    return op == "motion_goto_menu" || op == "motion_glideto_menu" ||
           op == "motion_pointtowards_menu" || op == "looks_costume" ||
           op == "looks_backdrops" || op == "sound_sounds_menu" ||
           op == "sensing_touchingobjectmenu" || op == "sensing_distancetomenu" ||
           op == "sensing_keyoptions" || op == "sensing_of_object_menu" ||
           op == "control_create_clone_of_menu" || op == "pen_menu_colorParam" ||
           op == "pen_menu_colorparam";
}

std::optional<std::string> menuValue(const Sb3Block& block) {
    for (const auto& kv : block.fields) {
        const JsonValue& val = kv.second;
        if (!val.isArray()) continue;
        const JsonArray& arr = val.asArray();
        if (!arr.empty()) {
            const JsonValue& first = arr.front();
            if (first.isString()) return first.asString();
            if (first.isNumber()) return jsonNumberToString(first);
        }
        if (arr.size() >= 2 && arr[1].isString()) return arr[1].asString();
    }
    return std::nullopt;
}

HatKind hatKind(const Sb3Block& block, std::vector<std::pair<std::string, std::string>>& broadcasts) {
    const std::string& op = block.opcode;
    if (op == "event_whenflagclicked") return HatKind::greenFlag();
    if (op == "event_whenkeypressed") {
        std::string key = fieldStr(block, "KEY_OPTION", 0).value_or("space");
        return HatKind::keyPressed(std::move(key));
    }
    if (op == "event_whenthisspriteclicked") return HatKind::spriteClicked();
    if (op == "event_whenstageclicked") return HatKind::stageClicked();
    if (op == "event_whenbackdropswitchesto") {
        std::string name = fieldStr(block, "BACKDROP", 0).value_or("backdrop1");
        return HatKind::backdropSwitch(std::move(name));
    }
    if (op == "event_whenbroadcastreceived") {
        auto nameOpt = fieldStr(block, "BROADCAST_OPTION", 0);
        if (!nameOpt) nameOpt = fieldId(block, "BROADCAST_OPTION");
        std::string name = nameOpt.value_or("message1");
        auto bidOpt = fieldId(block, "BROADCAST_OPTION");
        std::string bid = bidOpt.value_or(name);
        bool exists = false;
        for (const auto& p : broadcasts) {
            if (p.first == bid) { exists = true; break; }
        }
        if (!exists) broadcasts.emplace_back(bid, name);
        return HatKind::broadcast(name);
    }
    if (op == "event_whengreaterthan") {
        std::string menu = fieldStr(block, "WHENGREATERTHANMENU", 0).value_or("LOUDNESS");
        return HatKind::whenGreaterThan(std::move(menu));
    }
    if (op == "control_start_as_clone") return HatKind::cloneStart();
    return HatKind::unknown(op);
}

bool isKnownReporterOpcode(const std::string& op) {
    static const char* const kOps[] = {
        "procedures_call",       "operator_add",       "operator_subtract",
        "operator_multiply",     "operator_divide",    "operator_mod",
        "operator_round",        "operator_mathop",    "operator_equals",
        "operator_lt",           "operator_gt",        "operator_and",
        "operator_or",           "operator_not",       "operator_join",
        "operator_random",       "operator_letter_of", "operator_length",
        "operator_contains",     "data_itemoflist",    "data_lengthoflist",
        "data_variable",         "data_itemnumoflist", "data_listcontainsitem",
        "data_listcontents",     "motion_xposition",   "motion_yposition",
        "motion_direction",      "looks_costumenumbername",
        "looks_backdropnumbername", "looks_size",      "sound_volume",
        "control_get_counter",   "sensing_touchingobject",
        "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_distanceto",    "sensing_answer",     "sensing_keypressed",
        "sensing_mousedown",     "sensing_mousex",     "sensing_mousey",
        "sensing_loudness",      "sensing_loud",       "sensing_timer",
        "sensing_of",            "sensing_current",    "sensing_dayssince2000",
        "sensing_username",      "argument_reporter_string_number",
        "argument_reporter_boolean",
    };
    for (const char* s : kOps) {
        if (op == s) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// contexts
// ---------------------------------------------------------------------------

struct ProcInfo {
    uint32_t procId = 0;
    std::string proccode;
    uint32_t proccodeSid = 0;
    bool warp = false;
    std::vector<std::string> argIds;
    std::vector<std::string> argNames;
    std::string defBlockId;
    std::optional<std::string> bodyStart;
};

struct TargetCtx {
    std::string name;
    std::unordered_map<std::string, uint32_t> varMap;
    std::unordered_map<std::string, uint32_t> listMap;
    std::unordered_map<std::string, uint32_t> varNameMap;
    std::unordered_map<std::string, uint32_t> listNameMap;
    std::vector<ProcInfo> procs;
    std::unordered_map<std::string, uint32_t> procByCode;
};

struct ProcEmitCtx {
    std::vector<ValueId> params;
    std::unordered_map<std::string, ValueId> byArgId;
    std::unordered_map<std::string, ValueId> byArgName;
};

// ---------------------------------------------------------------------------
// Lowerer
// ---------------------------------------------------------------------------

class Lowerer {
public:
    Lowerer(Module& module, const TargetCtx& ctx, const Blocks& blocks,
            const ExtensionRegistry& registry)
        : module_(module), ctx_(ctx), blocks_(blocks), registry_(registry) {}

    // const emission -------------------------------------------------------
    ValueId emitConstF64(std::vector<OpNode>& ops, ValueId& nextId, double n) {
        const ValueId id = nextId++;
        ops.push_back(OpNode::single(Op::constF64(n), id, ValType::F64, TypeMask::fromF64(n)));
        return id;
    }
    ValueId emitConstBool(std::vector<OpNode>& ops, ValueId& nextId, bool b) {
        const ValueId id = nextId++;
        ops.push_back(OpNode::single(Op::constBool(b), id, ValType::Bool, TypeMask::BOOLEAN));
        return id;
    }
    ValueId emitConstStr(std::vector<OpNode>& ops, ValueId& nextId, const std::string& s) {
        const StrId sid = module_.internString(s);
        const ValueId id = nextId++;
        ops.push_back(OpNode::single(Op::constStr(sid), id, ValType::Str, TypeMask::STRING));
        return id;
    }
    ValueId emitCastBool(std::vector<OpNode>& ops, ValueId& nextId, ValueId v) {
        const ValueId id = nextId++;
        ops.push_back(OpNode::single(Op::castToBool(v), id, ValType::Bool, TypeMask::BOOLEAN));
        return id;
    }
    ValueId emitCastNum(std::vector<OpNode>& ops, ValueId& nextId, ValueId v) {
        const ValueId id = nextId++;
        ops.push_back(OpNode::single(Op::castToNum(v), id, ValType::F64, TypeMask::NUMBER_OR_NAN));
        return id;
    }
    ValueId pushSingle(std::vector<OpNode>& ops, ValueId& nextId, Op op, ValType ty, TypeMask mask) {
        const ValueId id = nextId++;
        ops.push_back(OpNode::single(std::move(op), id, ty, mask));
        return id;
    }
    ValueId emitHostReporter(std::vector<OpNode>& ops, ValueId& nextId, HostOp op,
                             std::vector<ValueId> args) {
        const ValueId id = nextId++;
        auto rt = hostOpResultType(op);
        const ValType ty = rt ? rt->first : ValType::Any;
        const TypeMask mask = rt ? rt->second : TypeMask::ANY;
        ops.push_back(OpNode::single(Op::host(op, std::move(args)), id, ty, mask));
        return id;
    }
    void emitHostStmt(std::vector<OpNode>& ops, HostOp op, std::vector<ValueId> args,
                      const std::optional<SourceRef>& src) {
        OpNode node = OpNode::makeVoid(Op::host(op, std::move(args)));
        node.source = src;
        ops.push_back(std::move(node));
    }

    std::vector<std::pair<StrId, StrId>> collectUnknownFields(const Sb3Block& block) {
        std::vector<std::pair<StrId, StrId>> out;
        for (const auto& kv : block.fields) { // std::map: sorted keys (Rust BTreeMap)
            const std::string& k = kv.first;
            auto vOpt = fieldStr(block, k.c_str(), 0);
            if (!vOpt) vOpt = fieldId(block, k.c_str());
            const std::string v = vOpt.value_or("");
            const StrId ks = module_.internString(k);
            const StrId vs = module_.internString(v);
            out.emplace_back(ks, vs);
        }
        return out;
    }

    ValueId emitJsonLiteral(std::vector<OpNode>& ops, ValueId& nextId, const JsonValue& v) {
        if (v.isNumber()) return emitConstF64(ops, nextId, jsonToF64(v));
        if (v.isBool()) return emitConstBool(ops, nextId, v.asBool());
        if (v.isString()) {
            const std::string& s = v.asString();
            if (s.empty()) return emitConstStr(ops, nextId, s);
            const double n = cast::parseEsNumber(s);
            if (std::isnan(n)) return emitConstStr(ops, nextId, s);
            return emitConstF64(ops, nextId, n);
        }
        return emitConstF64(ops, nextId, 0.0);
    }

    // field resolution -----------------------------------------------------
    std::optional<uint32_t> varByField(const Sb3Block& block, const char* key) {
        if (auto sid = fieldId(block, key)) {
            auto it = ctx_.varMap.find(*sid);
            if (it != ctx_.varMap.end()) return it->second;
        }
        // Name fallbacks (single-element fields carry only a name).
        if (auto nm = fieldStr(block, key, 0)) {
            auto it = ctx_.varMap.find(*nm);
            if (it != ctx_.varMap.end()) return it->second;
            auto nit = ctx_.varNameMap.find(*nm);
            if (nit != ctx_.varNameMap.end()) return nit->second;
        }
        return std::nullopt;
    }
    std::optional<uint32_t> listByField(const Sb3Block& block, const char* key) {
        if (auto sid = fieldId(block, key)) {
            auto it = ctx_.listMap.find(*sid);
            if (it != ctx_.listMap.end()) return it->second;
        }
        if (auto nm = fieldStr(block, key, 0)) {
            auto it = ctx_.listMap.find(*nm);
            if (it != ctx_.listMap.end()) return it->second;
            auto nit = ctx_.listNameMap.find(*nm);
            if (nit != ctx_.listNameMap.end()) return nit->second;
        }
        return std::nullopt;
    }

    std::optional<SourceRef> sourceRef(const Sb3Block& block) const {
        return SourceRef{ctx_.name, block.id, block.opcode};
    }

    // value resolution -----------------------------------------------------
    std::optional<ValueId> resolveValue(std::vector<OpNode>& ops, const Sb3Block& block,
                                        const std::string& key, ValueId& nextId,
                                        const ProcEmitCtx* procCtx, size_t depth) {
        const JsonArray* arr = inputArray(block, key);
        if (!arr) return std::nullopt;
        // candidates: primary [1], then shadow [2]
        for (size_t ci = 1; ci < arr->size() && ci <= 2; ++ci) {
            const JsonValue& cand = (*arr)[ci];
            if (cand.isNull()) continue;
            if (cand.isString()) {
                const std::string& s = cand.asString();
                if (s.empty()) continue;
                if (blocks_.find(s) != blocks_.end()) {
                    if (auto v = lowerReporterBlock(ops, s, nextId, procCtx, depth + 1)) return v;
                    continue;
                }
                return emitJsonLiteral(ops, nextId, cand);
            }
            if (cand.isArray()) {
                const JsonArray& inner = cand.asArray();
                if (inner.empty()) continue;
                uint64_t code = 0;
                if (inner.front().isNumber()) {
                    const double d = inner.front().asNumber();
                    if (d >= 0.0 && std::trunc(d) == d && d <= 1.8446744073709552e19) {
                        code = static_cast<uint64_t>(d);
                    }
                }
                if (code == 12) {
                    std::optional<std::string> sid;
                    if (inner.size() >= 3 && inner[2].isString()) sid = inner[2].asString();
                    const std::string name =
                        (inner.size() >= 2 && inner[1].isString()) ? inner[1].asString() : "";
                    const std::unordered_map<std::string, uint32_t>* maps[2] = {&ctx_.varMap,
                                                                                &ctx_.varNameMap};
                    for (const auto* m : maps) {
                        const std::string& probe = sid ? *sid : name;
                        auto it = m->find(probe);
                        if (it != m->end()) {
                            return pushSingle(ops, nextId, Op::varGet(it->second), ValType::Any,
                                                TypeMask::ANY);
                        }
                        if (sid) {
                            auto nit = m->find(name);
                            if (nit != m->end()) {
                                return pushSingle(ops, nextId, Op::varGet(nit->second), ValType::Any,
                                                    TypeMask::ANY);
                            }
                        }
                    }
                    return emitConstStr(ops, nextId, name);
                }
                if (code == 13 || code == 11) {
                    const std::string name =
                        (inner.size() >= 2 && inner[1].isString()) ? inner[1].asString() : "";
                    return emitConstStr(ops, nextId, name);
                }
                if (inner.size() >= 2) return emitJsonLiteral(ops, nextId, inner[1]);
                continue;
            }
            if (cand.isNumber() || cand.isBool()) return emitJsonLiteral(ops, nextId, cand);
        }
        return std::nullopt;
    }

    ValueId resolveOrFalse(std::vector<OpNode>& ops, const Sb3Block& block, const char* key,
                           ValueId& nextId, const ProcEmitCtx* procCtx,
                           const ExtensionRegistry& /*registryUnused*/) {
        // (registry is a member; kept implicit to mirror Rust signature)
        if (auto v = resolveValue(ops, block, key, nextId, procCtx, 0)) {
            return emitCastBool(ops, nextId, *v);
        }
        return emitConstBool(ops, nextId, false);
    }
    // Overload without the trailing registry argument (call sites below).
    ValueId resolveOrFalse(std::vector<OpNode>& ops, const Sb3Block& block, const char* key,
                           ValueId& nextId, const ProcEmitCtx* procCtx) {
        return resolveOrFalse(ops, block, key, nextId, procCtx, registry_);
    }

    ValueId resolveOrDefaultF64(std::vector<OpNode>& ops, const Sb3Block& block, const char* key,
                                ValueId& nextId, const ProcEmitCtx* procCtx, double def) {
        if (auto v = resolveValue(ops, block, key, nextId, procCtx, 0)) return *v;
        return emitConstF64(ops, nextId, def);
    }

    ValueId resolveFieldConst(std::vector<OpNode>& ops, ValueId& nextId, const Sb3Block& block,
                              const char* field, const char* def) {
        const std::string v = fieldStr(block, field, 0).value_or(def);
        return emitConstStr(ops, nextId, v);
    }

    ValueId resolveInputOrFieldStr(std::vector<OpNode>& ops, const Sb3Block& block,
                                   const char* inputKey, const char* fieldKey, ValueId& nextId,
                                   const ProcEmitCtx* procCtx, const char* def) {
        if (auto v = resolveValue(ops, block, inputKey, nextId, procCtx, 0)) return *v;
        return resolveFieldConst(ops, nextId, block, fieldKey, def);
    }

    ValueId resolveOrDefaultBroadcast(std::vector<OpNode>& ops, const Sb3Block& block,
                                      const char* key, ValueId& nextId, const ProcEmitCtx* procCtx) {
        if (auto v = resolveValue(ops, block, key, nextId, procCtx, 0)) return *v;
        return emitConstStr(ops, nextId, "message1");
    }

    ValueId resolveVariableNameConst(std::vector<OpNode>& ops, ValueId& nextId,
                                     const Sb3Block& block, const char* fieldKey) {
        auto vOpt = fieldStr(block, fieldKey, 0);
        if (!vOpt) vOpt = fieldId(block, fieldKey);
        const std::string v = vOpt.value_or("variable");
        return emitConstStr(ops, nextId, v);
    }

    // binary reporter helper ------------------------------------------------
    std::optional<ValueId> emitBinary(std::vector<OpNode>& ops, ValueId& nextId,
                                      const Sb3Block& block, const char* k1, const char* k2,
                                      const ProcEmitCtx* procCtx, size_t depth, OpKind kind,
                                      ValType ty, TypeMask mask) {
        auto a = resolveValue(ops, block, k1, nextId, procCtx, depth);
        if (!a) return std::nullopt;
        auto b = resolveValue(ops, block, k2, nextId, procCtx, depth);
        if (!b) return std::nullopt;
        Op op(kind);
        op.a = *a;
        op.b = *b;
        return pushSingle(ops, nextId, std::move(op), ty, mask);
    }

    // reporter lowering ----------------------------------------------------
    std::optional<ValueId> lowerReporterBlock(std::vector<OpNode>& ops, const std::string& blockId,
                                              ValueId& nextId, const ProcEmitCtx* procCtx,
                                              size_t depth) {
        if (depth > 128) return std::nullopt;
        auto it = blocks_.find(blockId);
        if (it == blocks_.end()) return std::nullopt;
        return lowerReporterForBlock(ops, it->second, nextId, procCtx, depth);
    }

    std::optional<ValueId> lowerReporterForBlock(std::vector<OpNode>& ops, const Sb3Block& block,
                                                 ValueId& nextId, const ProcEmitCtx* procCtx,
                                                 size_t depth) {
        if (isMenuOpcode(block.opcode)) {
            const std::string v = menuValue(block).value_or("");
            return emitConstStr(ops, nextId, v);
        }
        if (const ExtBlockSpec* spec = registry_.get(block.opcode)) {
            return lowerExtReporter(ops, block, nextId, procCtx, depth, *spec);
        }
        const std::string& op = block.opcode;

        if (op == "operator_add") return emitBinary(ops, nextId, block, "NUM1", "NUM2", procCtx, depth, OpKind::ScAdd, ValType::Any, TypeMask::ANY);
        if (op == "operator_subtract") return emitBinary(ops, nextId, block, "NUM1", "NUM2", procCtx, depth, OpKind::ScSub, ValType::Any, TypeMask::ANY);
        if (op == "operator_multiply") return emitBinary(ops, nextId, block, "NUM1", "NUM2", procCtx, depth, OpKind::ScMul, ValType::Any, TypeMask::ANY);
        if (op == "operator_divide") return emitBinary(ops, nextId, block, "NUM1", "NUM2", procCtx, depth, OpKind::ScDiv, ValType::Any, TypeMask::ANY);
        if (op == "operator_mod") return emitBinary(ops, nextId, block, "NUM1", "NUM2", procCtx, depth, OpKind::ScMod, ValType::Any, TypeMask::ANY);
        if (op == "operator_equals") return emitBinary(ops, nextId, block, "OPERAND1", "OPERAND2", procCtx, depth, OpKind::ScEq, ValType::Bool, TypeMask::BOOLEAN);
        if (op == "operator_lt") return emitBinary(ops, nextId, block, "OPERAND1", "OPERAND2", procCtx, depth, OpKind::ScLt, ValType::Bool, TypeMask::BOOLEAN);
        if (op == "operator_gt") return emitBinary(ops, nextId, block, "OPERAND1", "OPERAND2", procCtx, depth, OpKind::ScGt, ValType::Bool, TypeMask::BOOLEAN);
        if (op == "operator_join") return emitBinary(ops, nextId, block, "STRING1", "STRING2", procCtx, depth, OpKind::ScJoin, ValType::Any, TypeMask::ANY);
        if (op == "operator_random") return emitBinary(ops, nextId, block, "FROM", "TO", procCtx, depth, OpKind::ScRandom, ValType::F64, TypeMask::NUMBER_OR_NAN);
        if (op == "operator_letter_of") return emitBinary(ops, nextId, block, "LETTER", "STRING", procCtx, depth, OpKind::ScLetterOf, ValType::Any, TypeMask::ANY);
        if (op == "operator_contains") return emitBinary(ops, nextId, block, "STRING1", "STRING2", procCtx, depth, OpKind::ScStrContains, ValType::Bool, TypeMask::BOOLEAN);

        if (op == "operator_round") {
            auto a = resolveValue(ops, block, "NUM", nextId, procCtx, depth);
            if (!a) return std::nullopt;
            const ValueId f = emitCastNum(ops, nextId, *a);
            return pushSingle(ops, nextId, Op::f64Round(f), ValType::F64, TypeMask::NUMBER_OR_NAN);
        }
        if (op == "operator_mathop") {
            const std::string opName = fieldStr(block, "OPERATOR", 0).value_or("abs");
            auto a = resolveValue(ops, block, "NUM", nextId, procCtx, depth);
            if (!a) return std::nullopt;
            const ValueId f = emitCastNum(ops, nextId, *a);
            const std::string lower = toLowerAscii(opName);
            auto mk = [&](Op o) {
                return pushSingle(ops, nextId, std::move(o), ValType::F64, TypeMask::NUMBER_OR_NAN);
            };
            if (lower == "abs") return mk(Op::f64Abs(f));
            if (lower == "floor") return mk(Op::f64Floor(f));
            if (lower == "ceiling" || lower == "ceil") return mk(Op::f64Ceil(f));
            if (lower == "sqrt") return mk(Op::f64Sqrt(f));
            if (lower == "sin") return mk(Op::f64Sin(f));
            if (lower == "cos") return mk(Op::f64Cos(f));
            if (lower == "tan") return mk(Op::f64Tan(f));
            if (lower == "asin") return mk(Op::f64Asin(f));
            if (lower == "acos") return mk(Op::f64Acos(f));
            if (lower == "atan") return mk(Op::f64Atan(f));
            if (lower == "ln") return mk(Op::f64Ln(f));
            if (lower == "log") return mk(Op::f64Log10(f));
            if (lower == "e ^") return mk(Op::f64Exp(f));
            if (lower == "10 ^") return mk(Op::f64Pow10(f));
            // Unknown mathop operator: preserve as ExtCall with ALL effects.
            const StrId nameSid = module_.internString("operator_mathop:" + opName);
            const ValueId opSid = emitConstStr(ops, nextId, opName);
            const ValueId id = nextId++;
            OpNode node = OpNode::single(Op::extCall(nameSid, {opSid, *a}, {}), id, ValType::Any,
                                         TypeMask::ANY);
            node.effects = EffectMask::ALL;
            ops.push_back(std::move(node));
            return id;
        }
        if (op == "operator_and" || op == "operator_or") {
            auto a = resolveValue(ops, block, "OPERAND1", nextId, procCtx, depth);
            if (!a) return std::nullopt;
            auto b = resolveValue(ops, block, "OPERAND2", nextId, procCtx, depth);
            if (!b) return std::nullopt;
            const ValueId ab = emitCastBool(ops, nextId, *a);
            const ValueId bb = emitCastBool(ops, nextId, *b);
            return pushSingle(ops, nextId,
                              op == "operator_and" ? Op::boolAnd(ab, bb) : Op::boolOr(ab, bb),
                              ValType::Bool, TypeMask::BOOLEAN);
        }
        if (op == "operator_not") {
            auto a = resolveValue(ops, block, "OPERAND", nextId, procCtx, depth);
            if (!a) return std::nullopt;
            const ValueId ab = emitCastBool(ops, nextId, *a);
            return pushSingle(ops, nextId, Op::boolNot(ab), ValType::Bool, TypeMask::BOOLEAN);
        }
        if (op == "operator_length") {
            auto a = resolveValue(ops, block, "STRING", nextId, procCtx, depth);
            if (!a) return std::nullopt;
            return pushSingle(ops, nextId, Op::scStrLen(*a), ValType::F64, TypeMask::NUMBER_OR_NAN);
        }

        if (op == "data_itemoflist") {
            auto list = listByField(block, "LIST");
            if (!list) return std::nullopt;
            auto idx = resolveValue(ops, block, "INDEX", nextId, procCtx, depth);
            if (!idx) return std::nullopt;
            return pushSingle(ops, nextId, Op::listGet(*list, *idx), ValType::Any, TypeMask::ANY);
        }
        if (op == "data_lengthoflist") {
            auto list = listByField(block, "LIST");
            if (!list) return std::nullopt;
            return pushSingle(ops, nextId, Op::listLen(*list), ValType::I64, TypeMask::NUMBER_INT);
        }
        if (op == "data_variable") {
            auto var = varByField(block, "VARIABLE");
            if (!var) return std::nullopt;
            return pushSingle(ops, nextId, Op::varGet(*var), ValType::Any, TypeMask::ANY);
        }
        if (op == "data_itemnumoflist") {
            auto list = listByField(block, "LIST");
            if (!list) return std::nullopt;
            auto item = resolveValue(ops, block, "ITEM", nextId, procCtx, depth);
            if (!item) return std::nullopt;
            return pushSingle(ops, nextId, Op::listIndexOf(*list, *item), ValType::F64,
                              TypeMask::NUMBER_OR_NAN);
        }
        if (op == "data_listcontainsitem") {
            auto list = listByField(block, "LIST");
            if (!list) return std::nullopt;
            auto itemOpt = resolveValue(ops, block, "ITEM", nextId, procCtx, depth);
            if (!itemOpt) {
                for (const auto& kv : block.inputs) {
                    const std::string& k = kv.first;
                    if (k == "LIST" || k == "SUBSTACK" || k == "SUBSTACK2") continue;
                    if (auto v = resolveValue(ops, block, k, nextId, procCtx, depth)) {
                        itemOpt = v;
                        break;
                    }
                }
            }
            if (!itemOpt) return std::nullopt;
            return pushSingle(ops, nextId, Op::listContains(*list, *itemOpt), ValType::Bool,
                              TypeMask::BOOLEAN);
        }
        if (op == "data_listcontents") {
            auto list = listByField(block, "LIST");
            if (!list) return std::nullopt;
            return pushSingle(ops, nextId, Op::listContents(*list), ValType::Str, TypeMask::STRING);
        }

        if (op == "motion_xposition") return emitHostReporter(ops, nextId, HostOp::MotionXPosition, {});
        if (op == "motion_yposition") return emitHostReporter(ops, nextId, HostOp::MotionYPosition, {});
        if (op == "motion_direction") return emitHostReporter(ops, nextId, HostOp::MotionDirection, {});
        if (op == "looks_costumenumbername") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "NUMBER_NAME", "NUMBER_NAME", nextId, procCtx, "costume");
            return emitHostReporter(ops, nextId, HostOp::LooksCostumeNumberName, {a});
        }
        if (op == "looks_backdropnumbername") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "NUMBER_NAME", "NUMBER_NAME", nextId, procCtx, "backdrop");
            return emitHostReporter(ops, nextId, HostOp::LooksBackdropNumberName, {a});
        }
        if (op == "looks_size") return emitHostReporter(ops, nextId, HostOp::LooksSize, {});
        if (op == "sound_volume") return emitHostReporter(ops, nextId, HostOp::SoundVolume, {});
        if (op == "control_get_counter") return emitHostReporter(ops, nextId, HostOp::ControlGetCounter, {});
        if (op == "sensing_touchingobject") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "TOUCHINGOBJECTMENU", "TOUCHINGOBJECTMENU", nextId, procCtx, "_mouse_");
            return emitHostReporter(ops, nextId, HostOp::SensingTouchingObject, {a});
        }
        if (op == "sensing_touchingcolor") {
            const ValueId a = resolveOrDefaultF64(ops, block, "COLOR", nextId, procCtx, 0.0);
            return emitHostReporter(ops, nextId, HostOp::SensingTouchingColor, {a});
        }
        if (op == "sensing_coloristouchingcolor") {
            const ValueId a = resolveOrDefaultF64(ops, block, "COLOR", nextId, procCtx, 0.0);
            const ValueId b = resolveOrDefaultF64(ops, block, "COLOR2", nextId, procCtx, 0.0);
            return emitHostReporter(ops, nextId, HostOp::SensingColorIsTouchingColor, {a, b});
        }
        if (op == "sensing_distanceto") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "DISTANCETOMENU", "DISTANCETOMENU", nextId, procCtx, "_mouse_");
            return emitHostReporter(ops, nextId, HostOp::SensingDistanceTo, {a});
        }
        if (op == "sensing_answer") return emitHostReporter(ops, nextId, HostOp::SensingAnswer, {});
        if (op == "sensing_keypressed") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "KEY_OPTION", "KEY_OPTION", nextId, procCtx, "space");
            return emitHostReporter(ops, nextId, HostOp::SensingKeyPressed, {a});
        }
        if (op == "sensing_mousedown") return emitHostReporter(ops, nextId, HostOp::SensingMouseDown, {});
        if (op == "sensing_mousex") return emitHostReporter(ops, nextId, HostOp::SensingMouseX, {});
        if (op == "sensing_mousey") return emitHostReporter(ops, nextId, HostOp::SensingMouseY, {});
        if (op == "sensing_loudness") return emitHostReporter(ops, nextId, HostOp::SensingLoudness, {});
        if (op == "sensing_loud") return emitHostReporter(ops, nextId, HostOp::SensingLoud, {});
        if (op == "sensing_timer") return emitHostReporter(ops, nextId, HostOp::SensingTimer, {});
        if (op == "sensing_of") {
            const ValueId prop = resolveFieldConst(ops, nextId, block, "PROPERTY", "backdrop #");
            auto obj = resolveValue(ops, block, "OBJECT", nextId, procCtx, depth);
            const ValueId objv = obj ? *obj : emitConstStr(ops, nextId, "_stage_");
            return emitHostReporter(ops, nextId, HostOp::SensingOf, {prop, objv});
        }
        if (op == "sensing_current") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "CURRENTMENU", "CURRENTMENU", nextId, procCtx, "YEAR");
            return emitHostReporter(ops, nextId, HostOp::SensingCurrent, {a});
        }
        if (op == "sensing_dayssince2000") return emitHostReporter(ops, nextId, HostOp::SensingDaysSince2000, {});
        if (op == "sensing_username") return emitHostReporter(ops, nextId, HostOp::SensingUsername, {});

        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
            if (procCtx) {
                const std::string name = fieldStr(block, "VALUE", 0).value_or("");
                auto it = procCtx->byArgName.find(name);
                if (it != procCtx->byArgName.end()) return it->second;
            }
            if (op == "argument_reporter_boolean") return emitConstBool(ops, nextId, false);
            return emitConstStr(ops, nextId, "");
        }

        // Unknown reporter -> ExtCall preserving inputs & fields with ALL.
        {
            std::vector<ValueId> args;
            for (const auto& kv : block.inputs) {
                const std::string& k = kv.first;
                if (k == "SUBSTACK" || k == "SUBSTACK2" || k == "custom_block") continue;
                if (auto v = resolveValue(ops, block, k, nextId, procCtx, depth + 1)) args.push_back(*v);
            }
            auto fields = collectUnknownFields(block);
            const StrId opcodeSid = module_.internString(block.opcode);
            const ValueId id = nextId++;
            OpNode node = OpNode::single(Op::extCall(opcodeSid, std::move(args), std::move(fields)),
                                         id, ValType::Any, TypeMask::ANY);
            node.effects = EffectMask::ALL;
            ops.push_back(std::move(node));
            return id;
        }
    }

    // extensions -----------------------------------------------------------
    std::optional<ValueId> lowerExtReporter(std::vector<OpNode>& ops, const Sb3Block& block,
                                            ValueId& nextId, const ProcEmitCtx* procCtx, size_t depth,
                                            const ExtBlockSpec& spec) {
        std::vector<ValueId> args;
        args.reserve(spec.inputNames.size());
        for (const std::string& name : spec.inputNames) {
            if (auto v = resolveValue(ops, block, name, nextId, procCtx, depth + 1)) {
                args.push_back(*v);
            } else {
                args.push_back(emitConstStr(ops, nextId, ""));
            }
        }
        std::vector<std::pair<StrId, StrId>> fields;
        fields.reserve(spec.fieldNames.size());
        for (const std::string& name : spec.fieldNames) {
            const std::string v = fieldStr(block, name.c_str(), 0).value_or("");
            const StrId ks = module_.internString(name);
            const StrId vs = module_.internString(v);
            fields.emplace_back(ks, vs);
        }
        const StrId opcodeSid = module_.internString(spec.opcode);
        const ValueId id = nextId++;
        const ValType ty = spec.resultType ? spec.resultType->first : ValType::Any;
        const TypeMask mask = spec.resultType ? spec.resultType->second : TypeMask::ANY;
        OpNode node = OpNode::single(Op::extCall(opcodeSid, std::move(args), std::move(fields)), id, ty,
                                     mask);
        node.effects = spec.effects;
        ops.push_back(std::move(node));
        return id;
    }

    void lowerExtStmt(std::vector<OpNode>& ops, const Sb3Block& block, ValueId& nextId,
                      const ProcEmitCtx* procCtx, const ExtBlockSpec& spec,
                      const std::optional<SourceRef>& src) {
        std::vector<ValueId> args;
        args.reserve(spec.inputNames.size());
        for (const std::string& name : spec.inputNames) {
            if (auto v = resolveValue(ops, block, name, nextId, procCtx, 0)) {
                args.push_back(*v);
            } else {
                args.push_back(emitConstStr(ops, nextId, ""));
            }
        }
        std::vector<std::pair<StrId, StrId>> fields;
        fields.reserve(spec.fieldNames.size());
        for (const std::string& name : spec.fieldNames) {
            const std::string v = fieldStr(block, name.c_str(), 0).value_or("");
            const StrId ks = module_.internString(name);
            const StrId vs = module_.internString(v);
            fields.emplace_back(ks, vs);
        }
        const StrId opcodeSid = module_.internString(spec.opcode);
        OpNode node = OpNode::makeVoid(Op::extCall(opcodeSid, std::move(args), std::move(fields)));
        node.effects = spec.effects;
        node.source = src;
        ops.push_back(std::move(node));
    }

    void emitUnknownExtStmt(std::vector<OpNode>& ops, const Sb3Block& block, ValueId& nextId,
                            const ProcEmitCtx* procCtx, const std::optional<SourceRef>& src) {
        std::vector<ValueId> args;
        for (const auto& kv : block.inputs) {
            const std::string& k = kv.first;
            if (k == "SUBSTACK" || k == "SUBSTACK2" || k == "custom_block") continue;
            if (auto v = resolveValue(ops, block, k, nextId, procCtx, 0)) args.push_back(*v);
        }
        auto fields = collectUnknownFields(block);
        const StrId opcodeSid = module_.internString(block.opcode);
        OpNode node = OpNode::makeVoid(Op::extCall(opcodeSid, std::move(args), std::move(fields)));
        node.effects = EffectMask::ALL;
        node.source = src;
        ops.push_back(std::move(node));
    }

    void emitHostFallback(std::vector<OpNode>& ops, const Sb3Block& block, ValueId& nextId,
                          const ProcEmitCtx* procCtx) {
        emitUnknownExtStmt(ops, block, nextId, procCtx, sourceRef(block));
    }

    // pen ------------------------------------------------------------------
    bool tryEmitPenStmt(std::vector<OpNode>& ops, const Sb3Block& block, ValueId& nextId,
                        const ProcEmitCtx* procCtx, const std::optional<SourceRef>& src) {
        const std::string lower = toLowerAscii(block.opcode);
        std::optional<HostOp> opOpt;
        if (lower == "pen_clear") opOpt = HostOp::PenClear;
        else if (lower == "pen_stamp") opOpt = HostOp::PenStamp;
        else if (lower == "pen_pendown") opOpt = HostOp::PenDown;
        else if (lower == "pen_penup") opOpt = HostOp::PenUp;
        else if (lower == "pen_setpencolortocolor") opOpt = HostOp::PenSetColorToColor;
        else if (lower == "pen_changepencolorparamby") opOpt = HostOp::PenChangeColorParamBy;
        else if (lower == "pen_setpencolorparamto") opOpt = HostOp::PenSetColorParamTo;
        else if (lower == "pen_changepensizeby") opOpt = HostOp::PenChangeSizeBy;
        else if (lower == "pen_setpensizeto") opOpt = HostOp::PenSetSizeTo;
        else if (lower == "pen_setpenhuetonumber") opOpt = HostOp::PenSetHueLegacy;
        else if (lower == "pen_changepenhueby") opOpt = HostOp::PenChangeHueLegacy;
        else if (lower == "pen_setpenshadetonumber") opOpt = HostOp::PenSetShadeLegacy;
        else if (lower == "pen_changepenshadeby") opOpt = HostOp::PenChangeShadeLegacy;
        else return false;

        const HostOp op = *opOpt;
        if (op == HostOp::PenClear || op == HostOp::PenStamp || op == HostOp::PenDown ||
            op == HostOp::PenUp) {
            emitHostStmt(ops, op, {}, src);
        } else if (op == HostOp::PenSetColorToColor) {
            const ValueId a = resolveOrDefaultF64(ops, block, "COLOR", nextId, procCtx, 0.0);
            emitHostStmt(ops, op, {a}, src);
        } else if (op == HostOp::PenChangeColorParamBy || op == HostOp::PenSetColorParamTo) {
            ValueId p = resolveInputOrFieldStr(ops, block, "COLOR_PARAM", "COLOR_PARAM", nextId,
                                               procCtx, "color");
            const char* vKey = block.inputs.find("VALUE") != block.inputs.end()
                                   ? "VALUE"
                                   : (block.inputs.find("value") != block.inputs.end() ? "value" : "VALUE");
            const ValueId v = resolveOrDefaultF64(ops, block, vKey, nextId, procCtx, 10.0);
            if (block.inputs.find("COLOR_PARAM") == block.inputs.end() &&
                block.fields.find("COLOR_PARAM") == block.fields.end()) {
                p = resolveInputOrFieldStr(ops, block, "colorParam", "colorParam", nextId, procCtx,
                                           "color");
            }
            emitHostStmt(ops, op, {p, v}, src);
        } else if (op == HostOp::PenChangeSizeBy || op == HostOp::PenSetSizeTo) {
            const char* sKey = block.inputs.find("SIZE") != block.inputs.end()
                                   ? "SIZE"
                                   : (block.inputs.find("size") != block.inputs.end() ? "size" : "SIZE");
            const ValueId a = resolveOrDefaultF64(ops, block, sKey, nextId, procCtx, 1.0);
            emitHostStmt(ops, op, {a}, src);
        } else {
            const char* vKey = "VALUE";
            if (block.inputs.find("VALUE") != block.inputs.end()) vKey = "VALUE";
            else if (block.inputs.find("HUE") != block.inputs.end()) vKey = "HUE";
            else if (block.inputs.find("SHADE") != block.inputs.end()) vKey = "SHADE";
            const ValueId a = resolveOrDefaultF64(ops, block, vKey, nextId, procCtx, 10.0);
            emitHostStmt(ops, op, {a}, src);
        }
        return true;
    }

    // statement chains -----------------------------------------------------
    void emitChain(std::vector<OpNode>& ops, const std::optional<std::string>& start,
                   ValueId& nextId, const ProcEmitCtx* procCtx) {
        std::optional<std::string> cur = start;
        std::unordered_set<std::string> visited;
        while (cur) {
            if (!visited.insert(*cur).second) break;
            auto it = blocks_.find(*cur);
            if (it == blocks_.end()) break;
            const Sb3Block& block = it->second;
            const std::optional<std::string> next = block.next;
            emitSingle(ops, block, nextId, procCtx);
            cur = next;
        }
    }

    Region makeRegion(std::vector<OpNode>&& ops) {
        Region r;
        r.ops = std::move(ops);
        return r;
    }

    void pushVoid(std::vector<OpNode>& ops, Op op, const std::optional<SourceRef>& src) {
        OpNode node = OpNode::makeVoid(std::move(op));
        node.source = src;
        ops.push_back(std::move(node));
    }

    // single statement -----------------------------------------------------
    void emitSingle(std::vector<OpNode>& ops, const Sb3Block& block, ValueId& nextId,
                    const ProcEmitCtx* procCtx) {
        const std::optional<SourceRef> src = sourceRef(block);
        const std::string& op = block.opcode;

        if (const ExtBlockSpec* spec = registry_.get(op)) {
            const ExtBlockSpec specCopy = *spec;
            lowerExtStmt(ops, block, nextId, procCtx, specCopy, src);
            for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
                if (auto sub = substackId(block, key)) emitChain(ops, sub, nextId, procCtx);
            }
            return;
        }
        if (startsWith(toLowerAscii(op), "pen_")) {
            if (tryEmitPenStmt(ops, block, nextId, procCtx, src)) return;
        }

        auto host1 = [&](HostOp h, ValueId a) { emitHostStmt(ops, h, {a}, src); };
        (void)host1;

        if (op == "data_setvariableto") {
            auto var = varByField(block, "VARIABLE");
            if (!var) { emitHostFallback(ops, block, nextId, procCtx); return; }
            auto v = resolveValue(ops, block, "VALUE", nextId, procCtx, 0);
            if (!v) return;
            pushVoid(ops, Op::varSet(*var, *v), src);
            return;
        }
        if (op == "data_changevariableby") {
            auto var = varByField(block, "VARIABLE");
            if (!var) { emitHostFallback(ops, block, nextId, procCtx); return; }
            auto deltaOpt = resolveValue(ops, block, "VALUE", nextId, procCtx, 0);
            const ValueId delta = deltaOpt ? *deltaOpt : emitConstF64(ops, nextId, 0.0);
            const ValueId curId = nextId++;
            ops.push_back(OpNode::single(Op::varGet(*var), curId, ValType::Any, TypeMask::ANY)
                              .withSource(src));
            const ValueId sum = nextId++;
            ops.push_back(OpNode::single(Op::scAdd(curId, delta), sum, ValType::Any, TypeMask::ANY));
            pushVoid(ops, Op::varSet(*var, sum), src);
            return;
        }
        if (op == "data_replaceitemoflist") {
            auto list = listByField(block, "LIST");
            if (!list) { emitHostFallback(ops, block, nextId, procCtx); return; }
            auto idxOpt = resolveValue(ops, block, "INDEX", nextId, procCtx, 0);
            const ValueId index = idxOpt ? *idxOpt : emitConstF64(ops, nextId, 1.0);
            auto valOpt = resolveValue(ops, block, "ITEM", nextId, procCtx, 0);
            const ValueId value = valOpt ? *valOpt : emitConstF64(ops, nextId, 0.0);
            pushVoid(ops, Op::listReplace(*list, index, value), src);
            return;
        }
        if (op == "data_addtolist") {
            auto list = listByField(block, "LIST");
            if (!list) { emitHostFallback(ops, block, nextId, procCtx); return; }
            auto valOpt = resolveValue(ops, block, "ITEM", nextId, procCtx, 0);
            const ValueId value = valOpt ? *valOpt : emitConstF64(ops, nextId, 0.0);
            pushVoid(ops, Op::listPush(*list, value), src);
            return;
        }
        if (op == "data_deleteoflist") {
            auto list = listByField(block, "LIST");
            if (!list) { emitHostFallback(ops, block, nextId, procCtx); return; }
            // Static "all" -> ListDeleteAll.
            bool isAll = false;
            if (const JsonArray* arr = inputArrayC(block, "INDEX")) {
                if (arr->size() >= 2) {
                    const JsonValue& primary = (*arr)[1];
                    if (primary.isString()) {
                        const std::string& s = primary.asString();
                        if (blocks_.find(s) == blocks_.end() && eqIgnoreCase(s, "all")) isAll = true;
                    } else if (primary.isArray()) {
                        const JsonArray& inner = primary.asArray();
                        if (inner.size() >= 2 && inner[1].isString() && eqIgnoreCase(inner[1].asString(), "all")) {
                            isAll = true;
                        }
                    }
                }
            }
            if (isAll) {
                pushVoid(ops, Op::listDeleteAll(*list), src);
                return;
            }
            auto idxOpt = resolveValue(ops, block, "INDEX", nextId, procCtx, 0);
            const ValueId index = idxOpt ? *idxOpt : emitConstF64(ops, nextId, 1.0);
            pushVoid(ops, Op::listDelete(*list, index), src);
            return;
        }
        if (op == "data_deletealloflist") {
            auto list = listByField(block, "LIST");
            if (!list) { emitHostFallback(ops, block, nextId, procCtx); return; }
            pushVoid(ops, Op::listDeleteAll(*list), src);
            return;
        }
        if (op == "data_insertatlist") {
            auto list = listByField(block, "LIST");
            if (!list) { emitHostFallback(ops, block, nextId, procCtx); return; }
            auto idxOpt = resolveValue(ops, block, "INDEX", nextId, procCtx, 0);
            const ValueId index = idxOpt ? *idxOpt : emitConstF64(ops, nextId, 1.0);
            auto valOpt = resolveValue(ops, block, "ITEM", nextId, procCtx, 0);
            const ValueId value = valOpt ? *valOpt : emitConstStr(ops, nextId, "");
            pushVoid(ops, Op::listInsert(*list, index, value), src);
            return;
        }
        if (op == "data_showvariable") {
            emitHostStmt(ops, HostOp::DataShowVariable, {resolveVariableNameConst(ops, nextId, block, "VARIABLE")}, src);
            return;
        }
        if (op == "data_hidevariable") {
            emitHostStmt(ops, HostOp::DataHideVariable, {resolveVariableNameConst(ops, nextId, block, "VARIABLE")}, src);
            return;
        }
        if (op == "data_showlist") {
            emitHostStmt(ops, HostOp::DataShowList, {resolveVariableNameConst(ops, nextId, block, "LIST")}, src);
            return;
        }
        if (op == "data_hidelist") {
            emitHostStmt(ops, HostOp::DataHideList, {resolveVariableNameConst(ops, nextId, block, "LIST")}, src);
            return;
        }

        if (op == "control_if") {
            const ValueId cond = resolveOrFalse(ops, block, "CONDITION", nextId, procCtx);
            std::vector<OpNode> thenOps;
            emitChain(thenOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            pushVoid(ops, Op::ctrlIf(cond, Box<Region>(makeRegion(std::move(thenOps)))), src);
            return;
        }
        if (op == "control_if_else") {
            const ValueId cond = resolveOrFalse(ops, block, "CONDITION", nextId, procCtx);
            std::vector<OpNode> thenOps;
            emitChain(thenOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            std::vector<OpNode> elseOps;
            emitChain(elseOps, substackId(block, "SUBSTACK2"), nextId, procCtx);
            std::optional<Box<Region>> elseBox = Box<Region>(makeRegion(std::move(elseOps)));
            pushVoid(ops, Op::ctrlIf(cond, Box<Region>(makeRegion(std::move(thenOps))), std::move(elseBox)), src);
            return;
        }
        if (op == "control_repeat") {
            auto cntOpt = resolveValue(ops, block, "TIMES", nextId, procCtx, 0);
            const ValueId count = cntOpt ? *cntOpt : emitConstF64(ops, nextId, 0.0);
            std::vector<OpNode> bodyOps;
            emitChain(bodyOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            pushVoid(ops, Op::ctrlRepeat(count, {}, Box<Region>(makeRegion(std::move(bodyOps)))), src);
            return;
        }
        if (op == "control_for_each" || op == "control_for") {
            auto var = varByField(block, "VARIABLE");
            if (!var) { emitHostFallback(ops, block, nextId, procCtx); return; }
            auto cntOpt = resolveValue(ops, block, "VALUE", nextId, procCtx, 0);
            const ValueId count = cntOpt ? *cntOpt : emitConstF64(ops, nextId, 0.0);
            std::vector<OpNode> bodyOps;
            emitChain(bodyOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            pushVoid(ops, Op::ctrlForEach(*var, count, {}, Box<Region>(makeRegion(std::move(bodyOps)))), src);
            return;
        }
        if (op == "control_repeat_until") {
            std::vector<OpNode> condOps;
            const ValueId c = resolveOrFalse(condOps, block, "CONDITION", nextId, procCtx);
            const ValueId n = nextId++;
            condOps.push_back(OpNode::single(Op::boolNot(c), n, ValType::Bool, TypeMask::BOOLEAN));
            condOps.push_back(OpNode::makeVoid(Op::ctrlYieldValues({n})));
            std::vector<OpNode> bodyOps;
            emitChain(bodyOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            pushVoid(ops, Op::ctrlWhile({}, Box<Region>(makeRegion(std::move(condOps))),
                                        Box<Region>(makeRegion(std::move(bodyOps)))),
                     src);
            return;
        }
        if (op == "control_while") {
            std::vector<OpNode> condOps;
            const ValueId c = resolveOrFalse(condOps, block, "CONDITION", nextId, procCtx);
            condOps.push_back(OpNode::makeVoid(Op::ctrlYieldValues({c})));
            std::vector<OpNode> bodyOps;
            emitChain(bodyOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            pushVoid(ops, Op::ctrlWhile({}, Box<Region>(makeRegion(std::move(condOps))),
                                        Box<Region>(makeRegion(std::move(bodyOps)))),
                     src);
            return;
        }
        if (op == "control_forever") {
            std::vector<OpNode> bodyOps;
            emitChain(bodyOps, substackId(block, "SUBSTACK"), nextId, procCtx);
            bodyOps.push_back(OpNode::makeVoid(Op::makeYield(YieldKind::loop())));
            pushVoid(ops, Op::ctrlForever({}, Box<Region>(makeRegion(std::move(bodyOps)))), src);
            return;
        }
        if (op == "control_wait") {
            (void)resolveValue(ops, block, "DURATION", nextId, procCtx, 0);
            pushVoid(ops, Op::makeYield(YieldKind::waitPoll(PollOp::WaitSecs)), src);
            return;
        }
        if (op == "control_stop") {
            const std::string optStr = fieldStr(block, "STOP_OPTION", 0).value_or("this script");
            const std::string lower = toLowerAscii(optStr);
            StopKind kind = StopKind::ThisScript;
            if (lower.find("other") != std::string::npos) kind = StopKind::OtherScriptsInSprite;
            else if (lower.find("all") != std::string::npos) kind = StopKind::All;
            pushVoid(ops, Op::ctrlStop(kind), src);
            return;
        }
        if (op == "control_wait_until") {
            std::vector<OpNode> condOps;
            const ValueId c = resolveOrFalse(condOps, block, "CONDITION", nextId, procCtx);
            const ValueId n = nextId++;
            condOps.push_back(OpNode::single(Op::boolNot(c), n, ValType::Bool, TypeMask::BOOLEAN));
            condOps.push_back(OpNode::makeVoid(Op::ctrlYieldValues({n})));
            std::vector<OpNode> bodyOps;
            bodyOps.push_back(OpNode::makeVoid(Op::makeYield(YieldKind::loop())));
            pushVoid(ops, Op::ctrlWhile({}, Box<Region>(makeRegion(std::move(condOps))),
                                        Box<Region>(makeRegion(std::move(bodyOps)))),
                     src);
            return;
        }
        if (op == "control_create_clone_of") {
            const ValueId a = resolveInputOrFieldStr(ops, block, "CLONE_OPTION", "CLONE_OPTION", nextId, procCtx, "_myself_");
            emitHostStmt(ops, HostOp::ControlCreateCloneOf, {a}, src);
            return;
        }
        if (op == "control_delete_this_clone") {
            pushVoid(ops, Op::ctrlStop(StopKind::DeleteClone), src);
            return;
        }
        if (op == "control_incr_counter") {
            emitHostStmt(ops, HostOp::ControlIncrCounter, {}, src);
            return;
        }
        if (op == "control_clear_counter") {
            emitHostStmt(ops, HostOp::ControlClearCounter, {}, src);
            return;
        }
        if (op == "event_broadcast") {
            const ValueId a = resolveOrDefaultBroadcast(ops, block, "BROADCAST_INPUT", nextId, procCtx);
            emitHostStmt(ops, HostOp::EventBroadcast, {a}, src);
            return;
        }
        if (op == "event_broadcastandwait") {
            const ValueId a = resolveOrDefaultBroadcast(ops, block, "BROADCAST_INPUT", nextId, procCtx);
            emitHostStmt(ops, HostOp::EventBroadcastAndWait, {a}, src);
            return;
        }

        // Motion
        if (op == "motion_movesteps") {
            emitHostStmt(ops, HostOp::MotionMoveSteps, {resolveOrDefaultF64(ops, block, "STEPS", nextId, procCtx, 10.0)}, src);
            return;
        }
        if (op == "motion_turnright") {
            emitHostStmt(ops, HostOp::MotionTurnRight, {resolveOrDefaultF64(ops, block, "DEGREES", nextId, procCtx, 15.0)}, src);
            return;
        }
        if (op == "motion_turnleft") {
            emitHostStmt(ops, HostOp::MotionTurnLeft, {resolveOrDefaultF64(ops, block, "DEGREES", nextId, procCtx, 15.0)}, src);
            return;
        }
        if (op == "motion_goto") {
            emitHostStmt(ops, HostOp::MotionGoto, {resolveInputOrFieldStr(ops, block, "TO", "TO", nextId, procCtx, "_mouse_")}, src);
            return;
        }
        if (op == "motion_gotoxy") {
            const ValueId x = resolveOrDefaultF64(ops, block, "X", nextId, procCtx, 0.0);
            const ValueId y = resolveOrDefaultF64(ops, block, "Y", nextId, procCtx, 0.0);
            emitHostStmt(ops, HostOp::MotionGotoXY, {x, y}, src);
            return;
        }
        if (op == "motion_glideto") {
            const ValueId s = resolveOrDefaultF64(ops, block, "SECS", nextId, procCtx, 1.0);
            const ValueId to = resolveInputOrFieldStr(ops, block, "TO", "TO", nextId, procCtx, "_mouse_");
            emitHostStmt(ops, HostOp::MotionGlideTo, {s, to}, src);
            return;
        }
        if (op == "motion_glidesecstoxy") {
            const ValueId s = resolveOrDefaultF64(ops, block, "SECS", nextId, procCtx, 1.0);
            const ValueId x = resolveOrDefaultF64(ops, block, "X", nextId, procCtx, 0.0);
            const ValueId y = resolveOrDefaultF64(ops, block, "Y", nextId, procCtx, 0.0);
            emitHostStmt(ops, HostOp::MotionGlideSecsToXY, {s, x, y}, src);
            return;
        }
        if (op == "motion_pointindirection") {
            emitHostStmt(ops, HostOp::MotionPointInDirection, {resolveOrDefaultF64(ops, block, "DIRECTION", nextId, procCtx, 90.0)}, src);
            return;
        }
        if (op == "motion_pointtowards") {
            emitHostStmt(ops, HostOp::MotionPointTowards, {resolveInputOrFieldStr(ops, block, "TOWARDS", "TOWARDS", nextId, procCtx, "_mouse_")}, src);
            return;
        }
        if (op == "motion_changexby") {
            emitHostStmt(ops, HostOp::MotionChangeXBy, {resolveOrDefaultF64(ops, block, "DX", nextId, procCtx, 10.0)}, src);
            return;
        }
        if (op == "motion_setx") {
            emitHostStmt(ops, HostOp::MotionSetX, {resolveOrDefaultF64(ops, block, "X", nextId, procCtx, 0.0)}, src);
            return;
        }
        if (op == "motion_changeyby") {
            emitHostStmt(ops, HostOp::MotionChangeYBy, {resolveOrDefaultF64(ops, block, "DY", nextId, procCtx, 10.0)}, src);
            return;
        }
        if (op == "motion_sety") {
            emitHostStmt(ops, HostOp::MotionSetY, {resolveOrDefaultF64(ops, block, "Y", nextId, procCtx, 0.0)}, src);
            return;
        }
        if (op == "motion_ifonedgebounce") {
            emitHostStmt(ops, HostOp::MotionIfOnEdgeBounce, {}, src);
            return;
        }
        if (op == "motion_setrotationstyle") {
            emitHostStmt(ops, HostOp::MotionSetRotationStyle, {resolveInputOrFieldStr(ops, block, "STYLE", "STYLE", nextId, procCtx, "left-right")}, src);
            return;
        }

        // Looks
        if (op == "looks_sayforsecs") {
            auto mOpt = resolveValue(ops, block, "MESSAGE", nextId, procCtx, 0);
            const ValueId m = mOpt ? *mOpt : emitConstStr(ops, nextId, "");
            const ValueId s = resolveOrDefaultF64(ops, block, "SECS", nextId, procCtx, 2.0);
            emitHostStmt(ops, HostOp::LooksSayForSecs, {m, s}, src);
            return;
        }
        if (op == "looks_say") {
            auto mOpt = resolveValue(ops, block, "MESSAGE", nextId, procCtx, 0);
            const ValueId m = mOpt ? *mOpt : emitConstStr(ops, nextId, "");
            emitHostStmt(ops, HostOp::LooksSay, {m}, src);
            return;
        }
        if (op == "looks_thinkforsecs") {
            auto mOpt = resolveValue(ops, block, "MESSAGE", nextId, procCtx, 0);
            const ValueId m = mOpt ? *mOpt : emitConstStr(ops, nextId, "");
            const ValueId s = resolveOrDefaultF64(ops, block, "SECS", nextId, procCtx, 2.0);
            emitHostStmt(ops, HostOp::LooksThinkForSecs, {m, s}, src);
            return;
        }
        if (op == "looks_think") {
            auto mOpt = resolveValue(ops, block, "MESSAGE", nextId, procCtx, 0);
            const ValueId m = mOpt ? *mOpt : emitConstStr(ops, nextId, "");
            emitHostStmt(ops, HostOp::LooksThink, {m}, src);
            return;
        }
        if (op == "looks_switchcostumeto") {
            emitHostStmt(ops, HostOp::LooksSwitchCostumeTo, {resolveInputOrFieldStr(ops, block, "COSTUME", "COSTUME", nextId, procCtx, "costume1")}, src);
            return;
        }
        if (op == "looks_nextcostume") {
            emitHostStmt(ops, HostOp::LooksNextCostume, {}, src);
            return;
        }
        if (op == "looks_switchbackdropto") {
            emitHostStmt(ops, HostOp::LooksSwitchBackdropTo, {resolveInputOrFieldStr(ops, block, "BACKDROP", "BACKDROP", nextId, procCtx, "backdrop1")}, src);
            return;
        }
        if (op == "looks_nextbackdrop") {
            emitHostStmt(ops, HostOp::LooksNextBackdrop, {}, src);
            return;
        }
        if (op == "looks_switchbackdroptoandwait") {
            emitHostStmt(ops, HostOp::LooksSwitchBackdropToAndWait, {resolveInputOrFieldStr(ops, block, "BACKDROP", "BACKDROP", nextId, procCtx, "backdrop1")}, src);
            return;
        }
        if (op == "looks_changesizeby") {
            emitHostStmt(ops, HostOp::LooksChangeSizeBy, {resolveOrDefaultF64(ops, block, "CHANGE", nextId, procCtx, 10.0)}, src);
            return;
        }
        if (op == "looks_setsizeto") {
            emitHostStmt(ops, HostOp::LooksSetSizeTo, {resolveOrDefaultF64(ops, block, "SIZE", nextId, procCtx, 100.0)}, src);
            return;
        }
        if (op == "looks_changeeffectby") {
            const ValueId e = resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", nextId, procCtx, "color");
            const ValueId c = resolveOrDefaultF64(ops, block, "CHANGE", nextId, procCtx, 25.0);
            emitHostStmt(ops, HostOp::LooksChangeEffectBy, {e, c}, src);
            return;
        }
        if (op == "looks_seteffectto") {
            const ValueId e = resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", nextId, procCtx, "color");
            const ValueId v = resolveOrDefaultF64(ops, block, "VALUE", nextId, procCtx, 0.0);
            emitHostStmt(ops, HostOp::LooksSetEffectTo, {e, v}, src);
            return;
        }
        if (op == "looks_cleargraphiceffects") {
            emitHostStmt(ops, HostOp::LooksClearGraphicEffects, {}, src);
            return;
        }
        if (op == "looks_show") {
            emitHostStmt(ops, HostOp::LooksShow, {}, src);
            return;
        }
        if (op == "looks_hide") {
            emitHostStmt(ops, HostOp::LooksHide, {}, src);
            return;
        }
        if (op == "looks_gotofrontback") {
            emitHostStmt(ops, HostOp::LooksGotoFrontBack, {resolveInputOrFieldStr(ops, block, "FRONT_BACK", "FRONT_BACK", nextId, procCtx, "front")}, src);
            return;
        }
        if (op == "looks_goforwardbackwardlayers") {
            const ValueId fb = resolveInputOrFieldStr(ops, block, "FORWARD_BACKWARD", "FORWARD_BACKWARD", nextId, procCtx, "forward");
            const ValueId n = resolveOrDefaultF64(ops, block, "NUM", nextId, procCtx, 1.0);
            emitHostStmt(ops, HostOp::LooksGoForwardBackwardLayers, {fb, n}, src);
            return;
        }

        // Sound
        if (op == "sound_play") {
            emitHostStmt(ops, HostOp::SoundPlay, {resolveInputOrFieldStr(ops, block, "SOUND_MENU", "SOUND_MENU", nextId, procCtx, "")}, src);
            return;
        }
        if (op == "sound_playuntildone") {
            emitHostStmt(ops, HostOp::SoundPlayUntilDone, {resolveInputOrFieldStr(ops, block, "SOUND_MENU", "SOUND_MENU", nextId, procCtx, "")}, src);
            return;
        }
        if (op == "sound_stopallsounds") {
            emitHostStmt(ops, HostOp::SoundStopAllSounds, {}, src);
            return;
        }
        if (op == "sound_changeeffectby") {
            const ValueId e = resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", nextId, procCtx, "pitch");
            const ValueId v = resolveOrDefaultF64(ops, block, "VALUE", nextId, procCtx, 10.0);
            emitHostStmt(ops, HostOp::SoundChangeEffectBy, {e, v}, src);
            return;
        }
        if (op == "sound_seteffectto") {
            const ValueId e = resolveInputOrFieldStr(ops, block, "EFFECT", "EFFECT", nextId, procCtx, "pitch");
            const ValueId v = resolveOrDefaultF64(ops, block, "VALUE", nextId, procCtx, 100.0);
            emitHostStmt(ops, HostOp::SoundSetEffectTo, {e, v}, src);
            return;
        }
        if (op == "sound_cleareffects") {
            emitHostStmt(ops, HostOp::SoundClearEffects, {}, src);
            return;
        }
        if (op == "sound_changevolumeby") {
            emitHostStmt(ops, HostOp::SoundChangeVolumeBy, {resolveOrDefaultF64(ops, block, "VOLUME", nextId, procCtx, -10.0)}, src);
            return;
        }
        if (op == "sound_setvolumeto") {
            emitHostStmt(ops, HostOp::SoundSetVolumeTo, {resolveOrDefaultF64(ops, block, "VOLUME", nextId, procCtx, 100.0)}, src);
            return;
        }

        // Sensing statements
        if (op == "sensing_askandwait") {
            auto qOpt = resolveValue(ops, block, "QUESTION", nextId, procCtx, 0);
            const ValueId q = qOpt ? *qOpt : emitConstStr(ops, nextId, "");
            emitHostStmt(ops, HostOp::SensingAskAndWait, {q}, src);
            return;
        }
        if (op == "sensing_resettimer") {
            emitHostStmt(ops, HostOp::SensingResetTimer, {}, src);
            return;
        }
        if (op == "sensing_setdragmode") {
            emitHostStmt(ops, HostOp::SensingSetDragMode, {resolveInputOrFieldStr(ops, block, "DRAG_MODE", "DRAG_MODE", nextId, procCtx, "draggable")}, src);
            return;
        }

        if (op == "procedures_call") {
            std::string proccode;
            if (block.mutation) proccode = block.mutation->proccode;
            auto pit = ctx_.procByCode.find(proccode);
            if (pit != ctx_.procByCode.end()) {
                const uint32_t pid = pit->second;
                std::vector<std::string> argIds;
                for (const ProcInfo& p : ctx_.procs) {
                    if (p.procId == pid) { argIds = p.argIds; break; }
                }
                std::vector<ValueId> args;
                args.reserve(argIds.size());
                for (const std::string& aid : argIds) {
                    if (auto v = resolveValue(ops, block, aid, nextId, procCtx, 0)) {
                        args.push_back(*v);
                    } else {
                        args.push_back(emitConstStr(ops, nextId, ""));
                    }
                }
                pushVoid(ops, Op::ctrlCall(pid, std::move(args)), src);
            } else {
                emitHostFallback(ops, block, nextId, procCtx);
            }
            return;
        }
        if (op == "procedures_definition" || op == "procedures_prototype") return;

        // Reporter used as a statement: evaluate and drop; drain substacks.
        if (lowerReporterForBlock(ops, block, nextId, procCtx, 0)) {
            if (!ops.empty() && !ops.back().source) ops.back().source = src;
            for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
                if (auto sub = substackId(block, key)) emitChain(ops, sub, nextId, procCtx);
            }
        } else {
            emitHostFallback(ops, block, nextId, procCtx);
        }
    }

private:
    Module& module_;
    const TargetCtx& ctx_;
    const Blocks& blocks_;
    const ExtensionRegistry& registry_;
};

// ---------------------------------------------------------------------------
// yield / recursion analysis
// ---------------------------------------------------------------------------

bool regionHasYield(const Region& region) {
    for (const OpNode& n : region.ops) {
        if (n.effects.intersects(EffectMask::MAY_YIELD)) return true;
        const Op& o = n.op;
        switch (o.kind) {
            case OpKind::Yield:
                return true;
            case OpKind::Host:
                if (hostOpMayYield(o.hostOp)) return true;
                break;
            case OpKind::CtrlIf:
                if (regionHasYield(*o.thenRegion)) return true;
                if (o.elseRegion && regionHasYield(**o.elseRegion)) return true;
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                if (regionHasYield(*o.body)) return true;
                break;
            case OpKind::CtrlWhile:
                if (regionHasYield(*o.condRegion) || regionHasYield(*o.bodyRegion)) return true;
                break;
            default:
                break;
        }
    }
    return false;
}

bool regionCallsProc(const Region& region, uint32_t pid) {
    for (const OpNode& n : region.ops) {
        const Op& o = n.op;
        switch (o.kind) {
            case OpKind::CtrlCall:
                if (o.procId == pid) return true;
                break;
            case OpKind::CtrlIf:
                if (regionCallsProc(*o.thenRegion, pid)) return true;
                if (o.elseRegion && regionCallsProc(**o.elseRegion, pid)) return true;
                break;
            case OpKind::CtrlRepeat:
            case OpKind::CtrlForever:
            case OpKind::CtrlForEach:
                if (regionCallsProc(*o.body, pid)) return true;
                break;
            case OpKind::CtrlWhile:
                if (regionCallsProc(*o.condRegion, pid) || regionCallsProc(*o.bodyRegion, pid)) return true;
                break;
            default:
                break;
        }
    }
    return false;
}

} // namespace

std::optional<Module> lowerProject(const Sb3Project& project, std::string* /*err*/) {
    const ExtensionRegistry empty;
    return lowerProjectWithExtensions(project, empty, nullptr);
}

std::optional<Module> lowerProjectWithExtensions(const Sb3Project& project,
                                                 const ExtensionRegistry& registry,
                                                 std::string* /*err*/) {
    Module module = Module::empty(project.name);

    // ---- broadcasts (global) ----
    std::vector<std::pair<std::string, std::string>> broadcastPairs;
    for (const Sb3Target& t : project.targets) {
        for (const auto& kv : t.broadcasts) {
            bool exists = false;
            for (const auto& p : broadcastPairs) {
                if (p.first == kv.first) { exists = true; break; }
            }
            if (!exists) broadcastPairs.emplace_back(kv.first, kv.second);
        }
    }

    // ---- stage globals for cloning ----
    const Sb3Target* stageTarget = nullptr;
    for (const Sb3Target& t : project.targets) {
        if (t.is_stage) { stageTarget = &t; break; }
    }
    const std::vector<Sb3Variable> stageVars =
        stageTarget ? stageTarget->variables : std::vector<Sb3Variable>{};
    const std::vector<Sb3List> stageLists =
        stageTarget ? stageTarget->lists : std::vector<Sb3List>{};

    std::vector<std::pair<std::string, std::string>> extraBroadcasts;
    std::vector<Target> targetsOut;

    for (size_t ti = 0; ti < project.targets.size(); ++ti) {
        const Sb3Target& starget = project.targets[ti];
        const TargetKind kind = starget.is_stage ? TargetKind::Stage : TargetKind::Sprite;

        // ---- variables: own + cloned stage globals ----
        std::vector<VarDecl> varDecls;
        std::unordered_map<std::string, uint32_t> varMap;
        std::unordered_map<std::string, uint32_t> varNameMap;
        auto addVar = [&](const Sb3Variable& v, VariableScope scope) {
            const uint32_t id = static_cast<uint32_t>(varDecls.size());
            varMap[v.id] = id;
            if (varNameMap.find(v.name) == varNameMap.end()) varNameMap[v.name] = id;
            VarDecl d;
            d.id = id;
            d.scratchId = v.id;
            d.name = v.name;
            d.scope = scope;
            d.initialNumber = jsonToF64(v.value);
            d.facts.typeMask = TypeMask::fromF64(jsonToF64(v.value));
            d.facts.isCloud = v.is_cloud;
            varDecls.push_back(std::move(d));
        };
        for (const Sb3Variable& v : starget.variables) {
            addVar(v, starget.is_stage ? VariableScope::Global : VariableScope::Sprite);
        }
        if (!starget.is_stage) {
            for (const Sb3Variable& sv : stageVars) {
                if (varMap.find(sv.id) != varMap.end()) continue;
                addVar(sv, VariableScope::Global);
            }
        }

        std::vector<ListDecl> listDecls;
        std::unordered_map<std::string, uint32_t> listMap;
        std::unordered_map<std::string, uint32_t> listNameMap;
        auto addList = [&](const Sb3List& l, VariableScope scope) {
            const uint32_t id = static_cast<uint32_t>(listDecls.size());
            listMap[l.id] = id;
            if (listNameMap.find(l.name) == listNameMap.end()) listNameMap[l.name] = id;
            ListDecl d;
            d.id = id;
            d.scratchId = l.id;
            d.name = l.name;
            d.scope = scope;
            d.initialNumbers.reserve(l.values.size());
            for (const JsonValue& val : l.values) d.initialNumbers.push_back(jsonToF64(val));
            d.facts.elemMask = TypeMask::ANY;
            listDecls.push_back(std::move(d));
        };
        for (const Sb3List& l : starget.lists) {
            addList(l, starget.is_stage ? VariableScope::Global : VariableScope::Sprite);
        }
        if (!starget.is_stage) {
            for (const Sb3List& sl : stageLists) {
                if (listMap.find(sl.id) != listMap.end()) continue;
                addList(sl, VariableScope::Global);
            }
        }

        // ---- procedures: collect definitions ----
        std::vector<ProcInfo> procs;
        std::unordered_map<std::string, uint32_t> procByCode;
        for (const auto& kv : starget.blocks) {
            const std::string& bid = kv.first;
            const Sb3Block& b = kv.second;
            if (b.opcode != "procedures_definition") continue;
            auto protoId = substackId(b, "custom_block");
            if (!protoId) {
                if (const JsonArray* arr = inputArrayC(b, "custom_block")) {
                    if (arr->size() >= 2 && (*arr)[1].isString()) protoId = (*arr)[1].asString();
                }
            }
            if (!protoId) continue;
            auto pit = starget.blocks.find(*protoId);
            if (pit == starget.blocks.end()) continue;
            const Sb3Block& proto = pit->second;
            std::string proccode;
            if (proto.mutation) {
                proccode = proto.mutation->proccode;
            } else {
                proccode = "proc_" + bid;
            }
            const bool warp = proto.mutation ? proto.mutation->warp : false;
            std::vector<std::string> argIds;
            std::vector<std::string> argNames;
            if (proto.mutation) {
                argIds = proto.mutation->argument_ids;
                argNames = proto.mutation->argument_names;
            }
            const uint32_t procId = static_cast<uint32_t>(procs.size());
            if (procByCode.find(proccode) != procByCode.end()) continue;
            const uint32_t proccodeSid = module.internString(proccode);
            procByCode[proccode] = procId;
            ProcInfo info;
            info.procId = procId;
            info.proccode = proccode;
            info.proccodeSid = proccodeSid;
            info.warp = warp;
            info.argIds = std::move(argIds);
            info.argNames = std::move(argNames);
            info.defBlockId = bid;
            info.bodyStart = b.next;
            procs.push_back(std::move(info));
        }

        TargetCtx ctx;
        ctx.name = starget.name;
        ctx.varMap = varMap;
        ctx.listMap = listMap;
        ctx.varNameMap = varNameMap;
        ctx.listNameMap = listNameMap;
        ctx.procs = procs;
        ctx.procByCode = procByCode;

        Lowerer lowerer(module, ctx, starget.blocks, registry);

        // ---- lower procedures ----
        std::vector<Procedure> proceduresOut;
        for (size_t pi = 0; pi < ctx.procs.size(); ++pi) {
            const ProcInfo& p = ctx.procs[pi];
            ValueId nextId = 0;
            std::vector<BlockParam> params;
            ProcEmitCtx procCtx;
            for (size_t i = 0; i < p.argIds.size(); ++i) {
                const ValueId vid = nextId++;
                BlockParam bp;
                bp.id = vid;
                bp.ty = ValType::Any;
                bp.mask = TypeMask::ANY;
                params.push_back(bp);
                procCtx.params.push_back(vid);
                procCtx.byArgId[p.argIds[i]] = vid;
                if (i < p.argNames.size()) procCtx.byArgName[p.argNames[i]] = vid;
            }
            std::vector<OpNode> bodyOps;
            lowerer.emitChain(bodyOps, p.bodyStart, nextId, &procCtx);
            Region body;
            body.ops = std::move(bodyOps);
            Procedure proc;
            proc.id = p.procId;
            proc.proccode = p.proccodeSid;
            proc.warp = p.warp;
            proc.mayYield = regionHasYield(body);
            proc.isRecursive = regionCallsProc(body, p.procId);
            proc.params = params;
            proc.returnType = std::nullopt;
            proc.effects = regionEffects(body);
            proc.body = std::move(body);
            proceduresOut.push_back(std::move(proc));
        }

        // ---- lower scripts ----
        std::vector<Script> scriptsOut;
        std::unordered_set<std::string> defIds;
        for (const ProcInfo& p : ctx.procs) defIds.insert(p.defBlockId);
        std::unordered_set<std::string> protoIds;
        for (const auto& kv : starget.blocks) {
            const Sb3Block& b = kv.second;
            if (b.opcode == "procedures_definition") {
                if (const JsonArray* arr = inputArrayC(b, "custom_block")) {
                    if (arr->size() >= 2 && (*arr)[1].isString()) protoIds.insert((*arr)[1].asString());
                }
            }
        }

        std::vector<std::string> topIds;
        for (const auto& kv : starget.blocks) {
            const Sb3Block& b = kv.second;
            if (b.top_level || !b.parent.has_value()) topIds.push_back(kv.first);
        }
        std::sort(topIds.begin(), topIds.end());

        for (const std::string& tid : topIds) {
            auto bit = starget.blocks.find(tid);
            if (bit == starget.blocks.end()) continue;
            const Sb3Block& blk = bit->second;
            if (blk.opcode == "procedures_definition" || blk.opcode == "procedures_prototype") continue;
            if (defIds.find(tid) != defIds.end() || protoIds.find(tid) != protoIds.end()) continue;

            const bool isHat = isHatOpcode(blk.opcode);
            const bool isReporter =
                isMenuOpcode(blk.opcode) || isKnownReporterOpcode(blk.opcode) ||
                registry.get(blk.opcode) != nullptr;
            const bool isStmtStart = !isHat && !isReporter;
            const bool isCall = blk.opcode == "procedures_call";
            if (!isHat && !isStmtStart && !isCall) continue;

            HatKind hat = isHat ? hatKind(blk, extraBroadcasts) : HatKind::unknown(blk.opcode);
            for (const auto& bp : extraBroadcasts) {
                bool exists = false;
                for (const auto& q : broadcastPairs) {
                    if (q.first == bp.first) { exists = true; break; }
                }
                if (!exists) broadcastPairs.push_back(bp);
            }
            extraBroadcasts.clear();

            ValueId nextId = 0;
            std::vector<OpNode> bodyOps;
            if (isHat) {
                lowerer.emitChain(bodyOps, blk.next, nextId, nullptr);
            } else {
                lowerer.emitChain(bodyOps, std::optional<std::string>(tid), nextId, nullptr);
            }
            Region body;
            body.ops = std::move(bodyOps);
            Script script;
            script.id = static_cast<uint32_t>(scriptsOut.size());
            script.hat = hat;
            script.restartExisting = true;
            script.edgeActivated = hat.kind == HatKind::Kind::WhenGreaterThan;
            script.singleSpawn = false;
            script.warp = false;
            script.mayYield = regionHasYield(body);
            script.body = std::move(body);
            script.source = SourceRef{starget.name, blk.id, blk.opcode};
            scriptsOut.push_back(std::move(script));
        }

        Target target;
        target.id = static_cast<uint32_t>(ti);
        target.kind = kind;
        target.name = starget.name;
        target.variables = std::move(varDecls);
        target.lists = std::move(listDecls);
        target.procedures = std::move(proceduresOut);
        target.scripts = std::move(scriptsOut);
        targetsOut.push_back(std::move(target));
    }

    // ---- broadcasts decls ----
    std::vector<BroadcastDecl> broadcastsOut;
    for (size_t i = 0; i < broadcastPairs.size(); ++i) {
        BroadcastDecl d;
        d.id = static_cast<uint32_t>(i);
        d.name = module.internString(broadcastPairs[i].second);
        broadcastsOut.push_back(d);
    }
    module.broadcasts = std::move(broadcastsOut);
    module.targets = std::move(targetsOut);
    ScratchMetadata meta;
    meta.monitors = project.monitors;
    meta.extensions = project.extensions;
    meta.meta = project.meta;
    module.scratchMeta = std::move(meta);

    return module;
}

} // namespace xyo::mir
