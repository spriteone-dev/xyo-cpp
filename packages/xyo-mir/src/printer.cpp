// xyo-mir: 人間可読 MIR プリンタ（Rust `src/printer/mod.rs` の移植）。
#include "xyo_mir/printer.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xyo::mir {
namespace {

// Rust `{:?}`（Debug）相当の文字列リテラル化: ダブルクォートで囲み、
// 制御文字はエスケープする。マルチバイト UTF-8 はそのまま通す。
std::string debugString(std::string_view s) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.push_back('"');
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    out += "\\u{";
                    if (c >= 0x10) out.push_back(kHex[(c >> 4) & 0xf]);
                    out.push_back(kHex[c & 0xf]);
                    out.push_back('}');
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

// Rust `{:?}` 相当の f64 表記: 整数値には ".0" を付け、指数表記は
// Rust と同様に符号なし・ゼロ詰めなしへ正規化する。
std::string fmtF64(double f) {
    if (std::isnan(f)) return "nan";
    if (std::isinf(f)) return std::signbit(f) ? "-inf" : "inf";

    char buf[64];
    std::to_chars_result r = std::to_chars(buf, buf + sizeof(buf), f);
    if (r.ec != std::errc()) return "0.0";
    std::string s(buf, r.ptr);

    std::size_t epos = s.find_first_of("eE");
    if (epos != std::string::npos) {
        std::string mantissa = s.substr(0, epos);
        std::string expPart = s.substr(epos + 1);
        bool neg = false;
        std::size_t i = 0;
        if (i < expPart.size() && (expPart[i] == '+' || expPart[i] == '-')) {
            neg = expPart[i] == '-';
            ++i;
        }
        while (i + 1 < expPart.size() && expPart[i] == '0') ++i;
        std::string digits = expPart.substr(i);
        if (digits.empty()) digits = "0";
        s = mantissa + "e" + (neg ? "-" : "") + digits;
    } else if (s.find('.') == std::string::npos) {
        s += ".0";
    }
    return s;
}

// `@` の後に置ける名前なら裸で、そうでなければクォートする
// （Rust `sanitize_bare` 相当）。
std::string sanitizeBare(std::string_view name) {
    if (name.empty()) return debugString(name);
    const unsigned char first = static_cast<unsigned char>(name[0]);
    if (first >= '0' && first <= '9') return debugString(name);
    for (char ch : name) {
        const unsigned char c = static_cast<unsigned char>(ch);
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c >= 0x80;
        if (!alnum && c != '_' && c != '-') return debugString(name);
    }
    return std::string(name);
}

std::string valueName(ValueId id) { return "%" + std::to_string(id); }

std::string joinValues(const std::vector<ValueId>& ids) {
    std::string out;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) out += ", ";
        out += valueName(ids[i]);
    }
    return out;
}

std::string printParams(const std::vector<BlockParam>& params) {
    std::string out;
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (i != 0) out += ", ";
        out += "%" + std::to_string(params[i].id) + ": " + valTypeName(params[i].ty);
    }
    return out;
}

std::string resultsPrefix(const std::vector<OpResult>& results) {
    if (results.empty()) return std::string{};
    std::string out;
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (i != 0) out += ", ";
        out += "%" + std::to_string(results[i].id) + ": " + valTypeName(results[i].ty);
    }
    out += " = ";
    return out;
}

std::string printHat(const HatKind& hat) {
    switch (hat.kind) {
        case HatKind::Kind::GreenFlag: return "green_flag";
        case HatKind::Kind::KeyPressed: return "key_pressed(" + debugString(hat.value) + ")";
        case HatKind::Kind::SpriteClicked: return "sprite_clicked";
        case HatKind::Kind::StageClicked: return "stage_clicked";
        case HatKind::Kind::BackdropSwitch:
            return "backdrop_switch(" + debugString(hat.value) + ")";
        case HatKind::Kind::Broadcast: return "broadcast(" + debugString(hat.value) + ")";
        case HatKind::Kind::WhenGreaterThan:
            return "when_greater_than(" + debugString(hat.value) + ")";
        case HatKind::Kind::CloneStart: return "clone_start";
        case HatKind::Kind::Unknown: return "unknown(" + debugString(hat.value) + ")";
    }
    return "unknown";
}

const char* binopSym(ListBinOp op) {
    switch (op) {
        case ListBinOp::Add: return "+";
        case ListBinOp::Sub: return "-";
        case ListBinOp::Mul: return "*";
        case ListBinOp::Div: return "/";
    }
    return "+";
}

std::string printYield(const YieldKind& kind) {
    switch (kind.kind) {
        case YieldKind::Kind::Loop: return "loop";
        case YieldKind::Kind::WarpCheck: return "warp_check";
        case YieldKind::Kind::Tick: return "tick";
        case YieldKind::Kind::RecursiveCall: return "recursive_call";
        case YieldKind::Kind::WaitPoll:
            return "wait_poll(" + std::string(pollOpName(kind.poll)) + ")";
    }
    return "loop";
}

struct NameCtx {
    std::unordered_map<uint32_t, std::string> vars;
    std::unordered_map<uint32_t, std::string> lists;
    std::unordered_map<uint32_t, std::string> procs;

    static NameCtx forTarget(const Module& module, const Target& target) {
        NameCtx ctx;
        for (const VarDecl& v : target.variables) {
            ctx.vars[v.id] = sanitizeBare(v.name);
        }
        for (const ListDecl& l : target.lists) {
            ctx.lists[l.id] = sanitizeBare(l.name);
        }
        for (const Procedure& pr : target.procedures) {
            ctx.procs[pr.id] = module.stringAt(pr.proccode);
        }
        return ctx;
    }

    std::string var(uint32_t id) const {
        auto it = vars.find(id);
        if (it != vars.end()) return "@" + it->second;
        return "@var" + std::to_string(id);
    }

    std::string list(uint32_t id) const {
        auto it = lists.find(id);
        if (it != lists.end()) return "@" + it->second;
        return "@list" + std::to_string(id);
    }

    std::string proc(uint32_t id) const {
        auto it = procs.find(id);
        if (it != procs.end()) return "@" + sanitizeBare(it->second);
        return "@proc" + std::to_string(id);
    }
};

std::string printSimpleOp(const Op& op, const Module& module, const NameCtx& ctx) {
    switch (op.kind) {
        case OpKind::ConstF64: return "const.f64 " + fmtF64(op.f64Value);
        case OpKind::ConstI64: return "const.i64 " + std::to_string(op.i64Value);
        case OpKind::ConstBool: return std::string("const.bool ") + (op.boolValue ? "true" : "false");
        case OpKind::ConstStr: return "const.str " + debugString(module.stringAt(op.strValue));

        case OpKind::CastToNum: return "cast.num " + valueName(op.a);
        case OpKind::CastToNumOrNan: return "cast.num_or_nan " + valueName(op.a);
        case OpKind::CastToBool: return "cast.bool " + valueName(op.a);
        case OpKind::CastToStr: return "cast.str " + valueName(op.a);
        case OpKind::CastBox: return "cast.box " + valueName(op.a);

        case OpKind::ScAdd: return "sc.add " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScSub: return "sc.sub " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScMul: return "sc.mul " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScDiv: return "sc.div " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScMod: return "sc.mod " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScEq: return "sc.eq " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScLt: return "sc.lt " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScGt: return "sc.gt " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScJoin: return "sc.join " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScLetterOf: return "sc.letter_of " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScStrLen: return "sc.str_len " + valueName(op.a);
        case OpKind::ScStrContains: return "sc.str_contains " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::ScRandom: return "sc.random " + valueName(op.a) + ", " + valueName(op.b);

        case OpKind::F64Add: return "f64.add " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Sub: return "f64.sub " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Mul: return "f64.mul " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Div: return "f64.div " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Mod: return "f64.mod " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Neg: return "f64.neg " + valueName(op.a);
        case OpKind::F64Abs: return "f64.abs " + valueName(op.a);
        case OpKind::F64Floor: return "f64.floor " + valueName(op.a);
        case OpKind::F64Ceil: return "f64.ceil " + valueName(op.a);
        case OpKind::F64Round: return "f64.round " + valueName(op.a);
        case OpKind::F64Sqrt: return "f64.sqrt " + valueName(op.a);
        case OpKind::F64Sin: return "f64.sin " + valueName(op.a);
        case OpKind::F64Cos: return "f64.cos " + valueName(op.a);
        case OpKind::F64Tan: return "f64.tan " + valueName(op.a);
        case OpKind::F64Asin: return "f64.asin " + valueName(op.a);
        case OpKind::F64Acos: return "f64.acos " + valueName(op.a);
        case OpKind::F64Atan: return "f64.atan " + valueName(op.a);
        case OpKind::F64Ln: return "f64.ln " + valueName(op.a);
        case OpKind::F64Log10: return "f64.log10 " + valueName(op.a);
        case OpKind::F64Exp: return "f64.exp " + valueName(op.a);
        case OpKind::F64Pow10: return "f64.pow10 " + valueName(op.a);
        case OpKind::F64Eq: return "f64.eq " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Lt: return "f64.lt " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::F64Gt: return "f64.gt " + valueName(op.a) + ", " + valueName(op.b);

        case OpKind::I64Add: return "i64.add " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::I64Sub: return "i64.sub " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::I64Mul: return "i64.mul " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::I64Eq: return "i64.eq " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::I64Lt: return "i64.lt " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::I64Gt: return "i64.gt " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::I64ToF64: return "i64.to_f64 " + valueName(op.a);
        case OpKind::F64ToI64: return "f64.to_i64 " + valueName(op.a);

        case OpKind::BoolNot: return "bool.not " + valueName(op.a);
        case OpKind::BoolAnd: return "bool.and " + valueName(op.a) + ", " + valueName(op.b);
        case OpKind::BoolOr: return "bool.or " + valueName(op.a) + ", " + valueName(op.b);

        case OpKind::VarGet: return "var.get " + ctx.var(op.var);
        case OpKind::VarSet: return "var.set " + ctx.var(op.var) + ", " + valueName(op.value);
        case OpKind::VarGetF64: return "var.get.f64 " + ctx.var(op.var);
        case OpKind::VarSetF64: return "var.set.f64 " + ctx.var(op.var) + ", " + valueName(op.value);

        case OpKind::ListGet: return "list.get " + ctx.list(op.list) + "[" + valueName(op.index) + "]";
        case OpKind::ListGetF64:
            return "list.get.f64 " + ctx.list(op.list) + "[" + valueName(op.index) + "]";
        case OpKind::ListReplace:
            return "list.set " + ctx.list(op.list) + "[" + valueName(op.index) + "], " +
                   valueName(op.value);
        case OpKind::ListReplaceF64:
            return "list.set.f64 " + ctx.list(op.list) + "[" + valueName(op.index) + "], " +
                   valueName(op.value);
        case OpKind::ListPush: return "list.push " + ctx.list(op.list) + ", " + valueName(op.value);
        case OpKind::ListInsert:
            return "list.insert " + ctx.list(op.list) + "[" + valueName(op.index) + "], " +
                   valueName(op.value);
        case OpKind::ListDelete: return "list.delete " + ctx.list(op.list) + "[" + valueName(op.index) + "]";
        case OpKind::ListDeleteAll: return "list.clear " + ctx.list(op.list);
        case OpKind::ListLen: return "list.len " + ctx.list(op.list);
        case OpKind::ListIndexOf: return "list.index_of " + ctx.list(op.list) + ", " + valueName(op.item);
        case OpKind::ListContains: return "list.contains " + ctx.list(op.list) + ", " + valueName(op.item);
        case OpKind::ListContents: return "list.contents " + ctx.list(op.list);

        case OpKind::ListZip:
            return "list.zip " + ctx.list(op.dst) + " = " + ctx.list(op.lhs) + " " +
                   binopSym(op.listBinOp) + " " + ctx.list(op.rhs) + " (len=" +
                   valueName(op.len) + ")";
        case OpKind::ListMapScalar:
            return "list.map.scalar " + ctx.list(op.dst) + " = " + ctx.list(op.src) + " " +
                   binopSym(op.listBinOp) + " " + valueName(op.scalar) + " (len=" +
                   valueName(op.len) + ")";

        case OpKind::CtrlYieldValues:
            if (op.values.empty()) return "ctrl.yield";
            return "ctrl.yield " + joinValues(op.values);
        case OpKind::CtrlContinue:
            if (op.values.empty()) return "ctrl.continue";
            return "ctrl.continue " + joinValues(op.values);
        case OpKind::CtrlCall:
            return "ctrl.call " + ctx.proc(op.procId) + "(" + joinValues(op.args) + ")";
        case OpKind::CtrlReturn:
            if (op.returnValue.has_value()) return "ctrl.return " + valueName(*op.returnValue);
            return "ctrl.return";
        case OpKind::CtrlStop:
            return "ctrl.stop " + std::string(stopKindName(op.stopKind));

        case OpKind::Yield:
            return "yield " + printYield(op.yieldKind);

        case OpKind::Host:
            return std::string(hostOpName(op.hostOp)) + "(" + joinValues(op.args) + ")";

        case OpKind::ExtCall: {
            std::string base = "ext.call " + debugString(module.stringAt(op.opcode)) + "(" +
                               joinValues(op.args) + ")";
            if (op.fields.empty()) return base;
            std::string fields;
            for (std::size_t i = 0; i < op.fields.size(); ++i) {
                if (i != 0) fields += ", ";
                fields += module.stringAt(op.fields[i].first) + "=" +
                          debugString(module.stringAt(op.fields[i].second));
            }
            return base + " [" + fields + "]";
        }

        case OpKind::HostCall:
            return "host.call " + debugString(module.stringAt(op.nameId)) + "(" +
                   joinValues(op.args) + ")";

        // Structured control ops are handled by printNode; compact fallback.
        case OpKind::CtrlIf:
            return "ctrl.if " + valueName(op.cond) + " { ... }";
        case OpKind::CtrlRepeat:
            return "ctrl.repeat " + valueName(op.count) + " init(" + joinValues(op.initArgs) +
                   ") { ... }";
        case OpKind::CtrlForEach:
            return "ctrl.foreach " + ctx.var(op.var) + " x " + valueName(op.count) + " init(" +
                   joinValues(op.initArgs) + ") { ... }";
        case OpKind::CtrlWhile:
            return "ctrl.while init(" + joinValues(op.initArgs) + ") { ... }";
        case OpKind::CtrlForever:
            return "ctrl.forever init(" + joinValues(op.initArgs) + ") { ... }";
    }
    return std::string{};
}

struct Printer {
    const Module& module;
    std::string out;
    std::size_t indent = 0;

    void line(const std::string& s) {
        for (std::size_t i = 0; i < indent; ++i) out += "  ";
        out += s;
        out.push_back('\n');
    }

    void printModule() {
        line("module " + debugString(module.name) + " v" +
             std::to_string(module.schemaVersion) + " {");
        indent += 1;

        if (!module.features.empty()) {
            std::string joined;
            for (std::size_t i = 0; i < module.features.size(); ++i) {
                if (i != 0) joined += ", ";
                joined += module.features[i];
            }
            line("features: " + joined);
        }
        if (!module.strings.empty()) {
            line("strings {");
            indent += 1;
            for (std::size_t i = 0; i < module.strings.size(); ++i) {
                line("$" + std::to_string(i) + " = " + debugString(module.strings[i]));
            }
            indent -= 1;
            line("}");
        }
        if (!module.broadcasts.empty()) {
            line("broadcasts {");
            indent += 1;
            for (const BroadcastDecl& b : module.broadcasts) {
                line("$" + std::to_string(b.id) + " = " +
                     debugString(module.stringAt(b.name)));
            }
            indent -= 1;
            line("}");
        }
        for (const Target& target : module.targets) {
            printTarget(target);
        }

        indent -= 1;
        line("}");
    }

    void printTarget(const Target& target) {
        line("target " + std::to_string(target.id) + " " + targetKindName(target.kind) +
             " " + debugString(target.name) + " {");
        indent += 1;
        NameCtx ctx = NameCtx::forTarget(module, target);

        for (const VarDecl& v : target.variables) {
            line("var " + ctx.var(v.id) + ": any init=" + fmtF64(v.initialNumber) + " (" +
                 variableScopeName(v.scope) + ")");
        }
        for (const ListDecl& l : target.lists) {
            std::string elems;
            for (std::size_t i = 0; i < l.initialNumbers.size(); ++i) {
                if (i != 0) elems += ", ";
                elems += fmtF64(l.initialNumbers[i]);
            }
            line("list " + ctx.list(l.id) + " = [" + elems + "]");
        }
        for (const Procedure& proc : target.procedures) {
            printProcedure(proc, ctx);
        }
        for (const Script& script : target.scripts) {
            printScript(script, ctx);
        }

        indent -= 1;
        line("}");
    }

    void printProcedure(const Procedure& proc, const NameCtx& ctx) {
        std::string warp = proc.warp ? " warp" : "";
        std::string params = printParams(proc.params);
        line("proc " + ctx.proc(proc.id) + "(" + debugString(module.stringAt(proc.proccode)) +
             (params.empty() ? std::string{} : "; " + params) + ")" + warp + " {");
        indent += 1;
        printRegionBody(proc.body, ctx);
        indent -= 1;
        line("}");
    }

    void printScript(const Script& script, const NameCtx& ctx) {
        std::vector<std::string> flags;
        if (script.warp) flags.push_back("warp");
        if (script.mayYield) flags.push_back("may_yield");
        if (script.restartExisting) flags.push_back("restart");
        if (script.singleSpawn) flags.push_back("single_spawn");
        if (script.edgeActivated) flags.push_back("edge");
        std::string flagStr;
        if (!flags.empty()) {
            flagStr = " ";
            for (std::size_t i = 0; i < flags.size(); ++i) {
                if (i != 0) flagStr += " ";
                flagStr += flags[i];
            }
        }
        line("script " + std::to_string(script.id) + " on " + printHat(script.hat) + flagStr +
             " {");
        indent += 1;
        printRegionBody(script.body, ctx);
        indent -= 1;
        line("}");
    }

    void printRegionBody(const Region& region, const NameCtx& ctx) {
        if (!region.params.empty()) {
            line("^entry(" + printParams(region.params) + "):");
        }
        for (const OpNode& node : region.ops) {
            printNode(node, ctx);
        }
    }

    void printRegionBlock(const Region& region, const NameCtx& ctx) {
        if (!region.params.empty()) {
            line("^entry(" + printParams(region.params) + "):");
        }
        indent += 1;
        for (const OpNode& node : region.ops) {
            printNode(node, ctx);
        }
        indent -= 1;
    }

    void printNode(const OpNode& node, const NameCtx& ctx) {
        const Op& op = node.op;
        switch (op.kind) {
            case OpKind::CtrlIf: {
                line(resultsPrefix(node.results) + "ctrl.if " + valueName(op.cond) + " {");
                printRegionBlock(op.thenRegion.value(), ctx);
                if (op.elseRegion.has_value()) {
                    line("} else {");
                    printRegionBlock(op.elseRegion->value(), ctx);
                    line("}");
                } else {
                    line("}");
                }
                return;
            }
            case OpKind::CtrlRepeat:
                line(resultsPrefix(node.results) + "ctrl.repeat " + valueName(op.count) +
                     " init(" + joinValues(op.initArgs) + ") {");
                printRegionBlock(op.body.value(), ctx);
                line("}");
                return;
            case OpKind::CtrlForEach:
                line(resultsPrefix(node.results) + "ctrl.foreach " + ctx.var(op.var) + " x " +
                     valueName(op.count) + " init(" + joinValues(op.initArgs) + ") {");
                printRegionBlock(op.body.value(), ctx);
                line("}");
                return;
            case OpKind::CtrlWhile:
                line(resultsPrefix(node.results) + "ctrl.while init(" +
                     joinValues(op.initArgs) + ") cond {");
                printRegionBlock(op.condRegion.value(), ctx);
                line("} do {");
                printRegionBlock(op.bodyRegion.value(), ctx);
                line("}");
                return;
            case OpKind::CtrlForever:
                line("ctrl.forever init(" + joinValues(op.initArgs) + ") {");
                printRegionBlock(op.body.value(), ctx);
                line("}");
                return;
            default:
                line(resultsPrefix(node.results) + printSimpleOp(op, module, ctx));
                return;
        }
    }
};

} // namespace

std::string printModule(const Module& module) {
    Printer p{module, std::string{}, 0};
    p.printModule();
    return p.out;
}

} // namespace xyo::mir
