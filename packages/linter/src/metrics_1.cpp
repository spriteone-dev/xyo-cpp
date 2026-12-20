#include "registry.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xyo::lint {
namespace {

// ---------------------------------------------------------------------------
// Generic helpers
// ---------------------------------------------------------------------------

bool startsWith(const std::string& s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string replaceAll(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string trimJavaWhitespace(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && static_cast<unsigned char>(s[a]) <= 0x20) ++a;
    size_t b = s.size();
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= 0x20) --b;
    return s.substr(a, b - a);
}

// Java's String.length(): number of UTF-16 code units.
size_t javaStringLength(const std::string& s) {
    size_t n = 0;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            len = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            len = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3F);
            len = 4;
        } else {
            cp = 0xFFFD;
        }
        n += (cp > 0xFFFF) ? 2 : 1;
        i += len;
    }
    return n;
}

int firstJavaCharCode(const std::string& s) {
    if (s.empty()) return 0;
    unsigned char c = static_cast<unsigned char>(s[0]);
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0 && s.size() >= 2) {
        return ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[1]) & 0x3F);
    }
    if ((c & 0xF0) == 0xE0 && s.size() >= 3) {
        return ((c & 0x0F) << 12) |
               ((static_cast<unsigned char>(s[1]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[2]) & 0x3F);
    }
    return c;
}

std::string codeUnitToUtf8(int cp) {
    std::string out;
    if (cp < 0) cp = 0;
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

bool parseJavaDouble(const std::string& text, double& out) {
    std::string t = trimJavaWhitespace(text);
    if (t.empty()) return false;
    if (t == "NaN" || t == "+NaN" || t == "-NaN") {
        out = std::numeric_limits<double>::quiet_NaN();
        return true;
    }
    if (t == "Infinity" || t == "+Infinity") {
        out = std::numeric_limits<double>::infinity();
        return true;
    }
    if (t == "-Infinity") {
        out = -std::numeric_limits<double>::infinity();
        return true;
    }
    // Double.parseDouble accepts trailing float/double suffixes.
    if (!t.empty() && (t.back() == 'f' || t.back() == 'F' || t.back() == 'd' || t.back() == 'D')) {
        t.pop_back();
        if (t.empty()) return false;
    }
    char* end = nullptr;
    errno = 0;
    double v = std::strtod(t.c_str(), &end);
    if (end == t.c_str() || *end != '\0') return false;
    out = v;
    return true;
}

bool isNumberLike(const std::string& text) {
    double v = 0.0;
    if (parseJavaDouble(text, v)) return true;
    std::string t = trimJavaWhitespace(text);
    if (t.empty()) return false;
    for (char c : t) {
        if (!((c >= '0' && c <= '9') || c == 'e' || c == 'E' || c == '.' ||
              c == '+' || c == '-')) {
            return false;
        }
    }
    return true;
}

std::string formatJavaDouble(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value > 0 ? "Infinity" : "-Infinity";
    char buf[128];
    auto res = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::general);
    std::string s;
    if (res.ec == std::errc()) {
        s.assign(buf, res.ptr);
    } else {
        s = "0";
    }
    // Normalise C++ scientific notation towards Java's Double.toString form.
    size_t epos = s.find_first_of("eE");
    if (epos != std::string::npos) {
        std::string mant = s.substr(0, epos);
        std::string expPart = s.substr(epos + 1);
        if (!mant.empty() && mant.find('.') == std::string::npos) {
            mant += ".0";
        }
        int exp = 0;
        bool neg = false;
        size_t i = 0;
        if (i < expPart.size() && (expPart[i] == '+' || expPart[i] == '-')) {
            neg = expPart[i] == '-';
            ++i;
        }
        for (; i < expPart.size(); ++i) {
            if (expPart[i] >= '0' && expPart[i] <= '9') exp = exp * 10 + (expPart[i] - '0');
        }
        if (neg) exp = -exp;
        s = mant + "E" + std::to_string(exp);
    }
    return s;
}

std::string formatNumberLiteral(double num) {
    if (std::isfinite(num) && std::fmod(num, 1.0) == 0.0 &&
        num >= static_cast<double>(std::numeric_limits<int>::min()) &&
        num <= static_cast<double>(std::numeric_limits<int>::max())) {
        return std::to_string(static_cast<int>(num));
    }
    return formatJavaDouble(num);
}

std::string escapeBrackets(std::string name) {
    name = replaceAll(std::move(name), "(", "\\(");
    name = replaceAll(std::move(name), ")", "\\)");
    name = replaceAll(std::move(name), "[", "\\[");
    name = replaceAll(std::move(name), "]", "\\]");
    name = replaceAll(std::move(name), "::", ":\\:");
    return name;
}

// ---------------------------------------------------------------------------
// Opcode classification (matching LitterBox's AST converters/visitors)
// ---------------------------------------------------------------------------

bool isDependentMenuOpcode(const std::string& op) {
    static const std::unordered_set<std::string> s = {
        "motion_goto_menu", "motion_glideto_menu", "motion_pointtowards_menu",
        "looks_costume", "looks_backdrops", "sound_sounds_menu",
        "control_create_clone_of_menu", "sensing_distancetomenu",
        "sensing_touchingobjectmenu", "sensing_keyoptions", "sensing_of_object_menu",
        "pen_menu_colorParam", "text2speech_menu_voices", "text2speech_menu_languages",
        "music_menu_DRUM", "note", "music_menu_INSTRUMENT", "translate_menu_languages",
        "videoSensing_menu_VIDEO_STATE", "videoSensing_menu_ATTRIBUTE",
        "videoSensing_menu_SUBJECT"
    };
    return s.count(op) > 0;
}

bool isEventHatOpcode(const std::string& op) {
    if (startsWith(op, "event_when")) return true;
    if (op == "control_start_as_clone") return true;
    if (op == "videoSensing_whenMotionGreaterThan") return true;
    if (op == "when_volume_over" || op == "when_brightness_less" || op == "when_button_press" ||
        op == "main" || startsWith(op, "when_board_") || startsWith(op, "quantum_when")) {
        return true;
    }
    return false;
}

bool isReporterOpcode(const std::string& op) {
    return isReporterBlock(op);
}

bool isControlCountOpcode(const std::string& op) {
    static const std::unordered_set<std::string> s = {
        "control_if", "control_if_else", "control_repeat", "control_repeat_until",
        "control_forever", "control_wait", "control_wait_until", "control_stop",
        "control_start_as_clone", "control_create_clone_of", "control_delete_this_clone"
    };
    return s.count(op) > 0;
}

bool isControlWithSubstackOpcode(const std::string& op) {
    return op == "control_if" || op == "control_if_else" || op == "control_repeat" ||
           op == "control_repeat_until" || op == "control_forever";
}

bool isEventsCategoryOpcode(const std::string& op) {
    if (op == "event_broadcast" || op == "event_broadcastandwait") return true;
    if (startsWith(op, "event_when")) return true;
    if (op == "videoSensing_whenMotionGreaterThan") return true;
    if (op == "when_volume_over" || op == "when_brightness_less" || op == "when_button_press" ||
        op == "main" || startsWith(op, "when_board_") || startsWith(op, "quantum_when")) {
        return true;
    }
    return false;
}

bool inputIsStaticShadowMenu(const Input* in) {
    return in && in->shadowType == 1 && !in->blockId.empty();
}

bool inputIsDirectColorLiteral(const Input* in) {
    if (!in || !in->isLiteral || in->literalType != 9) return false;
    const std::string& c = in->literalValue;
    return c.size() == 7 && c[0] == '#';
}

const Block* menuForInput(const Target& t, const Block& b, const std::string& inputName) {
    const Input* in = getInput(b, inputName);
    if (!inputIsStaticShadowMenu(in)) return nullptr;
    return t.getBlock(in->blockId);
}

std::string menuFieldValue(const Block* menu, const std::string& field) {
    if (!menu) return "";
    std::string v = getFieldValue(*menu, field);
    if (!v.empty()) return v;
    if (menu->fields.size() == 1) return menu->fields.begin()->second.value;
    return "";
}

bool isMouseMenuTarget(const Target& t, const Block& b, const std::string& inputName,
                       const std::string& menuField) {
    const Block* menu = menuForInput(t, b, inputName);
    if (!menu) return false;
    return menuFieldValue(menu, menuField) == "_mouse_";
}

int keyCodeFromRawValue(const std::string& v) {
    if (v == "space") return 32;
    if (v == "up arrow") return 38;
    if (v == "down arrow") return 40;
    if (v == "left arrow") return 37;
    if (v == "right arrow") return 39;
    if (v == "any") return 0;
    if (v.empty()) return 0;
    return firstJavaCharCode(v);
}

std::string keyDisplayFromCode(int code) {
    switch (code) {
        case 0: return "any";
        case 32: return "space";
        case 37: return "left arrow";
        case 38: return "up arrow";
        case 39: return "right arrow";
        case 40: return "down arrow";
        default: return codeUnitToUtf8(code);
    }
}

std::string normalizeSensingAttribute(std::string v) {
    v = lowerAscii(std::move(v));
    if (v == "on_sound_over") return "loudness";
    if (v == "on_time_out") return "timer";
    return v;
}

// ---------------------------------------------------------------------------
// Unit collection & raw AST traversal
// ---------------------------------------------------------------------------

enum class UnitKind { Script, Procedure };

struct Unit {
    const Target* target = nullptr;
    UnitKind kind = UnitKind::Script;
    const Block* root = nullptr;
    std::string bodyStart;
    bool rootIsEvent = false;
};

enum class NodeRole { Event, ProcedureHeader, Stmt, ExprStmt, Expr };

struct RawHooks {
    std::function<void(const Target&, const Block&, NodeRole, bool)> onBlock;
    std::function<void(const Target&, const std::string&, bool, bool)> onVarRef;
    std::function<bool(const Target&, const Block&)> skipInputs;
};

std::vector<Unit> collectUnits(const Program& program) {
    std::vector<Unit> units;
    for (const Target& t : program.targets) {
        // Procedure definitions, in block order.
        for (const std::string& id : t.blockOrder) {
            const Block* b = t.getBlock(id);
            if (!b || b->shadow) continue;
            if (b->opcode == "procedures_definition") {
                Unit u;
                u.target = &t;
                u.kind = UnitKind::Procedure;
                u.root = b;
                u.bodyStart = b->next;
                units.push_back(std::move(u));
            }
        }
        // Script roots.
        for (const std::string& id : t.scripts) {
            const Block* b = t.getBlock(id);
            if (!b || b->shadow) continue;
            if (b->opcode == "procedures_definition") continue;
            if (isDependentMenuOpcode(b->opcode)) continue;
            Unit u;
            u.target = &t;
            u.kind = UnitKind::Script;
            u.root = b;
            u.rootIsEvent = isEventHatOpcode(b->opcode);
            u.bodyStart = u.rootIsEvent ? b->next : b->id;
            units.push_back(std::move(u));
        }
    }
    return units;
}

std::string renderBlockExpr(const Target& t, const Block& b, int ctx, int depth);

enum class ExprCtx { Normal, String, Direct };

std::string renderIdentifierName(const std::string& name, bool isList) {
    std::string out = escapeBrackets(name);
    if (isNumberLike(name)) {
        out += isList ? " :: list" : " :: variables";
    }
    return out;
}

std::string normalizeColorHex(const std::string& raw) {
    if (raw.size() == 7 && raw[0] == '#') {
        std::string hex = raw.substr(1);
        for (char& c : hex) {
            if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
        }
        return "[#" + hex + "]";
    }
    return "[" + escapeBrackets(raw) + "]";
}

std::string renderInputExpr(const Target& t, const Input* in, ExprCtx ctx, int depth = 0);

// Render an expression block (opcode-specific), used both by line-width and key grouping.
std::string renderBlockExprImpl(const Target& t, const Block& b, ExprCtx ctx, int depth) {
    if (depth > 200) return "";
    const std::string& op = b.opcode;
    auto num = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (!in || (!in->isLiteral && in->blockId.empty())) return std::string("<>");
        return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
    };
    auto str = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (!in || (!in->isLiteral && in->blockId.empty())) return std::string("<>");
        return renderInputExpr(t, in, ExprCtx::String, depth + 1);
    };
    auto boolIn = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (!in || (!in->isLiteral && in->blockId.empty())) return std::string("<>");
        return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
    };
    auto cmp = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (!in || (!in->isLiteral && in->blockId.empty())) return std::string("<>");
        return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
    };
    auto direct = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (!in || (!in->isLiteral && in->blockId.empty())) return std::string("<>");
        return renderInputExpr(t, in, ExprCtx::Direct, depth + 1);
    };

    if (op == "motion_xposition") return "(x position)";
    if (op == "motion_yposition") return "(y position)";
    if (op == "motion_direction") return "(direction)";
    if (op == "looks_size") return "(size)";
    if (op == "sound_volume") return "(volume)";
    if (op == "sensing_timer") return "(timer)";
    if (op == "sensing_dayssince2000") return "(days since 2000)";
    if (op == "sensing_answer") return "(answer)";
    if (op == "sensing_username") return "(username)";
    if (op == "sensing_loudness") return "(loudness)";
    if (op == "sensing_mousex") return "(mouse x)";
    if (op == "sensing_mousey") return "(mouse y)";
    if (op == "music_getTempo") return "(Tempo)";
    if (op == "translate_getViewerLanguage") return "";

    if (op == "looks_costumenumbername") {
        std::string v = lowerAscii(getFieldValue(b, "NUMBER_NAME"));
        if (v != "name" && v != "number") v = "number";
        return "(costume [" + v + " v])";
    }
    if (op == "looks_backdropnumbername") {
        std::string v = lowerAscii(getFieldValue(b, "NUMBER_NAME"));
        if (v != "name" && v != "number") v = "number";
        return "(backdrop [" + v + " v])";
    }
    if (op == "sensing_current") {
        std::string v = lowerAscii(getFieldValue(b, "CURRENTMENU"));
        if (v == "year") v = "year";
        else if (v == "month") v = "month";
        else if (v == "date") v = "date";
        else if (v == "dayofweek") v = "dayofweek";
        else if (v == "hour") v = "hour";
        else if (v == "minute") v = "minute";
        else if (v == "second") v = "second";
        return "(current (" + v + " v))";
    }

    if (op == "sensing_mousedown") return "<mouse down?>";
    if (op == "sensing_keypressed") {
        const Input* keyInput = getInput(b, "KEY_OPTION");
        std::string keyOut;
        if (inputIsStaticShadowMenu(keyInput)) {
            const Block* menu = t.getBlock(keyInput->blockId);
            std::string raw = menuFieldValue(menu, "KEY_OPTION");
            keyOut = "(" + keyDisplayFromCode(keyCodeFromRawValue(raw)) + " v)";
        } else if (keyInput && keyInput->isLiteral) {
            double d = 0.0;
            if (parseJavaDouble(keyInput->literalValue, d)) {
                keyOut = "(" + keyDisplayFromCode(static_cast<int>(d)) + " v)";
            } else {
                keyOut = renderInputExpr(t, keyInput, ExprCtx::Normal, depth + 1);
            }
        } else {
            keyOut = renderInputExpr(t, keyInput, ExprCtx::Normal, depth + 1);
        }
        return "<key " + keyOut + " pressed?>";
    }
    if (op == "sensing_touchingobject") {
        const Input* in = getInput(b, "TOUCHINGOBJECTMENU");
        std::string touch;
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string raw = menuFieldValue(menu, "TOUCHINGOBJECTMENU");
            if (raw == "_mouse_") touch = "(mouse-pointer v)";
            else if (raw == "_edge_") touch = "(edge v)";
            else touch = "(" + escapeBrackets(raw) + " v)";
        } else {
            touch = renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        }
        return "<touching " + touch + " ?>";
    }
    auto renderColorInput = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (inputIsDirectColorLiteral(in)) return normalizeColorHex(in->literalValue);
        return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
    };
    if (op == "sensing_touchingcolor") {
        return "<touching color " + renderColorInput("COLOR") + " ?>";
    }
    if (op == "sensing_coloristouchingcolor") {
        return "<color " + renderColorInput("COLOR") + " is touching " +
               renderColorInput("COLOR2") + " ?>";
    }
    auto renderPosition = [&](const char* inputKey, const std::string& fieldKey) {
        const Input* in = getInput(b, inputKey);
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, fieldKey);
            if (v == "_mouse_") return std::string("(mouse-pointer v)");
            if (v == "_random_") return std::string("(random position v)");
            if (v == "_myself_") return std::string("(myself v)");
            return "(" + escapeBrackets(v) + " v)";
        }
        return renderInputExpr(t, in, ExprCtx::String, depth + 1);
    };
    if (op == "sensing_distanceto") {
        return "(distance to " + renderPosition("DISTANCETOMENU", "DISTANCETOMENU") + ")";
    }
    if (op == "sensing_of") {
        std::string prop = getFieldValue(b, "PROPERTY");
        std::string attr;
        std::string lo = lowerAscii(prop);
        static const std::unordered_set<std::string> fixedAttrs = {
            "y position", "x position", "direction", "size", "volume",
            "backdrop name", "backdrop #", "costume name", "costume #"
        };
        if (fixedAttrs.count(lo)) attr = lo;
        else attr = renderIdentifierName(prop, false);
        const Input* in = getInput(b, "OBJECT");
        std::string elem;
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, "OBJECT");
            if (v == "_stage_") elem = "(Stage v)";
            else elem = "(" + escapeBrackets(v) + " v)";
        } else {
            elem = renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        }
        return "([" + attr + " v] of " + elem + ")";
    }

    if (op == "operator_add") return "(" + num("NUM1") + " + " + num("NUM2") + ")";
    if (op == "operator_subtract") return "(" + num("NUM1") + " - " + num("NUM2") + ")";
    if (op == "operator_multiply") return "(" + num("NUM1") + " * " + num("NUM2") + ")";
    if (op == "operator_divide") return "(" + num("NUM1") + " / " + num("NUM2") + ")";
    if (op == "operator_mod") return "(" + num("NUM1") + " mod " + num("NUM2") + ")";
    if (op == "operator_random") return "(pick random " + num("FROM") + " to " + num("TO") + ")";
    if (op == "operator_round") return "(round " + num("NUM") + ")";
    if (op == "operator_gt") return "<" + cmp("OPERAND1") + " > " + cmp("OPERAND2") + ">";
    if (op == "operator_lt") return "<" + cmp("OPERAND1") + " < " + cmp("OPERAND2") + ">";
    if (op == "operator_equals") return "<" + cmp("OPERAND1") + " = " + cmp("OPERAND2") + ">";
    if (op == "operator_and") return "<" + boolIn("OPERAND1") + " and " + boolIn("OPERAND2") + ">";
    if (op == "operator_or") return "<" + boolIn("OPERAND1") + " or " + boolIn("OPERAND2") + ">";
    if (op == "operator_not") return "<not " + boolIn("OPERAND") + ">";
    if (op == "operator_join") return "(join " + str("STRING1") + str("STRING2") + ")";
    if (op == "operator_letter_of") return "(letter " + num("LETTER") + " of " + str("STRING") + ")";
    if (op == "operator_length") return "(length of " + str("STRING") + ")";
    if (op == "operator_contains") {
        return "<" + str("STRING1") + " contains " + str("STRING2") + "?>";
    }
    if (op == "operator_mathop") {
        std::string fn = lowerAscii(getFieldValue(b, "OPERATOR"));
        if (fn == "ceiling") fn = "ceiling";
        else if (fn == "floor") fn = "floor";
        else if (fn == "sqrt") fn = "sqrt";
        else if (fn == "abs") fn = "abs";
        else if (fn == "sin" || fn == "cos" || fn == "tan" || fn == "asin" ||
                 fn == "acos" || fn == "atan" || fn == "ln" || fn == "log" ||
                 fn == "e ^" || fn == "10 ^") {
            // unchanged
        } else if (fn == "pow10") fn = "10 ^";
        else if (fn == "powe") fn = "e ^";
        else fn = "?";
        return "([" + fn + " v] of " + num("NUM") + ")";
    }

    if (op == "data_itemoflist") {
        const std::string listId = renderIdentifierName(getFieldValue(b, "LIST"), true);
        return "(item " + num("INDEX") + " of [" + listId + " v])";
    }
    if (op == "data_itemnumoflist") {
        const std::string listId = renderIdentifierName(getFieldValue(b, "LIST"), true);
        return "(item # of " + direct("ITEM") + " in [" + listId + " v])";
    }
    if (op == "data_lengthoflist") {
        const std::string listId = renderIdentifierName(getFieldValue(b, "LIST"), true);
        return "(length of [" + listId + " v])";
    }
    if (op == "data_listcontainsitem") {
        const std::string listId = renderIdentifierName(getFieldValue(b, "LIST"), true);
        return "<[" + listId + " v] contains " + str("ITEM") + " ?>";
    }
    if (op == "data_variable") {
        return "(" + renderIdentifierName(getFieldValue(b, "VARIABLE"), false) + ")";
    }
    if (op == "data_listcontents") {
        return "(" + renderIdentifierName(getFieldValue(b, "LIST"), true) + ")";
    }

    if (op == "argument_reporter_boolean") {
        return "<" + escapeBrackets(getFieldValue(b, "VALUE")) + ">";
    }
    if (op == "argument_reporter_string_number") {
        return "(" + escapeBrackets(getFieldValue(b, "VALUE")) + ")";
    }

    if (op == "translate_getTranslate") {
        std::string out = str("WORDS");
        const Input* lang = getInput(b, "LANGUAGE");
        if (lang && !inputIsStaticShadowMenu(lang)) {
            if (!lang->blockId.empty() || lang->isLiteral) {
                out += renderInputExpr(t, lang, ExprCtx::Direct, depth + 1);
            }
        }
        return out;
    }

    // Fall back to rendering the variable/list-like identifier if someone encodes it as a block.
    if (!b.fields.empty()) {
        (void)ctx;
    }
    return "";
}

std::string renderBlockExpr(const Target& t, const Block& b, int ctx, int depth) {
    return renderBlockExprImpl(t, b, static_cast<ExprCtx>(ctx), depth);
}

std::string renderInputExpr(const Target& t, const Input* in, ExprCtx ctx, int depth) {
    if (!in) return "<>";
    if (depth > 200) return "";
    if (!in->blockId.empty()) {
        const Block* child = t.getBlock(in->blockId);
        if (child && !child->shadow) {
            return renderBlockExpr(t, *child, static_cast<int>(ctx), depth + 1);
        }
        if (child && child->shadow) {
            if (child->opcode == "math_number" || child->opcode == "math_integer" ||
                child->opcode == "math_whole_number" || child->opcode == "math_positive_number" ||
                child->opcode == "math_angle") {
                double d = 0.0;
                std::string field = child->opcode == "math_number" ? "NUM" : "NUM";
                std::string v = getFieldValue(*child, field);
                if (v.empty() && !child->fields.empty()) v = child->fields.begin()->second.value;
                if (parseJavaDouble(v, d)) return "(" + formatNumberLiteral(d) + ")";
                return "[" + escapeBrackets(v) + "]";
            }
            if (child->opcode == "text") {
                std::string v = getFieldValue(*child, "TEXT");
                if (v.empty() && !child->fields.empty()) v = child->fields.begin()->second.value;
                return "[" + escapeBrackets(v) + "]";
            }
            if (child->opcode == "colour_picker") {
                std::string v = getFieldValue(*child, "COLOUR");
                if (v.empty() && !child->fields.empty()) v = child->fields.begin()->second.value;
                return normalizeColorHex(v);
            }
            return "";
        }
        return "";
    }
    if (!in->isLiteral) return "<>";

    if (in->literalType == 12 || in->literalType == 13) {
        bool isList = in->literalType == 13;
        std::string name = escapeBrackets(in->literalValue);
        if (isNumberLike(in->literalValue)) {
            name += isList ? " :: list" : " :: variables";
        }
        if (ctx != ExprCtx::Direct) {
            if (isList && ctx != ExprCtx::String) name += " :: list";
            return "(" + name + ")";
        }
        return name;
    }
    if (in->literalType == 11) {
        return "[" + escapeBrackets(in->literalValue) + "]";
    }
    if (in->literalType == 9) {
        return normalizeColorHex(in->literalValue);
    }
    if (in->literalType >= 4 && in->literalType <= 8) {
        double d = 0.0;
        if (parseJavaDouble(in->literalValue, d)) {
            return "(" + formatNumberLiteral(d) + ")";
        }
        return "[" + escapeBrackets(in->literalValue) + "]";
    }
    // Type 10 (string literal) or anything else.
    if (ctx != ExprCtx::String) {
        double d = 0.0;
        if (parseJavaDouble(in->literalValue, d)) {
            return "(" + formatNumberLiteral(d) + ")";
        }
    }
    return "[" + escapeBrackets(in->literalValue) + "]";
}

// ---------------------------------------------------------------------------
// Rendering ScratchBlocks text (for AvgLineWidthCount)
// ---------------------------------------------------------------------------

std::string normalizeGraphicEffect(const std::string& raw) {
    std::string v = lowerAscii(raw);
    return v;
}

std::string normalizeSoundEffect(const std::string& raw) {
    std::string v = lowerAscii(raw);
    if (startsWith(v, "pan")) return "pan left/right";
    if (startsWith(v, "pitch")) return "pitch";
    return v;
}

std::string musicDrumName(const std::string& raw) {
    static const std::unordered_map<std::string, std::string> names = {
        {"1", "(1) Snare Drum"}, {"2", "(2) Bass Drum"}, {"3", "(3) Side Stick"},
        {"4", "(4) Crash Cymbal"}, {"5", "(5) Open Hi-Hat"}, {"6", "(6) Closed Hi-Hat"},
        {"7", "(7) Tambourine"}, {"8", "(8) Hand Clap"}, {"9", "(9) Claves"},
        {"10", "(10) Wood Block"}, {"11", "(11) Cowbell"}, {"12", "(12) Triangle"},
        {"13", "(13) Bongo"}, {"14", "(14) Conga"}, {"15", "(15) Cabasa"},
        {"16", "(16) Guiro"}, {"17", "(17) Vibraslap"}, {"18", "(18) Cuica"}
    };
    auto it = names.find(lowerAscii(raw));
    return it == names.end() ? raw : it->second;
}

std::string musicInstrumentName(const std::string& raw) {
    static const std::unordered_map<std::string, std::string> names = {
        {"1", "(1) Piano"}, {"2", "(2) Electric Piano"}, {"3", "(3) Organ"},
        {"4", "(4) Guitar"}, {"5", "(5) Electric Guitar"}, {"6", "(6) Bass"},
        {"7", "(7) Pizzicato"}, {"8", "(8) Cello"}, {"9", "(9) Trombone"},
        {"10", "(10) Clarinet"}, {"11", "(11) Saxophone"}, {"12", "(12) Flute"},
        {"13", "(13) Wooden Flute"}, {"14", "(14) Bassoon"}, {"15", "(15) Choir"},
        {"16", "(16) Vibraphone"}, {"17", "(17) Music Box"}, {"18", "(18) Steel Drum"},
        {"19", "(19) Marimba"}, {"20", "(20) Synth Lead"}, {"21", "(21) Synth Pad"}
    };
    auto it = names.find(lowerAscii(raw));
    return it == names.end() ? raw : it->second;
}

std::string ttsLanguageName(const std::string& raw) {
    static const std::unordered_map<std::string, std::string> names = {
        {"ar", "Arabic"}, {"zh-cn", "Chinese (Mandarin)"}, {"da", "Danish"},
        {"nl", "Dutch"}, {"en", "English"}, {"fr", "French"}, {"de", "German"},
        {"hi", "Hindi"}, {"is", "Icelandic"}, {"it", "Italien"}, {"ja", "Japanese"},
        {"ko", "Korean"}, {"nb", "Norwegian"}, {"pl", "Polish"},
        {"pt-br", "Portuguese (Brazilian)"}, {"pt", "Portuguese"}, {"ro", "Romanian"},
        {"ru", "Russian"}, {"es", "Spanish"}, {"es-419", "Spanish (Latin America)"},
        {"sv", "Swedish"}, {"tr", "Turkish"}, {"cy", "Welsh"}
    };
    auto it = names.find(lowerAscii(raw));
    return it == names.end() ? raw : it->second;
}

std::string renderNumberInput(const Target& t, const Block& b, const char* key, int depth) {
    const Input* in = getInput(b, key);
    if (!in || (!in->isLiteral && in->blockId.empty())) return "<>";
    return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
}

std::string renderStringInput(const Target& t, const Block& b, const char* key, int depth) {
    const Input* in = getInput(b, key);
    if (!in || (!in->isLiteral && in->blockId.empty())) return "[]";
    return renderInputExpr(t, in, ExprCtx::String, depth + 1);
}

std::string renderBoolInput(const Target& t, const Block& b, const char* key, int depth) {
    const Input* in = getInput(b, key);
    if (!in || (!in->isLiteral && in->blockId.empty())) return "<>";
    return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
}

std::string renderPositionExpr(const Target& t, const Block& b, const char* inputKey,
                               const std::string& fieldKey, int depth) {
    const Input* in = getInput(b, inputKey);
    if (inputIsStaticShadowMenu(in)) {
        const Block* menu = t.getBlock(in->blockId);
        std::string v = menuFieldValue(menu, fieldKey);
        if (v == "_mouse_") return "(mouse-pointer v)";
        if (v == "_random_") return "(random position v)";
        if (v == "_myself_") return "(myself v)";
        return "(" + escapeBrackets(v) + " v)";
    }
    return renderInputExpr(t, in, ExprCtx::String, depth + 1);
}

std::string renderElementChoiceExpr(const Target& t, const Block& b, const char* inputKey,
                                    const std::string& menuField, bool backdropSpecial,
                                    int depth) {
    const Input* in = getInput(b, inputKey);
    if (inputIsStaticShadowMenu(in)) {
        const Block* menu = t.getBlock(in->blockId);
        std::string v = menuFieldValue(menu, menuField);
        if (backdropSpecial) {
            if (v == "next backdrop") return "(next backdrop v)";
            if (v == "previous backdrop") return "(previous backdrop v)";
            if (v == "random backdrop") return "(random backdrop v)";
        }
        if (v == "_stage_") return "(Stage v)";
        return "(" + escapeBrackets(v) + " v)";
    }
    return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
}

std::string renderBroadcastMessage(const Target& t, const Block& b, int depth) {
    const Input* in = getInput(b, "BROADCAST_INPUT");
    if (!in) return "[]";
    if (in->isLiteral && (in->literalType == 11 || in->literalType == 10)) {
        return "(" + escapeBrackets(in->literalValue) + " v)";
    }
    if (in->blockId.empty() && !in->isLiteral) return "<>";
    return renderInputExpr(t, in, ExprCtx::String, depth + 1);
}

std::string renderCallArgument(const Target& t, const Input* in, int depth) {
    if (!in || (!in->isLiteral && in->blockId.empty())) return "<>";
    return renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
}

std::string renderTechLanguage(const Target& t, const Block& b, int depth) {
    const Input* in = getInput(b, "LANGUAGE");
    if (inputIsStaticShadowMenu(in)) {
        const Block* menu = t.getBlock(in->blockId);
        std::string raw = menuFieldValue(menu, "LANGUAGES");
        return "( " + ttsLanguageName(raw) + " v)";
    }
    return renderInputExpr(t, in, ExprCtx::Direct, depth + 1);
}

std::string renderTechVoice(const Target& t, const Block& b, int depth) {
    const Input* in = getInput(b, "VOICE");
    if (inputIsStaticShadowMenu(in)) {
        const Block* menu = t.getBlock(in->blockId);
        std::string raw = lowerAscii(menuFieldValue(menu, "VOICES"));
        return "( " + raw + " v)";
    }
    return renderInputExpr(t, in, ExprCtx::Direct, depth + 1);
}

std::string renderParameterNameForProc(const Target& t, const Block& proto, size_t idx,
                                       const std::vector<std::string>& argIds,
                                       const std::vector<std::string>& argNames) {
    std::string name = idx < argNames.size() ? argNames[idx] : std::string();
    std::string escaped = escapeBrackets(name);
    bool isBool = false;
    if (idx < argIds.size()) {
        auto it = proto.inputs.find(argIds[idx]);
        if (it != proto.inputs.end() && !it->second.blockId.empty()) {
            const Block* ab = t.getBlock(it->second.blockId);
            if (ab && ab->opcode == "argument_reporter_boolean") isBool = true;
        }
    }
    if (isBool) return "<" + escaped + ">";
    return "[" + escaped + "]";
}

std::string resolveProcedureDefinitionName(const Target& t, const Block& def) {
    const Block* proto = nullptr;
    const Input* custom = getInput(def, "custom_block");
    if (custom && !custom->blockId.empty()) proto = t.getBlock(custom->blockId);
    std::string proccode;
    std::vector<std::string> argIds;
    std::vector<std::string> argNames;
    if (proto) {
        proccode = proto->mutation.proccode;
        argIds = proto->mutation.argumentIds;
        argNames = proto->mutation.argumentNames;
    }
    if (proccode.empty()) {
        if (const ProcedureInfo* pi = t.findProcedureByDefBlock(def.id)) {
            proccode = pi->proccode;
            if (argIds.empty()) argIds = pi->argIds;
            if (argNames.empty()) argNames = pi->argNames;
            if (!proto) {
                // No prototype block: build resolved name with boolean/string heuristic.
                std::string name = escapeBrackets(replaceAll(proccode, "%n", "%s"));
                for (size_t i = 0; i < argNames.size(); ++i) {
                    size_t pos = name.find('%');
                    if (pos == std::string::npos) break;
                    std::string pn = "[" + escapeBrackets(argNames[i]) + "]";
                    name = name.substr(0, pos) + pn + (pos + 2 <= name.size() ? name.substr(pos + 2) : "");
                }
                return name;
            }
        }
    }
    std::string name = escapeBrackets(replaceAll(proccode, "%n", "%s"));
    for (size_t i = 0; i < argNames.size(); ++i) {
        size_t pos = name.find('%');
        if (pos == std::string::npos) break;
        std::string pn = proto ? renderParameterNameForProc(t, *proto, i, argIds, argNames)
                               : "[" + escapeBrackets(argNames[i]) + "]";
        name = name.substr(0, pos) + pn + (pos + 2 <= name.size() ? name.substr(pos + 2) : "");
    }
    return name;
}

std::string resolveProcedureCallName(const Target& t, const Block& call, int depth) {
    std::string proccode = replaceAll(call.mutation.proccode, "%n", "%s");
    std::string name = escapeBrackets(proccode);
    const auto& argIds = call.mutation.argumentIds;
    std::vector<std::string> args;
    args.reserve(argIds.size());
    for (const auto& aid : argIds) {
        auto it = call.inputs.find(aid);
        if (it == call.inputs.end()) {
            args.push_back("<>");
        } else {
            args.push_back(renderCallArgument(t, &it->second, depth + 1));
        }
    }
    for (size_t i = 0; i < args.size(); ++i) {
        size_t pos = name.find('%');
        if (pos == std::string::npos) {
            name += " ";
            for (size_t j = i; j < args.size(); ++j) {
                if (j > i) name += " ";
                name += args[j];
            }
            break;
        }
        name = name.substr(0, pos) + args[i] + (pos + 2 <= name.size() ? name.substr(pos + 2) : "");
    }
    if (!name.empty() && (name[0] == '+' || name[0] == '-')) {
        name = "\\" + name;
    }
    return name;
}

void renderStmtChain(const Target& t, const std::string& startId, std::string& out, int depth);

void renderStmtBlock(const Target& t, const Block& b, std::string& out, int depth) {
    if (depth > 200) return;
    const std::string& op = b.opcode;
    auto line = [&](const std::string& s) {
        out += s;
        out.push_back('\n');
    };
    auto num = [&](const char* key) { return renderNumberInput(t, b, key, depth); };
    auto str = [&](const char* key) { return renderStringInput(t, b, key, depth); };
    auto bo = [&](const char* key) { return renderBoolInput(t, b, key, depth); };
    auto body = [&](const char* key) {
        const Input* in = getInput(b, key);
        if (in && !in->blockId.empty()) renderStmtChain(t, in->blockId, out, depth + 1);
    };

    if (op == "event_whenflagclicked") { line("when green flag clicked"); return; }
    if (op == "event_whenthisspriteclicked") { line("when this sprite clicked"); return; }
    if (op == "event_whenstageclicked") { line("when stage clicked"); return; }
    if (op == "event_whenkeypressed") {
        std::string raw = getFieldValue(b, "KEY_OPTION");
        line("when [" + keyDisplayFromCode(keyCodeFromRawValue(raw)) + " v] key pressed");
        return;
    }
    if (op == "control_start_as_clone") { line("when I start as a clone"); return; }
    if (op == "event_whenbroadcastreceived") {
        line("when I receive [" + escapeBrackets(getFieldValue(b, "BROADCAST_OPTION")) + " v]");
        return;
    }
    if (op == "event_whenbackdropswitchesto") {
        std::string v = getFieldValue(b, "BACKDROP");
        if (v.empty()) v = getFieldValue(b, "BACKDROP_OPTION");
        line("when backdrop switches to [" + escapeBrackets(v) + " v]");
        return;
    }
    if (op == "event_whengreaterthan") {
        std::string attr = normalizeSensingAttribute(getFieldValue(b, "WHENGREATERTHANMENU"));
        line("when [" + attr + " v] > " + num("VALUE"));
        return;
    }
    if (op == "event_broadcast") {
        line("broadcast " + renderBroadcastMessage(t, b, depth));
        return;
    }
    if (op == "event_broadcastandwait") {
        line("broadcast " + renderBroadcastMessage(t, b, depth) + " and wait");
        return;
    }
    if (op == "videoSensing_whenMotionGreaterThan") {
        line("when video motion > " + num("REFERENCE") + " :: video");
        return;
    }

    if (op == "control_wait") { line("wait " + num("DURATION") + " seconds"); return; }
    if (op == "control_wait_until") { line("wait until " + bo("CONDITION")); return; }
    if (op == "control_stop") {
        std::string opt = getFieldValue(b, "STOP_OPTION");
        if (opt == "all") line("stop [all v]");
        else if (opt == "this script") line("stop [this script v]");
        else line("stop [other scripts in sprite v]");
        return;
    }
    if (op == "control_create_clone_of") {
        const Input* in = getInput(b, "CLONE_OPTION");
        std::string choice;
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, "CLONE_OPTION");
            if (v == "_myself_") choice = "(myself v)";
            else choice = "(" + escapeBrackets(v) + " v)";
        } else {
            choice = renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        }
        line("create clone of " + choice);
        return;
    }
    if (op == "control_delete_this_clone") { line("delete this clone"); return; }
    if (op == "control_forever") {
        line("forever");
        body("SUBSTACK");
        line("end");
        return;
    }
    if (op == "control_repeat_until") {
        line("repeat until " + bo("CONDITION"));
        body("SUBSTACK");
        line("end");
        return;
    }
    if (op == "control_repeat") {
        line("repeat " + num("TIMES"));
        body("SUBSTACK");
        line("end");
        return;
    }
    if (op == "control_if") {
        line("if " + bo("CONDITION") + " then");
        body("SUBSTACK");
        line("end");
        return;
    }
    if (op == "control_if_else") {
        line("if " + bo("CONDITION") + " then");
        body("SUBSTACK");
        line("else");
        body("SUBSTACK2");
        line("end");
        return;
    }

    if (op == "motion_movesteps") { line("move " + num("STEPS") + " steps"); return; }
    if (op == "motion_turnright") { line("turn right " + num("DEGREES") + " degrees"); return; }
    if (op == "motion_turnleft") { line("turn left " + num("DEGREES") + " degrees"); return; }
    if (op == "motion_goto") {
        line("go to " + renderPositionExpr(t, b, "TO", "TO", depth));
        return;
    }
    if (op == "motion_glideto") {
        line("glide " + num("SECS") + " secs to " + renderPositionExpr(t, b, "TO", "TO", depth));
        return;
    }
    if (op == "motion_gotoxy") {
        line("go to x: " + num("X") + " y: " + num("Y"));
        return;
    }
    if (op == "motion_glidesecstoxy") {
        line("glide " + num("SECS") + " secs to x: " + num("X") + " y: " + num("Y"));
        return;
    }
    if (op == "motion_pointindirection") {
        line("point in direction " + num("DIRECTION"));
        return;
    }
    if (op == "motion_pointtowards") {
        line("point towards " + renderPositionExpr(t, b, "TOWARDS", "TOWARDS", depth));
        return;
    }
    if (op == "motion_changexby") { line("change x by " + num("DX")); return; }
    if (op == "motion_setx") { line("set x to " + num("X")); return; }
    if (op == "motion_changeyby") { line("change y by " + num("DY")); return; }
    if (op == "motion_sety") { line("set y to " + num("Y")); return; }
    if (op == "motion_ifonedgebounce") { line("if on edge, bounce"); return; }
    if (op == "motion_setrotationstyle") {
        line("set rotation style [" + lowerAscii(getFieldValue(b, "STYLE")) + " v]");
        return;
    }

    if (op == "looks_sayforsecs") {
        line("say " + str("MESSAGE") + " for " + num("SECS") + " seconds");
        return;
    }
    if (op == "looks_say") { line("say " + str("MESSAGE")); return; }
    if (op == "looks_thinkforsecs") {
        line("think " + str("MESSAGE") + " for " + num("SECS") + " seconds");
        return;
    }
    if (op == "looks_think") { line("think " + str("MESSAGE")); return; }
    if (op == "looks_switchcostumeto") {
        line("switch costume to " +
             renderElementChoiceExpr(t, b, "COSTUME", "COSTUME", false, depth));
        return;
    }
    if (op == "looks_nextcostume") { line("next costume"); return; }
    if (op == "looks_switchbackdropto") {
        line("switch backdrop to " +
             renderElementChoiceExpr(t, b, "BACKDROP", "BACKDROP", true, depth));
        return;
    }
    if (op == "looks_switchbackdroptoandwait") {
        line("switch backdrop to " +
             renderElementChoiceExpr(t, b, "BACKDROP", "BACKDROP", true, depth) + " and wait");
        return;
    }
    if (op == "looks_nextbackdrop") { line("next backdrop"); return; }
    if (op == "looks_changesizeby") { line("change size by " + num("CHANGE")); return; }
    if (op == "looks_setsizeto") { line("set size to " + num("SIZE") + " %"); return; }
    if (op == "looks_changeeffectby") {
        line("change [" + normalizeGraphicEffect(getFieldValue(b, "EFFECT")) + " v] effect by " +
             num("CHANGE"));
        return;
    }
    if (op == "looks_seteffectto") {
        line("set [" + normalizeGraphicEffect(getFieldValue(b, "EFFECT")) + " v] effect to " +
             num("VALUE"));
        return;
    }
    if (op == "looks_cleargraphiceffects") { line("clear graphic effects"); return; }
    if (op == "looks_show") { line("show"); return; }
    if (op == "looks_hide") { line("hide"); return; }
    if (op == "looks_gotofrontback") {
        line("go to [" + lowerAscii(getFieldValue(b, "FRONT_BACK")) + " v] layer");
        return;
    }
    if (op == "looks_goforwardbackwardlayers") {
        line("go [" + lowerAscii(getFieldValue(b, "FORWARD_BACKWARD")) + " v] " + num("NUM") +
             " layers");
        return;
    }

    if (op == "sound_playuntildone") {
        line("play sound " + renderElementChoiceExpr(t, b, "SOUND_MENU", "SOUND_MENU", false, depth) +
             " until done");
        return;
    }
    if (op == "sound_play") {
        line("start sound " +
             renderElementChoiceExpr(t, b, "SOUND_MENU", "SOUND_MENU", false, depth));
        return;
    }
    if (op == "sound_stopallsounds") { line("stop all sounds"); return; }
    if (op == "sound_changeeffectby") {
        line("change [" + normalizeSoundEffect(getFieldValue(b, "EFFECT")) + " v] effect by " +
             num("VALUE"));
        return;
    }
    if (op == "sound_seteffectto") {
        line("set [" + normalizeSoundEffect(getFieldValue(b, "EFFECT")) + " v] effect to " +
             num("VALUE"));
        return;
    }
    if (op == "sound_cleareffects") { line("clear sound effects"); return; }
    if (op == "sound_changevolumeby") { line("change volume by " + num("VOLUME")); return; }
    if (op == "sound_setvolumeto") { line("set volume to " + num("VOLUME") + " %"); return; }

    if (op == "sensing_askandwait") {
        line("ask " + str("QUESTION") + " and wait");
        return;
    }
    if (op == "sensing_setdragmode") {
        line("set drag mode [" + lowerAscii(getFieldValue(b, "DRAG_MODE")) + " v]");
        return;
    }
    if (op == "sensing_resettimer") { line("reset timer"); return; }

    if (op == "data_setvariableto") {
        line("set [" + renderIdentifierName(getFieldValue(b, "VARIABLE"), false) + " v] to " +
             num("VALUE"));
        return;
    }
    if (op == "data_changevariableby") {
        line("change [" + renderIdentifierName(getFieldValue(b, "VARIABLE"), false) + " v] by " +
             num("VALUE"));
        return;
    }
    if (op == "data_showvariable") {
        line("show variable [" + renderIdentifierName(getFieldValue(b, "VARIABLE"), false) + " v]");
        return;
    }
    if (op == "data_hidevariable") {
        line("hide variable [" + renderIdentifierName(getFieldValue(b, "VARIABLE"), false) + " v]");
        return;
    }
    if (op == "data_addtolist") {
        line("add " + str("ITEM") + " to [" + renderIdentifierName(getFieldValue(b, "LIST"), true) +
             " v]");
        return;
    }
    if (op == "data_deleteoflist") {
        line("delete " + num("INDEX") + " of [" +
             renderIdentifierName(getFieldValue(b, "LIST"), true) + " v]");
        return;
    }
    if (op == "data_deletealloflist") {
        line("delete all of [" + renderIdentifierName(getFieldValue(b, "LIST"), true) + " v]");
        return;
    }
    if (op == "data_insertatlist") {
        line("insert " + str("ITEM") + " at " + num("INDEX") + " of [" +
             renderIdentifierName(getFieldValue(b, "LIST"), true) + " v]");
        return;
    }
    if (op == "data_replaceitemoflist") {
        line("replace item " + num("INDEX") + " of [" +
             renderIdentifierName(getFieldValue(b, "LIST"), true) + " v] with " + str("ITEM"));
        return;
    }
    if (op == "data_showlist") {
        line("show list [" + renderIdentifierName(getFieldValue(b, "LIST"), true) + " v]");
        return;
    }
    if (op == "data_hidelist") {
        line("hide list [" + renderIdentifierName(getFieldValue(b, "LIST"), true) + " v]");
        return;
    }

    if (op == "procedures_call") {
        line(resolveProcedureCallName(t, b, depth));
        return;
    }

    if (op == "pen_clear") { line("erase all"); return; }
    if (op == "pen_stamp") { line("stamp"); return; }
    if (op == "pen_penDown") { line("pen down"); return; }
    if (op == "pen_penUp") { line("pen up"); return; }
    if (op == "pen_setPenColorToColor") {
        const Input* in = getInput(b, "COLOR");
        std::string col = inputIsDirectColorLiteral(in) ? normalizeColorHex(in->literalValue)
                                                        : renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        line("set pen color to " + col);
        return;
    }
    if (op == "pen_changePenColorParamBy" || op == "pen_setPenColorParamTo") {
        const Input* paramIn = getInput(b, "COLOR_PARAM");
        std::string param;
        if (inputIsStaticShadowMenu(paramIn)) {
            const Block* menu = t.getBlock(paramIn->blockId);
            std::string v = lowerAscii(menuFieldValue(menu, "COLOR_PARAM"));
            param = "(" + v + " v)";
        } else {
            param = renderInputExpr(t, paramIn, ExprCtx::Normal, depth + 1);
        }
        if (op == "pen_setPenColorParamTo") {
            line("set pen " + param + " to " + num("VALUE"));
        } else {
            line("change pen " + param + " by " + num("VALUE"));
        }
        return;
    }
    if (op == "pen_changePenSizeBy") { line("change pen size by " + num("SIZE")); return; }
    if (op == "pen_setPenSizeTo") { line("set pen size to " + num("SIZE")); return; }

    if (op == "text2speech_speakAndWait") {
        line("speak " + str("WORDS") + " :: tts");
        return;
    }
    if (op == "text2speech_setLanguage") {
        line("set language to " + renderTechLanguage(t, b, depth) + " :: tts");
        return;
    }
    if (op == "text2speech_setVoice") {
        line("set voice to " + renderTechVoice(t, b, depth) + " :: tts");
        return;
    }

    if (op == "music_restForBeats") { line("rest for " + num("BEATS") + " beats"); return; }
    if (op == "music_setTempo") { line("set tempo to " + num("TEMPO")); return; }
    if (op == "music_changeTempo") { line("change tempo by " + num("TEMPO")); return; }
    if (op == "music_playNoteForBeats") {
        std::string note;
        const Input* in = getInput(b, "NOTE");
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, "NOTE");
            double d = 0.0;
            if (parseJavaDouble(v, d)) note = "(" + formatNumberLiteral(d) + ")";
            else note = "(" + v + ")";
        } else {
            note = renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        }
        line("play note " + note + " for " + num("BEATS") + "beats");
        return;
    }
    if (op == "music_playDrumForBeats") {
        std::string drum;
        const Input* in = getInput(b, "DRUM");
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, "DRUM");
            drum = "(" + musicDrumName(v) + " v)";
        } else {
            drum = renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        }
        line("play drum " + drum + " for " + num("BEATS") + "beats");
        return;
    }
    if (op == "music_setInstrument") {
        std::string inst;
        const Input* in = getInput(b, "INSTRUMENT");
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, "INSTRUMENT");
            inst = "(" + musicInstrumentName(v) + " v)";
        } else {
            inst = renderInputExpr(t, in, ExprCtx::Normal, depth + 1);
        }
        line("set instrument to " + inst);
        return;
    }

    // Reporter used as a statement (ExpressionStmt).
    if (isReporterOpcode(op)) {
        std::string s = renderBlockExpr(t, b, static_cast<int>(ExprCtx::Normal), depth + 1);
        out += s;
        out.push_back('\n');
        return;
    }
}

void renderStmtChain(const Target& t, const std::string& startId, std::string& out, int depth) {
    if (depth > 200) return;
    std::string cur = startId;
    int guard = 0;
    while (!cur.empty() && guard++ < 100000) {
        const Block* b = t.getBlock(cur);
        if (!b) break;
        renderStmtBlock(t, *b, out, depth + 1);
        cur = b->next;
    }
}

std::string renderUnitText(const Unit& u) {
    std::string out;
    if (!u.root || !u.target) return out;
    const Target& t = *u.target;
    if (u.kind == UnitKind::Procedure) {
        out += "define ";
        out += resolveProcedureDefinitionName(t, *u.root);
        out.push_back('\n');
        renderStmtChain(t, u.root->next, out, 1);
    } else if (u.rootIsEvent) {
        renderStmtBlock(t, *u.root, out, 1);
        renderStmtChain(t, u.root->next, out, 1);
    } else {
        renderStmtChain(t, u.root->id, out, 1);
    }
    return out;
}

// Java BigDecimal.valueOf(avg).setScale(2, RoundingMode.HALF_UP).doubleValue()
double roundToTwoHalfUp(double value) {
    if (!std::isfinite(value)) return value;
    bool neg = value < 0;
    double av = std::fabs(value);
    char buf[128];
    auto res = std::to_chars(buf, buf + sizeof(buf), av, std::chars_format::general);
    if (res.ec != std::errc()) return value;
    std::string s(buf, res.ptr);
    std::string digits;
    int exp10 = 0;
    int dotPos = -1;
    size_t epos = s.find_first_of("eE");
    std::string mant = epos == std::string::npos ? s : s.substr(0, epos);
    if (epos != std::string::npos) {
        exp10 = std::atoi(s.c_str() + epos + 1);
    }
    for (char c : mant) {
        if (c == '.') {
            dotPos = static_cast<int>(digits.size());
        } else if (c >= '0' && c <= '9') {
            digits.push_back(c);
        }
    }
    if (dotPos < 0) dotPos = static_cast<int>(digits.size());
    int totalExp = exp10 + dotPos - static_cast<int>(digits.size());
    int shift = totalExp + 2;
    // scaled = digits * 10^shift, then round to nearest integer half-up.
    std::string integerPart;
    if (shift >= 0) {
        integerPart = digits;
        integerPart.append(static_cast<size_t>(shift), '0');
        while (integerPart.size() > 1 && integerPart[0] == '0') integerPart.erase(0, 1);
    } else {
        int keep = static_cast<int>(digits.size()) + shift;
        if (keep <= 0) {
            // value < 0.5 * 10^-2; check if exactly 0.005 boundary or above
            int firstDiscard = -keep;
            bool roundUp = false;
            if (firstDiscard < static_cast<int>(digits.size())) {
                char first = digits[static_cast<size_t>(firstDiscard)];
                if (first > '5') roundUp = true;
                else if (first == '5') {
                    roundUp = true; // HALF_UP also rounds 0.005000... up
                    if (firstDiscard + 1 < static_cast<int>(digits.size())) {
                        bool anyNonZero = false;
                        for (size_t i = static_cast<size_t>(firstDiscard + 1); i < digits.size(); ++i) {
                            if (digits[i] != '0') { anyNonZero = true; break; }
                        }
                        (void)anyNonZero;
                    }
                }
            }
            integerPart = roundUp ? "1" : "0";
        } else {
            std::string prefix = digits.substr(0, static_cast<size_t>(keep));
            char firstDiscard = keep < static_cast<int>(digits.size()) ? digits[static_cast<size_t>(keep)] : '0';
            bool roundUp = firstDiscard >= '5';
            integerPart = prefix;
            if (roundUp) {
                int i = static_cast<int>(integerPart.size()) - 1;
                while (i >= 0) {
                    if (integerPart[static_cast<size_t>(i)] < '9') {
                        integerPart[static_cast<size_t>(i)]++;
                        break;
                    }
                    integerPart[static_cast<size_t>(i)] = '0';
                    --i;
                }
                if (i < 0) integerPart.insert(integerPart.begin(), '1');
            }
        }
    }
    while (integerPart.size() > 1 && integerPart[0] == '0') integerPart.erase(0, 1);
    // turn integerPart (hundredths) into a decimal string with two fraction digits
    std::string out;
    if (integerPart.size() <= 2) {
        out = "0.";
        if (integerPart.size() == 1) out.push_back('0');
        out += integerPart;
    } else {
        out = integerPart.substr(0, integerPart.size() - 2) + "." +
              integerPart.substr(integerPart.size() - 2);
    }
    if (neg) out = "-" + out;
    double result = std::strtod(out.c_str(), nullptr);
    return result;
}

double calculateAvgLineWidth(const Program& program) {
    std::string body;
    bool hasContent = false;
    std::vector<Unit> units = collectUnits(program);
    // LitterBox visits procedures before scripts per actor; order does not change the average.
    for (const Unit& u : units) {
        std::string text = renderUnitText(u);
        if (text.empty()) continue;
        if (hasContent) body.push_back('\n');
        body += text;
        hasContent = true;
    }
    std::string out = "[scratchblocks]\n" + body + "[/scratchblocks]\n";
    out = replaceAll(out, "[scratchblocks]\n", "");
    out = replaceAll(out, "[/scratchblocks]\n", "");
    out = replaceAll(out, "end\n", "");
    // Remove empty lines: multiline ^\r?\n
    std::string noEmpty;
    noEmpty.reserve(out.size());
    bool atLineStart = true;
    for (size_t i = 0; i < out.size();) {
        if (atLineStart) {
            size_t j = i;
            if (j < out.size() && out[j] == '\r') ++j;
            if (j < out.size() && out[j] == '\n') {
                i = j + 1;
                continue;
            }
        }
        char c = out[i++];
        noEmpty.push_back(c);
        atLineStart = (c == '\n');
    }
    out.swap(noEmpty);

    std::vector<std::string> lines;
    if (out.empty()) {
        lines.push_back("");
    } else {
        size_t start = 0;
        while (start <= out.size()) {
            size_t pos = out.find('\n', start);
            if (pos == std::string::npos) {
                lines.push_back(out.substr(start));
                break;
            }
            lines.push_back(out.substr(start, pos - start));
            start = pos + 1;
        }
        while (!lines.empty() && lines.back().empty()) lines.pop_back();
        if (lines.empty()) return 0.0;
    }
    if (lines.empty()) return 0.0;
    size_t sum = 0;
    for (const auto& l : lines) sum += javaStringLength(l);
    double avg = static_cast<double>(sum) / static_cast<double>(lines.size());
    return roundToTwoHalfUp(avg);
}

// ---------------------------------------------------------------------------
// Traversal implementation
// ---------------------------------------------------------------------------

void traverseExprBlock(const Target& t, const std::string& id, bool looksBlocked,
                       const RawHooks& h, int depth);

void traverseInputExpr(const Target& t, const Input& in, bool looksBlocked,
                       const RawHooks& h, int depth) {
    if (!in.blockId.empty()) {
        const Block* child = t.getBlock(in.blockId);
        if (child && !child->shadow) {
            traverseExprBlock(t, in.blockId, looksBlocked, h, depth + 1);
        }
    } else if (in.isLiteral && (in.literalType == 12 || in.literalType == 13)) {
        if (h.onVarRef) h.onVarRef(t, in.literalValue, in.literalType == 13, looksBlocked);
    }
}

void traverseExprBlock(const Target& t, const std::string& id, bool looksBlocked,
                       const RawHooks& h, int depth) {
    if (depth > 400) return;
    const Block* b = t.getBlock(id);
    if (!b || b->shadow) return;
    if (h.onBlock) h.onBlock(t, *b, NodeRole::Expr, looksBlocked);
    if (h.skipInputs && h.skipInputs(t, *b)) return;
    for (const auto& [k, in] : b->inputs) {
        if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
        traverseInputExpr(t, in, looksBlocked, h, depth);
    }
}

void traverseStmtChain(const Target& t, const std::string& startId, bool looksBlocked,
                       const RawHooks& h, int depth);

void traverseUnit(const Unit& u, const RawHooks& h) {
    if (!u.target || !u.root) return;
    const Target& t = *u.target;
    if (u.kind == UnitKind::Procedure) {
        if (h.onBlock) h.onBlock(t, *u.root, NodeRole::ProcedureHeader, false);
        traverseStmtChain(t, u.root->next, false, h, 1);
        return;
    }
    if (u.rootIsEvent) {
        if (h.onBlock) h.onBlock(t, *u.root, NodeRole::Event, false);
        if (!(h.skipInputs && h.skipInputs(t, *u.root))) {
            for (const auto& [k, in] : u.root->inputs) {
                if (k == "SUBSTACK" || k == "SUBSTACK2") continue;
                traverseInputExpr(t, in, false, h, 1);
            }
        }
        traverseStmtChain(t, u.root->next, false, h, 1);
    } else {
        traverseStmtChain(t, u.root->id, false, h, 1);
    }
}

void traverseStmtChain(const Target& t, const std::string& startId, bool looksBlocked,
                       const RawHooks& h, int depth) {
    if (depth > 400) return;
    std::string cur = startId;
    int guard = 0;
    while (!cur.empty() && guard++ < 200000) {
        const Block* b = t.getBlock(cur);
        if (!b || b->shadow) break;
        bool childLooksBlocked = looksBlocked || (b->opcode == "sensing_askandwait");
        bool reporterStmt = isReporterOpcode(b->opcode);
        if (h.onBlock) {
            h.onBlock(t, *b, reporterStmt ? NodeRole::ExprStmt : NodeRole::Stmt, looksBlocked);
        }
        bool skip = h.skipInputs && h.skipInputs(t, *b);
        if (!skip) {
            for (const auto& [k, in] : b->inputs) {
                if (k == "SUBSTACK" || k == "SUBSTACK2") {
                    if (isControlWithSubstackOpcode(b->opcode) && !in.blockId.empty()) {
                        traverseStmtChain(t, in.blockId, false, h, depth + 1);
                    }
                } else {
                    traverseInputExpr(t, in, childLooksBlocked, h, depth);
                }
            }
        }
        cur = b->next;
    }
}

// ---------------------------------------------------------------------------
// Unit stats used by BlockCount / StatementCount / category metrics
// ---------------------------------------------------------------------------

struct UnitStats {
    double blockCount = 0.0;
    int statementCount = 0;
    int catEvents = 0;
    int catSound = 0;
    int catMotion = 0;
    int catLooks = 0;
    int catControl = 0;
    int catSensing = 0;
    int catVariables = 0;
    int catOperators = 0;
};

int wrapperExtrasForBlock(const Target& t, const Block& b) {
    const std::string& op = b.opcode;
    int extra = 0;
    if (op == "motion_goto" || op == "motion_glideto" || op == "motion_pointtowards" ||
        op == "sensing_distanceto") {
        extra += 1; // Position node
    }
    if (op == "sensing_touchingobject") {
        const Input* in = getInput(b, "TOUCHINGOBJECTMENU");
        if (inputIsStaticShadowMenu(in)) extra += 1; // concrete Touchable node
    }
    if (op == "sensing_keypressed") {
        extra += 1; // Key node
    }
    if (op == "sensing_touchingcolor") {
        if (!inputIsDirectColorLiteral(getInput(b, "COLOR"))) extra += 1;
    }
    if (op == "sensing_coloristouchingcolor") {
        if (!inputIsDirectColorLiteral(getInput(b, "COLOR"))) extra += 1;
        if (!inputIsDirectColorLiteral(getInput(b, "COLOR2"))) extra += 1;
    }
    if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait") {
        const Input* in = getInput(b, "BACKDROP");
        if (inputIsStaticShadowMenu(in)) {
            const Block* menu = t.getBlock(in->blockId);
            std::string v = menuFieldValue(menu, "BACKDROP");
            if (v == "next backdrop" || v == "previous backdrop" || v == "random backdrop") {
                extra += 1;
            }
        }
    }
    if (op == "pen_setPenColorToColor") {
        if (!inputIsDirectColorLiteral(getInput(b, "COLOR"))) extra += 1;
    }
    if (op == "pen_setPenColorParamTo" || op == "pen_changePenColorParamBy") {
        extra += 1; // ColorParam node
    }
    return extra;
}

UnitStats computeUnitStats(const Unit& u) {
    UnitStats stats;
    RawHooks h;
    h.onBlock = [&](const Target& t, const Block& b, NodeRole role, bool looksBlocked) {
        if (role == NodeRole::ProcedureHeader) {
            stats.blockCount += 1.0;
            stats.statementCount += 1;
            return;
        }
        if (role == NodeRole::Event) {
            stats.blockCount += 1.0;
            stats.statementCount += 1;
        } else if (role == NodeRole::Stmt) {
            stats.blockCount += 1.0;
            stats.statementCount += 1;
        } else {
            stats.blockCount += 1.0;
        }
        stats.blockCount += wrapperExtrasForBlock(t, b);

        const std::string& op = b.opcode;
        if (isEventsCategoryOpcode(op)) stats.catEvents++;
        if (startsWith(op, "sound_")) stats.catSound++;
        if (startsWith(op, "motion_")) stats.catMotion++;
        if (!looksBlocked && startsWith(op, "looks_")) stats.catLooks++;
        if (isControlCountOpcode(op)) stats.catControl++;
        if (startsWith(op, "sensing_")) stats.catSensing++;
        if (startsWith(op, "data_")) stats.catVariables++;
        if (startsWith(op, "operator_")) stats.catOperators++;
    };
    h.onVarRef = [&](const Target&, const std::string&, bool, bool) {
        stats.blockCount += 1.0;
        stats.catVariables++;
    };
    traverseUnit(u, h);
    return stats;
}

struct ProgramStats {
    double blockCount = 0.0;
    int statementCount = 0;
    std::vector<UnitStats> perUnit;
    std::vector<Unit> units;
};

ProgramStats computeProgramStats(const Program& program) {
    ProgramStats ps;
    ps.units = collectUnits(program);
    ps.perUnit.reserve(ps.units.size());
    for (const Unit& u : ps.units) {
        UnitStats s = computeUnitStats(u);
        ps.blockCount += s.blockCount;
        ps.statementCount += s.statementCount;
        ps.perUnit.push_back(s);
    }
    return ps;
}

// ---------------------------------------------------------------------------
// AvgVariableLengthCount helpers
// ---------------------------------------------------------------------------

void collectVariableNames(const Program& program, std::unordered_set<std::string>& names) {
    auto units = collectUnits(program);
    RawHooks h;
    h.onBlock = [&](const Target&, const Block& b, NodeRole, bool) {
        auto vit = b.fields.find("VARIABLE");
        if (vit != b.fields.end() && !vit->second.value.empty()) {
            names.insert(vit->second.value);
        }
        auto lit = b.fields.find("LIST");
        if (lit != b.fields.end() && !lit->second.value.empty()) {
            names.insert(lit->second.value);
        }
        if (b.opcode == "sensing_of") {
            std::string prop = getFieldValue(b, "PROPERTY");
            std::string lo = lowerAscii(prop);
            static const std::unordered_set<std::string> fixed = {
                "y position", "x position", "direction", "size", "volume",
                "backdrop name", "backdrop #", "costume name", "costume #"
            };
            if (!prop.empty() && fixed.count(lo) == 0) names.insert(prop);
        }
    };
    h.onVarRef = [&](const Target&, const std::string& name, bool, bool) {
        names.insert(name);
    };
    for (const Unit& u : units) traverseUnit(u, h);
}

// ---------------------------------------------------------------------------
// CT metric helper traversals
// ---------------------------------------------------------------------------

void scanBlocks(const Program& program,
                const std::function<void(const Target&, const Block&)>& onBlock,
                const std::function<bool(const Target&, const Block&)>& skipInputs) {
    auto units = collectUnits(program);
    RawHooks h;
    h.onBlock = [&](const Target& t, const Block& b, NodeRole, bool) {
        if (onBlock) onBlock(t, b);
    };
    h.skipInputs = skipInputs;
    for (const Unit& u : units) traverseUnit(u, h);
}

bool isDataRepScore3Opcode(const std::string& op) {
    static const std::unordered_set<std::string> s = {
        "data_addtolist", "data_deletealloflist", "data_deleteoflist",
        "data_insertatlist", "data_replaceitemoflist",
        "data_lengthoflist", "data_itemoflist", "data_listcontainsitem",
        "data_showlist", "data_hidelist"
    };
    return s.count(op) > 0;
}

bool isDataRepScore2Opcode(const std::string& op) {
    return op == "data_setvariableto" || op == "data_changevariableby" ||
           op == "data_showvariable" || op == "data_hidevariable";
}

bool isDataRepScore1Opcode(const std::string& op) {
    static const std::unordered_set<std::string> s = {
        // SpriteMotionStmt (including SetDragMode, which is a SpriteMotionStmt in LitterBox)
        "motion_movesteps", "motion_turnright", "motion_turnleft", "motion_gotoxy",
        "motion_goto", "motion_glideto", "motion_glidesecstoxy", "motion_pointindirection",
        "motion_pointtowards", "motion_changexby", "motion_changeyby", "motion_setx",
        "motion_sety", "motion_ifonedgebounce", "motion_setrotationstyle", "sensing_setdragmode",
        // SpriteLookStmt
        "looks_show", "looks_hide", "looks_sayforsecs", "looks_say", "looks_thinkforsecs",
        "looks_think", "looks_switchcostumeto", "looks_nextcostume", "looks_changesizeby",
        "looks_setsizeto", "looks_gotofrontback", "looks_goforwardbackwardlayers",
        // ActorLookStmt pieces explicitly overridden
        "looks_changeeffectby", "looks_seteffectto", "looks_cleargraphiceffects",
        "looks_nextbackdrop", "looks_switchbackdropto", "looks_switchbackdroptoandwait"
    };
    return s.count(op) > 0;
}

bool isDataRepStopOpcode(const std::string& op) {
    return isDataRepScore3Opcode(op) || isDataRepScore2Opcode(op) || isDataRepScore1Opcode(op);
}

double ctAbstraction(const Program& program) {
    int score = 0;
    int actorsWithManyScripts = 0;
    bool hasProcedure = false;
    bool hasCloneScript = false;
    for (const Target& t : program.targets) {
        int scriptCount = 0;
        for (const Unit& u : collectUnits(program)) {
            if (u.target != &t) continue;
            if (u.kind == UnitKind::Procedure) {
                hasProcedure = true;
            } else {
                scriptCount++;
                if (u.rootIsEvent && u.root && u.root->opcode == "control_start_as_clone") {
                    hasCloneScript = true;
                }
            }
        }
        if (scriptCount > 1) actorsWithManyScripts++;
    }
    if (actorsWithManyScripts > 1) score = std::max(score, 1);
    if (hasProcedure) score = std::max(score, 2);
    if (hasCloneScript) score = 3;
    return static_cast<double>(score);
}

double ctDataRepresentation(const Program& program) {
    int score = 0;
    scanBlocks(program,
               [&](const Target&, const Block& b) {
                   if (isDataRepScore3Opcode(b.opcode)) score = std::max(score, 3);
                   else if (isDataRepScore2Opcode(b.opcode)) score = std::max(score, 2);
                   else if (isDataRepScore1Opcode(b.opcode)) score = std::max(score, 1);
               },
               [](const Target&, const Block& b) { return isDataRepStopOpcode(b.opcode); });
    return static_cast<double>(score);
}

bool isControlOpcodeWithSubstack(const std::string& op) {
    return isControlWithSubstackOpcode(op);
}

int rawChainLength(const Target& t, const std::string& startId) {
    int n = 0;
    std::string cur = startId;
    int guard = 0;
    while (!cur.empty() && guard++ < 200000) {
        const Block* b = t.getBlock(cur);
        if (!b) break;
        n++;
        cur = b->next;
    }
    return n;
}

double ctFlowControl(const Program& program) {
    int score = 0;
    auto units = collectUnits(program);
    for (const Unit& u : units) {
        if (!u.target || !u.root) continue;
        const Target& t = *u.target;
        if (rawChainLength(t, u.bodyStart) > 1) score = std::max(score, 1);
        RawHooks h;
        h.onBlock = [&](const Target& tt, const Block& b, NodeRole, bool) {
            if (b.opcode == "control_repeat_until") score = std::max(score, 3);
            else if (b.opcode == "control_repeat" || b.opcode == "control_forever") {
                score = std::max(score, 2);
            }
            if (isControlOpcodeWithSubstack(b.opcode)) {
                const Input* s1 = getInput(b, "SUBSTACK");
                if (s1 && !s1->blockId.empty() && rawChainLength(tt, s1->blockId) > 1) {
                    score = std::max(score, 1);
                }
                const Input* s2 = getInput(b, "SUBSTACK2");
                if (s2 && !s2->blockId.empty() && rawChainLength(tt, s2->blockId) > 1) {
                    score = std::max(score, 1);
                }
            }
        };
        traverseUnit(u, h);
    }
    return static_cast<double>(score);
}

double ctLogic(const Program& program) {
    int score = 0;
    scanBlocks(program,
               [&](const Target&, const Block& b) {
                   if (b.opcode == "operator_and" || b.opcode == "operator_or" ||
                       b.opcode == "operator_not") {
                       score = std::max(score, 3);
                   } else if (b.opcode == "control_if_else") {
                       score = std::max(score, 2);
                   } else if (b.opcode == "control_if") {
                       score = std::max(score, 1);
                   }
               },
               [](const Target&, const Block& b) {
                   return b.opcode == "operator_and" || b.opcode == "operator_or" ||
                          b.opcode == "operator_not";
               });
    return static_cast<double>(score);
}

double ctParallelization(const Program& program) {
    int score = 0;
    std::unordered_map<std::string, int> counts;
    auto bump = [&](const std::string& key, int dupScore) {
        int c = ++counts[key];
        if (c > 1) score = std::max(score, dupScore);
    };
    auto canonicalNumKey = [&](const Target& t, const Input* in) -> std::string {
        std::function<std::string(const Input*, int)> rec = [&](const Input* ip, int d) -> std::string {
            if (!ip) return "null";
            if (d > 50) return "deep";
            if (!ip->blockId.empty()) {
                const Block* cb = t.getBlock(ip->blockId);
                if (!cb) return "missing";
                if (cb->shadow) return "shadow:" + cb->opcode;
                std::string key = "op:" + cb->opcode;
                for (const auto& [k, v] : cb->fields) {
                    key += "|f:" + k + "=" + v.value;
                }
                for (const auto& [k, v] : cb->inputs) {
                    key += "|i:" + k + "=" + rec(&v, d + 1);
                }
                return key;
            }
            if (!ip->isLiteral) return "null";
            if (ip->literalType == 12 || ip->literalType == 13) {
                return std::string(ip->literalType == 13 ? "list:" : "var:") + ip->literalValue;
            }
            if (ip->literalType == 4 || ip->literalType == 5 || ip->literalType == 6 ||
                ip->literalType == 7 || ip->literalType == 8 || ip->literalType == 10) {
                double d = 0.0;
                if (parseJavaDouble(ip->literalValue, d)) {
                    std::string s = "num:";
                    if (std::isnan(d)) s += "nan";
                    else if (std::isinf(d)) s += d > 0 ? "inf" : "-inf";
                    else {
                        char buf[64];
                        auto r = std::to_chars(buf, buf + sizeof(buf), d, std::chars_format::general);
                        if (r.ec == std::errc()) s.append(buf, r.ptr);
                    }
                    return s;
                }
                return "str:" + ip->literalValue;
            }
            if (ip->literalType == 9) return "color:" + lowerAscii(ip->literalValue);
            if (ip->literalType == 11) return "broadcast:" + ip->literalValue;
            return "lit:" + std::to_string(ip->literalType) + ":" + ip->literalValue;
        };
        return rec(in, 0);
    };
    for (const Unit& u : collectUnits(program)) {
        if (u.kind != UnitKind::Script || !u.rootIsEvent || !u.root || !u.target) continue;
        const Target& t = *u.target;
        const std::string& op = u.root->opcode;
        if (op == "event_whenbroadcastreceived") {
            std::string key = "recv:" + getFieldValue(*u.root, "BROADCAST_OPTION");
            bump(key, 3);
        } else if (op == "event_whenbackdropswitchesto") {
            std::string v = getFieldValue(*u.root, "BACKDROP");
            if (v.empty()) v = getFieldValue(*u.root, "BACKDROP_OPTION");
            bump("backdrop:" + v, 3);
        } else if (op == "event_whengreaterthan") {
            std::string attr = normalizeSensingAttribute(
                getFieldValue(*u.root, "WHENGREATERTHANMENU"));
            std::string val = canonicalNumKey(t, getInput(*u.root, "VALUE"));
            bump("attr:" + attr + "|" + val, 3);
        } else if (op == "event_whenkeypressed") {
            int code = keyCodeFromRawValue(getFieldValue(*u.root, "KEY_OPTION"));
            bump("key:" + std::to_string(code), 2);
        } else if (op == "event_whenthisspriteclicked") {
            bump("clicked", 2);
        } else if (op == "event_whenstageclicked") {
            bump("stageclicked", 2);
        } else if (op == "event_whenflagclicked") {
            bump("greenflag", 1);
        }
    }
    return static_cast<double>(score);
}

double ctSynchronization(const Program& program) {
    int score = 0;
    scanBlocks(program,
               [&](const Target&, const Block& b) {
                   const std::string& op = b.opcode;
                   if (op == "control_wait_until" || op == "event_whenbackdropswitchesto" ||
                       op == "event_broadcastandwait") {
                       score = std::max(score, 3);
                   } else if (op == "event_broadcast" || op == "event_whenbroadcastreceived" ||
                              op == "control_stop") {
                       score = std::max(score, 2);
                   } else if (op == "control_wait") {
                       score = std::max(score, 1);
                   }
               },
               [](const Target&, const Block& b) {
                   const std::string& op = b.opcode;
                   return op == "control_wait_until" || op == "event_whenbackdropswitchesto" ||
                          op == "event_broadcastandwait" || op == "event_broadcast" ||
                          op == "control_stop" || op == "control_wait";
               });
    return static_cast<double>(score);
}

double ctUserInteractivity(const Program& program) {
    int score = 0;
    scanBlocks(program,
               [&](const Target& t, const Block& b) {
                   const std::string& op = b.opcode;
                   if (op == "event_whengreaterthan") {
                       std::string attr = normalizeSensingAttribute(
                           getFieldValue(b, "WHENGREATERTHANMENU"));
                       if (attr == "loudness") score = std::max(score, 3);
                   }
                   if (op == "event_whenflagclicked") score = std::max(score, 1);
                   if (op == "event_whenkeypressed" || op == "event_whenthisspriteclicked" ||
                       op == "event_whenstageclicked" || op == "sensing_mousedown" ||
                       op == "sensing_mousex" || op == "sensing_mousey" ||
                       op == "sensing_keypressed" || op == "sensing_askandwait" ||
                       op == "sensing_answer") {
                       score = std::max(score, 2);
                   }
                   if ((op == "motion_goto" && isMouseMenuTarget(t, b, "TO", "TO")) ||
                       (op == "motion_glideto" && isMouseMenuTarget(t, b, "TO", "TO")) ||
                       (op == "motion_pointtowards" &&
                        isMouseMenuTarget(t, b, "TOWARDS", "TOWARDS")) ||
                       (op == "sensing_distanceto" &&
                        isMouseMenuTarget(t, b, "DISTANCETOMENU", "DISTANCETOMENU"))) {
                       score = std::max(score, 2);
                   }
                   if (op == "sensing_touchingobject" &&
                       isMouseMenuTarget(t, b, "TOUCHINGOBJECTMENU", "TOUCHINGOBJECTMENU")) {
                       score = std::max(score, 2);
                   }
               },
               [](const Target&, const Block& b) {
                   const std::string& op = b.opcode;
                   return op == "sensing_mousedown" || op == "sensing_mousex" ||
                          op == "sensing_mousey" || op == "sensing_keypressed" ||
                          op == "sensing_askandwait" || op == "sensing_answer";
               });
    return static_cast<double>(score);
}

double ctScoreTotal(const Program& program) {
    return ctAbstraction(program) + ctDataRepresentation(program) + ctFlowControl(program) +
           ctLogic(program) + ctParallelization(program) + ctSynchronization(program) +
           ctUserInteractivity(program);
}

// ---------------------------------------------------------------------------
// Metric extractor boilerplate
// ---------------------------------------------------------------------------

class FnMetric : public MetricExtractor {
public:
    FnMetric(std::string name, std::function<double(const Program&)> fn)
        : name_(std::move(name)), fn_(std::move(fn)) {}

    std::string name() const override { return name_; }
    double calculate(const Program& program) const override { return fn_(program); }

private:
    std::string name_;
    std::function<double(const Program&)> fn_;
};

} // namespace

void registerMetricsPart1(MetricList& out) {
    out.push_back(std::make_unique<FnMetric>(
        "avg_block_statement_count",
        [](const Program& p) {
            ProgramStats ps = computeProgramStats(p);
            return ps.statementCount > 0
                       ? ps.blockCount / static_cast<double>(ps.statementCount)
                       : 0.0;
        }));

    out.push_back(std::make_unique<FnMetric>(
        "avg_line_width_count",
        [](const Program& p) { return calculateAvgLineWidth(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "avg_variable_length_count",
        [](const Program& p) {
            std::unordered_set<std::string> names;
            collectVariableNames(p, names);
            if (names.empty()) return 0.0;
            size_t total = 0;
            for (const auto& n : names) total += javaStringLength(n);
            float avg = static_cast<float>(total) / static_cast<float>(names.size());
            return static_cast<double>(avg);
        }));

    out.push_back(std::make_unique<FnMetric>(
        "backdrop_count",
        [](const Program& p) {
            double count = 0.0;
            for (const Target& t : p.targets) {
                if (t.isStage) count += static_cast<double>(t.costumes.size());
            }
            return count;
        }));

    out.push_back(std::make_unique<FnMetric>(
        "block_count",
        [](const Program& p) { return computeProgramStats(p).blockCount; }));

    out.push_back(std::make_unique<FnMetric>(
        "boolean_operation_count",
        [](const Program& p) {
            int count = 0;
            scanBlocks(p,
                       [&](const Target&, const Block& b) {
                           if (b.opcode == "operator_and" || b.opcode == "operator_or" ||
                               b.opcode == "operator_not") {
                               count++;
                           }
                       },
                       nullptr);
            return static_cast<double>(count);
        }));

    out.push_back(std::make_unique<FnMetric>(
        "category_entropy",
        [](const Program& p) {
            ProgramStats ps = computeProgramStats(p);
            double programCount = 0.0;
            const double ln2 = std::log(2.0);
            for (const UnitStats& s : ps.perUnit) {
                if (s.blockCount == 0.0) continue;
                const std::array<double, 8> cats = {
                    static_cast<double>(s.catEvents), static_cast<double>(s.catSound),
                    static_cast<double>(s.catMotion), static_cast<double>(s.catLooks),
                    static_cast<double>(s.catControl), static_cast<double>(s.catSensing),
                    static_cast<double>(s.catVariables), static_cast<double>(s.catOperators)
                };
                double localEntropy = 0.0;
                for (double c : cats) {
                    double pX = c / s.blockCount;
                    if (pX == 0.0) continue;
                    localEntropy += pX * (std::log(pX) / ln2);
                }
                programCount += localEntropy;
            }
            return -programCount;
        }));

    out.push_back(std::make_unique<FnMetric>(
        "cohesion",
        [](const Program& p) {
            ProgramStats ps = computeProgramStats(p);
            double count = 0.0;
            for (const UnitStats& s : ps.perUnit) {
                int distinct = 0;
                if (s.catEvents > 0) distinct++;
                if (s.catSound > 0) distinct++;
                if (s.catMotion > 0) distinct++;
                if (s.catLooks > 0) distinct++;
                if (s.catControl > 0) distinct++;
                if (s.catSensing > 0) distinct++;
                if (s.catVariables > 0) distinct++;
                if (s.catOperators > 0) distinct++;
                if (s.blockCount != 0.0) {
                    count += static_cast<double>(distinct) / s.blockCount;
                }
            }
            return count;
        }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_average",
        [](const Program& p) { return ctScoreTotal(p) / 7.0; }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score",
        [](const Program& p) { return ctScoreTotal(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_abstraction",
        [](const Program& p) { return ctAbstraction(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_data_representation",
        [](const Program& p) { return ctDataRepresentation(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_flow_control",
        [](const Program& p) { return ctFlowControl(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_logic",
        [](const Program& p) { return ctLogic(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_parallelization",
        [](const Program& p) { return ctParallelization(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_synchronization",
        [](const Program& p) { return ctSynchronization(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "ct_score_user_interactivity",
        [](const Program& p) { return ctUserInteractivity(p); }));

    out.push_back(std::make_unique<FnMetric>(
        "control_block_count",
        [](const Program& p) {
            ProgramStats ps = computeProgramStats(p);
            int count = 0;
            for (const UnitStats& s : ps.perUnit) count += s.catControl;
            return static_cast<double>(count);
        }));

    out.push_back(std::make_unique<FnMetric>(
        "costume_count",
        [](const Program& p) {
            double count = 0.0;
            for (const Target& t : p.targets) {
                if (!t.isStage) count += static_cast<double>(t.costumes.size());
            }
            return count;
        }));

    out.push_back(std::make_unique<FnMetric>(
        "events_block_count",
        [](const Program& p) {
            ProgramStats ps = computeProgramStats(p);
            int count = 0;
            for (const UnitStats& s : ps.perUnit) count += s.catEvents;
            return static_cast<double>(count);
        }));
}

} // namespace xyo::lint
