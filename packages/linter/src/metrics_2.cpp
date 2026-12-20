#include "registry.hpp"

#include "xyo_lint/ast.hpp"
#include "xyo_lint/metric.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {
namespace {

// ---------------------------------------------------------------------------
// Small shared helpers
// ---------------------------------------------------------------------------

bool startsWith(const std::string& s, const char* prefix) {
    const size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool isMenuOpcode(const std::string& op) {
    return op.find("_menu") != std::string::npos ||
           op == "procedures_prototype" ||
           op == "sensing_keyoptions" ||
           op == "math_number" ||
           op == "text" ||
           op == "colour_picker" ||
           op == "note";
}

bool isTopLevelScriptRoot(const Block& b) {
    return b.topLevel && !b.shadow && !isMenuOpcode(b.opcode);
}

bool isEventHatOpcode(const std::string& op) {
    return isEventHat(op) ||
           op == "event_whenflagclicked" ||
           op == "event_whenkeypressed" ||
           op == "event_whenthisspriteclicked" ||
           op == "event_whenstageclicked" ||
           op == "event_whenbackdropswitchesto" ||
           op == "event_whengreaterthan" ||
           op == "event_whenbroadcastreceived" ||
           op == "videoSensing_whenMotionGreaterThan";
}

bool isEventHatBlock(const Block& b) {
    return !b.shadow && !isMenuOpcode(b.opcode) &&
           (isEventHatOpcode(b.opcode) || b.opcode == "control_start_as_clone");
}

std::string fieldValue(const Block& b, const std::string& name, const std::string& def = std::string()) {
    auto it = b.fields.find(name);
    if (it == b.fields.end()) return def;
    return it->second.value;
}

std::string fieldId(const Block& b, const std::string& name) {
    auto it = b.fields.find(name);
    if (it == b.fields.end()) return std::string();
    return it->second.id;
}

const Block* inputBlock(const Target& t, const Block& b, const std::string& name) {
    auto it = b.inputs.find(name);
    if (it == b.inputs.end() || it->second.blockId.empty()) return nullptr;
    return t.getBlock(it->second.blockId);
}

const Input* inputPtr(const Block& b, const std::string& name) {
    auto it = b.inputs.find(name);
    return it == b.inputs.end() ? nullptr : &it->second;
}

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimWs(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return s.substr(a, b - a);
}

bool parseDoubleFull(const std::string& raw, double& out) {
    const std::string s = trimWs(raw);
    if (s.empty()) return false;
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    if (!end) return false;
    while (*end && std::isspace(static_cast<unsigned char>(*end))) end++;
    if (end == s.c_str() || *end != '\0') return false;
    // Java's Double.parseDouble accepts these too.
    out = v;
    return true;
}

bool isNumberLike(const std::string& raw) {
    double d = 0.0;
    if (parseDoubleFull(raw, d)) return true;
    const std::string s = trimWs(raw);
    if (s.empty()) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || c == 'e' || c == 'E' ||
              c == '.' || c == '+' || c == '-')) {
            return false;
        }
    }
    return true;
}

std::string formatNumber(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    return std::string(buf);
}

std::string numberDisplay(const std::string& raw) {
    double v = 0.0;
    if (!parseDoubleFull(raw, v)) return raw;
    if (std::isfinite(v) && std::floor(v) == v && std::abs(v) < 2147483647.0) {
        return std::to_string(static_cast<long long>(v));
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%g", v);
    return std::string(buf);
}

size_t utf16Length(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3F);
            i += 4;
        } else {
            cp = c;
            i += 1;
        }
        n += (cp > 0xFFFF) ? 2 : 1;
    }
    return n;
}

std::string escapeBrackets(std::string s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '(' || c == ')' || c == '[' || c == ']' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == ':' && i + 1 < s.size() && s[i + 1] == ':') {
            out += ":\\.";
            // Java replaces "::" with ":\\:" (see ScratchBlocksVisitor.escapeBrackets).
            out.pop_back();
            out.push_back(':');
            ++i;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Symbol/owner resolution (as done by LitterBox's symbol table for Qualified)
// ---------------------------------------------------------------------------

class NameResolver {
public:
    explicit NameResolver(const Program& program) {
        for (const auto& t : program.targets) {
            for (const auto& [id, v] : t.variables) {
                varOwnerById_.emplace(id, t.name);
                if (!varOwnerByName_.count(v.name)) varOwnerByName_.emplace(v.name, t.name);
            }
            for (const auto& [id, l] : t.lists) {
                listOwnerById_.emplace(id, t.name);
                if (!listOwnerByName_.count(l.name)) listOwnerByName_.emplace(l.name, t.name);
            }
        }
    }

    std::string varOwner(const Target& t, const std::string& id, const std::string& name) const {
        auto i = varOwnerById_.find(id);
        if (!id.empty() && i != varOwnerById_.end()) return i->second;
        auto n = varOwnerByName_.find(name);
        if (n != varOwnerByName_.end()) return n->second;
        auto tv = t.variables.find(id);
        if (tv != t.variables.end()) return t.name;
        for (const auto& [vid, v] : t.variables) {
            if (v.name == name) return t.name;
        }
        return "Stage";
    }

    std::string listOwner(const Target& t, const std::string& id, const std::string& name) const {
        auto i = listOwnerById_.find(id);
        if (!id.empty() && i != listOwnerById_.end()) return i->second;
        auto n = listOwnerByName_.find(name);
        if (n != listOwnerByName_.end()) return n->second;
        auto tl = t.lists.find(id);
        if (tl != t.lists.end()) return t.name;
        for (const auto& [lid, l] : t.lists) {
            if (l.name == name) return t.name;
        }
        return "Stage";
    }

    std::string varKey(const Target& t, const std::string& id, const std::string& name) const {
        return "var:" + varOwner(t, id, name) + ":" + name;
    }
    std::string listKey(const Target& t, const std::string& id, const std::string& name) const {
        return "list:" + listOwner(t, id, name) + ":" + name;
    }

    std::string varFieldKey(const Target& t, const Block& b, const std::string& fieldName = "VARIABLE") const {
        return varKey(t, fieldId(b, fieldName), fieldValue(b, fieldName));
    }
    std::string listFieldKey(const Target& t, const Block& b, const std::string& fieldName = "LIST") const {
        return listKey(t, fieldId(b, fieldName), fieldValue(b, fieldName));
    }

private:
    std::unordered_map<std::string, std::string> varOwnerById_;
    std::unordered_map<std::string, std::string> varOwnerByName_;
    std::unordered_map<std::string, std::string> listOwnerById_;
    std::unordered_map<std::string, std::string> listOwnerByName_;
};

// ---------------------------------------------------------------------------
// Halstead metrics
// ---------------------------------------------------------------------------

enum class ExprCtx { Any, Num, Str, Bool };

struct HalsteadData {
    int totalOperands = 0;
    int uniqueOperands = 0;
    int totalOperators = 0;
    int uniqueOperators = 0;
};

std::string normalizeKeyCode(const std::string& v) {
    if (v == "space") return "32";
    if (v == "up arrow") return "38";
    if (v == "down arrow") return "40";
    if (v == "left arrow") return "37";
    if (v == "right arrow") return "39";
    if (v == "any") return "0";
    if (v.empty()) return "0";
    return std::to_string(static_cast<unsigned char>(v[0]));
}

bool isBoolExprOpcode(const std::string& op) {
    return op == "operator_gt" || op == "operator_lt" || op == "operator_equals" ||
           op == "operator_and" || op == "operator_or" || op == "operator_not" ||
           op == "operator_contains" ||
           op == "sensing_touchingobject" || op == "sensing_touchingcolor" ||
           op == "sensing_coloristouchingcolor" || op == "sensing_keypressed" ||
           op == "sensing_mousedown" ||
           op == "data_listcontainsitem" ||
           op == "argument_reporter_boolean";
}

bool isExprOpcode(const std::string& op) {
    if (startsWith(op, "operator_")) return true;
    static const std::set<std::string> exprs = {
        "motion_xposition", "motion_yposition", "motion_direction", "looks_size",
        "looks_costumenumbername", "looks_backdropnumbername", "sound_volume",
        "sensing_timer", "sensing_dayssince2000", "sensing_mousex", "sensing_mousey",
        "sensing_loudness", "sensing_answer", "sensing_username", "sensing_mousedown",
        "sensing_touchingobject", "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_distanceto", "sensing_keypressed", "sensing_of", "sensing_current",
        "data_variable", "data_listcontents", "data_itemoflist", "data_itemnumoflist",
        "data_lengthoflist", "data_listcontainsitem",
        "argument_reporter_string_number", "argument_reporter_boolean",
        "music_getTempo", "translate_getViewerLanguage", "translate_getTranslate",
        "sensing_answer", "sensing_username"
    };
    return exprs.count(op) > 0;
}

std::string eventClassKey(const std::string& op) {
    if (op == "event_whenflagclicked") return "GreenFlag";
    if (op == "event_whenkeypressed") return "KeyPressed";
    if (op == "event_whenthisspriteclicked") return "SpriteClicked";
    if (op == "event_whenstageclicked") return "StageClicked";
    if (op == "event_whenbackdropswitchesto") return "BackdropSwitchTo";
    if (op == "event_whengreaterthan") return "AttributeAboveValue";
    if (op == "event_whenbroadcastreceived") return "ReceptionOfMessage";
    if (op == "control_start_as_clone") return "StartedAsClone";
    if (op == "videoSensing_whenMotionGreaterThan") return "WhenVideoMotionGreaterThan";
    return op;
}

class HalsteadAnalyzer {
public:
    explicit HalsteadAnalyzer(const Program& program) : program_(program), resolver_(program) {}

    HalsteadData run() {
        for (const auto& t : program_.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") {
                    procedure(t, *b);
                } else if (isEventHatBlock(*b)) {
                    eventOperands(t, *b);
                    if (!b->next.empty()) stmtChain(t, b->next);
                } else if (isExprOpcode(b->opcode)) {
                    addOp("ExpressionStmt");
                    exprBlock(t, *b, ExprCtx::Any);
                } else {
                    stmt(t, *b);
                    if (!b->next.empty()) stmtChain(t, b->next);
                }
            }
        }
        std::unordered_set<std::string> uo(operands_.begin(), operands_.end());
        std::unordered_set<std::string> uop(operators_.begin(), operators_.end());
        HalsteadData d;
        d.totalOperands = static_cast<int>(operands_.size());
        d.uniqueOperands = static_cast<int>(uo.size());
        d.totalOperators = static_cast<int>(operators_.size());
        d.uniqueOperators = static_cast<int>(uop.size());
        return d;
    }

private:
    const Program& program_;
    NameResolver resolver_;
    std::vector<std::string> operators_;
    std::vector<std::string> operands_;

    void addOp(const std::string& k) { operators_.push_back(k); }
    void addOperand(const std::string& k) { operands_.push_back(k); }

    std::string literalKey(const Target& t, const Input& in, ExprCtx ctx) const {
        const int typ = in.literalType;
        const std::string& val = in.literalValue;
        if (typ >= 4 && typ <= 8) {
            if (ctx == ExprCtx::Str) return "str:" + val;
            double d = 0.0;
            if (parseDoubleFull(val, d)) return "num:" + formatNumber(d);
            return "str:" + val;
        }
        if (typ == 10) {
            if (ctx == ExprCtx::Str) return "str:" + val;
            double d = 0.0;
            if (parseDoubleFull(val, d)) return "num:" + formatNumber(d);
            return "str:" + val;
        }
        if (typ == 9) return "color:" + toLower(val);
        if (typ == 11) return "str:" + val;
        if (typ == 12) return resolver_.varKey(t, in.literalId, val);
        if (typ == 13) return resolver_.listKey(t, in.literalId, val);
        return "lit:" + std::to_string(typ) + ":" + val;
    }

    void menuOperand(const Target& t, const Block& parent, const std::string& inputName,
                     const Block& menu, ExprCtx ctx) {
        (void)parent;
        const std::string& op = menu.opcode;
        if (op.find("touchingobjectmenu") != std::string::npos) {
            std::string v = fieldValue(menu, "TOUCHINGOBJECTMENU");
            if (v == "_mouse_") addOperand("MousePointer");
            else if (v == "_edge_") addOperand("Edge");
            else addOperand("SpriteTouchable:" + v);
            return;
        }
        if (op.find("distancetomenu") != std::string::npos) {
            std::string v = fieldValue(menu, "DISTANCETOMENU");
            if (v == "_mouse_") addOperand("MousePos");
            else if (v == "_random_") addOperand("RandomPos");
            else addOperand("FromExpression:" + v);
            return;
        }
        if (op.find("goto_menu") != std::string::npos || op.find("glideto_menu") != std::string::npos ||
            op.find("pointtowards_menu") != std::string::npos) {
            std::string v = fieldValue(menu, inputName == "TOWARDS" || fieldValue(menu, "TOWARDS").size() ? "TOWARDS" : "TO");
            if (v.empty()) v = fieldValue(menu, "TO");
            if (v == "_mouse_") addOperand("MousePos");
            else if (v == "_random_") addOperand("RandomPos");
            else addOperand("FromExpression:" + v);
            return;
        }
        if (op.find("keyoptions") != std::string::npos || op == "sensing_keyoptions") {
            addOperand("Key:" + normalizeKeyCode(fieldValue(menu, "KEY_OPTION")));
            return;
        }
        if (op.find("sensing_of_object_menu") != std::string::npos) {
            addOperand("WithExpr:" + fieldValue(menu, "OBJECT"));
            return;
        }
        if (op.find("create_clone_of_menu") != std::string::npos) {
            std::string v = fieldValue(menu, "CLONE_OPTION");
            if (v == "_myself_") addOperand("Myself");
            else addOperand("strid:" + v);
            return;
        }
        if (op.find("costume") != std::string::npos && op.find("menu") != std::string::npos) {
            addOperand("WithExpr:" + fieldValue(menu, "COSTUME"));
            return;
        }
        if (op == "looks_backdrops" || (op.find("backdrop") != std::string::npos && op.find("menu") != std::string::npos)) {
            std::string v = fieldValue(menu, "BACKDROP");
            if (v == "next backdrop") addOperand("Next");
            else if (v == "previous backdrop") addOperand("Prev");
            else if (v == "random backdrop") addOperand("Random");
            else addOperand("WithExpr:" + v);
            return;
        }
        if (op.find("sounds_menu") != std::string::npos) {
            std::string v = fieldValue(menu, "SOUND_MENU");
            if (v.empty()) v = fieldValue(menu, "SOUND");
            addOperand("str:" + v);
            return;
        }
        if (op == "math_number") {
            double d = 0.0;
            std::string v = fieldValue(menu, "NUM", "0");
            addOperand(parseDoubleFull(v, d) ? "num:" + formatNumber(d) : "str:" + v);
            return;
        }
        if (op == "text") {
            addOperand("str:" + fieldValue(menu, "TEXT"));
            return;
        }
        if (op == "colour_picker") {
            addOperand("color:" + toLower(fieldValue(menu, "COLOUR")));
            return;
        }
        exprBlock(t, menu, ctx);
    }

    void exprInput(const Target& t, const Block& parent, const std::string& name,
                   ExprCtx ctx, bool required = true) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) {
            if (required && ctx == ExprCtx::Bool) addOperand("UnspecifiedBoolExpr");
            return;
        }
        if (ip->isLiteral) {
            addOperand(literalKey(t, *ip, ctx));
            return;
        }
        if (!ip->blockId.empty()) {
            const Block* b = t.getBlock(ip->blockId);
            if (!b) {
                if (required && ctx == ExprCtx::Bool) addOperand("UnspecifiedBoolExpr");
                return;
            }
            if (b->shadow || isMenuOpcode(b->opcode)) {
                menuOperand(t, parent, name, *b, ctx);
                return;
            }
            exprBlock(t, *b, ctx);
            return;
        }
        if (required && ctx == ExprCtx::Bool) addOperand("UnspecifiedBoolExpr");
    }

    void condInput(const Target& t, const Block& parent, const std::string& name) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) {
            addOperand("UnspecifiedBoolExpr");
            return;
        }
        if (ip->isLiteral) {
            if (ip->literalType >= 4 && ip->literalType <= 10) {
                bool val = false;
                if (ip->literalType == 10) {
                    val = toLower(ip->literalValue) == "true";
                } else {
                    double d = 0.0;
                    if (parseDoubleFull(ip->literalValue, d)) val = (d == 0.0);
                }
                addOperand(std::string("BoolLiteral:") + (val ? "true" : "false"));
            } else {
                addOperand(literalKey(t, *ip, ExprCtx::Any));
            }
            return;
        }
        if (ip->blockId.empty()) {
            addOperand("UnspecifiedBoolExpr");
            return;
        }
        const Block* b = t.getBlock(ip->blockId);
        if (!b) {
            addOperand("UnspecifiedBoolExpr");
            return;
        }
        if (b->shadow || isMenuOpcode(b->opcode)) {
            menuOperand(t, parent, name, *b, ExprCtx::Bool);
            return;
        }
        if (isBoolExprOpcode(b->opcode)) {
            exprBlock(t, *b, ExprCtx::Bool);
        } else {
            // AsBool(ExprConverter.convertExpr(...))
            exprBlock(t, *b, ExprCtx::Any);
        }
    }

    void colorInput(const Target& t, const Block& parent, const std::string& name) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) return;
        if (ip->isLiteral) {
            if (ip->literalType == 9) addOperand("color:" + toLower(ip->literalValue));
            else addOperand(literalKey(t, *ip, ExprCtx::Num));
            return;
        }
        if (!ip->blockId.empty()) {
            const Block* b = t.getBlock(ip->blockId);
            if (b) {
                if (b->shadow || isMenuOpcode(b->opcode)) menuOperand(t, parent, name, *b, ExprCtx::Num);
                else exprBlock(t, *b, ExprCtx::Num);
            }
        }
    }

    void exprBlock(const Target& t, const Block& b, ExprCtx ctx) {
        const std::string& op = b.opcode;
        if (op == "data_variable") {
            addOperand(resolver_.varFieldKey(t, b));
            return;
        }
        if (op == "data_listcontents") {
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
            addOperand("strid:" + fieldValue(b, "VALUE"));
            return;
        }
        static const std::map<std::string, std::string> singular = {
            {"motion_xposition", "PositionX"}, {"motion_yposition", "PositionY"},
            {"motion_direction", "Direction"}, {"looks_size", "Size"},
            {"sound_volume", "Volume"}, {"sensing_timer", "Timer"},
            {"sensing_dayssince2000", "DaysSince2000"}, {"sensing_mousex", "MouseX"},
            {"sensing_mousey", "MouseY"}, {"sensing_loudness", "Loudness"},
            {"sensing_answer", "Answer"}, {"sensing_username", "Username"},
            {"sensing_mousedown", "IsMouseDown"}, {"music_getTempo", "Tempo"},
            {"translate_getViewerLanguage", "ViewerLanguage"}
        };
        auto sit = singular.find(op);
        if (sit != singular.end()) {
            addOperand(sit->second);
            return;
        }
        if (op == "looks_costumenumbername") {
            addOp("Costume");
            addOperand("NameNum:" + fieldValue(b, "NUMBER_NAME", "number"));
            return;
        }
        if (op == "looks_backdropnumbername") {
            addOp("Backdrop");
            addOperand("NameNum:" + fieldValue(b, "NUMBER_NAME", "number"));
            return;
        }
        if (op == "sensing_of") {
            addOp("sensing_of");
            std::string prop = fieldValue(b, "PROPERTY");
            static const std::set<std::string> fixed = {
                "y position", "x position", "direction", "costume #", "costume name",
                "size", "volume", "backdrop name", "backdrop #"
            };
            if (fixed.count(prop)) addOperand("FixedAttribute:" + prop);
            // AttributeFromVariable -> Variable is not handled by HalsteadVisitor.
            const Input* ip = inputPtr(b, "OBJECT");
            if (ip) {
                if (ip->isLiteral) {
                    addOperand(literalKey(t, *ip, ExprCtx::Any));
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            if (mb->opcode == "sensing_of_object_menu") {
                                addOperand("WithExpr:" + fieldValue(*mb, "OBJECT"));
                            } else {
                                exprBlock(t, *mb, ctx);
                            }
                        } else {
                            exprBlock(t, *mb, ctx);
                        }
                    }
                }
            }
            return;
        }
        if (op == "sensing_current") {
            addOp("sensing_current");
            addOperand("TimeComp:" + toLower(fieldValue(b, "CURRENTMENU")));
            return;
        }
        if (op == "sensing_distanceto") {
            addOp("sensing_distanceto");
            const Input* ip = inputPtr(b, "DISTANCETOMENU");
            if (ip) {
                if (ip->isLiteral) {
                    addOperand(literalKey(t, *ip, ExprCtx::Str));
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            menuOperand(t, b, "DISTANCETOMENU", *mb, ctx);
                        } else {
                            exprBlock(t, *mb, ExprCtx::Str);
                        }
                    }
                }
            }
            return;
        }
        if (op == "sensing_touchingobject") {
            addOp("sensing_touchingobject");
            const Input* ip = inputPtr(b, "TOUCHINGOBJECTMENU");
            if (ip) {
                if (ip->isLiteral) {
                    addOperand(literalKey(t, *ip, ExprCtx::Any));
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            menuOperand(t, b, "TOUCHINGOBJECTMENU", *mb, ctx);
                        } else {
                            exprBlock(t, *mb, ExprCtx::Str);
                        }
                    }
                }
            }
            return;
        }
        if (op == "sensing_touchingcolor") {
            addOp("sensing_touchingcolor");
            colorInput(t, b, "COLOR");
            return;
        }
        if (op == "sensing_coloristouchingcolor") {
            addOp("sensing_coloristouchingcolor");
            colorInput(t, b, "COLOR");
            colorInput(t, b, "COLOR2");
            return;
        }
        if (op == "sensing_keypressed") {
            addOp("sensing_keypressed");
            const Input* ip = inputPtr(b, "KEY_OPTION");
            if (ip) {
                if (ip->isLiteral) {
                    addOperand(literalKey(t, *ip, ExprCtx::Num));
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            menuOperand(t, b, "KEY_OPTION", *mb, ctx);
                        } else {
                            exprBlock(t, *mb, ExprCtx::Num);
                        }
                    }
                }
            }
            return;
        }
        if (op == "operator_add" || op == "operator_subtract" || op == "operator_multiply" ||
            op == "operator_divide" || op == "operator_mod") {
            addOp(op);
            exprInput(t, b, "NUM1", ExprCtx::Num, true);
            exprInput(t, b, "NUM2", ExprCtx::Num, true);
            return;
        }
        if (op == "operator_random") {
            addOp(op);
            exprInput(t, b, "FROM", ExprCtx::Num, true);
            exprInput(t, b, "TO", ExprCtx::Num, true);
            return;
        }
        if (op == "operator_round") {
            addOp("Round");
            exprInput(t, b, "NUM", ExprCtx::Num, true);
            return;
        }
        if (op == "operator_mathop") {
            addOp("NumFunctOf");
            addOperand("NumFunct:" + fieldValue(b, "OPERATOR"));
            exprInput(t, b, "NUM", ExprCtx::Num, true);
            return;
        }
        if (op == "operator_gt" || op == "operator_lt" || op == "operator_equals") {
            addOp(op);
            exprInput(t, b, "OPERAND1", ExprCtx::Any, true);
            exprInput(t, b, "OPERAND2", ExprCtx::Any, true);
            return;
        }
        if (op == "operator_and" || op == "operator_or") {
            addOp(op);
            condInput(t, b, "OPERAND1");
            condInput(t, b, "OPERAND2");
            return;
        }
        if (op == "operator_not") {
            addOp("Not");
            condInput(t, b, "OPERAND");
            return;
        }
        if (op == "operator_join") {
            addOp(op);
            exprInput(t, b, "STRING1", ExprCtx::Str, true);
            exprInput(t, b, "STRING2", ExprCtx::Str, true);
            return;
        }
        if (op == "operator_letter_of") {
            addOp(op);
            exprInput(t, b, "LETTER", ExprCtx::Num, true);
            exprInput(t, b, "STRING", ExprCtx::Str, true);
            return;
        }
        if (op == "operator_length") {
            addOp(op);
            exprInput(t, b, "STRING", ExprCtx::Str, true);
            return;
        }
        if (op == "operator_contains") {
            addOp(op);
            exprInput(t, b, "STRING1", ExprCtx::Str, true);
            exprInput(t, b, "STRING2", ExprCtx::Str, true);
            return;
        }
        if (op == "data_itemoflist") {
            addOp("ItemOfVariable");
            exprInput(t, b, "INDEX", ExprCtx::Num, true);
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_itemnumoflist") {
            addOp("IndexOf");
            exprInput(t, b, "ITEM", ExprCtx::Any, true);
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_lengthoflist") {
            addOp("LengthOfVar");
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_listcontainsitem") {
            addOp("ListContains");
            addOperand(resolver_.listFieldKey(t, b));
            exprInput(t, b, "ITEM", ExprCtx::Str, true);
            return;
        }
        // Generic expression/reporter fallback.
        addOp(op);
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            ExprCtx c = ExprCtx::Any;
            if (iname == "MESSAGE" || iname == "STRING" || iname == "STRING1" ||
                iname == "STRING2" || iname == "QUESTION" || iname == "ITEM") {
                c = ExprCtx::Str;
            } else if (iname == "NUM" || iname == "NUM1" || iname == "NUM2" ||
                       iname == "STEPS" || iname == "DEGREES" || iname == "SECS" ||
                       iname == "DURATION" || iname == "TIMES" || iname == "VALUE" ||
                       iname == "INDEX" || iname == "X" || iname == "Y" ||
                       iname == "DX" || iname == "DY" || iname == "LETTER" ||
                       iname == "FROM" || iname == "TO" || iname == "CHANGE" ||
                       iname == "SIZE") {
                c = ExprCtx::Num;
            }
            if (in.isLiteral) addOperand(literalKey(t, in, c));
            else if (!in.blockId.empty()) {
                const Block* mb = t.getBlock(in.blockId);
                if (mb) {
                    if (mb->shadow || isMenuOpcode(mb->opcode)) menuOperand(t, b, iname, *mb, c);
                    else exprBlock(t, *mb, c);
                }
            }
        }
    }

    void stmtChain(const Target& t, const std::string& startId) {
        std::string cur = startId;
        std::unordered_set<std::string> seen;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* b = t.getBlock(cur);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) stmt(t, *b);
            cur = b->next;
        }
    }

    void walkSubstacks(const Target& t, const Block& b) {
        for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
            const Block* sub = inputBlock(t, b, sn);
            if (sub) stmtChain(t, sub->id);
        }
    }

    void stmt(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        if (isExprOpcode(op)) {
            addOp("ExpressionStmt");
            exprBlock(t, b, ExprCtx::Any);
            return;
        }
        if (isEventHatBlock(b)) return;
        if (op == "procedures_call") {
            addOp("CallStmt");
            for (const std::string& aid : b.mutation.argumentIds) {
                auto it = b.inputs.find(aid);
                if (it != b.inputs.end()) {
                    const Input& in = it->second;
                    if (in.isLiteral) addOperand(literalKey(t, in, ExprCtx::Any));
                    else if (!in.blockId.empty()) {
                        const Block* mb = t.getBlock(in.blockId);
                        if (mb) {
                            if (mb->shadow || isMenuOpcode(mb->opcode)) menuOperand(t, b, aid, *mb, ExprCtx::Any);
                            else exprBlock(t, *mb, ExprCtx::Any);
                        }
                    } else {
                        addOperand("UnspecifiedBoolExpr");
                    }
                } else {
                    addOperand("UnspecifiedBoolExpr");
                }
            }
            return;
        }
        std::string key;
        if (op == "control_stop") {
            std::string so = fieldValue(b, "STOP_OPTION");
            if (so == "all") key = "StopAll";
            else if (so == "this script") key = "StopThisScript";
            else key = "StopOtherScripts";
        } else {
            key = op;
        }
        addOp(key);

        if (op == "event_broadcast" || op == "event_broadcastandwait") {
            exprInput(t, b, "BROADCAST_INPUT", ExprCtx::Str, true);
            return;
        }
        if (op == "data_showvariable" || op == "data_hidevariable") {
            addOperand(resolver_.varFieldKey(t, b));
            return;
        }
        if (op == "data_showlist" || op == "data_hidelist") {
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_addtolist") {
            exprInput(t, b, "ITEM", ExprCtx::Str, true);
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_deleteoflist") {
            exprInput(t, b, "INDEX", ExprCtx::Num, true);
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_deletealloflist") {
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_insertatlist" || op == "data_replaceitemoflist") {
            exprInput(t, b, "ITEM", ExprCtx::Str, true);
            exprInput(t, b, "INDEX", ExprCtx::Num, true);
            addOperand(resolver_.listFieldKey(t, b));
            return;
        }
        if (op == "data_setvariableto" || op == "data_changevariableby") {
            addOperand(resolver_.varFieldKey(t, b));
            exprInput(t, b, "VALUE", ExprCtx::Any, true);
            return;
        }
        if (op == "control_create_clone_of") {
            const Input* ip = inputPtr(b, "CLONE_OPTION");
            if (ip) {
                if (ip->isLiteral) {
                    addOperand(literalKey(t, *ip, ExprCtx::Any));
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            std::string v = fieldValue(*mb, "CLONE_OPTION");
                            if (v == "_myself_") addOperand("Myself");
                            else addOperand("strid:" + v);
                        } else {
                            exprBlock(t, *mb, ExprCtx::Any);
                        }
                    }
                }
            }
            return;
        }
        if (op == "looks_switchcostumeto") {
            const Input* ip = inputPtr(b, "COSTUME");
            if (ip) {
                if (ip->isLiteral) {
                    addOperand("WithExpr(lit)");
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            addOperand("WithExpr:" + fieldValue(*mb, "COSTUME"));
                        } else {
                            addOperand("WithExpr(<expr>)");
                        }
                    }
                }
            }
            return;
        }
        if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait") {
            const Input* ip = inputPtr(b, "BACKDROP");
            if (ip) {
                auto emitChoice = [&](const std::string& v) {
                    if (v == "next backdrop") addOperand("Next");
                    else if (v == "previous backdrop") addOperand("Prev");
                    else if (v == "random backdrop") addOperand("Random");
                    else addOperand("WithExpr:" + v);
                };
                if (ip->isLiteral) {
                    if (ip->literalType == 10 || ip->literalType == 11) emitChoice(ip->literalValue);
                    else addOperand("WithExpr(<lit>)");
                } else if (!ip->blockId.empty()) {
                    const Block* mb = t.getBlock(ip->blockId);
                    if (mb) {
                        if (ip->shadowType == 1 && (mb->shadow || isMenuOpcode(mb->opcode))) {
                            emitChoice(fieldValue(*mb, "BACKDROP"));
                        } else {
                            addOperand("WithExpr(<expr>)");
                        }
                    }
                }
            }
            return;
        }

        std::set<std::string> handled;
        if (op == "control_if" || op == "control_if_else") {
            condInput(t, b, "CONDITION");
            handled.insert("CONDITION");
        } else if (op == "control_repeat") {
            exprInput(t, b, "TIMES", ExprCtx::Num, true);
            handled.insert("TIMES");
        } else if (op == "control_repeat_until" || op == "control_while" || op == "control_wait_until") {
            condInput(t, b, "CONDITION");
            handled.insert("CONDITION");
        } else if (op == "control_wait") {
            exprInput(t, b, "DURATION", ExprCtx::Num, true);
            handled.insert("DURATION");
        }

        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2" || iname == "CONDITION") continue;
            if (handled.count(iname)) continue;
            ExprCtx c = ExprCtx::Any;
            if (iname == "MESSAGE" || iname == "STRING" || iname == "STRING1" ||
                iname == "STRING2" || iname == "QUESTION") {
                c = ExprCtx::Str;
            } else if (iname == "STEPS" || iname == "DEGREES" || iname == "X" ||
                       iname == "Y" || iname == "DX" || iname == "DY" || iname == "SECS" ||
                       iname == "DURATION" || iname == "TIMES" || iname == "NUM" ||
                       iname == "NUM1" || iname == "NUM2" || iname == "FROM" ||
                       iname == "TO" || iname == "VALUE" || iname == "INDEX" ||
                       iname == "LETTER" || iname == "CHANGE" || iname == "SIZE") {
                c = ExprCtx::Num;
            }
            if (in.isLiteral) addOperand(literalKey(t, in, c));
            else if (!in.blockId.empty()) {
                const Block* mb = t.getBlock(in.blockId);
                if (mb) {
                    if (mb->shadow || isMenuOpcode(mb->opcode)) menuOperand(t, b, iname, *mb, c);
                    else exprBlock(t, *mb, c);
                }
            }
        }
        walkSubstacks(t, b);
    }

    void eventOperands(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        addOp(eventClassKey(op));
        if (op == "event_whenkeypressed") {
            addOperand("Key:" + normalizeKeyCode(fieldValue(b, "KEY_OPTION")));
        } else if (op == "event_whenbroadcastreceived") {
            addOperand("str:" + fieldValue(b, "BROADCAST_OPTION"));
        } else if (op == "event_whenbackdropswitchesto") {
            std::string v = fieldValue(b, "BACKDROP");
            if (v.empty()) v = fieldValue(b, "BACKDROP_OPTION");
            addOperand("strid:" + v);
        } else if (op == "event_whengreaterthan") {
            addOperand("EventAttribute:" + toLower(fieldValue(b, "WHENGREATERTHANMENU")));
            exprInput(t, b, "VALUE", ExprCtx::Num, true);
        } else if (op == "videoSensing_whenMotionGreaterThan") {
            exprInput(t, b, "REFERENCE", ExprCtx::Num, true);
        }
    }

    void procedure(const Target& t, const Block& b) {
        addOp("ProcedureDefinition");
        const Block* proto = inputBlock(t, b, "custom_block");
        if (proto && proto->hasMutation) {
            for (const auto& nm : proto->mutation.argumentNames) {
                addOperand("strid:" + nm);
            }
        }
        if (!b.next.empty()) stmtChain(t, b.next);
    }
};

// ---------------------------------------------------------------------------
// ListUseCount
// ---------------------------------------------------------------------------

class ListUseCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "list_block_count_only_direct_list"; }

    double calculate(const Program& program) const override {
        int count = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") {
                    if (!b->next.empty()) walkStmtChain(t, b->next, count);
                } else if (isEventHatBlock(*b)) {
                    for (const auto& [iname, in] : b->inputs) {
                        (void)iname;
                        if (in.isLiteral) {
                            if (in.literalType == 13) count++;
                        } else if (!in.blockId.empty()) {
                            const Block* sub = t.getBlock(in.blockId);
                            if (sub) walkExprBlock(t, *sub, count);
                        }
                    }
                    if (!b->next.empty()) walkStmtChain(t, b->next, count);
                } else {
                    if (isExprOpcode(b->opcode)) walkExprBlock(t, *b, count);
                    else walkStmtBlock(t, *b, count);
                    if (!b->next.empty()) walkStmtChain(t, b->next, count);
                }
            }
        }
        return static_cast<double>(count);
    }

private:
    static void walkExprBlock(const Target& t, const Block& b, int& count) {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        const std::string& op = b.opcode;
        if (op == "data_listcontents") {
            count++;
            return;
        }
        if (op == "data_itemoflist") {
            walkExprInput(t, b, "INDEX", count);
            return;
        }
        if (op == "data_itemnumoflist") {
            walkExprInput(t, b, "ITEM", count);
            return;
        }
        if (op == "data_lengthoflist") return;
        if (op == "data_listcontainsitem") {
            walkExprInput(t, b, "ITEM", count);
            return;
        }
        if (op == "data_variable") return;
        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") return;
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            if (in.isLiteral) {
                if (in.literalType == 13) count++;
            } else if (!in.blockId.empty()) {
                const Block* sub = t.getBlock(in.blockId);
                if (sub) walkExprBlock(t, *sub, count);
            }
        }
    }

    static void walkExprInput(const Target& t, const Block& parent, const std::string& name, int& count) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) return;
        if (ip->isLiteral) {
            if (ip->literalType == 13) count++;
            return;
        }
        if (!ip->blockId.empty()) {
            const Block* b = t.getBlock(ip->blockId);
            if (b) walkExprBlock(t, *b, count);
        }
    }

    static void walkStmtChain(const Target& t, const std::string& start, int& count) {
        std::string cur = start;
        std::unordered_set<std::string> seen;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* b = t.getBlock(cur);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) walkStmtBlock(t, *b, count);
            cur = b->next;
        }
    }

    static void walkStmtBlock(const Target& t, const Block& b, int& count) {
        const std::string& op = b.opcode;
        if (op == "data_addtolist") {
            walkExprInput(t, b, "ITEM", count);
            return;
        }
        if (op == "data_deletealloflist") return;
        if (op == "data_deleteoflist") {
            walkExprInput(t, b, "INDEX", count);
            return;
        }
        if (op == "data_insertatlist" || op == "data_replaceitemoflist") {
            walkExprInput(t, b, "ITEM", count);
            walkExprInput(t, b, "INDEX", count);
            return;
        }
        if (op == "data_showlist" || op == "data_hidelist") return;
        if (isExprOpcode(op)) {
            walkExprBlock(t, b, count);
            return;
        }
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            if (in.isLiteral) {
                if (in.literalType == 13) count++;
            } else if (!in.blockId.empty()) {
                const Block* sub = t.getBlock(in.blockId);
                if (sub && !iname.empty() && iname.find("MENU") == std::string::npos &&
                    !isMenuOpcode(sub->opcode)) {
                    walkExprBlock(t, *sub, count);
                } else if (sub && !sub->shadow && !isMenuOpcode(sub->opcode)) {
                    walkExprBlock(t, *sub, count);
                }
            }
        }
        for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
            const Block* sub = inputBlock(t, b, sn);
            if (sub) walkStmtChain(t, sub->id, count);
        }
    }
};

// ---------------------------------------------------------------------------
// LiteralCount
// ---------------------------------------------------------------------------

class LiteralCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "literal_count"; }

    double calculate(const Program& program) const override {
        int count = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") {
                    if (!b->next.empty()) walkStmtChain(t, b->next, count);
                } else if (isEventHatBlock(*b)) {
                    countEvent(t, *b, count);
                    if (!b->next.empty()) walkStmtChain(t, b->next, count);
                } else {
                    if (isExprOpcode(b->opcode)) walkExprBlock(t, *b, count);
                    else walkStmtBlock(t, *b, count);
                    if (!b->next.empty()) walkStmtChain(t, b->next, count);
                }
            }
        }
        return static_cast<double>(count);
    }

private:
    static bool isLiteralTypeCounted(int typ) {
        return typ == 4 || typ == 5 || typ == 6 || typ == 7 || typ == 8 ||
               typ == 10 || typ == 11;
    }

    static void countEvent(const Target& t, const Block& b, int& count) {
        const std::string& op = b.opcode;
        if (op == "event_whenkeypressed") count++;
        if (op == "event_whenbroadcastreceived") count++;
        if (op == "event_whengreaterthan") {
            const Input* ip = inputPtr(b, "VALUE");
            if (ip) countInput(t, *ip, count);
        }
        if (op == "videoSensing_whenMotionGreaterThan") {
            const Input* ip = inputPtr(b, "REFERENCE");
            if (ip) countInput(t, *ip, count);
        }
    }

    static void countInput(const Target& t, const Input& in, int& count) {
        if (in.isLiteral) {
            if (isLiteralTypeCounted(in.literalType)) count++;
            return;
        }
        if (in.blockId.empty()) return;
        const Block* b = t.getBlock(in.blockId);
        if (!b) return;
        if (b->shadow || isMenuOpcode(b->opcode)) {
            countMenu(*b, count);
            return;
        }
        walkExprBlock(t, *b, count);
    }

    static void countMenu(const Block& menu, int& count) {
        const std::string& op = menu.opcode;
        if (op == "math_number" || op == "text") count++;
        else if (op == "sensing_touchingobjectmenu") {
            std::string v = fieldValue(menu, "TOUCHINGOBJECTMENU");
            if (v != "_mouse_" && v != "_edge_") count++;
        } else if (op == "sensing_keyoptions") {
            count++;
        } else if (op == "looks_costume" || op == "looks_backdrops" ||
                   op.find("sounds_menu") != std::string::npos) {
            // Menu values are StrId / fixed options, not literals.
        } else if (op == "colour_picker") {
            // ColorLiteral is not counted.
        }
    }

    static void walkExprBlock(const Target& t, const Block& b, int& count) {
        if (b.shadow || isMenuOpcode(b.opcode)) {
            countMenu(b, count);
            return;
        }
        const std::string& op = b.opcode;
        if (op == "data_variable" || op == "data_listcontents" ||
            op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
            return;
        }
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            countInput(t, in, count);
        }
    }

    static void walkStmtChain(const Target& t, const std::string& start, int& count) {
        std::string cur = start;
        std::unordered_set<std::string> seen;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* b = t.getBlock(cur);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) walkStmtBlock(t, *b, count);
            cur = b->next;
        }
    }

    static void walkStmtBlock(const Target& t, const Block& b, int& count) {
        if (isExprOpcode(b.opcode)) {
            walkExprBlock(t, b, count);
            return;
        }
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            countInput(t, in, count);
        }
        for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
            const Block* sub = inputBlock(t, b, sn);
            if (sub) walkStmtChain(t, sub->id, count);
        }
    }
};

// ---------------------------------------------------------------------------
// LooksBlockCount
// ---------------------------------------------------------------------------

class LooksBlockCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "looks_block_count"; }

    double calculate(const Program& program) const override {
        int count = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                walkScript(t, sid, [&](const Block& blk) {
                    if (!blk.shadow && !isMenuOpcode(blk.opcode) &&
                        startsWith(blk.opcode, "looks_")) {
                        count++;
                    }
                });
            }
        }
        return static_cast<double>(count);
    }
};

// ---------------------------------------------------------------------------
// HatCount / LengthLongestScript / MaxNestedBlockCount / MostComplexScript
// ---------------------------------------------------------------------------

class HatCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "hat_count"; }

    double calculate(const Program& program) const override {
        int count = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") continue;
                if (isEventHatBlock(*b)) count++;
            }
        }
        return static_cast<double>(count);
    }
};

int countStatementBlocks(const Target& t, const std::string& startId) {
    if (startId.empty()) return 0;
    int count = 0;
    walkStatements(t, startId, [&](const Block& b) {
        if (!b.shadow && !isMenuOpcode(b.opcode)) count++;
    });
    return count;
}

class LengthLongestScriptExtractor : public MetricExtractor {
public:
    std::string name() const override { return "length_longest_script"; }

    double calculate(const Program& program) const override {
        int best = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                int len = 0;
                if (b->opcode == "procedures_definition") {
                    len = 1 + countStatementBlocks(t, b->next);
                } else if (isEventHatBlock(*b)) {
                    len = 1 + countStatementBlocks(t, b->next);
                } else {
                    len = countStatementBlocks(t, b->id);
                }
                best = std::max(best, len);
            }
        }
        return static_cast<double>(best);
    }
};

bool isNestingControlOpcode(const std::string& op) {
    return op == "control_if" || op == "control_if_else" ||
           op == "control_repeat" || op == "control_forever" ||
           op == "control_repeat_until";
}

int maxNestedDepthFrom(const Target& t, const std::string& startId, int depth) {
    int best = depth;
    std::unordered_set<std::string> seen;
    std::string cur = startId;
    while (!cur.empty() && seen.insert(cur).second) {
        const Block* b = t.getBlock(cur);
        if (!b) break;
        if (!b->shadow && !isMenuOpcode(b->opcode)) {
            if (isNestingControlOpcode(b->opcode)) {
                int nd = depth + 1;
                best = std::max(best, nd);
                for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
                    const Block* sub = inputBlock(t, *b, sn);
                    if (sub) best = std::max(best, maxNestedDepthFrom(t, sub->id, nd));
                }
            }
        }
        cur = b->next;
    }
    return best;
}

class MaxNestedBlockCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "max_nested_block_count"; }

    double calculate(const Program& program) const override {
        int best = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                std::string start;
                if (b->opcode == "procedures_definition") start = b->next;
                else if (isEventHatBlock(*b)) start = b->next;
                else start = b->id;
                best = std::max(best, maxNestedDepthFrom(t, start, 0));
            }
        }
        return static_cast<double>(best);
    }
};

bool isMostComplexControlOpcode(const std::string& op) {
    return op == "control_if" || op == "control_if_else" ||
           op == "control_wait_until" || op == "control_repeat_until" ||
           op == "control_forever" || op == "control_repeat";
}

int countComplexControls(const Target& t, const std::string& startId) {
    if (startId.empty()) return 0;
    int count = 0;
    walkStatements(t, startId, [&](const Block& b) {
        if (!b.shadow && !isMenuOpcode(b.opcode) && isMostComplexControlOpcode(b.opcode)) {
            count++;
        }
    });
    return count;
}

class MostComplexScriptExtractor : public MetricExtractor {
public:
    std::string name() const override { return "most_complex_script"; }

    double calculate(const Program& program) const override {
        int best = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                int c = 1;
                if (b->opcode == "procedures_definition") {
                    c += countComplexControls(t, b->next);
                } else if (isEventHatBlock(*b)) {
                    c += countComplexControls(t, b->next);
                } else {
                    c += countComplexControls(t, b->id);
                }
                best = std::max(best, c);
            }
        }
        return static_cast<double>(best);
    }
};

// ---------------------------------------------------------------------------
// MaxVariableLengthCount
// ---------------------------------------------------------------------------

class MaxVariableLengthCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "max_variable_length_count"; }

    double calculate(const Program& program) const override {
        size_t best = 0;
        std::set<std::string> names;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                walkScript(t, sid, [&](const Block& blk) {
                    if (blk.shadow) return;
                    auto vit = blk.fields.find("VARIABLE");
                    if (vit != blk.fields.end()) names.insert(vit->second.value);
                    auto lit = blk.fields.find("LIST");
                    if (lit != blk.fields.end()) names.insert(lit->second.value);
                    if (blk.opcode == "sensing_of") {
                        std::string prop = fieldValue(blk, "PROPERTY");
                        static const std::set<std::string> fixed = {
                            "y position", "x position", "direction", "costume #", "costume name",
                            "size", "volume", "backdrop name", "backdrop #"
                        };
                        if (!fixed.count(prop) && !prop.empty()) names.insert(prop);
                    }
                    for (const auto& [iname, in] : blk.inputs) {
                        (void)iname;
                        if (in.isLiteral && (in.literalType == 12 || in.literalType == 13)) {
                            names.insert(in.literalValue);
                        }
                    }
                });
            }
        }
        for (const auto& n : names) best = std::max(best, utf16Length(n));
        return static_cast<double>(best);
    }
};

// ---------------------------------------------------------------------------
// MaxStackedStatementCount
// ---------------------------------------------------------------------------

bool stackedResetOpcode(const std::string& op) {
    static const std::set<std::string> resets = {
        "motion_movesteps", "motion_turnleft", "motion_turnright", "motion_goto",
        "motion_gotoxy", "motion_glideto", "motion_glidesecstoxy", "motion_pointindirection",
        "motion_pointtowards", "motion_changexby", "motion_changeyby", "motion_setx",
        "motion_sety",
        "looks_sayforsecs", "looks_say", "looks_thinkforsecs", "looks_think",
        "looks_changesizeby", "looks_setsizeto", "looks_goforwardbackwardlayers",
        "sound_playuntildone", "sound_play", "sound_changeeffectby", "sound_seteffectto",
        "sound_changevolumeby", "sound_setvolumeto",
        "event_broadcast", "event_broadcastandwait",
        "control_wait", "control_if_else", "control_wait_until", "control_create_clone_of",
        "control_if", "control_repeat", "control_forever", "control_repeat_until",
        "sensing_askandwait",
        "data_setvariableto", "data_changevariableby", "data_addtolist",
        "data_deleteoflist", "data_insertatlist", "data_replaceitemoflist",
        "procedures_call",
        "pen_setPenColorToColor", "pen_changePenColorParamBy", "pen_setPenColorParamTo",
        "pen_setPenSizeTo", "pen_changePenSizeBy",
        "text2speech_setLanguage", "text2speech_setVoice", "text2speech_speakAndWait"
    };
    return resets.count(op) > 0;
}

bool stackedIncrementOpcode(const std::string& op) {
    static const std::set<std::string> incs = {
        "sound_volume", "looks_size", "looks_switchcostumeto", "looks_switchbackdropto",
        "sensing_touchingobject", "sensing_touchingcolor", "sensing_coloristouchingcolor",
        "sensing_distanceto", "sensing_keypressed", "sensing_of", "sensing_answer",
        "sensing_mousedown", "sensing_mousex", "sensing_mousey", "sensing_loudness",
        "sensing_timer", "sensing_dayssince2000", "sensing_username", "sensing_current",
        "operator_gt", "operator_lt", "operator_equals", "operator_and", "operator_or",
        "operator_not", "operator_add", "operator_multiply", "operator_divide",
        "operator_subtract", "operator_random", "operator_join", "operator_letter_of",
        "operator_round", "operator_mod", "operator_contains", "operator_length",
        "operator_mathop",
        "data_listcontents", "data_variable", "data_itemoflist", "data_itemnumoflist",
        "data_lengthoflist", "data_listcontainsitem",
        "motion_xposition", "motion_yposition", "motion_direction",
        "data_showvariable", "data_hidevariable", "data_showlist", "data_hidelist",
        "data_deletealloflist",
        "looks_costumenumbername", "looks_backdropnumbername"
    };
    if (incs.count(op)) {
        // Costume/Backdrop reporters are not overridden in LitterBox's visitor.
        return op != "looks_costumenumbername" && op != "looks_backdropnumbername";
    }
    return false;
}

class MaxStackedStatementCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "max_stacked_statement_count"; }

    double calculate(const Program& program) const override {
        MaxStackedStatementCountExtractor worker;
        return worker.run(program);
    }

private:
    double run(const Program& program) {
        maxDepth_ = 0;
        curDepth_ = 0;
        for (const auto& t : program.targets) {
            // LitterBox visits ProcedureDefinitionList before ScriptList.
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") visitProcedure(t, *b);
            }
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") continue;
                visitScript(t, *b);
            }
        }
        return static_cast<double>(maxDepth_);
    }

    int maxDepth_ = 0;
    int curDepth_ = 0;

    void bump() {
        curDepth_++;
        maxDepth_ = std::max(maxDepth_, curDepth_);
    }

    void visitExprBlock(const Target& t, const Block& b) {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        const std::string& op = b.opcode;
        if (op == "data_variable" || op == "data_listcontents") {
            bump();
            return;
        }
        if (op == "data_itemoflist" || op == "data_itemnumoflist" ||
            op == "data_lengthoflist" || op == "data_listcontainsitem") {
            bump(); // reporter node itself
            bump(); // list identifier (ScratchList) child
            for (const auto& [iname, in] : b.inputs) {
                if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
                visitExprInputRaw(t, b, in);
            }
            return;
        }
        if (stackedIncrementOpcode(op)) {
            bump();
            if (op == "looks_switchcostumeto" || op == "looks_switchbackdropto") {
                // Menu choice has no counted children, but an expression choice can.
                const char* inputName = op == "looks_switchcostumeto" ? "COSTUME" : "BACKDROP";
                visitExprInput(t, b, inputName);
                return;
            }
            for (const auto& [iname, in] : b.inputs) {
                if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
                visitInputRaw(t, in);
            }
            return;
        }
        // Other expressions: default visitChildren.
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            visitInputRaw(t, in);
        }
    }

    void visitInputRaw(const Target& t, const Input& in) {
        if (in.isLiteral) {
            if (in.literalType == 12 || in.literalType == 13) bump();
            return;
        }
        if (in.blockId.empty()) return;
        const Block* sub = t.getBlock(in.blockId);
        if (sub) visitExprBlock(t, *sub);
    }

    void visitExprInputRaw(const Target& t, const Block& parent, const Input& in) {
        (void)parent;
        visitInputRaw(t, in);
    }

    void visitExprInput(const Target& t, const Block& parent, const std::string& name) {
        const Input* ip = inputPtr(parent, name);
        if (ip) visitInputRaw(t, *ip);
    }

    void visitStmtBlock(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        if (isExprOpcode(op)) {
            visitExprBlock(t, b);
            return;
        }
        if (stackedResetOpcode(op)) curDepth_ = 0;
        if (op == "looks_switchcostumeto" || op == "looks_switchbackdropto") {
            bump();
        }
        // Visit fields that create Variable/ScratchList nodes.
        if (b.fields.count("VARIABLE") || b.fields.count("LIST")) {
            bump();
        }
        if (op == "control_if" || op == "control_if_else" || op == "control_repeat" ||
            op == "control_repeat_until" || op == "control_wait_until") {
            const char* exprName = (op == "control_repeat") ? "TIMES" : "CONDITION";
            visitExprInput(t, b, exprName);
        }
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            if (op == "control_if" || op == "control_if_else" || op == "control_repeat" ||
                op == "control_repeat_until" || op == "control_wait_until") {
                if (iname == "CONDITION" || iname == "TIMES") continue;
            }
            (void)iname;
            visitInputRaw(t, in);
        }
        for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
            const Block* sub = inputBlock(t, b, sn);
            if (sub) visitStmtChain(t, sub->id);
        }
    }

    void visitStmtChain(const Target& t, std::string start) {
        std::unordered_set<std::string> seen;
        while (!start.empty() && seen.insert(start).second) {
            const Block* b = t.getBlock(start);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) visitStmtBlock(t, *b);
            start = b->next;
        }
    }

    void visitEvent(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        if (op == "event_whengreaterthan") {
            std::string attr = toLower(fieldValue(b, "WHENGREATERTHANMENU"));
            if (attr == "loudness" || attr == "timer") {
                curDepth_ = 0;
                visitExprInput(t, b, "VALUE");
            }
        }
    }

    void visitProcedure(const Target& t, const Block& b) {
        if (!b.next.empty()) visitStmtChain(t, b.next);
    }

    void visitScript(const Target& t, const Block& b) {
        if (isEventHatBlock(b)) {
            visitEvent(t, b);
            if (!b.next.empty()) visitStmtChain(t, b.next);
        } else {
            visitStmtChain(t, b.id);
        }
    }
};

// ---------------------------------------------------------------------------
// MaxBlockStatementCount
// ---------------------------------------------------------------------------

// Approximate LitterBox BlockCount for an expression input (blocks only).
int blockCountInput(const Target& t, const Input& in);

int blockCountBlock(const Target& t, const Block& b);

int blockCountInput(const Target& t, const Input& in) {
    if (in.isLiteral) {
        return (in.literalType == 12 || in.literalType == 13) ? 1 : 0;
    }
    if (in.blockId.empty()) return 0;
    const Block* b = t.getBlock(in.blockId);
    if (!b) return 0;
    return blockCountBlock(t, *b);
}

int blockCountBlock(const Target& t, const Block& b) {
    if (b.shadow || isMenuOpcode(b.opcode)) {
        if (b.opcode == "math_number" || b.opcode == "text" || b.opcode == "colour_picker") return 0;
        return 0;
    }
    const std::string& op = b.opcode;
    int count = 0;
    if (op == "data_variable" || op == "data_listcontents" ||
        op == "argument_reporter_string_number" || op == "argument_reporter_boolean") {
        return 1;
    }
    if (op == "looks_size" || op == "looks_costumenumbername" || op == "looks_backdropnumbername" ||
        op == "sound_volume" || op == "sensing_timer" || op == "sensing_dayssince2000" ||
        op == "sensing_mousex" || op == "sensing_mousey" || op == "sensing_loudness" ||
        op == "sensing_answer" || op == "sensing_username" || op == "sensing_mousedown" ||
        op == "motion_xposition" || op == "motion_yposition" || op == "motion_direction" ||
        op == "sensing_current") {
        // Unspecified/leaf expression: BlockCount counts generic AST node.
        return 1;
    }
    if (op == "operator_gt" || op == "operator_lt" || op == "operator_equals" ||
        op == "operator_and" || op == "operator_or" || op == "operator_not" ||
        op == "operator_contains" || op == "operator_add" || op == "operator_subtract" ||
        op == "operator_multiply" || op == "operator_divide" || op == "operator_mod" ||
        op == "operator_round" || op == "operator_random" || op == "operator_join" ||
        op == "operator_letter_of" || op == "operator_length" || op == "operator_mathop" ||
        op == "sensing_touchingobject" || op == "sensing_touchingcolor" ||
        op == "sensing_coloristouchingcolor" || op == "sensing_keypressed" ||
        op == "sensing_distanceto" || op == "sensing_of" ||
        op == "data_itemoflist" || op == "data_itemnumoflist" ||
        op == "data_listcontainsitem") {
        count = 1;
    } else if (op == "data_lengthoflist") {
        // BlockCount.visit(LengthOfVar) counts 1 and suppresses children.
        return 1;
    } else {
        count = 1;
    }
    for (const auto& [iname, in] : b.inputs) {
        if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
        count += blockCountInput(t, in);
    }
    // Menu choices that become generic ASTNodes (positions / element choices)
    // are counted by BlockCount. WithExpr is overridden to not count itself.
    for (const auto& [iname, in] : b.inputs) {
        if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
        if (in.isLiteral) continue;
        if (in.blockId.empty()) continue;
        const Block* mb = t.getBlock(in.blockId);
        if (!mb || !(mb->shadow || isMenuOpcode(mb->opcode))) continue;
        const std::string& mop = mb->opcode;
        if (mop.find("goto_menu") != std::string::npos ||
            mop.find("glideto_menu") != std::string::npos ||
            mop.find("pointtowards_menu") != std::string::npos) {
            std::string v = fieldValue(*mb, "TO");
            if (v.empty()) v = fieldValue(*mb, "TOWARDS");
            if (v == "_mouse_" || v == "_random_") count += 1;
        } else if (mop.find("touchingobjectmenu") != std::string::npos) {
            count += 1;
        } else if (mop.find("keyoptions") != std::string::npos) {
            count += 1;
        } else if (mop.find("distancetomenu") != std::string::npos) {
            count += 1;
        } else if (mop.find("sensing_of_object_menu") != std::string::npos) {
            // WithExpr -> no count itself, child StrId -> no count.
        } else if (mop.find("costume") != std::string::npos && mop.find("menu") != std::string::npos) {
            // WithExpr -> no count.
        } else if (mop == "looks_backdrops") {
            std::string v = fieldValue(*mb, "BACKDROP");
            if (v == "next backdrop" || v == "previous backdrop" || v == "random backdrop") count += 1;
        } else if (mop.find("create_clone_of_menu") != std::string::npos) {
            std::string v = fieldValue(*mb, "CLONE_OPTION");
            if (v != "_myself_") {
                // WithCloneExpr visits child StrId -> no count.
            }
        }
    }
    return count;
}

class MaxBlockStatementCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "max_block_statement_count"; }

    double calculate(const Program& program) const override {
        MaxBlockStatementCountExtractor worker;
        return worker.run(program);
    }

private:
    double run(const Program& program) {
        maxBlocks_ = 0.0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") {
                    if (!b->next.empty()) visitChain(t, b->next);
                } else if (isEventHatBlock(*b)) {
                    visitEvent(t, *b);
                    if (!b->next.empty()) visitChain(t, b->next);
                } else {
                    if (isExprOpcode(b->opcode)) {
                        double c = blockCountBlock(t, *b) + 1.0;
                        maxBlocks_ = std::max(maxBlocks_, c);
                    } else {
                        visitStmt(t, *b);
                    }
                    if (!b->next.empty()) visitChain(t, b->next);
                }
            }
        }
        return maxBlocks_;
    }

    double maxBlocks_ = 0.0;

    void visitEvent(const Target& t, const Block& b) {
        double c = 1.0;
        if (b.opcode == "event_whengreaterthan") {
            const Input* ip = inputPtr(b, "VALUE");
            if (ip) c += blockCountInput(t, *ip);
        } else if (b.opcode == "videoSensing_whenMotionGreaterThan") {
            const Input* ip = inputPtr(b, "REFERENCE");
            if (ip) c += blockCountInput(t, *ip);
        }
        maxBlocks_ = std::max(maxBlocks_, c + 1.0);
    }

    void visitChain(const Target& t, const std::string& start) {
        std::string cur = start;
        std::unordered_set<std::string> seen;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* b = t.getBlock(cur);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) visitStmt(t, *b);
            cur = b->next;
        }
    }

    void visitSubstack(const Target& t, const Block& b, const char* name) {
        const Block* sub = inputBlock(t, b, name);
        if (sub) visitChain(t, sub->id);
    }

    void visitStmt(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        if (op == "control_if" || op == "control_if_else") {
            const Input* cond = inputPtr(b, "CONDITION");
            if (cond) maxBlocks_ = std::max(maxBlocks_, static_cast<double>(blockCountInput(t, *cond)));
            visitSubstack(t, b, "SUBSTACK");
            if (op == "control_if_else") visitSubstack(t, b, "SUBSTACK2");
            return;
        }
        if (op == "control_repeat") {
            const Input* times = inputPtr(b, "TIMES");
            if (times) maxBlocks_ = std::max(maxBlocks_, static_cast<double>(blockCountInput(t, *times)));
            visitSubstack(t, b, "SUBSTACK");
            return;
        }
        if (op == "control_repeat_until") {
            const Input* cond = inputPtr(b, "CONDITION");
            if (cond) maxBlocks_ = std::max(maxBlocks_, static_cast<double>(blockCountInput(t, *cond)));
            visitSubstack(t, b, "SUBSTACK");
            return;
        }
        if (op == "control_forever") {
            visitSubstack(t, b, "SUBSTACK");
            return;
        }
        if (isExprOpcode(op)) {
            maxBlocks_ = std::max(maxBlocks_, static_cast<double>(blockCountBlock(t, b) + 1));
            return;
        }
        double c = blockCountBlock(t, b) + 1.0;
        maxBlocks_ = std::max(maxBlocks_, c);
    }
};

// ---------------------------------------------------------------------------
// InterproceduralCyclomaticComplexity + shared CFG builder
// ---------------------------------------------------------------------------

struct CfgNodeInfo {
    bool registered = false;
    bool isStmt = false;
    bool isEvent = false;
    bool timed = false;
    bool isCloneEvent = false;
    const Block* block = nullptr;
    std::set<std::string> defs;
    std::set<std::string> uses;
};

class ScratchCfg {
public:
    ScratchCfg() : entry_(nodeId("entry", true)), exit_(nodeId("exit", true)) {}

    int nodeId(const std::string& key, bool registerNow) {
        auto it = keys_.find(key);
        int id;
        if (it == keys_.end()) {
            id = static_cast<int>(nodes_.size());
            keys_.emplace(key, id);
            nodes_.push_back(CfgNodeInfo{});
        } else {
            id = it->second;
        }
        if (registerNow) nodes_[id].registered = true;
        return id;
    }

    int newUniqueNode(const std::string& prefix, bool registerNow) {
        std::string key = prefix + ":" + std::to_string(uniqueCounter_++);
        return nodeId(key, registerNow);
    }

    int addUniqueStmtNode(const Block* b) {
        int id = newUniqueNode("stmt", true);
        nodes_[id].isStmt = true;
        nodes_[id].block = b;
        for (int c : current_) putEdge(c, id);
        current_.assign(1, id);
        return id;
    }

    int addUniqueEventNode(const Block* b, bool fromEntry) {
        int id = newUniqueNode("event", true);
        nodes_[id].isEvent = true;
        nodes_[id].block = b;
        if (fromEntry) putEdge(entry_, id);
        putEdge(id, exit_);
        current_.assign(1, id);
        return id;
    }

    int addKeyedNode(const std::string& key, const Block* b, bool isClone) {
        int id = nodeId(key, false);
        nodes_[id].isEvent = true;
        nodes_[id].isCloneEvent = isClone;
        nodes_[id].block = b;
        putEdge(id, exit_);
        current_.assign(1, id);
        return id;
    }

    void putEdge(int a, int b) {
        if (a < 0 || b < 0) return;
        nodes_[a].registered = true;
        nodes_[b].registered = true;
        edges_.insert({a, b});
    }

    void addEdgeFromCurrentTo(int node) {
        for (int c : current_) putEdge(c, node);
        current_.assign(1, node);
    }

    void setCurrent(int node) { current_.assign(1, node); }
    void addCurrent(int node) { current_.push_back(node); }
    void clearCurrent() { current_.clear(); }
    const std::vector<int>& current() const { return current_; }
    std::vector<int> takeCurrent() {
        std::vector<int> v = current_;
        current_.clear();
        return v;
    }

    void addEdgeToExit() {
        for (int c : current_) putEdge(c, exit_);
        current_.clear();
    }

    void addEdgeToExitNode(int node) { putEdge(node, exit_); }

    int entry() const { return entry_; }
    int exit() const { return exit_; }
    int nodeCount() const {
        int n = 0;
        for (const auto& node : nodes_) if (node.registered) n++;
        return n;
    }
    int edgeCount() const { return static_cast<int>(edges_.size()); }
    const std::vector<CfgNodeInfo>& nodes() const { return nodes_; }
    std::vector<CfgNodeInfo>& nodes() { return nodes_; }
    const std::set<std::pair<int, int>>& edges() const { return edges_; }

    std::vector<int> receivedMessages;
    std::vector<int> expressionBroadcasts;
    struct CallRec { int returnNode; std::string procKey; };
    std::vector<CallRec> callRecs;
    std::map<std::string, std::vector<int>> procEnds;

    void addMissingEdgesToExit() {
        for (int c : current_) putEdge(c, exit_);
        current_.clear();
    }

    void connectCustomBlockCalls() {
        for (const auto& cr : callRecs) {
            auto it = procEnds.find(cr.procKey);
            if (it != procEnds.end()) {
                for (int end : it->second) putEdge(end, cr.returnNode);
            } else {
                putEdge(nodeId(cr.procKey, false), cr.returnNode);
            }
        }
    }

    void connectBroadcastExpressions() {
        for (int bcast : expressionBroadcasts) {
            for (int handler : receivedMessages) {
                putEdge(handler, exit_);
                putEdge(bcast, handler);
            }
        }
    }

    void fixDetachedEntryExit() {
        bool incident = false;
        for (const auto& e : edges_) {
            if (e.first == entry_ || e.second == entry_) { incident = true; break; }
        }
        if (!incident) putEdge(entry_, exit_);
    }

private:
    std::unordered_map<std::string, int> keys_;
    std::vector<CfgNodeInfo> nodes_;
    std::set<std::pair<int, int>> edges_;
    std::vector<int> current_;
    int entry_ = 0;
    int exit_ = 1;
    int uniqueCounter_ = 0;
};

class ScratchCfgBuilder {
public:
    ScratchCfgBuilder(const Program& program, const Target& target, bool collectAccess)
        : program_(program), target_(target), resolver_(program), collect_(collectAccess) {}

    ScratchCfg& cfg() { return cfg_; }

    void setActorName(const std::string& n) { actorName_ = n; }

    void visitProcedure(const Block& def) {
        std::string procCode = normalizedProcCode(def);
        std::string procKey = "proc:" + actorName_ + ":" + procCode;
        int pnode = cfg_.nodeId(procKey, false);
        cfg_.setCurrent(pnode);
        if (!def.next.empty()) visitChain(def.next);
        cfg_.procEnds[procKey] = cfg_.current();
    }

    void visitScript(const Block& root) {
        if (isEventHatBlock(root)) {
            visitEvent(root);
            if (!root.next.empty()) visitChain(root.next);
        } else {
            visitChain(root.id);
        }
        cfg_.addEdgeToExit();
    }

    void finalize() {
        cfg_.addMissingEdgesToExit();
        cfg_.connectCustomBlockCalls();
        cfg_.connectBroadcastExpressions();
        cfg_.fixDetachedEntryExit();
    }

private:
    const Program& program_;
    const Target& target_;
    NameResolver resolver_;
    bool collect_ = false;
    ScratchCfg cfg_;
    std::string actorName_;

    std::string normalizedProcCode(const Block& def) {
        const Block* proto = inputBlock(target_, def, "custom_block");
        std::string s;
        if (proto && proto->hasMutation) s = proto->mutation.proccode;
        for (size_t pos = 0; (pos = s.find("%n", pos)) != std::string::npos;) {
            s.replace(pos, 2, "%s");
            pos += 2;
        }
        return s;
    }

    static std::string callProcCode(const Block& b) {
        std::string s = b.hasMutation ? b.mutation.proccode : std::string();
        for (size_t pos = 0; (pos = s.find("%n", pos)) != std::string::npos;) {
            s.replace(pos, 2, "%s");
            pos += 2;
        }
        return s;
    }

    bool isTimed(const std::string& op) const {
        static const std::set<std::string> timed = {
            "looks_sayforsecs", "looks_thinkforsecs", "sound_playuntildone",
            "event_broadcastandwait", "control_wait", "motion_glideto",
            "motion_glidesecstoxy", "sensing_askandwait"
        };
        return timed.count(op) > 0;
    }

    std::string litVarKey(const Input& in) const {
        std::string owner = resolver_.varOwner(target_, in.literalId, in.literalValue);
        return "var:" + owner + ":" + in.literalValue;
    }
    std::string litListKey(const Input& in) const {
        std::string owner = resolver_.listOwner(target_, in.literalId, in.literalValue);
        return "list:" + owner + ":" + in.literalValue;
    }

    std::string stageActorName() const {
        for (const auto& t : program_.targets) {
            if (t.isStage) return t.name;
        }
        return actorName_;
    }

    std::string spriteActorName() const {
        return target_.isStage ? actorName_ : stageActorName();
    }

    static std::string attrKey(const std::string& actor, const std::string& type,
                               const std::string& param = std::string()) {
        std::string k = "attr:" + actor + ":" + type;
        if (!param.empty()) k += ":" + param;
        return k;
    }

    void addStmtAttributes(const Block& b, std::set<std::string>& defs,
                           std::set<std::string>& uses) {
        const std::string& op = b.opcode;
        const std::string actor = actorName_.empty() ? target_.name : actorName_;
        const std::string stage = spriteActorName();
        auto addUse = [&](const std::string& type, const std::string& param = std::string()) {
            uses.insert(attrKey(actor, type, param));
        };
        auto addDef = [&](const std::string& type, const std::string& param = std::string()) {
            defs.insert(attrKey(actor, type, param));
        };
        auto addUseStage = [&](const std::string& type) {
            uses.insert(attrKey(stage, type));
        };
        auto addDefStage = [&](const std::string& type) {
            defs.insert(attrKey(stage, type));
        };
        auto effectParam = [&]() { return toLower(fieldValue(b, "EFFECT")); };

        // Attribute uses (AttributeUseVisitor).
        if (op == "motion_changexby") addUse("positionX");
        else if (op == "motion_changeyby") addUse("positionY");
        else if (op == "motion_movesteps") { addUse("positionX"); addUse("positionY"); addUse("rotation"); }
        else if (op == "motion_glideto" || op == "motion_glidesecstoxy" ||
                 op == "motion_pointtowards" || op == "motion_ifonedgebounce") {
            addUse("positionX"); addUse("positionY");
            if (op == "motion_ifonedgebounce") addUse("rotation");
        }
        else if (op == "motion_turnleft" || op == "motion_turnright") addUse("rotation");
        else if (op == "looks_say" || op == "looks_sayforsecs") addUse("visibility");
        else if (op == "sensing_askandwait") addUse("visibility");
        else if (op == "sound_changeeffectby") addUse("soundEffect", effectParam());
        else if (op == "sound_changevolumeby") addUse("volume");
        else if (op == "looks_nextcostume") addUse("costume");
        else if (op == "looks_nextbackdrop") addUseStage("backdrop");
        else if (op == "looks_changesizeby") addUse("size");
        else if (op == "looks_goforwardbackwardlayers") addUse("layer");
        else if (op == "event_whenbackdropswitchesto") addUseStage("backdrop");
        else if (op == "event_whengreaterthan" &&
                 toLower(fieldValue(b, "WHENGREATERTHANMENU")) == "timer") addUseStage("timer");
        else if (op == "videoSensing_whenMotionGreaterThan") addUseStage("videoState");

        // Attribute definitions (AttributeDefinitionVisitor).
        if (op == "looks_show" || op == "looks_hide") addDef("visibility");
        else if (op == "looks_changeeffectby" || op == "looks_seteffectto") addDef("graphicEffect", effectParam());
        else if (op == "looks_cleargraphiceffects") {
            addDef("graphicEffect");
            for (const char* e : {"color", "fisheye", "whirl", "pixelate", "mosaic", "brightness", "ghost"}) {
                addDef("graphicEffect", e);
            }
        }
        else if (op == "sound_changeeffectby" || op == "sound_seteffectto") addDef("soundEffect", effectParam());
        else if (op == "sound_cleareffects") {
            addDef("soundEffect");
            addDef("soundEffect", "pitch");
            addDef("soundEffect", "pan");
        }
        else if (op == "sound_setvolumeto" || op == "sound_changevolumeby") addDef("volume");
        else if (op == "looks_gotofrontback" || op == "looks_goforwardbackwardlayers") addDef("layer");
        else if (op == "motion_changexby" || op == "motion_setx") addDef("positionX");
        else if (op == "motion_changeyby" || op == "motion_sety") addDef("positionY");
        else if (op == "motion_goto" || op == "motion_gotoxy" || op == "motion_movesteps" ||
                 op == "motion_glideto" || op == "motion_glidesecstoxy") {
            addDef("positionX"); addDef("positionY");
        }
        else if (op == "motion_ifonedgebounce") {
            addDef("positionX"); addDef("positionY"); addDef("rotation");
        }
        else if (op == "motion_turnleft" || op == "motion_turnright" ||
                 op == "motion_pointindirection" || op == "motion_pointtowards") addDef("rotation");
        else if (op == "motion_setrotationstyle") addDef("rotationStyle");
        else if (op == "sensing_setdragmode") addDef("dragMode");
        else if (op == "looks_nextcostume" || op == "looks_switchcostumeto") addDef("costume");
        else if (op == "looks_changesizeby" || op == "looks_setsizeto") addDef("size");
        else if (op == "looks_nextbackdrop" || op == "looks_switchbackdropto" ||
                 op == "looks_switchbackdroptoandwait") addDefStage("backdrop");
        else if (op == "sensing_resettimer") addDefStage("timer");
        else if (op == "sound_stopallsounds") addDef("soundState");
        else if (op == "videoSensing_videoToggle") addDefStage("videoState");
        else if (op == "videoSensing_setVideoTransparency") addDefStage("videoTransparency");
    }

    void addExprAttributes(const Block& b, std::set<std::string>& uses) {
        const std::string& op = b.opcode;
        const std::string actor = actorName_.empty() ? target_.name : actorName_;
        const std::string stage = spriteActorName();
        auto add = [&](const std::string& type) { uses.insert(attrKey(actor, type)); };
        if (op == "motion_xposition") add("positionX");
        else if (op == "motion_yposition") add("positionY");
        else if (op == "motion_direction") add("rotation");
        else if (op == "looks_size") add("size");
        else if (op == "looks_costumenumbername") add("costume");
        else if (op == "looks_backdropnumbername") uses.insert(attrKey(stage, "backdrop"));
        else if (op == "sensing_timer") uses.insert(attrKey(stage, "timer"));
        else if (op == "sound_volume") add("volume");
        else if (op == "sensing_distanceto") { add("positionX"); add("positionY"); }
        else if (op == "sensing_of") {
            std::string prop = fieldValue(b, "PROPERTY");
            std::string targetActor = actor;
            const Input* obj = inputPtr(b, "OBJECT");
            if (obj) {
                if (!obj->blockId.empty()) {
                    const Block* mb = target_.getBlock(obj->blockId);
                    if (mb && (mb->shadow || isMenuOpcode(mb->opcode))) {
                        std::string v = fieldValue(*mb, "OBJECT");
                        if (v == "_stage_") v = stage;
                        if (!v.empty()) targetActor = v;
                    }
                }
            }
            auto addFor = [&](const std::string& type) {
                uses.insert(attrKey(targetActor, type));
            };
            if (prop == "x position") addFor("positionX");
            else if (prop == "y position") addFor("positionY");
            else if (prop == "size") addFor("size");
            else if (prop == "direction") addFor("rotation");
            else if (prop == "costume #" || prop == "costume name") addFor("costume");
            else if (prop == "volume") addFor("volume");
            else if (prop == "backdrop #" || prop == "backdrop name") uses.insert(attrKey(stage, "backdrop"));
        }
        else if (op == "sensing_touchingobject") {
            const Input* ip = inputPtr(b, "TOUCHINGOBJECTMENU");
            if (ip && ip->shadowType == 1 && !ip->blockId.empty()) {
                const Block* mb = target_.getBlock(ip->blockId);
                if (mb && (mb->shadow || isMenuOpcode(mb->opcode)) &&
                    mb->opcode.find("touchingobjectmenu") != std::string::npos) {
                    std::string v = fieldValue(*mb, "TOUCHINGOBJECTMENU");
                    if (v != "_mouse_" && v != "_edge_" && !v.empty()) add("visibility");
                }
            }
        }
    }

    void scanInputExpr(const Input& in, std::set<std::string>& defs, std::set<std::string>& uses) {
        (void)defs;
        if (in.isLiteral) {
            if (in.literalType == 12) uses.insert(litVarKey(in));
            else if (in.literalType == 13) uses.insert(litListKey(in));
            return;
        }
        if (in.blockId.empty()) return;
        const Block* b = target_.getBlock(in.blockId);
        if (!b) return;
        scanExprBlock(*b, uses);
    }

    void scanExprBlock(const Block& b, std::set<std::string>& uses) {
        if (b.shadow || isMenuOpcode(b.opcode)) return;
        const std::string& op = b.opcode;
        addExprAttributes(b, uses);
        if (op == "data_variable") {
            uses.insert(resolver_.varFieldKey(target_, b));
            return;
        }
        if (op == "data_listcontents") {
            uses.insert(resolver_.listFieldKey(target_, b));
            return;
        }
        if (op == "argument_reporter_string_number" || op == "argument_reporter_boolean") return;
        if (op == "data_itemoflist") {
            uses.insert(resolver_.listFieldKey(target_, b));
            if (const Input* ip = inputPtr(b, "INDEX")) {
                std::set<std::string> dummy;
                scanInputExpr(*ip, dummy, uses);
            }
            return;
        }
        if (op == "data_itemnumoflist") {
            uses.insert(resolver_.listFieldKey(target_, b));
            if (const Input* ip = inputPtr(b, "ITEM")) {
                std::set<std::string> dummy;
                scanInputExpr(*ip, dummy, uses);
            }
            return;
        }
        if (op == "data_lengthoflist") {
            uses.insert(resolver_.listFieldKey(target_, b));
            return;
        }
        if (op == "data_listcontainsitem") {
            uses.insert(resolver_.listFieldKey(target_, b));
            if (const Input* ip = inputPtr(b, "ITEM")) {
                std::set<std::string> dummy;
                scanInputExpr(*ip, dummy, uses);
            }
            return;
        }
        if (op == "sensing_answer") {
            uses.insert("var:answer");
            return;
        }
        if (op == "sensing_of") {
            const Input* obj = inputPtr(b, "OBJECT");
            if (obj) {
                std::set<std::string> dummy;
                scanInputExpr(*obj, dummy, uses);
            }
            return;
        }
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            std::set<std::string> dummy;
            scanInputExpr(in, dummy, uses);
        }
    }

    void scanStmtAccess(const Block& b, std::set<std::string>& defs, std::set<std::string>& uses) {
        const std::string& op = b.opcode;
        addStmtAttributes(b, defs, uses);
        auto scanInput = [&](const std::string& name) {
            if (const Input* ip = inputPtr(b, name)) scanInputExpr(*ip, defs, uses);
        };
        if (op == "data_setvariableto") {
            defs.insert(resolver_.varFieldKey(target_, b));
            scanInput("VALUE");
            return;
        }
        if (op == "data_changevariableby") {
            defs.insert(resolver_.varFieldKey(target_, b));
            uses.insert(resolver_.varFieldKey(target_, b));
            scanInput("VALUE");
            return;
        }
        if (op == "data_showvariable" || op == "data_hidevariable" ||
            op == "data_showlist" || op == "data_hidelist") {
            return;
        }
        if (op == "data_deletealloflist") {
            defs.insert(resolver_.listFieldKey(target_, b));
            return;
        }
        if (op == "data_addtolist") {
            defs.insert(resolver_.listFieldKey(target_, b));
            uses.insert(resolver_.listFieldKey(target_, b));
            scanInput("ITEM");
            return;
        }
        if (op == "data_deleteoflist") {
            defs.insert(resolver_.listFieldKey(target_, b));
            uses.insert(resolver_.listFieldKey(target_, b));
            scanInput("INDEX");
            return;
        }
        if (op == "data_insertatlist" || op == "data_replaceitemoflist") {
            defs.insert(resolver_.listFieldKey(target_, b));
            uses.insert(resolver_.listFieldKey(target_, b));
            scanInput("ITEM");
            scanInput("INDEX");
            return;
        }
        if (op == "sensing_askandwait") {
            defs.insert("var:answer");
            scanInput("QUESTION");
            return;
        }
        if (op == "control_if" || op == "control_if_else" ||
            op == "control_repeat_until" || op == "control_while") {
            scanInput("CONDITION");
            return;
        }
        if (op == "control_repeat") {
            scanInput("TIMES");
            return;
        }
        if (op == "control_forever") {
            return;
        }
        if (isExprOpcode(op)) {
            scanExprBlock(b, uses);
            if (op == "data_setvariableto" || op == "data_changevariableby") return;
            return;
        }
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            std::set<std::string> dummy;
            scanInputExpr(in, dummy, uses);
        }
    }

    void setNodeAccess(int id, const Block& b, bool isStmt) {
        if (!collect_) return;
        if (isStmt) {
            scanStmtAccess(b, cfg_.nodes()[id].defs, cfg_.nodes()[id].uses);
            cfg_.nodes()[id].timed = isTimed(b.opcode);
        } else {
            scanStmtAccess(b, cfg_.nodes()[id].defs, cfg_.nodes()[id].uses);
        }
    }

    void visitEvent(const Block& b) {
        const std::string& op = b.opcode;
        int id = -1;
        if (op == "event_whenbackdropswitchesto") {
            id = cfg_.addUniqueEventNode(&b, false);
        } else if (op == "control_start_as_clone") {
            id = cfg_.addKeyedNode("clone:" + actorName_, &b, true);
        } else if (op == "event_whenbroadcastreceived") {
            std::string msg = fieldValue(b, "BROADCAST_OPTION");
            id = cfg_.addKeyedNode("msg:str:" + msg, &b, false);
            cfg_.receivedMessages.push_back(id);
        } else {
            id = cfg_.addUniqueEventNode(&b, true);
        }
        if (collect_) {
            // Event nodes can have variable uses in their value expressions.
            scanStmtAccess(b, cfg_.nodes()[id].defs, cfg_.nodes()[id].uses);
        }
    }

    std::string literalInputMessageKey(const Input& in) const {
        if (!in.isLiteral) return std::string();
        if (in.literalType == 11 || in.literalType == 10) return "str:" + in.literalValue;
        return std::string();
    }

    void visitChain(const std::string& start) {
        std::string cur = start;
        std::unordered_set<std::string> seen;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* b = target_.getBlock(cur);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) visitStmtBlock(*b);
            cur = b->next;
        }
    }

    void visitSubstacks(const Block& b) {
        for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
            const Block* sub = inputBlock(target_, b, sn);
            if (sub) visitChain(sub->id);
        }
    }

    void visitStmtBlock(const Block& b) {
        const std::string& op = b.opcode;
        if (isExprOpcode(op)) {
            int id = cfg_.addUniqueStmtNode(&b);
            cfg_.nodes()[id].isStmt = true;
            setNodeAccess(id, b, true);
            return;
        }
        if (op == "procedures_call") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            std::string procKey = "proc:" + actorName_ + ":" + callProcCode(b);
            int pnode = cfg_.nodeId(procKey, false);
            cfg_.putEdge(id, pnode);
            int ret = cfg_.newUniqueNode("ret", false);
            cfg_.setCurrent(ret);
            cfg_.callRecs.push_back(ScratchCfg::CallRec{ret, procKey});
            return;
        }
        if (op == "control_forever") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            visitSubstacks(b);
            cfg_.addEdgeFromCurrentTo(id);
            cfg_.addEdgeToExit();
            return;
        }
        if (op == "control_repeat") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            visitSubstacks(b);
            cfg_.addEdgeFromCurrentTo(id);
            return;
        }
        if (op == "control_repeat_until" || op == "control_while") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            visitSubstacks(b);
            cfg_.addEdgeFromCurrentTo(id);
            cfg_.addEdgeToExitNode(id);
            return;
        }
        if (op == "control_wait_until") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            cfg_.addEdgeToExit();
            cfg_.setCurrent(id);
            return;
        }
        if (op == "control_if") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            const Block* sub = inputBlock(target_, b, "SUBSTACK");
            if (sub) visitChain(sub->id);
            cfg_.addCurrent(id);
            return;
        }
        if (op == "control_if_else") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            const Block* thenSub = inputBlock(target_, b, "SUBSTACK");
            if (thenSub) visitChain(thenSub->id);
            std::vector<int> endThen = cfg_.takeCurrent();
            cfg_.setCurrent(id);
            const Block* elseSub = inputBlock(target_, b, "SUBSTACK2");
            if (elseSub) visitChain(elseSub->id);
            for (int n : endThen) cfg_.addCurrent(n);
            return;
        }
        if (op == "control_stop" || op == "control_delete_this_clone") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            if (op == "control_stop") {
                std::string so = fieldValue(b, "STOP_OPTION");
                if (so.find("other scripts") != std::string::npos) return;
            }
            cfg_.addEdgeToExitNode(id);
            return;
        }
        if (op == "control_create_clone_of") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            const Input* ip = inputPtr(b, "CLONE_OPTION");
            bool menuChoice = false;
            std::string cloneName;
            if (ip && ip->shadowType == 1 && !ip->blockId.empty()) {
                const Block* mb = target_.getBlock(ip->blockId);
                if (mb && (mb->shadow || isMenuOpcode(mb->opcode))) {
                    menuChoice = true;
                    cloneName = fieldValue(*mb, "CLONE_OPTION");
                }
            }
            if (menuChoice) {
                if (cloneName == "_myself_") cloneName = actorName_;
                int handler = cfg_.nodeId("clone:" + cloneName, false);
                cfg_.putEdge(handler, cfg_.exit());
                cfg_.putEdge(id, handler);
            } else {
                for (const auto& t : program_.targets) {
                    if (t.isStage) continue;
                    int handler = cfg_.nodeId("clone:" + t.name, false);
                    cfg_.putEdge(handler, cfg_.exit());
                    cfg_.putEdge(id, handler);
                }
            }
            return;
        }
        if (op == "event_broadcast" || op == "event_broadcastandwait") {
            int id = cfg_.addUniqueStmtNode(&b);
            setNodeAccess(id, b, true);
            const Input* ip = inputPtr(b, "BROADCAST_INPUT");
            std::string msgKey;
            if (ip) msgKey = literalInputMessageKey(*ip);
            if (!msgKey.empty()) {
                int handler = cfg_.nodeId("msg:" + msgKey, false);
                cfg_.putEdge(handler, cfg_.exit());
                cfg_.putEdge(id, handler);
            } else {
                cfg_.expressionBroadcasts.push_back(id);
            }
            return;
        }
        int id = cfg_.addUniqueStmtNode(&b);
        setNodeAccess(id, b, true);
        if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait" ||
            op == "control_if" || op == "control_if_else") {
            visitSubstacks(b);
        }
    }
};

class InterproceduralCyclomaticComplexityExtractor : public MetricExtractor {
public:
    std::string name() const override { return "interprocedural_cyclomatic_complexity"; }

    double calculate(const Program& program) const override {
        int logicalOps = 0;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                walkScript(t, sid, [&](const Block& blk) {
                    if (!blk.shadow && (blk.opcode == "operator_and" || blk.opcode == "operator_or")) {
                        logicalOps++;
                    }
                });
            }
        }
        ProgramCfgBuilder pb(program);
        pb.build();
        const ScratchCfg& cfg = pb.cfg();
        double cfgComplexity = static_cast<double>(cfg.edgeCount() - cfg.nodeCount() + 2);
        return cfgComplexity + static_cast<double>(logicalOps);
    }

private:
    class ProgramCfgBuilder {
    public:
        explicit ProgramCfgBuilder(const Program& p) : program_(p) {}

        void build() {
            for (const auto& t : program_.targets) {
                currentTarget_ = &t;
                actorName_ = t.name;
                // ProcedureDefinitionList before ScriptList.
                for (const auto& sid : t.scripts) {
                    const Block* b = t.getBlock(sid);
                    if (!b || !isTopLevelScriptRoot(*b)) continue;
                    if (b->opcode == "procedures_definition") visitProcedure(*b);
                }
                for (const auto& sid : t.scripts) {
                    const Block* b = t.getBlock(sid);
                    if (!b || !isTopLevelScriptRoot(*b)) continue;
                    if (b->opcode == "procedures_definition") continue;
                    visitScript(*b);
                }
            }
            cfg_.addMissingEdgesToExit();
            cfg_.connectCustomBlockCalls();
            cfg_.connectBroadcastExpressions();
            cfg_.fixDetachedEntryExit();
        }

        const ScratchCfg& cfg() const { return cfg_; }

    private:
        const Program& program_;
        const Target* currentTarget_ = nullptr;
        std::string actorName_;
        ScratchCfg cfg_;
        int uniqueCalls_ = 0;

        bool isTimed(const std::string& op) const {
            static const std::set<std::string> timed = {
                "looks_sayforsecs", "looks_thinkforsecs", "sound_playuntildone",
                "event_broadcastandwait", "control_wait", "motion_glideto",
                "motion_glidesecstoxy", "sensing_askandwait"
            };
            return timed.count(op) > 0;
        }

        std::string normalizedProcCode(const Block& def) {
            const Block* proto = inputBlock(*currentTarget_, def, "custom_block");
            std::string s;
            if (proto && proto->hasMutation) s = proto->mutation.proccode;
            for (size_t pos = 0; (pos = s.find("%n", pos)) != std::string::npos;) {
                s.replace(pos, 2, "%s");
                pos += 2;
            }
            return s;
        }

        static std::string callProcCode(const Block& b) {
            std::string s = b.hasMutation ? b.mutation.proccode : std::string();
            for (size_t pos = 0; (pos = s.find("%n", pos)) != std::string::npos;) {
                s.replace(pos, 2, "%s");
                pos += 2;
            }
            return s;
        }

        void visitProcedure(const Block& def) {
            std::string procCode = normalizedProcCode(def);
            std::string procKey = "proc:" + actorName_ + ":" + procCode;
            int pnode = cfg_.nodeId(procKey, false);
            cfg_.setCurrent(pnode);
            if (!def.next.empty()) visitChain(def.next);
            cfg_.procEnds[procKey] = cfg_.current();
        }

        void visitScript(const Block& root) {
            if (isEventHatBlock(root)) {
                visitEvent(root);
                if (!root.next.empty()) visitChain(root.next);
            } else {
                visitChain(root.id);
            }
            cfg_.addEdgeToExit();
        }

        void visitEvent(const Block& b) {
            const std::string& op = b.opcode;
            if (op == "event_whenbackdropswitchesto") {
                cfg_.addUniqueEventNode(&b, false);
            } else if (op == "control_start_as_clone") {
                cfg_.addKeyedNode("clone:" + actorName_, &b, true);
            } else if (op == "event_whenbroadcastreceived") {
                std::string msg = fieldValue(b, "BROADCAST_OPTION");
                int id = cfg_.addKeyedNode("msg:str:" + msg, &b, false);
                cfg_.receivedMessages.push_back(id);
            } else {
                cfg_.addUniqueEventNode(&b, true);
            }
        }

        std::string literalInputMessageKey(const Input& in) const {
            if (!in.isLiteral) return std::string();
            if (in.literalType == 11 || in.literalType == 10) return "str:" + in.literalValue;
            return std::string();
        }

        void visitChain(const std::string& start) {
            std::string cur = start;
            std::unordered_set<std::string> seen;
            while (!cur.empty() && seen.insert(cur).second) {
                const Block* b = currentTarget_->getBlock(cur);
                if (!b) break;
                if (!b->shadow && !isMenuOpcode(b->opcode)) visitStmtBlock(*b);
                cur = b->next;
            }
        }

        void visitSubstacks(const Block& b) {
            for (const char* sn : {"SUBSTACK", "SUBSTACK2"}) {
                const Block* sub = inputBlock(*currentTarget_, b, sn);
                if (sub) visitChain(sub->id);
            }
        }

        void visitStmtBlock(const Block& b) {
            const std::string& op = b.opcode;
            if (isExprOpcode(op)) {
                cfg_.addUniqueStmtNode(&b);
                return;
            }
            if (op == "procedures_call") {
                int id = cfg_.addUniqueStmtNode(&b);
                std::string procKey = "proc:" + actorName_ + ":" + callProcCode(b);
                int pnode = cfg_.nodeId(procKey, false);
                cfg_.putEdge(id, pnode);
                int ret = cfg_.newUniqueNode("ret", false);
                cfg_.setCurrent(ret);
                cfg_.callRecs.push_back(ScratchCfg::CallRec{ret, procKey});
                return;
            }
            if (op == "control_forever") {
                int id = cfg_.addUniqueStmtNode(&b);
                visitSubstacks(b);
                cfg_.addEdgeFromCurrentTo(id);
                cfg_.addEdgeToExit();
                return;
            }
            if (op == "control_repeat") {
                int id = cfg_.addUniqueStmtNode(&b);
                visitSubstacks(b);
                cfg_.addEdgeFromCurrentTo(id);
                return;
            }
            if (op == "control_repeat_until" || op == "control_while") {
                int id = cfg_.addUniqueStmtNode(&b);
                visitSubstacks(b);
                cfg_.addEdgeFromCurrentTo(id);
                cfg_.addEdgeToExitNode(id);
                return;
            }
            if (op == "control_wait_until") {
                int id = cfg_.addUniqueStmtNode(&b);
                cfg_.addEdgeToExit();
                cfg_.setCurrent(id);
                return;
            }
            if (op == "control_if") {
                int id = cfg_.addUniqueStmtNode(&b);
                const Block* sub = inputBlock(*currentTarget_, b, "SUBSTACK");
                if (sub) visitChain(sub->id);
                cfg_.addCurrent(id);
                return;
            }
            if (op == "control_if_else") {
                int id = cfg_.addUniqueStmtNode(&b);
                const Block* thenSub = inputBlock(*currentTarget_, b, "SUBSTACK");
                if (thenSub) visitChain(thenSub->id);
                std::vector<int> endThen = cfg_.takeCurrent();
                cfg_.setCurrent(id);
                const Block* elseSub = inputBlock(*currentTarget_, b, "SUBSTACK2");
                if (elseSub) visitChain(elseSub->id);
                for (int n : endThen) cfg_.addCurrent(n);
                return;
            }
            if (op == "control_stop" || op == "control_delete_this_clone") {
                int id = cfg_.addUniqueStmtNode(&b);
                if (op == "control_stop") {
                    std::string so = fieldValue(b, "STOP_OPTION");
                    if (so.find("other scripts") != std::string::npos) return;
                }
                cfg_.addEdgeToExitNode(id);
                return;
            }
            if (op == "control_create_clone_of") {
                int id = cfg_.addUniqueStmtNode(&b);
                const Input* ip = inputPtr(b, "CLONE_OPTION");
                bool menuChoice = false;
                std::string cloneName;
                if (ip && ip->shadowType == 1 && !ip->blockId.empty()) {
                    const Block* mb = currentTarget_->getBlock(ip->blockId);
                    if (mb && (mb->shadow || isMenuOpcode(mb->opcode))) {
                        menuChoice = true;
                        cloneName = fieldValue(*mb, "CLONE_OPTION");
                    }
                }
                if (menuChoice) {
                    if (cloneName == "_myself_") cloneName = actorName_;
                    int handler = cfg_.nodeId("clone:" + cloneName, false);
                    cfg_.putEdge(handler, cfg_.exit());
                    cfg_.putEdge(id, handler);
                } else {
                    for (const auto& t : program_.targets) {
                        if (t.isStage) continue;
                        int handler = cfg_.nodeId("clone:" + t.name, false);
                        cfg_.putEdge(handler, cfg_.exit());
                        cfg_.putEdge(id, handler);
                    }
                }
                return;
            }
            if (op == "event_broadcast" || op == "event_broadcastandwait") {
                int id = cfg_.addUniqueStmtNode(&b);
                const Input* ip = inputPtr(b, "BROADCAST_INPUT");
                std::string msgKey;
                if (ip) msgKey = literalInputMessageKey(*ip);
                if (!msgKey.empty()) {
                    int handler = cfg_.nodeId("msg:" + msgKey, false);
                    cfg_.putEdge(handler, cfg_.exit());
                    cfg_.putEdge(id, handler);
                } else {
                    cfg_.expressionBroadcasts.push_back(id);
                }
                return;
            }
            cfg_.addUniqueStmtNode(&b);
        }
    };
};

// ---------------------------------------------------------------------------
// InterproceduralSliceCoverage (CFG + approximation of LitterBox PDG)
// ---------------------------------------------------------------------------

class InterproceduralSliceCoverageExtractor : public MetricExtractor {
public:
    std::string name() const override { return "interprocedural_slice_coverage"; }

    double calculate(const Program& program) const override {
        std::unordered_map<std::string, double> coverageMap;
        for (const auto& t : program.targets) {
            for (const auto& sid : t.scripts) {
                const Block* b = t.getBlock(sid);
                if (!b || !isTopLevelScriptRoot(*b)) continue;
                if (b->opcode == "procedures_definition") continue;
                ScratchCfgBuilder builder(program, t, true);
                builder.setActorName(t.name);
                builder.visitScript(*b);
                builder.finalize();
                computeScriptCoverage(builder.cfg(), coverageMap);
            }
        }
        if (coverageMap.empty()) return 0.0;
        double sum = 0.0;
        for (const auto& [k, v] : coverageMap) {
            (void)k;
            sum += v;
        }
        return sum / static_cast<double>(coverageMap.size());
    }

private:
    static void computeScriptCoverage(const ScratchCfg& cfg,
                                      std::unordered_map<std::string, double>& coverageMap) {
        const auto& nodes = cfg.nodes();
        const int n = static_cast<int>(nodes.size());
        // cfg.nodes() may contain unregistered tail nodes; restrict to registered.
        std::vector<int> allNodes;
        std::vector<int> stmtNodes;
        std::vector<int> nodeIndex(n, -1);
        for (int i = 0; i < n; ++i) {
            if (!nodes[i].registered) continue;
            nodeIndex[i] = static_cast<int>(allNodes.size());
            allNodes.push_back(i);
            if (nodes[i].isStmt) stmtNodes.push_back(i);
        }
        const int N = static_cast<int>(allNodes.size());
        if (N == 0) return;
        int entry = cfg.entry();
        int exit = cfg.exit();
        if (nodeIndex[entry] < 0) {
            nodeIndex[entry] = N; // shouldn't happen
        }
        if (nodeIndex[exit] < 0) {
            nodeIndex[exit] = N;
        }
        const int methodLength = static_cast<int>(stmtNodes.size());

        // Build adjacency (registered nodes only).
        std::vector<std::vector<int>> succ(N), pred(N);
        for (const auto& e : cfg.edges()) {
            int a = nodeIndex[e.first];
            int b = nodeIndex[e.second];
            if (a < 0 || b < 0 || a >= N || b >= N) continue;
            succ[a].push_back(b);
            pred[b].push_back(a);
        }
        for (int i = 0; i < N; ++i) {
            std::sort(succ[i].begin(), succ[i].end());
            succ[i].erase(std::unique(succ[i].begin(), succ[i].end()), succ[i].end());
            std::sort(pred[i].begin(), pred[i].end());
            pred[i].erase(std::unique(pred[i].begin(), pred[i].end()), pred[i].end());
        }
        int entryI = nodeIndex[entry];
        int exitI = nodeIndex[exit];

        // Collect defineables from all CFG nodes (uses + definitions).
        std::set<std::string> defineables;
        for (int i = 0; i < N; ++i) {
            for (const auto& u : nodes[allNodes[i]].uses) defineables.insert(u);
            for (const auto& d : nodes[allNodes[i]].defs) defineables.insert(d);
        }
        if (defineables.empty()) {
            return;
        }

        // Build PDG predecessor/successor sets.
        std::vector<std::set<int>> pdgSucc(N), pdgPred(N);

        // CDG using iterative postdominators.
        std::vector<std::set<int>> postdom(N);
        for (int i = 0; i < N; ++i) {
            if (i == exitI) postdom[i] = {i};
            else {
                for (int j = 0; j < N; ++j) postdom[i].insert(j);
            }
        }
        bool changed = true;
        int iter = 0;
        while (changed && iter++ < N * 4 + 16) {
            changed = false;
            for (int i = 0; i < N; ++i) {
                if (i == exitI) continue;
                std::set<int> np;
                if (succ[i].empty()) {
                    np.insert(i);
                } else {
                    bool first = true;
                    for (int s : succ[i]) {
                        if (first) { np = postdom[s]; first = false; }
                        else {
                            std::set<int> inter;
                            std::set_intersection(np.begin(), np.end(),
                                                  postdom[s].begin(), postdom[s].end(),
                                                  std::inserter(inter, inter.begin()));
                            np.swap(inter);
                        }
                    }
                    np.insert(i);
                }
                if (np != postdom[i]) {
                    postdom[i] = std::move(np);
                    changed = true;
                }
            }
        }
        // Immediate postdominator parent.
        std::vector<int> ipdom(N, -1);
        std::vector<size_t> pdsize(N, 0);
        for (int i = 0; i < N; ++i) pdsize[i] = postdom[i].size();
        for (int i = 0; i < N; ++i) {
            if (i == exitI) continue;
            int best = -1;
            size_t bestSize = 0;
            for (int p : postdom[i]) {
                if (p == i) continue;
                if (best == -1 || pdsize[p] > bestSize || (pdsize[p] == bestSize && p < best)) {
                    best = p;
                    bestSize = pdsize[p];
                }
            }
            ipdom[i] = best;
        }
        auto isPostdomAncestor = [&](int anc, int node) {
            if (anc == node) return true;
            int cur = node;
            int guard = 0;
            while (cur >= 0 && guard++ <= N) {
                if (cur == anc) return true;
                cur = ipdom[cur];
            }
            return false;
        };
        auto lcaPostdom = [&](int a, int b) {
            std::set<int> anc;
            int cur = a;
            int guard = 0;
            while (cur >= 0 && guard++ <= N) {
                anc.insert(cur);
                cur = ipdom[cur];
            }
            cur = b;
            guard = 0;
            while (cur >= 0 && guard++ <= N) {
                if (anc.count(cur)) return cur;
                cur = ipdom[cur];
            }
            return -1;
        };
        auto addPdgEdge = [&](int a, int b) {
            if (a < 0 || b < 0 || a >= N || b >= N) return;
            if (pdgSucc[a].insert(b).second) pdgPred[b].insert(a);
        };
        // Edges in S and control dependence edges.
        std::vector<int> cdgInDegree(N, 0);
        std::set<std::pair<int, int>> cdgEdges;
        for (int u = 0; u < N; ++u) {
            for (int v : succ[u]) {
                if (isPostdomAncestor(v, u)) continue; // v postdominates u
                int lca = lcaPostdom(u, v);
                int cur = v;
                int guard = 0;
                while (cur >= 0 && cur != lca && guard++ <= N) {
                    if (cdgEdges.insert({u, cur}).second) cdgInDegree[cur]++;
                    cur = ipdom[cur];
                }
                if (u == lca) {
                    if (cdgEdges.insert({u, lca}).second) cdgInDegree[lca]++;
                }
            }
        }
        for (const auto& e : cdgEdges) addPdgEdge(e.first, e.second);
        // Nodes with no control dependence get an edge from Entry (except CloneEventNode).
        for (int i = 0; i < N; ++i) {
            if (i == entryI) continue;
            if (cdgInDegree[i] == 0) {
                if (nodes[allNodes[i]].isCloneEvent) continue;
                addPdgEdge(entryI, i);
            }
        }

        // DDG via reaching definitions (forward may).
        struct Fact { int src; std::string key; };
        using FactSet = std::set<std::pair<int, std::string>>;
        std::vector<FactSet> rdIn(N), rdOut(N);
        bool rdChanged = true;
        iter = 0;
        while (rdChanged && iter++ < N * 8 + 32) {
            rdChanged = false;
            for (int i = 0; i < N; ++i) {
                FactSet inSet;
                for (int p : pred[i]) inSet.insert(rdOut[p].begin(), rdOut[p].end());
                if (inSet != rdIn[i]) { rdIn[i] = inSet; rdChanged = true; }
                FactSet out = inSet;
                const auto& defs = nodes[allNodes[i]].defs;
                if (!defs.empty()) {
                    for (auto it = out.begin(); it != out.end();) {
                        if (defs.count(it->second)) it = out.erase(it);
                        else ++it;
                    }
                    for (const auto& d : defs) out.insert({allNodes[i], d});
                }
                if (out != rdOut[i]) { rdOut[i] = out; rdChanged = true; }
            }
        }
        for (int i = 0; i < N; ++i) {
            const auto& uses = nodes[allNodes[i]].uses;
            if (uses.empty()) continue;
            for (const auto& [src, key] : rdIn[i]) {
                if (!uses.count(key)) continue;
                int sIdx = nodeIndex[src];
                if (sIdx >= 0) addPdgEdge(sIdx, i);
            }
        }

        // TDG: forward may propagation of Delays from TimedStmt nodes.
        std::vector<std::set<int>> delayIn(N), delayOut(N);
        bool dChanged = true;
        iter = 0;
        while (dChanged && iter++ < N * 8 + 32) {
            dChanged = false;
            for (int i = 0; i < N; ++i) {
                std::set<int> inSet;
                for (int p : pred[i]) inSet.insert(delayOut[p].begin(), delayOut[p].end());
                if (inSet != delayIn[i]) { delayIn[i] = inSet; dChanged = true; }
                std::set<int> out = inSet;
                if (nodes[allNodes[i]].timed) out.insert(allNodes[i]);
                if (out != delayOut[i]) { delayOut[i] = out; dChanged = true; }
            }
        }
        for (int i = 0; i < N; ++i) {
            for (int src : delayIn[i]) {
                int sIdx = nodeIndex[src];
                if (sIdx >= 0) addPdgEdge(sIdx, i);
            }
        }

        // SliceProfile.
        std::unordered_map<int, int> stmtNumber;
        int num = 0;
        for (int i = 0; i < N; ++i) {
            if (nodes[allNodes[i]].isStmt) stmtNumber[allNodes[i]] = num++;
        }
        auto backwardSlice = [&](int targetNode) {
            std::set<int> visited;
            std::vector<int> stack = {targetNode};
            while (!stack.empty()) {
                int u = stack.back();
                stack.pop_back();
                if (!visited.insert(u).second) continue;
                for (int p : pdgPred[u]) stack.push_back(p);
            }
            std::set<int> stmtSet;
            for (int u : visited) {
                if (nodes[allNodes[u]].isStmt) stmtSet.insert(allNodes[u]);
            }
            return stmtSet;
        };
        auto forwardSlice = [&](int sourceNode) {
            std::set<int> visited;
            std::vector<int> stack = {sourceNode};
            while (!stack.empty()) {
                int u = stack.back();
                stack.pop_back();
                if (!visited.insert(u).second) continue;
                for (int s : pdgSucc[u]) stack.push_back(s);
            }
            std::set<int> stmtSet;
            for (int u : visited) {
                if (nodes[allNodes[u]].isStmt) stmtSet.insert(allNodes[u]);
            }
            return stmtSet;
        };

        for (const auto& defKey : defineables) {
            std::set<int> ref, def;
            for (int i = 0; i < N; ++i) {
                if (!nodes[allNodes[i]].isStmt) continue;
                if (nodes[allNodes[i]].uses.count(defKey)) ref.insert(allNodes[i]);
                if (nodes[allNodes[i]].defs.count(defKey)) def.insert(allNodes[i]);
            }
            std::set<int> slice;
            int guard = 0;
            while ((!ref.empty() || !def.empty()) && guard++ < N * 4 + 16) {
                // Last referencing statement.
                int bwCriterion = -1;
                for (int s : ref) {
                    if (bwCriterion == -1 || stmtNumber[s] > stmtNumber[bwCriterion]) bwCriterion = s;
                }
                std::set<int> bwSlice;
                if (bwCriterion != -1) {
                    int idx = nodeIndex[bwCriterion];
                    if (idx >= 0) bwSlice = backwardSlice(idx);
                }
                std::set<int> unionDR = def;
                unionDR.insert(ref.begin(), ref.end());
                int fwCriterion = -1;
                if (bwSlice.empty()) {
                    for (int s : unionDR) {
                        if (fwCriterion == -1 || stmtNumber[s] < stmtNumber[fwCriterion]) fwCriterion = s;
                    }
                } else {
                    for (int s : unionDR) {
                        if (!bwSlice.count(s)) continue;
                        if (fwCriterion == -1 || stmtNumber[s] < stmtNumber[fwCriterion]) fwCriterion = s;
                    }
                }
                std::set<int> fwSlice;
                if (fwCriterion != -1) {
                    int idx = nodeIndex[fwCriterion];
                    if (idx >= 0) fwSlice = forwardSlice(idx);
                }
                std::set<int> unionSlice = bwSlice;
                unionSlice.insert(fwSlice.begin(), fwSlice.end());
                if (unionSlice.empty()) {
                    // Avoid infinite loop if a criterion cannot be sliced.
                    if (bwCriterion != -1) ref.erase(bwCriterion);
                    else if (fwCriterion != -1) def.erase(fwCriterion);
                    else break;
                    continue;
                }
                for (int u : unionSlice) {
                    ref.erase(u);
                    def.erase(u);
                    slice.insert(u);
                }
                bool progress = false;
                for (int u : unionSlice) {
                    (void)u;
                    progress = true;
                    break;
                }
                if (!progress) break;
            }
            double coverage = (methodLength > 0)
                                  ? static_cast<double>(slice.size()) / static_cast<double>(methodLength)
                                  : 0.0;
            auto it = coverageMap.find(defKey);
            if (it == coverageMap.end()) coverageMap.emplace(defKey, coverage);
            else it->second += coverage;
        }
    }
};

// ---------------------------------------------------------------------------
// MaxLineWidthCount (ScratchBlocks line renderer, matching ScratchBlocksVisitor)
// ---------------------------------------------------------------------------

class ScratchBlocksRenderer {
public:
    explicit ScratchBlocksRenderer(const Program& p) : program_(p) {}

    size_t maxWidth() const { return maxWidth_; }

    void renderProgram() {
        for (const auto& t : program_.targets) {
            renderTarget(t);
        }
    }

private:
    const Program& program_;
    size_t maxWidth_ = 0;

    void considerLine(const std::string& line) {
        maxWidth_ = std::max(maxWidth_, utf16Length(line));
    }

    void renderTarget(const Target& t) {
        // Procedure definitions first, then scripts (ActorDefinition order).
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || !isTopLevelScriptRoot(*b)) continue;
            if (b->opcode == "procedures_definition") renderProcedure(t, *b);
        }
        for (const auto& sid : t.scripts) {
            const Block* b = t.getBlock(sid);
            if (!b || !isTopLevelScriptRoot(*b)) continue;
            if (b->opcode == "procedures_definition") continue;
            if (isEventHatBlock(*b)) {
                considerLine(renderEventLine(t, *b));
                if (!b->next.empty()) renderChain(t, b->next);
            } else {
                renderChain(t, b->id);
            }
        }
    }

    std::string escape(const std::string& s) const { return escapeBrackets(s); }

    std::string renderProcedure(const Target& t, const Block& def) {
        const Block* proto = inputBlock(t, def, "custom_block");
        std::string proc = proto && proto->hasMutation ? proto->mutation.proccode : std::string();
        proc = escape(proc);
        std::vector<std::string> names;
        std::vector<std::string> defaults;
        if (proto && proto->hasMutation) {
            names = proto->mutation.argumentNames;
            defaults = proto->mutation.argumentDefaults;
        }
        for (size_t i = 0; i < names.size(); ++i) {
            std::string disp = paramDisplay(t, def, proto, i, names[i], defaults);
            size_t pos = proc.find('%');
            if (pos == std::string::npos) break;
            proc = proc.substr(0, pos) + disp + proc.substr(pos + 2);
        }
        std::string line = "define " + proc;
        considerLine(line);
        if (!def.next.empty()) renderChain(t, def.next);
        return line;
    }

    std::string paramDisplay(const Target& t, const Block& def, const Block* proto,
                             size_t idx, const std::string& name, const std::vector<std::string>& defaults) {
        (void)def;
        bool boolean = false;
        if (proto && proto->hasMutation && idx < proto->mutation.argumentIds.size()) {
            const std::string& aid = proto->mutation.argumentIds[idx];
            auto it = proto->inputs.find(aid);
            if (it != proto->inputs.end() && !it->second.blockId.empty()) {
                const Block* shadow = t.getBlock(it->second.blockId);
                if (shadow && shadow->opcode == "argument_reporter_boolean") boolean = true;
            }
        } else if (idx < defaults.size()) {
            std::string d = toLower(defaults[idx]);
            if (d == "true" || d == "false") boolean = true;
        }
        if (boolean) return "<" + escape(name) + ">";
        return "[" + escape(name) + "]";
    }

    std::string renderEventLine(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        if (op == "event_whenflagclicked") return "when green flag clicked";
        if (op == "event_whenthisspriteclicked") return "when this sprite clicked";
        if (op == "event_whenstageclicked") return "when stage clicked";
        if (op == "event_whenkeypressed") {
            return "when [" + keyDisplay(fieldValue(b, "KEY_OPTION")) + " v] key pressed";
        }
        if (op == "control_start_as_clone") return "when I start as a clone";
        if (op == "event_whenbroadcastreceived") {
            return "when I receive [" + escape(fieldValue(b, "BROADCAST_OPTION")) + " v]";
        }
        if (op == "event_whenbackdropswitchesto") {
            std::string v = fieldValue(b, "BACKDROP");
            if (v.empty()) v = fieldValue(b, "BACKDROP_OPTION");
            return "when backdrop switches to [" + escape(v) + " v]";
        }
        if (op == "event_whengreaterthan") {
            std::string attr = toLower(fieldValue(b, "WHENGREATERTHANMENU"));
            return "when [" + attr + " v] > " + renderInput(t, b, "VALUE", Mode::Num);
        }
        if (op == "videoSensing_whenMotionGreaterThan") {
            return "when video motion > " + renderInput(t, b, "REFERENCE", Mode::Num) + " :: video";
        }
        if (op == "event_whenbackdropswitchesto") return "when backdrop switches to";
        return op;
    }

    std::string keyDisplay(const std::string& v) const {
        if (v == "space") return "space";
        if (v == "up arrow") return "up arrow";
        if (v == "down arrow") return "down arrow";
        if (v == "left arrow") return "left arrow";
        if (v == "right arrow") return "right arrow";
        if (v == "any") return "any";
        if (v.empty()) return "0";
        return v.substr(0, 1);
    }

    enum class Mode { Any, Num, Str, Bool };

    std::string renderInput(const Target& t, const Block& parent, const std::string& name,
                            Mode mode, bool wrapQualified = false) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) {
            if (mode == Mode::Bool) return "<>";
            if (mode == Mode::Str) return "[]";
            if (mode == Mode::Num) return "()";
            return "";
        }
        if (ip->isLiteral) {
            if (mode == Mode::Str && (ip->literalType == 12 || ip->literalType == 13)) {
                return "(" + renderLiteral(*ip, mode, false) + ")";
            }
            return renderLiteral(*ip, mode, wrapQualified);
        }
        if (ip->blockId.empty()) {
            if (mode == Mode::Bool) return "<>";
            if (mode == Mode::Str) return "[]";
            if (mode == Mode::Num) return "()";
            return "";
        }
        const Block* b = t.getBlock(ip->blockId);
        if (!b) return "";
        if (b->shadow || isMenuOpcode(b->opcode)) {
            return renderMenuValue(*b, mode, wrapQualified);
        }
        if (mode == Mode::Str && (b->opcode == "data_variable" || b->opcode == "data_listcontents")) {
            // StringExprConverter wraps non-string expressions in AsString; ScratchBlocks
            // renders AsString(Qualified) with one pair of parentheses.
            return "(" + renderExprBlock(t, *b, false) + ")";
        }
        if (mode == Mode::Num && (b->opcode == "data_variable" || b->opcode == "data_listcontents")) {
            return renderExprBlock(t, *b, true);
        }
        return renderExprBlock(t, *b, wrapQualified);
    }

    std::string renderLiteral(const Input& in, Mode mode, bool wrapQualified) {
        const int typ = in.literalType;
        const std::string& val = in.literalValue;
        if (typ >= 4 && typ <= 8) {
            if (mode == Mode::Str) {
                double d = 0.0;
                if (parseDoubleFull(val, d)) return "(" + numberDisplay(val) + ")";
                return "[" + escape(val) + "]";
            }
            double d = 0.0;
            if (parseDoubleFull(val, d)) return "(" + numberDisplay(val) + ")";
            return "[" + escape(val) + "]";
        }
        if (typ == 10) {
            if (mode == Mode::Str) return "[" + escape(val) + "]";
            double d = 0.0;
            if (parseDoubleFull(val, d)) return "(" + numberDisplay(val) + ")";
            return "[" + escape(val) + "]";
        }
        if (typ == 9) {
            std::string c = toLower(val);
            if (!c.empty() && c[0] == '#') return "[" + c + "]";
            return "[#" + c + "]";
        }
        if (typ == 11) {
            if (mode == Mode::Str) return "[" + escape(val) + "]";
            return "(" + escape(val) + " v)";
        }
        if (typ == 12) {
            std::string n = val;
            if (isNumberLike(val)) n += " :: variables";
            if (wrapQualified || mode == Mode::Num) return "(" + n + ")";
            return n;
        }
        if (typ == 13) {
            std::string out = val;
            if (isNumberLike(val)) out += " :: list";
            if (wrapQualified || mode == Mode::Num) out = "(" + out + " :: list)";
            return out;
        }
        return "[" + escape(val) + "]";
    }

    std::string renderMenuValue(const Block& menu, Mode mode, bool wrapQualified) {
        const std::string& op = menu.opcode;
        if (op == "math_number" || op == "text") {
            return "(" + numberDisplay(fieldValue(menu, "NUM")) + ")";
        }
        if (op == "colour_picker") {
            std::string c = toLower(fieldValue(menu, "COLOUR"));
            if (!c.empty() && c[0] == '#') return "[" + c + "]";
            return "[#" + c + "]";
        }
        if (op.find("touchingobjectmenu") != std::string::npos) {
            std::string v = fieldValue(menu, "TOUCHINGOBJECTMENU");
            if (v == "_mouse_") return "(mouse-pointer v)";
            if (v == "_edge_") return "(edge v)";
            return "(" + escape(v) + " v)";
        }
        if (op.find("distancetomenu") != std::string::npos ||
            op.find("goto_menu") != std::string::npos ||
            op.find("glideto_menu") != std::string::npos ||
            op.find("pointtowards_menu") != std::string::npos) {
            std::string v = fieldValue(menu, "DISTANCETOMENU");
            if (v.empty()) v = fieldValue(menu, "TO");
            if (v.empty()) v = fieldValue(menu, "TOWARDS");
            if (v == "_mouse_") return "(mouse-pointer v)";
            if (v == "_random_") return "(random position v)";
            return "(" + escape(v) + " v)";
        }
        if (op.find("keyoptions") != std::string::npos) {
            return "(" + keyDisplay(fieldValue(menu, "KEY_OPTION")) + " v)";
        }
        if (op.find("sensing_of_object_menu") != std::string::npos) {
            std::string v = fieldValue(menu, "OBJECT");
            if (v == "_stage_") v = "Stage";
            return "(" + escape(v) + " v)";
        }
        if (op.find("create_clone_of_menu") != std::string::npos) {
            std::string v = fieldValue(menu, "CLONE_OPTION");
            if (v == "_myself_") return "(myself v)";
            return "(" + escape(v) + " v)";
        }
        if (op.find("costume") != std::string::npos && op.find("menu") != std::string::npos) {
            return "(" + escape(fieldValue(menu, "COSTUME")) + " v)";
        }
        if (op == "looks_backdrops" || (op.find("backdrop") != std::string::npos && op.find("menu") != std::string::npos)) {
            std::string v = fieldValue(menu, "BACKDROP");
            if (v == "next backdrop") return "(next backdrop v)";
            if (v == "previous backdrop") return "(previous backdrop v)";
            if (v == "random backdrop") return "(random backdrop v)";
            return "(" + escape(v) + " v)";
        }
        if (op.find("sounds_menu") != std::string::npos) {
            std::string v = fieldValue(menu, "SOUND_MENU");
            if (v.empty()) v = fieldValue(menu, "SOUND");
            return "(" + escape(v) + " v)";
        }
        if (mode == Mode::Bool) return "<>";
        if (mode == Mode::Str) return "[]";
        if (mode == Mode::Num) return "()";
        (void)wrapQualified;
        return "";
    }

    std::string renderCondition(const Target& t, const Block& parent, const std::string& name) {
        return renderInput(t, parent, name, Mode::Bool, false);
    }

    std::string renderPositionInput(const Target& t, const Block& parent, const std::string& name) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) return "";
        if (ip->isLiteral) return renderLiteral(*ip, Mode::Str, false);
        if (!ip->blockId.empty()) {
            const Block* b = t.getBlock(ip->blockId);
            if (!b) return "";
            if (b->shadow || isMenuOpcode(b->opcode)) return renderMenuValue(*b, Mode::Str, false);
            if (b->opcode == "data_variable" || b->opcode == "data_listcontents") {
                return "(" + renderExprBlock(t, *b, false) + ")";
            }
            return renderExprBlock(t, *b, false);
        }
        return "";
    }

    std::string renderedQualifiedExpr(const Target& t, const Block& parent, const std::string& name) {
        const Input* ip = inputPtr(parent, name);
        if (!ip) return "";
        if (ip->isLiteral) return renderLiteral(*ip, Mode::Any, true);
        if (!ip->blockId.empty()) {
            const Block* b = t.getBlock(ip->blockId);
            if (!b) return "";
            if (b->shadow || isMenuOpcode(b->opcode)) return renderMenuValue(*b, Mode::Any, true);
            if (b->opcode == "data_variable" || b->opcode == "data_listcontents") {
                if (b->opcode == "data_variable") return "(" + fieldValue(*b, "VARIABLE") + ")";
                std::string ln = fieldValue(*b, "LIST");
                if (isNumberLike(ln)) ln += " :: list";
                return "(" + ln + " :: list)";
            }
            return renderExprBlock(t, *b, false);
        }
        return "";
    }

    std::string renderExprBlock(const Target& t, const Block& b, bool wrapQualified) {
        if (b.shadow || isMenuOpcode(b.opcode)) return renderMenuValue(b, Mode::Any, wrapQualified);
        const std::string& op = b.opcode;
        if (op == "data_variable") {
            std::string n = fieldValue(b, "VARIABLE");
            if (isNumberLike(n)) n += " :: variables";
            return wrapQualified ? "(" + n + ")" : n;
        }
        if (op == "data_listcontents") {
            std::string n = fieldValue(b, "LIST");
            if (isNumberLike(n)) n += " :: list";
            if (wrapQualified) n = "(" + n + " :: list)";
            return n;
        }
        if (op == "argument_reporter_boolean") return "<" + fieldValue(b, "VALUE") + ">";
        if (op == "argument_reporter_string_number") return "(" + fieldValue(b, "VALUE") + ")";
        if (op == "operator_add" || op == "operator_subtract" || op == "operator_multiply" ||
            op == "operator_divide") {
            const char* sym = op == "operator_add" ? " + " :
                              op == "operator_subtract" ? " - " :
                              op == "operator_multiply" ? " * " : " / ";
            return "(" + renderInput(t, b, "NUM1", Mode::Num) + sym +
                   renderInput(t, b, "NUM2", Mode::Num) + ")";
        }
        if (op == "operator_mod") {
            return "(" + renderInput(t, b, "NUM1", Mode::Num) + " mod " +
                   renderInput(t, b, "NUM2", Mode::Num) + ")";
        }
        if (op == "operator_random") {
            return "(pick random " + renderInput(t, b, "FROM", Mode::Num) + " to " +
                   renderInput(t, b, "TO", Mode::Num) + ")";
        }
        if (op == "operator_round") {
            return "(round " + renderInput(t, b, "NUM", Mode::Num) + ")";
        }
        if (op == "operator_mathop") {
            return "([" + fieldValue(b, "OPERATOR") + " v] of " +
                   renderInput(t, b, "NUM", Mode::Num) + ")";
        }
        if (op == "operator_gt") {
            return "<" + renderedQualifiedExpr(t, b, "OPERAND1") + " > " +
                   renderedQualifiedExpr(t, b, "OPERAND2") + ">";
        }
        if (op == "operator_lt") {
            return "<" + renderedQualifiedExpr(t, b, "OPERAND1") + " < " +
                   renderedQualifiedExpr(t, b, "OPERAND2") + ">";
        }
        if (op == "operator_equals") {
            return "<" + renderedQualifiedExpr(t, b, "OPERAND1") + " = " +
                   renderedQualifiedExpr(t, b, "OPERAND2") + ">";
        }
        if (op == "operator_and") {
            return "<" + renderCondition(t, b, "OPERAND1") + " and " +
                   renderCondition(t, b, "OPERAND2") + ">";
        }
        if (op == "operator_or") {
            return "<" + renderCondition(t, b, "OPERAND1") + " or " +
                   renderCondition(t, b, "OPERAND2") + ">";
        }
        if (op == "operator_not") {
            return "<not " + renderCondition(t, b, "OPERAND") + ">";
        }
        if (op == "operator_contains") {
            return "<" + renderInput(t, b, "STRING1", Mode::Str) + " contains " +
                   renderInput(t, b, "STRING2", Mode::Str) + "?>";
        }
        if (op == "operator_join") {
            return "(join " + renderInput(t, b, "STRING1", Mode::Str) +
                   renderInput(t, b, "STRING2", Mode::Str) + ")";
        }
        if (op == "operator_letter_of") {
            return "(letter " + renderInput(t, b, "LETTER", Mode::Num) + " of " +
                   renderInput(t, b, "STRING", Mode::Str) + ")";
        }
        if (op == "operator_length") {
            return "(length of " + renderInput(t, b, "STRING", Mode::Str) + ")";
        }
        if (op == "sensing_touchingobject") return "<touching " + touchableInput(t, b, "TOUCHINGOBJECTMENU") + " ?>";
        if (op == "sensing_touchingcolor") return "<touching color " + colorInput(t, b, "COLOR") + " ?>";
        if (op == "sensing_coloristouchingcolor") {
            return "<color " + colorInput(t, b, "COLOR") + " is touching " + colorInput(t, b, "COLOR2") + " ?>";
        }
        if (op == "sensing_keypressed") {
            std::string key = keyInput(t, b, "KEY_OPTION");
            return "<key " + key + " pressed?>";
        }
        if (op == "sensing_distanceto") {
            return "(distance to " + renderPositionInput(t, b, "DISTANCETOMENU") + ")";
        }
        if (op == "sensing_of") {
            std::string prop = fieldValue(b, "PROPERTY");
            return "([" + escape(prop) + " v] of " + renderPositionInput(t, b, "OBJECT") + ")";
        }
        if (op == "sensing_current") {
            return "(current (" + toLower(fieldValue(b, "CURRENTMENU")) + " v))";
        }
        if (op == "motion_xposition") return "(x position)";
        if (op == "motion_yposition") return "(y position)";
        if (op == "motion_direction") return "(direction)";
        if (op == "looks_size") return "(size)";
        if (op == "sound_volume") return "(volume)";
        if (op == "sensing_timer") return "(timer)";
        if (op == "sensing_answer") return "(answer)";
        if (op == "sensing_mousedown") return "<mouse down?>";
        if (op == "sensing_mousex") return "(mouse x)";
        if (op == "sensing_mousey") return "(mouse y)";
        if (op == "sensing_loudness") return "(loudness)";
        if (op == "sensing_dayssince2000") return "(days since 2000)";
        if (op == "sensing_username") return "(username)";
        if (op == "looks_costumenumbername") {
            return "(costume [" + fieldValue(b, "NUMBER_NAME", "number") + " v])";
        }
        if (op == "looks_backdropnumbername") {
            return "(backdrop [" + fieldValue(b, "NUMBER_NAME", "number") + " v])";
        }
        if (op == "data_itemoflist") {
            return "(item " + renderInput(t, b, "INDEX", Mode::Num) + " of [" +
                   fieldValue(b, "LIST") + " v])";
        }
        if (op == "data_itemnumoflist") {
            return "(item # of " + renderInput(t, b, "ITEM", Mode::Str) + " in [" +
                   fieldValue(b, "LIST") + " v])";
        }
        if (op == "data_lengthoflist") {
            return "(length of [" + fieldValue(b, "LIST") + " v])";
        }
        if (op == "data_listcontainsitem") {
            return "<[" + fieldValue(b, "LIST") + " v] contains " +
                   renderInput(t, b, "ITEM", Mode::Str) + " ?>";
        }
        // Fallback
        return op;
    }

    std::string touchableInput(const Target& t, const Block& b, const std::string& name) {
        const Input* ip = inputPtr(b, name);
        if (!ip) return "";
        if (ip->isLiteral) return renderLiteral(*ip, Mode::Any, false);
        if (!ip->blockId.empty()) {
            const Block* mb = t.getBlock(ip->blockId);
            if (!mb) return "";
            if (mb->shadow || isMenuOpcode(mb->opcode)) return renderMenuValue(*mb, Mode::Any, false);
            return renderExprBlock(t, *mb, false);
        }
        return "";
    }

    std::string colorInput(const Target& t, const Block& b, const std::string& name) {
        const Input* ip = inputPtr(b, name);
        if (!ip) return "";
        if (ip->isLiteral) {
            if (ip->literalType == 9) {
                std::string c = toLower(ip->literalValue);
                if (!c.empty() && c[0] == '#') return "[" + c + "]";
                return "[#" + c + "]";
            }
            return renderLiteral(*ip, Mode::Num, false);
        }
        if (!ip->blockId.empty()) {
            const Block* mb = t.getBlock(ip->blockId);
            if (!mb) return "";
            if (mb->shadow || isMenuOpcode(mb->opcode)) return renderMenuValue(*mb, Mode::Any, false);
            return renderExprBlock(t, *mb, false);
        }
        return "";
    }

    std::string keyInput(const Target& t, const Block& b, const std::string& name) {
        const Input* ip = inputPtr(b, name);
        if (!ip) return "(space v)";
        if (ip->isLiteral) {
            if (ip->literalType == 10) return "(" + keyDisplay(ip->literalValue) + " v)";
            return renderLiteral(*ip, Mode::Num, false);
        }
        if (!ip->blockId.empty()) {
            const Block* mb = t.getBlock(ip->blockId);
            if (!mb) return "";
            if (mb->shadow || isMenuOpcode(mb->opcode)) return renderMenuValue(*mb, Mode::Any, false);
            return renderExprBlock(t, *mb, false);
        }
        return "";
    }

    std::string messageInput(const Target& t, const Block& b) {
        const Input* ip = inputPtr(b, "BROADCAST_INPUT");
        if (!ip) return "";
        if (ip->isLiteral) {
            if (ip->literalType == 11 || ip->literalType == 10) {
                return "(" + escape(ip->literalValue) + " v)";
            }
            return renderLiteral(*ip, Mode::Any, false);
        }
        if (!ip->blockId.empty()) {
            const Block* mb = t.getBlock(ip->blockId);
            if (!mb) return "";
            if (mb->opcode == "data_variable") {
                return "(" + fieldValue(*mb, "VARIABLE") + ")";
            }
            return renderExprBlock(t, *mb, false);
        }
        return "";
    }

    std::string choiceInput(const Target& t, const Block& b, const std::string& name,
                            const std::string& fieldName, bool isBackdrop) {
        const Input* ip = inputPtr(b, name);
        if (!ip) return "";
        auto renderChoiceName = [&](const std::string& v) {
            if (isBackdrop) {
                if (v == "next backdrop") return std::string("(next backdrop v)");
                if (v == "previous backdrop") return std::string("(previous backdrop v)");
                if (v == "random backdrop") return std::string("(random backdrop v)");
            }
            std::string n = v;
            if (n == "_stage_") n = "Stage";
            return "(" + escape(n) + " v)";
        };
        if (ip->isLiteral) {
            if (ip->literalType == 10 || ip->literalType == 11) return renderChoiceName(ip->literalValue);
            return renderLiteral(*ip, Mode::Any, false);
        }
        if (!ip->blockId.empty()) {
            const Block* mb = t.getBlock(ip->blockId);
            if (!mb) return "";
            if (mb->shadow || isMenuOpcode(mb->opcode)) {
                return renderChoiceName(fieldValue(*mb, fieldName));
            }
            if (mb->opcode == "data_variable") {
                return "(" + fieldValue(*mb, "VARIABLE") + ")";
            }
            return renderExprBlock(t, *mb, false);
        }
        return "";
    }

    std::string cloneChoice(const Target& t, const Block& b) {
        const Input* ip = inputPtr(b, "CLONE_OPTION");
        if (!ip) return "";
        if (ip->isLiteral) {
            if (ip->literalType == 10) return "(" + escape(ip->literalValue) + " v)";
            if (ip->literalType == 12) return "(" + ip->literalValue + ")";
            return renderLiteral(*ip, Mode::Any, false);
        }
        if (!ip->blockId.empty()) {
            const Block* mb = t.getBlock(ip->blockId);
            if (!mb) return "";
            if (mb->shadow || isMenuOpcode(mb->opcode)) {
                std::string v = fieldValue(*mb, "CLONE_OPTION");
                if (v == "_myself_") return "(myself v)";
                return "(" + escape(v) + " v)";
            }
            if (mb->opcode == "data_variable") return "(" + fieldValue(*mb, "VARIABLE") + ")";
            return renderExprBlock(t, *mb, false);
        }
        return "";
    }

    std::string renderStmtLine(const Target& t, const Block& b) {
        const std::string& op = b.opcode;
        // Events
        if (isEventHatBlock(b)) return renderEventLine(t, b);

        // Motion
        if (op == "motion_movesteps") return "move " + renderInput(t, b, "STEPS", Mode::Num) + " steps";
        if (op == "motion_turnright") return "turn right " + renderInput(t, b, "DEGREES", Mode::Num) + " degrees";
        if (op == "motion_turnleft") return "turn left " + renderInput(t, b, "DEGREES", Mode::Num) + " degrees";
        if (op == "motion_goto") return "go to " + renderPositionInput(t, b, "TO");
        if (op == "motion_gotoxy") {
            return "go to x: " + renderInput(t, b, "X", Mode::Num) + " y: " +
                   renderInput(t, b, "Y", Mode::Num);
        }
        if (op == "motion_glideto") {
            return "glide " + renderInput(t, b, "SECS", Mode::Num) + " secs to " +
                   renderPositionInput(t, b, "TO");
        }
        if (op == "motion_glidesecstoxy") {
            return "glide " + renderInput(t, b, "SECS", Mode::Num) + " secs to x: " +
                   renderInput(t, b, "X", Mode::Num) + " y: " + renderInput(t, b, "Y", Mode::Num);
        }
        if (op == "motion_pointindirection") return "point in direction " + renderInput(t, b, "DIRECTION", Mode::Num);
        if (op == "motion_pointtowards") return "point towards " + renderPositionInput(t, b, "TOWARDS");
        if (op == "motion_changexby") return "change x by " + renderInput(t, b, "DX", Mode::Num);
        if (op == "motion_setx") return "set x to " + renderInput(t, b, "X", Mode::Num);
        if (op == "motion_changeyby") return "change y by " + renderInput(t, b, "DY", Mode::Num);
        if (op == "motion_sety") return "set y to " + renderInput(t, b, "Y", Mode::Num);
        if (op == "motion_ifonedgebounce") return "if on edge, bounce";
        if (op == "motion_setrotationstyle") {
            return "set rotation style [" + fieldValue(b, "STYLE") + " v]";
        }
        // Looks
        if (op == "looks_sayforsecs") {
            return "say " + renderInput(t, b, "MESSAGE", Mode::Str) + " for " +
                   renderInput(t, b, "SECS", Mode::Num) + " seconds";
        }
        if (op == "looks_say") return "say " + renderInput(t, b, "MESSAGE", Mode::Str);
        if (op == "looks_thinkforsecs") {
            return "think " + renderInput(t, b, "MESSAGE", Mode::Str) + " for " +
                   renderInput(t, b, "SECS", Mode::Num) + " seconds";
        }
        if (op == "looks_think") return "think " + renderInput(t, b, "MESSAGE", Mode::Str);
        if (op == "looks_switchcostumeto") {
            return "switch costume to " + choiceInput(t, b, "COSTUME", "COSTUME", false);
        }
        if (op == "looks_nextcostume") return "next costume";
        if (op == "looks_switchbackdropto") {
            return "switch backdrop to " + choiceInput(t, b, "BACKDROP", "BACKDROP", true);
        }
        if (op == "looks_switchbackdroptoandwait") {
            return "switch backdrop to " + choiceInput(t, b, "BACKDROP", "BACKDROP", true) + " and wait";
        }
        if (op == "looks_nextbackdrop") return "next backdrop";
        if (op == "looks_changesizeby") return "change size by " + renderInput(t, b, "CHANGE", Mode::Num);
        if (op == "looks_setsizeto") return "set size to " + renderInput(t, b, "SIZE", Mode::Num) + " %";
        if (op == "looks_changeeffectby") {
            return "change [" + fieldValue(b, "EFFECT") + " v] effect by " +
                   renderInput(t, b, "CHANGE", Mode::Num);
        }
        if (op == "looks_seteffectto") {
            return "set [" + fieldValue(b, "EFFECT") + " v] effect to " +
                   renderInput(t, b, "VALUE", Mode::Num);
        }
        if (op == "looks_cleargraphiceffects") return "clear graphic effects";
        if (op == "looks_show") return "show";
        if (op == "looks_hide") return "hide";
        if (op == "looks_gotofrontback") return "go to [" + fieldValue(b, "FRONT_BACK") + " v] layer";
        if (op == "looks_goforwardbackwardlayers") {
            return "go [" + fieldValue(b, "FORWARD_BACKWARD") + " v] " +
                   renderInput(t, b, "NUM", Mode::Num) + " layers";
        }
        // Sound
        if (op == "sound_playuntildone") {
            return "play sound " + choiceInput(t, b, "SOUND_MENU", "SOUND_MENU", false) + " until done";
        }
        if (op == "sound_play") {
            return "start sound " + choiceInput(t, b, "SOUND_MENU", "SOUND_MENU", false);
        }
        if (op == "sound_stopallsounds") return "stop all sounds";
        if (op == "sound_changeeffectby") {
            return "change [" + fieldValue(b, "EFFECT") + " v] effect by " +
                   renderInput(t, b, "VALUE", Mode::Num);
        }
        if (op == "sound_seteffectto") {
            return "set [" + fieldValue(b, "EFFECT") + " v] effect to " +
                   renderInput(t, b, "VALUE", Mode::Num);
        }
        if (op == "sound_cleareffects") return "clear sound effects";
        if (op == "sound_changevolumeby") return "change volume by " + renderInput(t, b, "VOLUME", Mode::Num);
        if (op == "sound_setvolumeto") return "set volume to " + renderInput(t, b, "VOLUME", Mode::Num) + " %";
        // Events
        if (op == "event_broadcast") return "broadcast " + messageInput(t, b);
        if (op == "event_broadcastandwait") return "broadcast " + messageInput(t, b) + " and wait";
        // Control
        if (op == "control_wait") return "wait " + renderInput(t, b, "DURATION", Mode::Num) + " seconds";
        if (op == "control_wait_until") return "wait until " + renderCondition(t, b, "CONDITION");
        if (op == "control_stop") {
            std::string so = fieldValue(b, "STOP_OPTION");
            if (so == "this script") return "stop [this script v]";
            if (so == "all") return "stop [all v]";
            return "stop [other scripts in sprite v]";
        }
        if (op == "looks_switchbackdroptoandwait") return "switch backdrop to";
        if (op == "control_repeat") return "repeat " + renderInput(t, b, "TIMES", Mode::Num);
        if (op == "control_repeat_until") return "repeat until " + renderCondition(t, b, "CONDITION");
        if (op == "control_forever") return "forever";
        if (op == "control_if") return "if " + renderCondition(t, b, "CONDITION") + " then";
        if (op == "control_if_else") return "if " + renderCondition(t, b, "CONDITION") + " then";
        if (op == "control_create_clone_of") return "create clone of " + cloneChoice(t, b);
        if (op == "control_delete_this_clone") return "delete this clone";
        // Sensing
        if (op == "sensing_askandwait") {
            return "ask " + renderInput(t, b, "QUESTION", Mode::Str) + " and wait";
        }
        if (op == "sensing_setdragmode") {
            return "set drag mode [" + fieldValue(b, "DRAG_MODE") + " v]";
        }
        if (op == "sensing_resettimer") return "reset timer";
        // Variables
        if (op == "data_setvariableto") {
            return "set [" + fieldValue(b, "VARIABLE") + " v] to " +
                   renderedQualifiedExpr(t, b, "VALUE");
        }
        if (op == "data_changevariableby") {
            return "change [" + fieldValue(b, "VARIABLE") + " v] by " +
                   renderedQualifiedExpr(t, b, "VALUE");
        }
        if (op == "data_showvariable") return "show variable [" + fieldValue(b, "VARIABLE") + " v]";
        if (op == "data_hidevariable") return "hide variable [" + fieldValue(b, "VARIABLE") + " v]";
        if (op == "data_addtolist") {
            return "add " + renderInput(t, b, "ITEM", Mode::Str) + " to [" + fieldValue(b, "LIST") + " v]";
        }
        if (op == "data_deleteoflist") {
            return "delete " + renderInput(t, b, "INDEX", Mode::Num) + " of [" + fieldValue(b, "LIST") + " v]";
        }
        if (op == "data_deletealloflist") return "delete all of [" + fieldValue(b, "LIST") + " v]";
        if (op == "data_insertatlist") {
            return "insert " + renderInput(t, b, "ITEM", Mode::Str) + " at " +
                   renderInput(t, b, "INDEX", Mode::Num) + " of [" + fieldValue(b, "LIST") + " v]";
        }
        if (op == "data_replaceitemoflist") {
            return "replace item " + renderInput(t, b, "INDEX", Mode::Num) + " of [" +
                   fieldValue(b, "LIST") + " v] with " + renderInput(t, b, "ITEM", Mode::Str);
        }
        if (op == "data_showlist") return "show list [" + fieldValue(b, "LIST") + " v]";
        if (op == "data_hidelist") return "hide list [" + fieldValue(b, "LIST") + " v]";
        // Pen
        if (op == "pen_clear") return "erase all";
        if (op == "pen_stamp") return "stamp";
        if (op == "pen_penDown") return "pen down";
        if (op == "pen_penUp") return "pen up";
        if (op == "pen_setPenColorToColor") {
            return "set pen color to " + colorInput(t, b, "COLOR");
        }
        if (op == "pen_changePenSizeBy") return "change pen size by " + renderInput(t, b, "SIZE", Mode::Num);
        if (op == "pen_setPenSizeTo") return "set pen size to " + renderInput(t, b, "SIZE", Mode::Num);
        // Procedures
        if (op == "procedures_call") return renderCallLine(t, b);
        // Expression statement
        if (isExprOpcode(op)) return renderedExprStmt(t, b);
        // Extensions / fallback
        if (startsWith(op, "text2speech_")) {
            if (op == "text2speech_speakAndWait") {
                return "speak " + renderInput(t, b, "WORDS", Mode::Str) + " :: tts";
            }
            if (op == "text2speech_setVoice") {
                return "set voice to ( " + renderInput(t, b, "VOICE", Mode::Str) + " v) :: tts";
            }
            if (op == "text2speech_setLanguage") {
                return "set language to ( " + renderInput(t, b, "LANGUAGE", Mode::Str) + " v) :: tts";
            }
            return op;
        }
        // Generic fallback: opcode with inputs.
        std::string line = op;
        for (const auto& [iname, in] : b.inputs) {
            if (iname == "SUBSTACK" || iname == "SUBSTACK2") continue;
            (void)in;
            line += " " + iname;
        }
        return line;
    }

    std::string renderedExprStmt(const Target& t, const Block& b) {
        (void)t;
        if (b.opcode == "data_variable") {
            std::string n = fieldValue(b, "VARIABLE");
            if (isNumberLike(n)) n += " :: variables";
            return "(" + n + ")";
        }
        if (b.opcode == "data_listcontents") {
            std::string n = fieldValue(b, "LIST");
            if (isNumberLike(n)) n += " :: list";
            return "(" + n + " :: list)";
        }
        return renderExprBlock(t, b, false);
    }

    std::string renderCallLine(const Target& t, const Block& b) {
        std::string proc = b.hasMutation ? b.mutation.proccode : std::string();
        proc = escapeBrackets(proc);
        std::vector<std::string> argIds = b.mutation.argumentIds;
        size_t argIdx = 0;
        for (size_t i = 0; i < argIds.size(); ++i) {
            size_t pos = proc.find('%');
            if (pos == std::string::npos) break;
            std::string argText;
            auto it = b.inputs.find(argIds[i]);
            if (it != b.inputs.end()) {
                const Input& in = it->second;
                if (in.isLiteral) argText = renderLiteral(in, Mode::Any, true);
                else if (!in.blockId.empty()) {
                    const Block* mb = t.getBlock(in.blockId);
                    if (mb) {
                        if (mb->opcode == "data_variable" || mb->opcode == "data_listcontents") {
                            argText = renderExprBlock(t, *mb, true);
                        } else {
                            argText = renderExprBlock(t, *mb, false);
                        }
                    }
                }
            }
            proc = proc.substr(0, pos) + argText + proc.substr(pos + 2);
            argIdx = i + 1;
        }
        if (argIdx < argIds.size() && proc.find('%') == std::string::npos) {
            // Guard matching LitterBox's remaining-parameter behavior.
            std::string remaining;
            for (size_t i = argIdx; i < argIds.size(); ++i) {
                auto it = b.inputs.find(argIds[i]);
                if (it == b.inputs.end()) continue;
                if (!remaining.empty()) remaining += " ";
                if (it->second.isLiteral) remaining += renderLiteral(it->second, Mode::Any, true);
                else if (!it->second.blockId.empty()) {
                    const Block* mb = t.getBlock(it->second.blockId);
                    if (mb) {
                        bool wrap = mb->opcode == "data_variable" || mb->opcode == "data_listcontents";
                        remaining += renderExprBlock(t, *mb, wrap);
                    }
                }
            }
            if (!remaining.empty()) proc += " " + remaining;
        }
        if (!proc.empty() && (proc[0] == '+' || proc[0] == '-')) proc = "\\" + proc;
        return proc;
    }

    void renderChain(const Target& t, const std::string& start) {
        std::string cur = start;
        std::unordered_set<std::string> seen;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* b = t.getBlock(cur);
            if (!b) break;
            if (!b->shadow && !isMenuOpcode(b->opcode)) {
                if (b->opcode == "data_variable" || b->opcode == "data_listcontents") {
                    considerLine(renderedExprStmt(t, *b));
                } else {
                    considerLine(renderStmtLine(t, *b));
                }
                if (b->opcode == "control_if" || b->opcode == "control_if_else" ||
                    b->opcode == "control_repeat" || b->opcode == "control_repeat_until" ||
                    b->opcode == "control_forever") {
                    const Block* sub1 = inputBlock(t, *b, "SUBSTACK");
                    if (sub1) renderChain(t, sub1->id);
                    if (b->opcode == "control_if_else") {
                        considerLine("else");
                    }
                    const Block* sub2 = inputBlock(t, *b, "SUBSTACK2");
                    if (sub2) renderChain(t, sub2->id);
                }
            }
            cur = b->next;
        }
    }
};

class MaxLineWidthCountExtractor : public MetricExtractor {
public:
    std::string name() const override { return "max_line_width_count"; }

    double calculate(const Program& program) const override {
        ScratchBlocksRenderer r(program);
        r.renderProgram();
        return static_cast<double>(r.maxWidth());
    }
};

// ---------------------------------------------------------------------------
// Typed metric wrappers
// ---------------------------------------------------------------------------

template <typename Fn>
class FnMetric : public MetricExtractor {
public:
    FnMetric(std::string n, Fn fn) : name_(std::move(n)), fn_(std::move(fn)) {}
    std::string name() const override { return name_; }
    double calculate(const Program& program) const override { return fn_(program); }
private:
    std::string name_;
    Fn fn_;
};

} // namespace

void registerMetricsPart2(MetricList& out) {
    // 1-5: Halstead metrics
    out.push_back(std::make_unique<FnMetric<double (*)(const Program&)>>(
        "halstead_difficulty",
        +[](const Program& p) -> double {
            HalsteadData d = HalsteadAnalyzer(p).run();
            double n1 = static_cast<double>(d.uniqueOperators);
            double n2 = static_cast<double>(d.uniqueOperands);
            if (n2 == 0.0) return 0.0;
            return (n1 / 2.0) * (static_cast<double>(d.totalOperands) / n2);
        }));
    out.push_back(std::make_unique<FnMetric<double (*)(const Program&)>>(
        "halstead_effort",
        +[](const Program& p) -> double {
            HalsteadData d = HalsteadAnalyzer(p).run();
            double length = static_cast<double>(d.totalOperands + d.totalOperators);
            double size = static_cast<double>(d.uniqueOperands + d.uniqueOperators);
            double volume = length * std::log(size) / std::log(2.0);
            double n1 = static_cast<double>(d.uniqueOperators);
            double n2 = static_cast<double>(d.uniqueOperands);
            if (n2 == 0.0) return 0.0;
            double difficulty = (n1 / 2.0) * (static_cast<double>(d.totalOperands) / n2);
            return volume * difficulty;
        }));
    out.push_back(std::make_unique<FnMetric<double (*)(const Program&)>>(
        "halstead_length",
        +[](const Program& p) -> double {
            HalsteadData d = HalsteadAnalyzer(p).run();
            return static_cast<double>(d.totalOperands + d.totalOperators);
        }));
    out.push_back(std::make_unique<FnMetric<double (*)(const Program&)>>(
        "halstead_size",
        +[](const Program& p) -> double {
            HalsteadData d = HalsteadAnalyzer(p).run();
            return static_cast<double>(d.uniqueOperands + d.uniqueOperators);
        }));
    out.push_back(std::make_unique<FnMetric<double (*)(const Program&)>>(
        "halstead_volume",
        +[](const Program& p) -> double {
            HalsteadData d = HalsteadAnalyzer(p).run();
            int length = d.totalOperands + d.totalOperators;
            int size = d.uniqueOperands + d.uniqueOperators;
            if (size == 0) return 0.0;
            return static_cast<double>(length) * std::log(static_cast<double>(size)) / std::log(2.0);
        }));

    // 6
    out.push_back(std::make_unique<HatCountExtractor>());
    // 7
    out.push_back(std::make_unique<InterproceduralCyclomaticComplexityExtractor>());
    // 8
    out.push_back(std::make_unique<InterproceduralSliceCoverageExtractor>());
    // 9
    out.push_back(std::make_unique<LengthLongestScriptExtractor>());
    // 10
    out.push_back(std::make_unique<ListUseCountExtractor>());
    // 11
    out.push_back(std::make_unique<LiteralCountExtractor>());
    // 12
    out.push_back(std::make_unique<LooksBlockCountExtractor>());
    // 13
    out.push_back(std::make_unique<MaxBlockStatementCountExtractor>());
    // 14
    out.push_back(std::make_unique<MaxLineWidthCountExtractor>());
    // 15
    out.push_back(std::make_unique<MaxNestedBlockCountExtractor>());
    // 16
    out.push_back(std::make_unique<MaxStackedStatementCountExtractor>());
    // 17
    out.push_back(std::make_unique<MaxVariableLengthCountExtractor>());
    // 18
    out.push_back(std::make_unique<MostComplexScriptExtractor>());
}

} // namespace xyo::lint
