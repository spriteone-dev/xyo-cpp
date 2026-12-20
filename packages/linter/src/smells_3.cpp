#include "registry.hpp"

#include "xyo_lint/ast.hpp"
#include "xyo_lint/issue.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xyo::lint {
namespace {

bool isDependentMenuOpcode(const std::string& opcode) {
    static const std::unordered_set<std::string> kMenus = {
        "motion_goto_menu",
        "motion_glideto_menu",
        "motion_pointtowards_menu",
        "looks_costume",
        "looks_backdrops",
        "sound_sounds_menu",
        "control_create_clone_of_menu",
        "sensing_distancetomenu",
        "sensing_touchingobjectmenu",
        "sensing_keyoptions",
        "sensing_of_object_menu",
        "pen_menu_colorParam",
        "text2speech_menu_voices",
        "text2speech_menu_languages",
        "music_menu_DRUM",
        "note",
        "music_menu_INSTRUMENT",
        "translate_menu_languages",
        "videoSensing_menu_VIDEO_STATE",
        "videoSensing_menu_ATTRIBUTE",
        "videoSensing_menu_SUBJECT",
    };
    return kMenus.find(opcode) != kMenus.end();
}

bool isEventRootOpcode(const std::string& opcode) {
    static const std::unordered_set<std::string> kEventOpcodes = {
        "event_whenflagclicked",
        "event_whenstageclicked",
        "event_whenthisspriteclicked",
        "event_whenbroadcastreceived",
        "event_whenbackdropswitchesto",
        "event_whengreaterthan",
        "event_whenkeypressed",
        "control_start_as_clone",
        "when_board_launch",
        "main",
        "when_board_shake",
        "when_board_tilt",
        "when_board_button",
        "when_volume_over",
        "when_brightness_less",
        "when_button_press",
        "videoSensing_whenMotionGreaterThan",
        "quantum_whenSuperpositionStart",
        "quantum_whenEntanglementStart",
        "quantum_whenMeasured",
    };
    return kEventOpcodes.find(opcode) != kEventOpcodes.end();
}

bool isBoolExprOpcode(const std::string& opcode) {
    static const std::unordered_set<std::string> kBoolOpcodes = {
        "sensing_touchingobject",
        "sensing_touchingcolor",
        "sensing_coloristouchingcolor",
        "sensing_keypressed",
        "sensing_mousedown",
        "operator_gt",
        "operator_lt",
        "operator_equals",
        "operator_and",
        "operator_or",
        "operator_not",
        "operator_contains",
        "data_listcontainsitem",
        "event_led_matrix_position_is_light",
        "event_button_pressed",
        "event_connect_rocky",
        "event_is_shaked",
        "event_is_tilt",
        "event_is_orientate_to",
        "rocky_event_obstacles_ahead",
        "event_is_color",
        "event_external_linefollower",
        "event_board_button_pressed",
        "event_ir_remote",
    };
    return kBoolOpcodes.find(opcode) != kBoolOpcodes.end();
}

bool isIgnoredForStmtList(const Block& block) {
    if (isDependentMenuOpcode(block.opcode)) return true;
    if (block.opcode == "procedures_definition" || block.opcode == "procedures_prototype") return true;
    if (block.shadow &&
        (block.opcode == "argument_reporter_string_number" ||
         block.opcode == "argument_reporter_boolean")) {
        return true;
    }
    return false;
}

std::vector<const Block*> getStmtList(const Target& target, const std::string& firstId) {
    std::vector<const Block*> out;
    std::unordered_set<std::string> seen;
    std::string id = firstId;
    while (!id.empty()) {
        if (!seen.insert(id).second) break;
        const Block* b = target.getBlock(id);
        if (!b) break;
        if (isIgnoredForStmtList(*b)) break;
        out.push_back(b);
        id = b->next;
    }
    return out;
}

std::string substackFirstId(const Block& block, const std::string& key) {
    const Input* in = getInput(block, key);
    if (!in || in->blockId.empty()) return std::string();
    return in->blockId;
}

struct ScriptContext {
    const Target* target = nullptr;
    const Block* root = nullptr;
    std::string rootId;
    std::string firstStmtId;
    bool isProcedure = false;
    bool isLoose = false;
    bool isEvent = false;
};

std::vector<ScriptContext> collectContexts(const Program& program, bool ignoreLooseBlocks,
                                           bool includeProcedures, bool includeScripts) {
    std::vector<ScriptContext> out;
    for (const Target& target : program.targets) {
        if (includeProcedures) {
            std::unordered_set<std::string> added;
            for (const std::string& id : target.blockOrder) {
                const Block* b = target.getBlock(id);
                if (!b || b->opcode != "procedures_definition") continue;
                ScriptContext ctx;
                ctx.target = &target;
                ctx.root = b;
                ctx.rootId = id;
                ctx.firstStmtId = b->next;
                ctx.isProcedure = true;
                out.push_back(std::move(ctx));
                added.insert(id);
            }
            for (const ProcedureInfo& proc : target.procedures) {
                if (added.find(proc.defBlockId) != added.end()) continue;
                const Block* b = target.getBlock(proc.defBlockId);
                if (!b) continue;
                ScriptContext ctx;
                ctx.target = &target;
                ctx.root = b;
                ctx.rootId = proc.defBlockId;
                ctx.firstStmtId = b->next;
                ctx.isProcedure = true;
                out.push_back(std::move(ctx));
                added.insert(proc.defBlockId);
            }
        }
        if (includeScripts) {
            for (const std::string& sid : target.scripts) {
                const Block* b = target.getBlock(sid);
                if (!b) continue;
                if (b->opcode == "procedures_definition" || b->opcode == "procedures_prototype") continue;
                if (isDependentMenuOpcode(b->opcode)) continue;
                const bool event = isEventRootOpcode(b->opcode);
                const bool loose = !event;
                if (loose && ignoreLooseBlocks) continue;
                ScriptContext ctx;
                ctx.target = &target;
                ctx.root = b;
                ctx.rootId = sid;
                ctx.isLoose = loose;
                ctx.isEvent = event;
                ctx.firstStmtId = event ? b->next : b->id;
                if (loose && getStmtList(target, ctx.firstStmtId).empty()) continue;
                out.push_back(std::move(ctx));
            }
        }
    }
    return out;
}

template <bool StopAtEquals, typename Fn>
void walkExprBlockT(const Target& target, const std::string& blockId,
                    std::unordered_set<std::string>& visited, const Fn& fn) {
    if (blockId.empty() || !visited.insert(blockId).second) return;
    const Block* b = target.getBlock(blockId);
    if (!b) return;
    fn(*b);
    if constexpr (StopAtEquals) {
        if (b->opcode == "operator_equals") return;
    }
    for (const auto& kv : b->inputs) {
        if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") continue;
        if (!kv.second.blockId.empty()) {
            walkExprBlockT<StopAtEquals>(target, kv.second.blockId, visited, fn);
        }
    }
}

template <bool StopAtEquals, typename Fn>
void walkStmtListT(const Target& target, const std::string& firstId,
                   std::unordered_set<std::string>& visited, const Fn& fn) {
    std::vector<const Block*> stmts = getStmtList(target, firstId);
    for (const Block* b : stmts) {
        if (!b) continue;
        if (!visited.insert(b->id).second) continue;
        fn(*b);
        if constexpr (StopAtEquals) {
            if (b->opcode == "operator_equals") continue;
        }
        for (const auto& kv : b->inputs) {
            if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") {
                if (!kv.second.blockId.empty()) {
                    walkStmtListT<StopAtEquals>(target, kv.second.blockId, visited, fn);
                }
            } else if (!kv.second.blockId.empty()) {
                walkExprBlockT<StopAtEquals>(target, kv.second.blockId, visited, fn);
            }
        }
    }
}

template <bool StopAtEquals, typename Fn>
void walkContextT(const ScriptContext& ctx, const Fn& fn) {
    const Target& target = *ctx.target;
    std::unordered_set<std::string> visited;
    if (ctx.isProcedure) {
        walkStmtListT<StopAtEquals>(target, ctx.firstStmtId, visited, fn);
    } else if (ctx.isEvent) {
        walkExprBlockT<StopAtEquals>(target, ctx.rootId, visited, fn);
        walkStmtListT<StopAtEquals>(target, ctx.firstStmtId, visited, fn);
    } else {
        walkStmtListT<StopAtEquals>(target, ctx.firstStmtId, visited, fn);
    }
}

template <typename Fn>
void walkContext(const ScriptContext& ctx, const Fn& fn) {
    walkContextT<false>(ctx, fn);
}

void walkNestedStmtLists(const Target& target, const std::string& firstId,
                         std::unordered_set<std::string>& seenLists,
                         const std::function<void(const std::vector<const Block*>&)>& fn) {
    if (firstId.empty()) return;
    if (!seenLists.insert(firstId).second) return;
    std::vector<const Block*> stmts = getStmtList(target, firstId);
    if (stmts.empty()) return;
    fn(stmts);
    for (const Block* b : stmts) {
        if (!b) continue;
        for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
            std::string sub = substackFirstId(*b, key);
            if (!sub.empty()) walkNestedStmtLists(target, sub, seenLists, fn);
        }
    }
}

template <typename Fn>
void forEachStmtList(const Program& program, bool ignoreLooseBlocks,
                     const Fn& fn) {
    std::vector<ScriptContext> contexts = collectContexts(program, ignoreLooseBlocks, true, true);
    for (const ScriptContext& ctx : contexts) {
        std::unordered_set<std::string> seenLists;
        walkNestedStmtLists(*ctx.target, ctx.firstStmtId, seenLists,
                            [&](const std::vector<const Block*>& stmts) {
                                fn(ctx, stmts);
                            });
    }
}

bool parseDoubleFull(const std::string& raw, double& out) {
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && static_cast<unsigned char>(raw[begin]) <= ' ') ++begin;
    while (end > begin && static_cast<unsigned char>(raw[end - 1]) <= ' ') --end;
    if (begin == end) return false;
    std::string s = raw.substr(begin, end - begin);
    char* parseEnd = nullptr;
    double value = std::strtod(s.c_str(), &parseEnd);
    if (parseEnd == s.c_str() || *parseEnd != '\0') return false;
    out = value;
    return true;
}

std::string canonicalDouble(double value) {
    if (std::isnan(value)) return "nan";
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return std::to_string(bits);
}

struct Canonicalizer {
    const Target& target;
    std::unordered_map<std::string, std::string> cache;
    std::unordered_set<std::string> active;

    explicit Canonicalizer(const Target& t) : target(t) {}

    std::string input(const Input& in) {
        if (in.isLiteral) {
            if (in.literalType >= 4 && in.literalType <= 8) {
                double d = 0.0;
                if (parseDoubleFull(in.literalValue, d)) return "n:" + canonicalDouble(d);
                return "raw:" + in.literalValue;
            }
            if (in.literalType == 10) return "s:" + in.literalValue;
            if (in.literalType == 9) return "c:" + in.literalValue;
            if (in.literalType == 11) return "m:" + in.literalValue;
            if (in.literalType == 12) return "v:" + in.literalValue;
            if (in.literalType == 13) return "l:" + in.literalValue;
            return "lit:" + std::to_string(in.literalType) + ":" + in.literalValue;
        }
        if (!in.blockId.empty()) return "b:" + blockById(in.blockId);
        return "empty";
    }

    std::string stmtList(const std::string& firstId) {
        std::vector<const Block*> stmts = getStmtList(target, firstId);
        std::string out = "[";
        out += std::to_string(stmts.size());
        out += ":";
        for (const Block* b : stmts) {
            if (!b) continue;
            out += block(*b);
            out += ";";
        }
        out += "]";
        return out;
    }

    std::string blockById(const std::string& id) {
        if (id.empty()) return "empty";
        const Block* b = target.getBlock(id);
        if (!b) return "missing";
        return block(*b);
    }

    std::string block(const Block& b) {
        if (!b.id.empty()) {
            auto it = cache.find(b.id);
            if (it != cache.end()) return it->second;
            if (!active.insert(b.id).second) return "<cycle>";
        }
        std::string out;
        out += "B(";
        out += b.opcode;
        if (b.hasMutation) {
            out += "|m:";
            out += b.mutation.proccode;
            out += ":";
            for (size_t i = 0; i < b.mutation.argumentIds.size(); ++i) {
                if (i) out += ",";
                out += b.mutation.argumentIds[i];
            }
        }
        for (const auto& kv : b.fields) {
            out += "|f";
            out += kv.first;
            out += "=";
            out += kv.second.value;
        }
        for (const auto& kv : b.inputs) {
            out += "|i";
            out += kv.first;
            out += "=";
            if (kv.first == "SUBSTACK" || kv.first == "SUBSTACK2") {
                out += stmtList(kv.second.blockId);
            } else {
                out += input(kv.second);
            }
        }
        out += ")";
        if (!b.id.empty()) {
            active.erase(b.id);
            cache[b.id] = out;
        }
        return out;
    }
};

bool equalsIgnoreCaseAscii(const std::string& a, const char* b) {
    size_t n = std::char_traits<char>::length(b);
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

int javaDoubleToInt(double value) {
    if (std::isnan(value)) return 0;
    if (value >= 2147483647.0) return 2147483647;
    if (value <= -2147483648.0) return -2147483648;
    return static_cast<int>(value);
}

struct EqualsOperand {
    bool isBoolExpr = false;
    bool isNumberLiteral = false;
    bool isStringLiteral = false;
    double number = 0.0;
    std::string text;
};

EqualsOperand analyzeEqualsOperand(const Target& target, const Input* input) {
    EqualsOperand out;
    if (!input) return out;
    if (input->isLiteral) {
        if (input->literalType == 12 || input->literalType == 13) {
            return out;
        }
        if (input->literalType == 11 || input->literalType == 9) {
            out.isStringLiteral = true;
            out.text = input->literalValue;
            return out;
        }
        if ((input->literalType >= 4 && input->literalType <= 8) || input->literalType == 10) {
            double d = 0.0;
            if (parseDoubleFull(input->literalValue, d)) {
                out.isNumberLiteral = true;
                out.number = d;
            } else {
                out.isStringLiteral = true;
                out.text = input->literalValue;
            }
            return out;
        }
        return out;
    }
    if (!input->blockId.empty()) {
        const Block* b = target.getBlock(input->blockId);
        if (b && isBoolExprOpcode(b->opcode)) out.isBoolExpr = true;
    }
    return out;
}

bool isTrueLiteral(const EqualsOperand& op) {
    if (op.isNumberLiteral) return javaDoubleToInt(op.number) == 1;
    if (op.isStringLiteral) return equalsIgnoreCaseAscii(op.text, "true");
    return false;
}

bool isFalseLiteral(const EqualsOperand& op) {
    if (op.isNumberLiteral) return javaDoubleToInt(op.number) == 0;
    if (op.isStringLiteral) return equalsIgnoreCaseAscii(op.text, "false");
    return false;
}

int statementSequenceCount(const Target& target, const std::vector<const Block*>& stmts) {
    int length = static_cast<int>(stmts.size());
    for (const Block* stmt : stmts) {
        if (!stmt) continue;
        if (stmt->opcode == "control_if_else") {
            length += statementSequenceCount(target, getStmtList(target, substackFirstId(*stmt, "SUBSTACK")));
            length += statementSequenceCount(target, getStmtList(target, substackFirstId(*stmt, "SUBSTACK2")));
        } else if (stmt->opcode == "control_if") {
            length += statementSequenceCount(target, getStmtList(target, substackFirstId(*stmt, "SUBSTACK")));
        } else if (stmt->opcode == "control_forever" ||
                   stmt->opcode == "control_repeat" ||
                   stmt->opcode == "control_repeat_until") {
            length += statementSequenceCount(target, getStmtList(target, substackFirstId(*stmt, "SUBSTACK")));
        }
    }
    return length;
}

std::string broadcastMessageKey(const Target& target, const Block& block,
                                Canonicalizer& canon) {
    const Input* input = getInput(block, "BROADCAST_INPUT");
    if (!input) {
        auto field = block.fields.find("BROADCAST_OPTION");
        if (field != block.fields.end()) return "s:" + field->second.value;
        return "missing";
    }
    if (input->isLiteral) {
        if (input->literalType == 10 || input->literalType == 11 || input->literalType == 9) {
            return "s:" + input->literalValue;
        }
        if (input->literalType >= 4 && input->literalType <= 8) {
            double d = 0.0;
            if (parseDoubleFull(input->literalValue, d)) return "n:" + canonicalDouble(d);
            return "raw:" + input->literalValue;
        }
        return "lit:" + std::to_string(input->literalType) + ":" + input->literalValue;
    }
    if (!input->blockId.empty()) {
        const Block* b = target.getBlock(input->blockId);
        if (b) {
            auto field = b->fields.find("BROADCAST_OPTION");
            if (field != b->fields.end() && !field->second.value.empty()) {
                return "s:" + field->second.value;
            }
            return "x:" + canon.block(*b);
        }
    }
    return "empty";
}

void scanMessageOtherPlaces(const Target& target, const std::string& firstId,
                            bool parentIsScript, std::unordered_set<std::string>& other,
                            std::unordered_set<std::string>& seenLists,
                            Canonicalizer& canon) {
    if (firstId.empty()) return;
    if (!seenLists.insert(firstId).second) return;
    std::vector<const Block*> stmts = getStmtList(target, firstId);
    for (size_t index = 0; index < stmts.size(); ++index) {
        const Block* b = stmts[index];
        if (!b) continue;
        if (b->opcode == "event_broadcast" || b->opcode == "event_broadcastandwait") {
            if (index > 0 || !parentIsScript) {
                other.insert(broadcastMessageKey(target, *b, canon));
            }
        }
        for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
            std::string sub = substackFirstId(*b, key);
            if (!sub.empty()) {
                scanMessageOtherPlaces(target, sub, false, other, seenLists, canon);
            }
        }
    }
}

const char* const kDefaultSpriteNames[] = {
    "스프라이트",
    "Actor",
    "Aktè",
    "Ator",
    "Ciplun",
    "Duszek",
    "Figur",
    "Figura",
    "Gariņš",
    "Hahmo",
    "i-Sprite",
    "Kihusika",
    "Kukla",
    "Lik",
    "Motšeakarolo",
    "Nhân vật",
    "Obchecto",
    "Objeto",
    "Parehe",
    "Pêlîstik",
    "Personaj",
    "Personatge",
    "Personaxe",
    "Pertsonaia",
    "Postava",
    "Rolulo",
    "Sprait",
    "Sprajt",
    "Sprayt",
    "Sprid",
    "Sprìd",
    "Sprite",
    "Spriti",
    "Szereplő",
    "Teikning",
    "Umlingisi",
    "Veikėjas",
    "Αντικείμενο",
    "Анагӡаҩ",
    "Дүрс",
    "Лик",
    "Спрайт",
    "სპრაიტი",
    "Կերպար",
    "דמות",
    "الكائن",
    "تەن",
    "شکلک",
    "ገፀ-ባህርይ",
    "স্প্রাইট",
    "ସ୍ପ୍ରାଇଟ",
    "สไปรต์",
    "តួអង្គ",
    "スプライト",
    "角色",
};

const char* const kDefaultSpriteNamesLower[] = {
    "스프라이트",
    "actor",
    "aktè",
    "ator",
    "ciplun",
    "duszek",
    "figur",
    "figura",
    "gariņš",
    "hahmo",
    "i-sprite",
    "kihusika",
    "kukla",
    "lik",
    "motšeakarolo",
    "nhân vật",
    "obchecto",
    "objeto",
    "parehe",
    "pêlîstik",
    "personaj",
    "personatge",
    "personaxe",
    "pertsonaia",
    "postava",
    "rolulo",
    "sprait",
    "sprajt",
    "sprayt",
    "sprid",
    "sprìd",
    "sprite",
    "spriti",
    "szereplő",
    "teikning",
    "umlingisi",
    "veikėjas",
    "αντικείμενο",
    "анагӡаҩ",
    "дүрс",
    "лик",
    "спрайт",
    "სპრაიტი",
    "կերպար",
    "דמות",
    "الكائن",
    "تەن",
    "شکلک",
    "ገፀ-ባህርይ",
    "স্প্রাইট",
    "ସ୍ପ୍ରାଇଟ",
    "สไปรต์",
    "តួអង្គ",
    "スプライト",
    "角色",
};

const std::unordered_set<std::string>& defaultSpriteNames() {
    static const std::unordered_set<std::string> kNames = [] {
        std::unordered_set<std::string> names;
        for (const char* name : kDefaultSpriteNames) names.insert(name);
        for (const char* name : kDefaultSpriteNamesLower) names.insert(name);
        return names;
    }();
    return kNames;
}

std::string asciiLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string trimSpriteName(std::string name) {
    size_t begin = 0;
    size_t end = name.size();
    while (begin < end && static_cast<unsigned char>(name[begin]) <= ' ') ++begin;
    while (end > begin && static_cast<unsigned char>(name[end - 1]) <= ' ') --end;
    name = name.substr(begin, end - begin);
    size_t cut = name.size();
    while (cut > 0) {
        unsigned char c = static_cast<unsigned char>(name[cut - 1]);
        const bool digit = (c >= '0' && c <= '9');
        const bool ws = (c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r');
        if (!digit && !ws) break;
        --cut;
    }
    name.resize(cut);
    return name;
}

class NestedLoopsFinder final : public IssueFinder {
public:
    std::string name() const override { return "nested_loops"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Medium; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<ScriptContext> contexts = collectContexts(program, ignoreLooseBlocks, true, true);
        for (const ScriptContext& ctx : contexts) {
            const Target& target = *ctx.target;
            walkContext(ctx, [&](const Block& b) {
                if (b.opcode != "control_repeat_until" &&
                    b.opcode != "control_repeat" &&
                    b.opcode != "control_forever") {
                    return;
                }
                std::vector<const Block*> body =
                    getStmtList(target, substackFirstId(b, "SUBSTACK"));
                if (body.size() != 1 || !body[0]) return;
                const std::string& nested = body[0]->opcode;
                if (nested == "control_repeat_until" ||
                    nested == "control_repeat" ||
                    nested == "control_forever") {
                    out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Medium,
                                        target.name, ctx.rootId, b.id, name()});
                }
            });
        }
    }
};

class PointlessTimerResetFinder final : public IssueFinder {
public:
    std::string name() const override { return "pointless_timer_reset"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        struct ResetSite {
            std::string actor;
            std::string scriptId;
            std::string blockId;
        };
        std::vector<ResetSite> resets;
        bool timerUsed = false;
        std::vector<ScriptContext> contexts = collectContexts(program, ignoreLooseBlocks, true, true);
        for (const ScriptContext& ctx : contexts) {
            const Target& target = *ctx.target;
            walkContext(ctx, [&](const Block& b) {
                if (b.opcode == "sensing_timer") {
                    timerUsed = true;
                } else if (b.opcode == "sensing_resettimer") {
                    resets.push_back(ResetSite{target.name, ctx.rootId, b.id});
                }
            });
        }
        if (timerUsed) return;
        for (const ResetSite& site : resets) {
            out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Low,
                                site.actor, site.scriptId, site.blockId, name()});
        }
    }
};

class SameVariableDifferentSpriteFinder final : public IssueFinder {
public:
    std::string name() const override { return "same_variable_different_sprite"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool /*ignoreLooseBlocks*/) const override {
        struct Decl {
            std::string name;
            std::string actor;
        };
        std::vector<Decl> variables;
        std::vector<Decl> lists;
        for (const Target& target : program.targets) {
            for (const auto& kv : target.variables) {
                variables.push_back(Decl{kv.second.name, target.name});
            }
            for (const auto& kv : target.lists) {
                lists.push_back(Decl{kv.second.name, target.name});
            }
        }
        auto reportDuplicates = [&](const std::vector<Decl>& decls) {
            if (decls.size() < 2) return;
            for (size_t i = 0; i + 1 < decls.size(); ++i) {
                bool found = false;
                for (size_t j = i + 1; j < decls.size(); ++j) {
                    if (decls[i].name == decls[j].name && decls[i].actor != decls[j].actor) {
                        found = true;
                        break;
                    }
                }
                if (found) {
                    out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::High,
                                        decls[i].actor, std::string(), std::string(), name()});
                }
            }
        };
        reportDuplicates(variables);
        reportDuplicates(lists);
    }
};

class SequentialActionsFinder final : public IssueFinder {
public:
    std::string name() const override { return "sequential_actions"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        constexpr int kMinLength = 2;
        constexpr int kMinOccurrence = 3;
        forEachStmtList(program, ignoreLooseBlocks,
                        [&](const ScriptContext& ctx, const std::vector<const Block*>& stmts) {
            const Target& target = *ctx.target;
            Canonicalizer canon(target);
            const int n = static_cast<int>(stmts.size());
            auto blockCanon = [&](const Block* b) -> std::string {
                if (!b) return std::string();
                return canon.block(*b);
            };
            auto countSubsequences = [&](int startIndex,
                                         const std::vector<const Block*>& subSequence) -> int {
                int count = 0;
                const int remaining = n - startIndex;
                const int len = static_cast<int>(subSequence.size());
                if (len <= 0) return 0;
                for (int k = 0; k < remaining - len + 1; k += len) {
                    bool match = true;
                    for (int j = 0; j < len; ++j) {
                        const Block* a = stmts[startIndex + k + j];
                        const Block* b = subSequence[j];
                        if (!a || !b || blockCanon(a) != blockCanon(b)) {
                            match = false;
                            break;
                        }
                    }
                    if (!match) return count;
                    ++count;
                }
                return count;
            };
            for (int i = 0; i < n; ++i) {
                const int maxSequenceLength = (n - i) / kMinOccurrence;
                for (int sequenceLength = maxSequenceLength;
                     sequenceLength > 0 && sequenceLength < n - i;
                     --sequenceLength) {
                    if (i + sequenceLength > n) break;
                    std::vector<const Block*> currentSequence(
                        stmts.begin() + i, stmts.begin() + i + sequenceLength);
                    if (statementSequenceCount(target, currentSequence) < kMinLength) break;
                    const int numSubsequences = countSubsequences(i, currentSequence);
                    if (numSubsequences >= kMinOccurrence) {
                        const Block* first = currentSequence.empty() ? nullptr : currentSequence[0];
                        if (first) {
                            out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Low,
                                                target.name, ctx.rootId, first->id, name()});
                        }
                        i += numSubsequences * sequenceLength;
                    }
                }
            }
        });
    }
};

class SpriteNamingFinder final : public IssueFinder {
public:
    std::string name() const override { return "sprite_naming"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool /*ignoreLooseBlocks*/) const override {
        std::vector<std::string> visitedNames;
        const auto& defaults = defaultSpriteNames();
        for (const Target& target : program.targets) {
            const std::string trimmed = trimSpriteName(target.name);
            const std::string lower = asciiLower(trimmed);
            const bool isDefault = defaults.find(lower) != defaults.end();
            if (isDefault) {
                out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::High,
                                    target.name, std::string(), std::string(),
                                    "sprite_naming_default"});
                visitedNames.push_back(trimmed);
                continue;
            }
            bool duplicate = false;
            for (const std::string& visited : visitedNames) {
                if (trimmed == visited) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) {
                out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::High,
                                    target.name, std::string(), std::string(), name()});
                visitedNames.push_back(trimmed);
                continue;
            }
            visitedNames.push_back(trimmed);
        }
    }
};

class StutteringMovementFinder final : public IssueFinder {
public:
    std::string name() const override { return "stuttering_movement"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<ScriptContext> contexts = collectContexts(program, ignoreLooseBlocks, false, true);
        for (const ScriptContext& ctx : contexts) {
            if (ctx.isLoose || !ctx.root || ctx.root->opcode != "event_whenkeypressed") continue;
            const Target& target = *ctx.target;
            std::vector<const Block*> stmts = getStmtList(target, ctx.root->next);
            if (stmts.empty() || stmts.size() > 2) continue;
            bool hasPositionMove = false;
            bool hasRotation = false;
            std::unordered_set<std::string> seen;
            std::function<void(const std::string&, int)> walk;
            walk = [&](const std::string& firstId, int loopDepth) {
                std::vector<const Block*> list = getStmtList(target, firstId);
                for (const Block* b : list) {
                    if (!b) continue;
                    if (!seen.insert(b->id).second) continue;
                    if (b->opcode == "motion_movesteps" ||
                        b->opcode == "motion_changexby" ||
                        b->opcode == "motion_changeyby") {
                        if (loopDepth == 0) hasPositionMove = true;
                    } else if (b->opcode == "motion_turnright" ||
                               b->opcode == "motion_turnleft") {
                        if (loopDepth == 0) hasRotation = true;
                    }
                    int childDepth = loopDepth;
                    if (b->opcode == "control_repeat_until" || b->opcode == "control_forever") {
                        childDepth = loopDepth + 1;
                    }
                    for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
                        std::string sub = substackFirstId(*b, key);
                        if (!sub.empty()) walk(sub, childDepth);
                    }
                }
            };
            walk(ctx.root->next, 0);
            if (hasPositionMove || hasRotation) {
                out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::High,
                                    target.name, ctx.rootId, stmts[0]->id, name()});
            }
        }
    }
};

class UnnecessaryBooleanFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_boolean"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<ScriptContext> contexts = collectContexts(program, ignoreLooseBlocks, true, true);
        for (const ScriptContext& ctx : contexts) {
            const Target& target = *ctx.target;
            walkContextT<true>(ctx, [&](const Block& b) {
                if (b.opcode != "operator_equals") return;
                const Input* i1 = getInput(b, "OPERAND1");
                const Input* i2 = getInput(b, "OPERAND2");
                EqualsOperand o1 = analyzeEqualsOperand(target, i1);
                EqualsOperand o2 = analyzeEqualsOperand(target, i2);
                std::string hint;
                if (o1.isBoolExpr) {
                    if (isTrueLiteral(o2)) hint = "unnecessary_boolean_true";
                    else if (isFalseLiteral(o2)) hint = "unnecessary_boolean_false";
                } else if (o2.isBoolExpr) {
                    if (isTrueLiteral(o1)) hint = "unnecessary_boolean_true";
                    else if (isFalseLiteral(o1)) hint = "unnecessary_boolean_false";
                }
                if (!hint.empty()) {
                    out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::High,
                                        target.name, ctx.rootId, b.id, hint});
                }
            });
        }
    }
};

class UnnecessaryIfFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_if"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachStmtList(program, ignoreLooseBlocks,
                        [&](const ScriptContext& ctx, const std::vector<const Block*>& stmts) {
            const Target& target = *ctx.target;
            Canonicalizer canon(target);
            bool hasLast = false;
            std::string lastBody;
            for (const Block* s : stmts) {
                if (!s) continue;
                if (s->opcode == "control_if") {
                    std::string body =
                        canon.stmtList(substackFirstId(*s, "SUBSTACK"));
                    if (hasLast && body == lastBody) {
                        out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Low,
                                            target.name, ctx.rootId, s->id, name()});
                    }
                    hasLast = true;
                    lastBody = std::move(body);
                } else {
                    hasLast = false;
                    lastBody.clear();
                }
            }
        });
    }
};

class UnnecessaryIfAfterUntilFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_if_after_until"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        forEachStmtList(program, ignoreLooseBlocks,
                        [&](const ScriptContext& ctx, const std::vector<const Block*>& stmts) {
            const Target& target = *ctx.target;
            Canonicalizer canon(target);
            for (size_t i = 0; i + 1 < stmts.size(); ++i) {
                const Block* until = stmts[i];
                const Block* next = stmts[i + 1];
                if (!until || !next || until->opcode != "control_repeat_until") continue;
                if (next->opcode != "control_if" && next->opcode != "control_if_else") continue;
                const Input* untilCond = getInput(*until, "CONDITION");
                const Input* nextCond = getInput(*next, "CONDITION");
                std::string c1 = untilCond ? canon.input(*untilCond) : "empty";
                std::string c2 = nextCond ? canon.input(*nextCond) : "empty";
                if (c1 != c2) continue;
                const std::string hint = (next->opcode == "control_if_else")
                                             ? "unnecessary_if_after_until_else"
                                             : name();
                out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Low,
                                    target.name, ctx.rootId, next->id, hint});
            }
        });
    }
};

class UnnecessaryLoopFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_loop"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::vector<ScriptContext> contexts = collectContexts(program, ignoreLooseBlocks, true, true);
        for (const ScriptContext& ctx : contexts) {
            const Target& target = *ctx.target;
            std::unordered_set<std::string> seenLists;
            std::function<void(const std::string&)> walkList;
            walkList = [&](const std::string& firstId) {
                if (firstId.empty() || !seenLists.insert(firstId).second) return;
                std::vector<const Block*> stmts = getStmtList(target, firstId);
                for (const Block* b : stmts) {
                    if (!b) continue;
                    if (b->opcode == "control_repeat") {
                        const Input* times = getInput(*b, "TIMES");
                        if (times && times->isLiteral) {
                            std::optional<double> value;
                            if ((times->literalType >= 4 && times->literalType <= 8) ||
                                times->literalType == 10) {
                                double d = 0.0;
                                if (parseDoubleFull(times->literalValue, d)) value = d;
                            }
                            if (value && *value == 1.0) {
                                out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Low,
                                                    target.name, ctx.rootId, b->id, "loop_one"});
                            } else if (value && *value == 0.0) {
                                out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::Low,
                                                    target.name, ctx.rootId, b->id, "loop_zero"});
                            }
                        }
                        // LitterBox does not descend into RepeatTimesStmt children.
                        continue;
                    }
                    for (const char* key : {"SUBSTACK", "SUBSTACK2"}) {
                        std::string sub = substackFirstId(*b, key);
                        if (!sub.empty()) walkList(sub);
                    }
                }
            };
            walkList(ctx.firstStmtId);
        }
    }
};

class UnnecessaryMessageFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_message"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::unordered_set<std::string> otherPlaces;
        std::vector<ScriptContext> allContexts =
            collectContexts(program, ignoreLooseBlocks, true, true);
        for (const ScriptContext& ctx : allContexts) {
            const Target& target = *ctx.target;
            Canonicalizer canon(target);
            std::unordered_set<std::string> seenLists;
            bool parentIsScript = !ctx.isProcedure;
            scanMessageOtherPlaces(target, ctx.firstStmtId, parentIsScript,
                                   otherPlaces, seenLists, canon);
        }
        std::vector<ScriptContext> scriptContexts =
            collectContexts(program, ignoreLooseBlocks, false, true);
        for (const ScriptContext& ctx : scriptContexts) {
            const Target& target = *ctx.target;
            std::vector<const Block*> stmts = getStmtList(target, ctx.firstStmtId);
            if (stmts.empty() || !stmts[0]) continue;
            const Block* first = stmts[0];
            if (first->opcode != "event_broadcast") continue;
            Canonicalizer canon(target);
            std::string key = broadcastMessageKey(target, *first, canon);
            if (otherPlaces.find(key) != otherPlaces.end()) continue;
            out.push_back(Issue{name(), IssueType::Smell, IssueSeverity::High,
                                target.name, ctx.rootId, ctx.rootId, name()});
        }
    }
};

} // namespace

void registerSmellsPart3(FinderList& out) {
    out.push_back(std::make_unique<NestedLoopsFinder>());
    out.push_back(std::make_unique<PointlessTimerResetFinder>());
    out.push_back(std::make_unique<SameVariableDifferentSpriteFinder>());
    out.push_back(std::make_unique<SequentialActionsFinder>());
    out.push_back(std::make_unique<SpriteNamingFinder>());
    out.push_back(std::make_unique<StutteringMovementFinder>());
    out.push_back(std::make_unique<UnnecessaryBooleanFinder>());
    out.push_back(std::make_unique<UnnecessaryIfFinder>());
    out.push_back(std::make_unique<UnnecessaryIfAfterUntilFinder>());
    out.push_back(std::make_unique<UnnecessaryLoopFinder>());
    out.push_back(std::make_unique<UnnecessaryMessageFinder>());
}

} // namespace xyo::lint
