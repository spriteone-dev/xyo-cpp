#include "xyo_lint/issue.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {

namespace {

bool startsWith(const std::string& s, const char* prefix) {
    const size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string trimCopy(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool isValidNumberString(const std::string& raw) {
    const std::string s = trimCopy(raw);
    if (s.empty()) return false;
    size_t i = 0;
    if (s[i] == '+' || s[i] == '-') ++i;
    bool digitsBefore = false;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        digitsBefore = true;
        ++i;
    }
    bool digitsAfter = false;
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            digitsAfter = true;
            ++i;
        }
    }
    if (!digitsBefore && !digitsAfter) return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        bool expDigits = false;
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            expDigits = true;
            ++i;
        }
        if (!expDigits) return false;
    }
    return i == s.size();
}

bool isNumberLike(const std::string& raw) {
    const std::string s = trimCopy(raw);
    if (s.empty()) return false;
    char* end = nullptr;
    std::strtod(s.c_str(), &end);
    if (end && *end == '\0' && end != s.c_str()) return true;
    for (unsigned char c : s) {
        if (!(std::isdigit(c) || c == 'e' || c == 'E' || c == '.' || c == '+' || c == '-')) {
            return false;
        }
    }
    return true;
}

std::string formatNumberLiteral(const std::string& raw) {
    const std::string s = trimCopy(raw);
    if (s.empty()) return raw;
    char* end = nullptr;
    const double d = std::strtod(s.c_str(), &end);
    if (!end || end == s.c_str() || *end != '\0' || !std::isfinite(d)) return s;
    if (d == 0.0) {
        return std::signbit(d) ? "-0" : "0";
    }
    if (d == std::floor(d) && std::abs(d) < 1e15) {
        return std::to_string(static_cast<long long>(d));
    }
    char buf[128];
    const auto res = std::to_chars(buf, buf + sizeof(buf), d);
    if (res.ec == std::errc()) return std::string(buf, res.ptr);
    return s;
}

bool isArgumentReporter(const std::string& opcode) {
    return opcode == "argument_reporter_string_number" ||
           opcode == "argument_reporter_boolean";
}

bool isDependentMenuOpcode(const std::string& opcode) {
    return opcode == "motion_goto_menu" ||
           opcode == "motion_glideto_menu" ||
           opcode == "motion_pointtowards_menu" ||
           opcode == "looks_costume" ||
           opcode == "looks_backdrops" ||
           opcode == "sound_sounds_menu" ||
           opcode == "control_create_clone_of_menu" ||
           opcode == "sensing_distancetomenu" ||
           opcode == "sensing_touchingobjectmenu" ||
           opcode == "sensing_keyoptions" ||
           opcode == "sensing_of_object_menu" ||
           opcode == "pen_menu_colorParam" ||
           opcode == "text2speech_menu_voices" ||
           opcode == "text2speech_menu_languages" ||
           opcode == "music_menu_DRUM" ||
           opcode == "note" ||
           opcode == "music_menu_INSTRUMENT" ||
           opcode == "translate_menu_languages" ||
           opcode == "videoSensing_menu_VIDEO_STATE" ||
           opcode == "videoSensing_menu_ATTRIBUTE" ||
           opcode == "videoSensing_menu_SUBJECT";
}

bool isIgnoredInStmtList(const std::string& opcode) {
    return isDependentMenuOpcode(opcode) ||
           opcode == "procedures_definition" ||
           opcode == "procedures_prototype";
}

bool isTopLevelEventOpcode(const std::string& opcode) {
    return isEventHat(opcode) ||
           opcode == "control_start_as_clone" ||
           opcode == "when_volume_over" ||
           startsWith(opcode, "when_") ||
           startsWith(opcode, "quantum_when") ||
           opcode == "main";
}

struct RootInfo {
    const Target* target = nullptr;
    const Block* root = nullptr;
    std::string id;
    std::string bodyStart;
    bool isProcedure = false;
    bool loose = false;
};

std::vector<const Block*> procedureDefinitions(const Target& target) {
    std::vector<const Block*> out;
    for (const auto& id : target.blockOrder) {
        const Block* b = target.getBlock(id);
        if (b && b->opcode == "procedures_definition") out.push_back(b);
    }
    return out;
}

template <typename Fn>
void forEachRoot(const Program& program, bool ignoreLooseBlocks, Fn&& fn) {
    for (const auto& target : program.targets) {
        std::unordered_set<std::string> seenScripts;
        for (const auto& sid : target.scripts) {
            seenScripts.insert(sid);
            const Block* root = target.getBlock(sid);
            if (!root) continue;
            if (root->shadow) continue;
            if (isShadowOpcode(root->opcode)) continue;
            if (root->opcode == "procedures_prototype") continue;
            if (root->opcode == "procedures_definition") {
                fn(RootInfo{&target, root, sid, root->next, true, false});
            } else if (isTopLevelEventOpcode(root->opcode)) {
                fn(RootInfo{&target, root, sid, root->next, false, false});
            } else {
                if (ignoreLooseBlocks) continue;
                fn(RootInfo{&target, root, sid, root->id, false, true});
            }
        }
        for (const Block* def : procedureDefinitions(target)) {
            if (seenScripts.find(def->id) != seenScripts.end()) continue;
            fn(RootInfo{&target, def, def->id, def->next, true, false});
        }
    }
}

bool stmtListNonEmpty(const Target& target, const std::string& startId) {
    if (startId.empty()) return false;
    const Block* b = target.getBlock(startId);
    if (!b) return false;
    if (isIgnoredInStmtList(b->opcode)) return false;
    if (b->shadow && isArgumentReporter(b->opcode)) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Variable / list / attribute key helpers
// ---------------------------------------------------------------------------

const Target* stageOf(const Program& program) {
    return program.stage();
}

bool targetHasVariable(const Target& t, const std::string& id, const std::string& name) {
    if (!id.empty()) return t.variables.find(id) != t.variables.end();
    if (!name.empty()) {
        for (const auto& [vid, v] : t.variables) {
            (void)vid;
            if (v.name == name) return true;
        }
    }
    return false;
}

bool targetHasList(const Target& t, const std::string& id, const std::string& name) {
    if (!id.empty()) return t.lists.find(id) != t.lists.end();
    if (!name.empty()) {
        for (const auto& [lid, l] : t.lists) {
            (void)lid;
            if (l.name == name) return true;
        }
    }
    return false;
}

struct KeyCtx {
    KeyCtx(const Program& p, const Target& t) : program(p), target(t) {}
    const Program& program;
    const Target& target;
    int depth = 0;
    std::unordered_set<std::string> exprVisited;
};

std::string resolveOwner(KeyCtx& kc, bool isList, const std::string& name, const std::string& id) {
    const Target& t = kc.target;
    if ((isList && targetHasList(t, id, "")) ||
        (!isList && targetHasVariable(t, id, ""))) {
        return t.name;
    }
    if (kc.depth > 0) return t.name;
    const Target* stage = stageOf(kc.program);
    if (stage && stage != &t) {
        if ((isList && targetHasList(*stage, id, "")) ||
            (!isList && targetHasVariable(*stage, id, ""))) {
            return stage->name;
        }
    }
    if (!id.empty()) {
        for (const auto& other : kc.program.targets) {
            if (&other == &t || &other == stage) continue;
            if ((isList && targetHasList(other, id, "")) ||
                (!isList && targetHasVariable(other, id, ""))) {
                return other.name;
            }
        }
    }
    if (!id.empty()) {
        if (stage && ((isList && targetHasList(*stage, "", name)) ||
                      (!isList && targetHasVariable(*stage, "", name)))) {
            return stage->name;
        }
        return t.name;
    }
    if ((isList && targetHasList(t, "", name)) ||
        (!isList && targetHasVariable(t, "", name))) {
        return t.name;
    }
    if (stage && ((isList && targetHasList(*stage, "", name)) ||
                  (!isList && targetHasVariable(*stage, "", name)))) {
        return stage->name;
    }
    return t.name;
}

std::string varKey(KeyCtx& kc, const std::string& name, const std::string& id) {
    const std::string owner = resolveOwner(kc, false, name, id);
    return "V:" + owner + "\x1f" + name;
}

std::string listKey(KeyCtx& kc, const std::string& name, const std::string& id) {
    const std::string owner = resolveOwner(kc, true, name, id);
    return "L:" + owner + "\x1f" + name;
}

std::string answerKey() {
    return std::string("V:\x1f") + "answer";
}

std::string attrKey(const Target& target, const std::string& kind, const std::string& param = "") {
    return "A:" + target.name + "\x1f" + kind + (param.empty() ? "" : "\x1f" + param);
}

// ---------------------------------------------------------------------------
// Shared finder base
// ---------------------------------------------------------------------------

class BugFinderBase : public IssueFinder {
public:
    BugFinderBase(std::string finderName, IssueSeverity severity)
        : finderName_(std::move(finderName)), severity_(severity) {}

    std::string name() const override { return finderName_; }
    IssueType issueType() const override { return IssueType::Bug; }
    IssueSeverity defaultSeverity() const override { return severity_; }

protected:
    void add(std::vector<Issue>& out,
             IssueSeverity severity,
             const Target& target,
             const std::string& scriptId,
             const std::string& blockId,
             const std::string& hint) const {
        Issue issue;
        issue.finderName = finderName_;
        issue.type = IssueType::Bug;
        issue.severity = severity;
        issue.actorName = target.name;
        issue.scriptId = scriptId;
        issue.blockId = blockId;
        issue.hint = hint.empty() ? finderName_ : hint;
        out.push_back(std::move(issue));
    }

    std::string finderName_;
    IssueSeverity severity_;
};

// ---------------------------------------------------------------------------
// 1. MissingWaitUntilCondition
// ---------------------------------------------------------------------------

class MissingWaitUntilConditionFinder final : public BugFinderBase {
public:
    MissingWaitUntilConditionFinder()
        : BugFinderBase("missing_wait_until_condition", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& r) {
            if (r.bodyStart.empty()) return;
            walkStatements(*r.target, r.bodyStart, [&](const Block& b) {
                if (b.opcode != "control_wait_until") return;
                const Input* cond = getInput(b, "CONDITION");
                bool missing = false;
                if (!cond) {
                    missing = true;
                } else if (cond->blockId.empty() && !cond->isLiteral) {
                    missing = true;
                } else if (!cond->blockId.empty() && cond->isLiteral == false &&
                           r.target->getBlock(cond->blockId) == nullptr) {
                    missing = true;
                }
                if (missing) {
                    add(out, IssueSeverity::Medium, *r.target, r.id, b.id,
                        "missing_wait_until_condition");
                }
            });
        });
    }
};

// ---------------------------------------------------------------------------
// 2. NoWorkingScripts
// ---------------------------------------------------------------------------

class NoWorkingScriptsFinder final : public BugFinderBase {
public:
    NoWorkingScriptsFinder()
        : BugFinderBase("no_working_scripts", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            bool stillFulfilledEmptyScript = true;
            bool deadCodeFound = false;
            bool foundEvent = false;

            for (const auto& sid : target.scripts) {
                const Block* root = target.getBlock(sid);
                if (!root) continue;
                if (root->shadow) continue;
                if (isShadowOpcode(root->opcode)) continue;
                if (root->opcode == "procedures_definition") continue;
                if (root->opcode == "procedures_prototype") continue;

                if (!stillFulfilledEmptyScript) continue;

                if (isTopLevelEventOpcode(root->opcode)) {
                    foundEvent = true;
                    if (stmtListNonEmpty(target, root->next)) {
                        stillFulfilledEmptyScript = false;
                    }
                } else {
                    if (!isIgnoredInStmtList(root->opcode) &&
                        !(root->shadow && isArgumentReporter(root->opcode))) {
                        deadCodeFound = true;
                    }
                }
            }

            if (deadCodeFound && stillFulfilledEmptyScript && foundEvent) {
                add(out, IssueSeverity::High, target, "", "",
                    "no_working_scripts");
            }
        }
    }
};

// ---------------------------------------------------------------------------
// Procedure parameter helpers
// ---------------------------------------------------------------------------

const Block* procedurePrototype(const Target& target, const Block& def) {
    if (def.opcode != "procedures_definition") return nullptr;
    return getInputBlock(target, def, "custom_block");
}

// ---------------------------------------------------------------------------
// 3. OrphanedParameter
// ---------------------------------------------------------------------------

class OrphanedParameterFinder final : public BugFinderBase {
public:
    OrphanedParameterFinder()
        : BugFinderBase("orphaned_parameter", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            for (const Block* def : procedureDefinitions(target)) {
                const std::string sid = def->id;
                const Block* proto = procedurePrototype(target, *def);
                std::unordered_set<std::string> valid;
                if (proto) {
                    for (const auto& name : proto->mutation.argumentNames) {
                        valid.insert(name);
                    }
                }
                if (def->next.empty()) continue;
                walkScript(target, def->next, [&](const Block& b) {
                    if (!isArgumentReporter(b.opcode)) return;
                    const std::string name = getFieldValue(b, "VALUE");
                    if (valid.find(name) == valid.end()) {
                        add(out, IssueSeverity::Medium, target, sid, b.id,
                            "orphaned_parameter");
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 4. OverwrittenVisualEffect
// ---------------------------------------------------------------------------

bool isTimedHaltingOpcodeForEffect(const std::string& opcode) {
    return opcode == "control_wait" ||
           opcode == "looks_sayforsecs" ||
           opcode == "looks_thinkforsecs" ||
           opcode == "motion_glideto" ||
           opcode == "motion_glidesecstoxy" ||
           opcode == "sound_playuntildone" ||
           opcode == "music_playDrumForBeats" ||
           opcode == "music_playNoteForBeats" ||
           opcode == "music_restForBeats" ||
           opcode == "text2speech_speakAndWait";
}

bool containsTimedHalting(const Target& target, const std::string& blockId,
                          std::unordered_set<std::string>& visiting);

bool stmtListContainsTimedHalting(const Target& target, const std::string& startId,
                                  std::unordered_set<std::string>& visiting) {
    std::unordered_set<std::string> chainSeen;
    std::string id = startId;
    while (!id.empty() && chainSeen.insert(id).second) {
        const Block* b = target.getBlock(id);
        if (!b) break;
        if (containsTimedHalting(target, id, visiting)) return true;
        id = b->next;
    }
    return false;
}

bool containsTimedHalting(const Target& target, const std::string& blockId,
                          std::unordered_set<std::string>& visiting) {
    if (blockId.empty() || !visiting.insert(blockId).second) return false;
    const Block* b = target.getBlock(blockId);
    if (!b) return false;
    bool result = isTimedHaltingOpcodeForEffect(b->opcode);
    if (!result) {
        for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
            const Input* in = getInput(*b, sub);
            if (in && !in->blockId.empty() &&
                stmtListContainsTimedHalting(target, in->blockId, visiting)) {
                result = true;
                break;
            }
        }
    }
    return result;
}

class OverwrittenVisualEffectFinder final : public BugFinderBase {
public:
    OverwrittenVisualEffectFinder()
        : BugFinderBase("overwritten_visual_effect", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& r) {
            if (r.bodyStart.empty()) return;
            analyzeList(*r.target, r.bodyStart, r.id, out);
        });
    }

private:
    void analyzeList(const Target& target, const std::string& startId,
                     const std::string& scriptId, std::vector<Issue>& out) const {
        std::map<std::string, std::string> lastEffectStmt;
        std::unordered_set<std::string> seen;
        std::string id = startId;
        while (!id.empty() && seen.insert(id).second) {
            const Block* b = target.getBlock(id);
            if (!b) break;

            std::unordered_set<std::string> visiting;
            const bool halting = containsTimedHalting(target, b->id, visiting);

            auto checkAndPut = [&](const std::string& key, const Block& stmt) {
                auto it = lastEffectStmt.find(key);
                if (it != lastEffectStmt.end()) {
                    add(out, IssueSeverity::High, target, scriptId, it->second,
                        "overwritten_visual_effect");
                }
                lastEffectStmt[key] = stmt.id;
            };

            const std::string& op = b->opcode;
            if (op == "looks_switchcostumeto" || op == "looks_nextcostume") {
                checkAndPut("COSTUME", *b);
            } else if (op == "looks_switchbackdropto" || op == "looks_nextbackdrop") {
                checkAndPut("BACKDROP", *b);
            } else if (op == "looks_setsizeto") {
                checkAndPut("SIZE", *b);
            } else if (op == "looks_show" || op == "looks_hide") {
                checkAndPut("VISIBILITY", *b);
            } else if (op == "looks_gotofrontback" || op == "looks_goforwardbackwardlayers") {
                checkAndPut("LAYER", *b);
            } else if (op == "looks_say" || op == "looks_think") {
                checkAndPut("BUBBLE", *b);
            } else if (op == "looks_seteffectto") {
                checkAndPut("EFFECT_" + getFieldValue(*b, "EFFECT"), *b);
            } else if (op == "looks_cleargraphiceffects") {
                auto itClear = lastEffectStmt.find("CLEAR");
                if (itClear != lastEffectStmt.end()) {
                    add(out, IssueSeverity::High, target, scriptId, itClear->second,
                        "overwritten_visual_effect");
                }
                std::vector<std::string> reported;
                for (const auto& [key, stmtId] : lastEffectStmt) {
                    if (startsWith(key, "EFFECT_")) {
                        add(out, IssueSeverity::High, target, scriptId, stmtId,
                            "overwritten_visual_effect");
                    }
                }
                for (auto it = lastEffectStmt.begin(); it != lastEffectStmt.end();) {
                    if (startsWith(it->first, "EFFECT_") || it->first == "CLEAR") {
                        it = lastEffectStmt.erase(it);
                    } else {
                        ++it;
                    }
                }
                lastEffectStmt["CLEAR"] = b->id;
            }

            if (halting) {
                lastEffectStmt.clear();
            }

            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                const Input* in = getInput(*b, sub);
                if (in && !in->blockId.empty()) {
                    analyzeList(target, in->blockId, scriptId, out);
                }
            }

            id = b->next;
        }
    }
};

// ---------------------------------------------------------------------------
// Literal occurrence helpers (ParameterAsLiteral / VariableAsLiteral)
// ---------------------------------------------------------------------------

bool isStringExprInput(const std::string& opcode, const std::string& inputName) {
    if (opcode == "looks_say" || opcode == "looks_think" ||
        opcode == "looks_sayforsecs" || opcode == "looks_thinkforsecs") {
        return inputName == "MESSAGE";
    }
    if (opcode == "sensing_askandwait") return inputName == "QUESTION";
    if (opcode == "operator_join") return inputName == "STRING1" || inputName == "STRING2";
    if (opcode == "operator_letter_of") return inputName == "STRING";
    if (opcode == "operator_length") return inputName == "STRING";
    if (opcode == "operator_contains") return inputName == "STRING1" || inputName == "STRING2";
    if (opcode == "data_listcontainsitem") return inputName == "ITEM";
    if (opcode == "data_addtolist" || opcode == "data_insertatlist" ||
        opcode == "data_replaceitemoflist") {
        return inputName == "ITEM";
    }
    if (opcode == "text2speech_speakAndWait") return inputName == "WORDS";
    if (opcode == "translate_getTranslate") return inputName == "WORDS";
    if (opcode == "motion_goto" || opcode == "motion_glideto") return inputName == "TO";
    if (opcode == "motion_pointtowards") return inputName == "TOWARDS";
    if (opcode == "sensing_distanceto") return inputName == "DISTANCETOMENU";
    return false;
}

struct LiteralOccurrence {
    bool isStringLiteral = false;
    std::string value;
};

std::optional<LiteralOccurrence> classifyLiteralOccurrence(const Block& parent,
                                                           const std::string& inputName,
                                                           const Input& in) {
    if (!in.isLiteral) return std::nullopt;
    const bool stringSlot = isStringExprInput(parent.opcode, inputName);
    switch (in.literalType) {
        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
        case 10: {
            LiteralOccurrence occ;
            if (stringSlot) {
                occ.isStringLiteral = true;
                occ.value = in.literalValue;
            } else if (isNumberLike(in.literalValue) && isValidNumberString(in.literalValue)) {
                occ.isStringLiteral = false;
                occ.value = formatNumberLiteral(in.literalValue);
            } else if (isNumberLike(in.literalValue) && !isValidNumberString(in.literalValue)) {
                // LitterBox turns invalid number-like text into AsNumber(StringLiteral).
                occ.isStringLiteral = true;
                occ.value = in.literalValue;
            } else {
                occ.isStringLiteral = true;
                occ.value = in.literalValue;
            }
            return occ;
        }
        case 9: {
            LiteralOccurrence occ;
            occ.isStringLiteral = true;
            occ.value = in.literalValue;
            return occ;
        }
        case 11: {
            // Broadcast inputs are wrapped in Message; VariableAsLiteral ignores Message.
            // They are not considered here.
            return std::nullopt;
        }
        default:
            return std::nullopt;
    }
}

// ---------------------------------------------------------------------------
// 5. ParameterAsLiteral
// ---------------------------------------------------------------------------

class ParameterAsLiteralFinder final : public BugFinderBase {
public:
    ParameterAsLiteralFinder()
        : BugFinderBase("parameter_as_literal", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            for (const Block* def : procedureDefinitions(target)) {
                const std::string sid = def->id;
                const Block* proto = procedurePrototype(target, *def);
                std::unordered_set<std::string> params;
                if (proto) {
                    for (const auto& n : proto->mutation.argumentNames) params.insert(n);
                }
                if (def->next.empty()) continue;
                walkScript(target, def->next, [&](const Block& b) {
                    for (const auto& [inputName, in] : b.inputs) {
                        if (inputName == "SUBSTACK" || inputName == "SUBSTACK2") continue;
                        auto occ = classifyLiteralOccurrence(b, inputName, in);
                        if (!occ || !occ->isStringLiteral) continue;
                        if (params.find(occ->value) != params.end()) {
                            add(out, IssueSeverity::High, target, sid, b.id,
                                "parameter_as_literal");
                        }
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 6. ParameterOutOfScope
// ---------------------------------------------------------------------------

class ParameterOutOfScopeFinder final : public BugFinderBase {
public:
    ParameterOutOfScopeFinder()
        : BugFinderBase("parameter_out_of_scope", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& r) {
            if (r.isProcedure) return;
            if (!r.root) return;
            walkScript(*r.target, r.root->id, [&](const Block& b) {
                if (isArgumentReporter(b.opcode)) {
                    add(out, IssueSeverity::Low, *r.target, r.id, b.id,
                        "parameter_out_of_scope");
                }
            });
        });
    }
};

// ---------------------------------------------------------------------------
// 7. RecursiveCloning
// ---------------------------------------------------------------------------

class RecursiveCloningFinder final : public BugFinderBase {
public:
    RecursiveCloningFinder()
        : BugFinderBase("recursive_cloning", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& r) {
            if (r.isProcedure) return;
            if (!r.root || r.root->opcode != "control_start_as_clone") return;

            bool foundDelete = false;
            std::vector<const Block*> myselfClones;
            walkScript(*r.target, r.root->id, [&](const Block& b) {
                if (b.opcode == "control_delete_this_clone") {
                    foundDelete = true;
                } else if (b.opcode == "control_create_clone_of") {
                    const Block* menu = getInputBlock(*r.target, b, "CLONE_OPTION");
                    if (menu && menu->opcode == "control_create_clone_of_menu" &&
                        getFieldValue(*menu, "CLONE_OPTION") == "_myself_") {
                        myselfClones.push_back(&b);
                    }
                }
            });
            if (foundDelete) return;
            for (const Block* clone : myselfClones) {
                add(out, IssueSeverity::Low, *r.target, r.id, clone->id,
                    "recursive_cloning");
            }
        });
    }
};

// ---------------------------------------------------------------------------
// 9. TerminatedLoop
// ---------------------------------------------------------------------------

class TerminatedLoopFinder final : public BugFinderBase {
public:
    TerminatedLoopFinder()
        : BugFinderBase("terminated_loop", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& r) {
            if (r.bodyStart.empty()) return;
            walkStatements(*r.target, r.bodyStart, [&](const Block& b) {
                if (b.opcode != "control_forever" &&
                    b.opcode != "control_repeat" &&
                    b.opcode != "control_repeat_until") {
                    return;
                }
                const Input* sub = getInput(b, "SUBSTACK");
                if (!sub || sub->blockId.empty()) return;
                const Block* last = nullptr;
                std::string id = sub->blockId;
                std::unordered_set<std::string> seen;
                while (!id.empty() && seen.insert(id).second) {
                    const Block* cur = r.target->getBlock(id);
                    if (!cur) break;
                    last = cur;
                    id = cur->next;
                }
                if (!last || last->opcode != "control_stop") return;
                const std::string opt = getFieldValue(*last, "STOP_OPTION");
                if (opt == "all" || opt == "this script") {
                    add(out, IssueSeverity::Low, *r.target, r.id, b.id,
                        "terminated_loop");
                }
            });
        });
    }
};

// ---------------------------------------------------------------------------
// CFG construction shared by RedundantAssignment and TypeError
// ---------------------------------------------------------------------------

bool isNumExprOpcode(const std::string& op) {
    static const std::unordered_set<std::string> ops = {
        "operator_add", "operator_subtract", "operator_multiply", "operator_divide",
        "operator_mod", "operator_random", "operator_round", "operator_length",
        "data_lengthoflist", "data_itemnumoflist", "sensing_timer", "sensing_dayssince2000",
        "sensing_current", "sensing_distanceto", "sensing_mousex", "sensing_mousey",
        "sensing_loudness", "operator_mathop", "sound_volume", "motion_xposition",
        "motion_yposition", "motion_direction", "looks_size", "videoSensing_videoOn",
        "music_getTempo", "detect_timer", "detect_time", "detect_sound_volume",
        "detect_potentiometer", "detect_volume", "detect_lightness", "dump_energy",
        "detect_shaked_strength", "detect_gyro_roll_angle", "detect_gyro_pitch_angle",
        "detect_rotatex_angle", "detect_rotatey_angle", "detect_rotatez_angle"
    };
    return ops.find(op) != ops.end();
}

bool isBoolExprOpcode(const std::string& op) {
    static const std::unordered_set<std::string> ops = {
        "operator_gt", "operator_lt", "operator_equals", "operator_and", "operator_or",
        "operator_not", "operator_contains", "sensing_touchingobject", "sensing_touchingcolor",
        "sensing_coloristouchingcolor", "sensing_keypressed", "sensing_mousedown",
        "data_listcontainsitem", "event_led_matrix_position_is_light", "event_button_pressed",
        "event_connect_rocky", "event_is_shaked", "event_is_tilt", "event_is_orientate_to",
        "rocky_event_obstacles_ahead", "event_is_color", "event_external_linefollower",
        "event_board_button_pressed", "event_ir_remote"
    };
    return ops.find(op) != ops.end();
}

bool isStringExprOpcode(const std::string& op) {
    static const std::unordered_set<std::string> ops = {
        "operator_join", "operator_letter_of", "sensing_username", "data_itemoflist",
        "looks_costumenumbername", "looks_backdropnumbername", "sensing_answer", "sensing_of",
        "comm_receive_ir", "detect_ir", "translate_getViewerLanguage", "translate_getTranslate"
    };
    return ops.find(op) != ops.end();
}

bool isListUseOpcode(const std::string& op) {
    return op == "data_addtolist" || op == "data_deleteoflist" ||
           op == "data_insertatlist" || op == "data_replaceitemoflist" ||
           op == "data_itemoflist" || op == "data_itemnumoflist" ||
           op == "data_lengthoflist" || op == "data_listcontainsitem" ||
           op == "data_listcontents";
}

std::string listFieldKey(KeyCtx& kc, const Block& b) {
    const std::string name = getFieldValue(b, "LIST");
    const std::string id = getFieldId(b, "LIST");
    if (name.empty() && id.empty()) return {};
    return listKey(kc, name, id);
}

void collectExprUses(KeyCtx& kc, const std::string& blockId,
                     std::set<std::string>& uses);

void collectInputUses(KeyCtx& kc, const Block& parent, const Input& in,
                      std::set<std::string>& uses) {
    if (!in.blockId.empty()) {
        collectExprUses(kc, in.blockId, uses);
        return;
    }
    if (!in.isLiteral) return;
    if (in.literalType == 12) {
        if (!in.literalValue.empty() || !in.literalId.empty()) {
            uses.insert(varKey(kc, in.literalValue, in.literalId));
        }
    } else if (in.literalType == 13) {
        if (!in.literalValue.empty() || !in.literalId.empty()) {
            uses.insert(listKey(kc, in.literalValue, in.literalId));
        }
    }
    (void)parent;
}

std::string sensingOfAttrKind(const std::string& property) {
    if (property == "x position") return "POSITION_X";
    if (property == "y position") return "POSITION_Y";
    if (property == "size") return "SIZE";
    if (property == "direction") return "ROTATION";
    if (property == "costume #" || property == "costume name") return "COSTUME";
    if (property == "backdrop name" || property == "backdrop #") return "BACKDROP";
    if (property == "volume") return "VOLUME";
    return {};
}

void collectExprUses(KeyCtx& kc, const std::string& blockId,
                     std::set<std::string>& uses) {
    if (blockId.empty()) return;
    if (!kc.exprVisited.insert(blockId).second) return;
    const Block* b = kc.target.getBlock(blockId);
    if (!b) return;
    const std::string& op = b->opcode;

    if (op == "data_variable") {
        uses.insert(varKey(kc, getFieldValue(*b, "VARIABLE"), getFieldId(*b, "VARIABLE")));
    } else if (op == "data_listcontents") {
        uses.insert(listFieldKey(kc, *b));
    } else if (isArgumentReporter(op)) {
        uses.insert(varKey(kc, getFieldValue(*b, "VALUE"), ""));
    } else if (op == "sensing_answer") {
        uses.insert(answerKey());
    } else if (op == "sensing_timer") {
        uses.insert(attrKey(kc.target, "TIMER"));
    } else if (op == "motion_xposition") {
        uses.insert(attrKey(kc.target, "POSITION_X"));
    } else if (op == "motion_yposition") {
        uses.insert(attrKey(kc.target, "POSITION_Y"));
    } else if (op == "motion_direction") {
        uses.insert(attrKey(kc.target, "ROTATION"));
    } else if (op == "looks_size") {
        uses.insert(attrKey(kc.target, "SIZE"));
    } else if (op == "sound_volume") {
        uses.insert(attrKey(kc.target, "VOLUME"));
    } else if (op == "looks_costumenumbername") {
        uses.insert(attrKey(kc.target, "COSTUME"));
    } else if (op == "looks_backdropnumbername") {
        uses.insert(attrKey(kc.target, "BACKDROP"));
    } else if (op == "sensing_distanceto") {
        uses.insert(attrKey(kc.target, "POSITION_X"));
        uses.insert(attrKey(kc.target, "POSITION_Y"));
    } else if (op == "sensing_touchingobject") {
        const Input* in = getInput(*b, "TOUCHINGOBJECTMENU");
        if (in && !in->blockId.empty()) {
            const Block* menu = kc.target.getBlock(in->blockId);
            const std::string v = menu ? getFieldValue(*menu, "TOUCHINGOBJECTMENU") : "";
            if (v != "_mouse_" && v != "_edge_" && v != "_random_") {
                uses.insert(attrKey(kc.target, "VISIBILITY"));
            }
        }
        if (in) collectInputUses(kc, *b, *in, uses);
    } else if (op == "sensing_of") {
        const std::string prop = getFieldValue(*b, "PROPERTY");
        const std::string kind = sensingOfAttrKind(prop);
        if (!kind.empty()) {
            std::string owner = kc.target.name;
            const Input* objIn = getInput(*b, "OBJECT");
            if (objIn && !objIn->blockId.empty()) {
                const Block* menu = kc.target.getBlock(objIn->blockId);
                const std::string objName = menu ? getFieldValue(*menu, "OBJECT") : "";
                if (!objName.empty() && objName != "_stage_" && objName != "_mouse_" &&
                    objName != "_random_") {
                    owner = objName;
                }
            }
            uses.insert("A:" + owner + "\x1f" + kind);
        }
    }

    if (isListUseOpcode(op) || op == "data_deletealloflist" || op == "data_addtolist") {
        std::string lk = listFieldKey(kc, *b);
        if (!lk.empty()) uses.insert(lk);
    }

    for (const auto& [inputName, in] : b->inputs) {
        if (inputName == "SUBSTACK" || inputName == "SUBSTACK2") continue;
        collectInputUses(kc, *b, in, uses);
    }
}

void addEffectDefUse(const Target& target, std::set<std::string>& defs,
                     std::set<std::string>& uses, const std::string& effect,
                     bool isDef, bool isUse) {
    const std::string key = attrKey(target, "GRAPHIC_EFFECT", effect);
    if (isDef) defs.insert(key);
    if (isUse) uses.insert(key);
}

void addSoundEffectDefUse(const Target& target, std::set<std::string>& defs,
                          std::set<std::string>& uses, const std::string& effect,
                          bool isDef, bool isUse) {
    const std::string key = attrKey(target, "SOUND_EFFECT", effect);
    if (isDef) defs.insert(key);
    if (isUse) uses.insert(key);
}

void collectNodeDefsUses(KeyCtx& kc, const Block& b,
                         std::set<std::string>& defs,
                         std::set<std::string>& uses) {
    const Target& target = kc.target;
    const std::string& op = b.opcode;

    auto addVarDef = [&]() {
        defs.insert(varKey(kc, getFieldValue(b, "VARIABLE"), getFieldId(b, "VARIABLE")));
    };
    auto addVarUse = [&]() {
        uses.insert(varKey(kc, getFieldValue(b, "VARIABLE"), getFieldId(b, "VARIABLE")));
    };
    auto addListDef = [&]() {
        std::string k = listFieldKey(kc, b);
        if (!k.empty()) defs.insert(k);
    };
    auto addListUse = [&]() {
        std::string k = listFieldKey(kc, b);
        if (!k.empty()) uses.insert(k);
    };

    if (op == "data_setvariableto") {
        addVarDef();
    } else if (op == "data_changevariableby") {
        addVarDef();
        addVarUse();
    } else if (op == "sensing_askandwait") {
        defs.insert(answerKey());
        uses.insert(attrKey(target, "VISIBILITY"));
    } else if (op == "looks_show" || op == "looks_hide") {
        defs.insert(attrKey(target, "VISIBILITY"));
    } else if (op == "looks_say" || op == "looks_think" ||
               op == "looks_sayforsecs" || op == "looks_thinkforsecs") {
        uses.insert(attrKey(target, "VISIBILITY"));
    } else if (op == "looks_switchcostumeto" || op == "looks_nextcostume") {
        defs.insert(attrKey(target, "COSTUME"));
    } else if (op == "looks_switchbackdropto" || op == "looks_nextbackdrop" ||
               op == "looks_switchbackdroptoandwait") {
        defs.insert(attrKey(target, "BACKDROP"));
    } else if (op == "looks_setsizeto") {
        defs.insert(attrKey(target, "SIZE"));
    } else if (op == "looks_changesizeby") {
        defs.insert(attrKey(target, "SIZE"));
        uses.insert(attrKey(target, "SIZE"));
    } else if (op == "looks_gotofrontback") {
        defs.insert(attrKey(target, "LAYER"));
    } else if (op == "looks_goforwardbackwardlayers") {
        defs.insert(attrKey(target, "LAYER"));
        uses.insert(attrKey(target, "LAYER"));
    } else if (op == "looks_seteffectto") {
        addEffectDefUse(target, defs, uses, getFieldValue(b, "EFFECT"), true, false);
    } else if (op == "looks_changeeffectby") {
        addEffectDefUse(target, defs, uses, getFieldValue(b, "EFFECT"), true, true);
    } else if (op == "looks_cleargraphiceffects") {
        defs.insert(attrKey(target, "GRAPHIC_EFFECT"));
        for (const char* e : {"color", "fisheye", "whirl", "pixelate", "mosaic", "brightness", "ghost"}) {
            addEffectDefUse(target, defs, uses, e, true, false);
        }
    } else if (op == "sound_seteffectto") {
        addSoundEffectDefUse(target, defs, uses, getFieldValue(b, "EFFECT"), true, false);
    } else if (op == "sound_changeeffectby") {
        addSoundEffectDefUse(target, defs, uses, getFieldValue(b, "EFFECT"), true, true);
    } else if (op == "sound_cleareffects") {
        defs.insert(attrKey(target, "SOUND_EFFECT"));
        addSoundEffectDefUse(target, defs, uses, "pitch", true, false);
        addSoundEffectDefUse(target, defs, uses, "pan", true, false);
    } else if (op == "sound_setvolumeto") {
        defs.insert(attrKey(target, "VOLUME"));
    } else if (op == "sound_changevolumeby") {
        defs.insert(attrKey(target, "VOLUME"));
        uses.insert(attrKey(target, "VOLUME"));
    } else if (op == "sound_stopallsounds") {
        defs.insert(attrKey(target, "SOUND_STATE"));
    } else if (op == "sensing_resettimer") {
        defs.insert(attrKey(target, "TIMER"));
    } else if (op == "motion_changexby") {
        defs.insert(attrKey(target, "POSITION_X"));
        uses.insert(attrKey(target, "POSITION_X"));
    } else if (op == "motion_changeyby") {
        defs.insert(attrKey(target, "POSITION_Y"));
        uses.insert(attrKey(target, "POSITION_Y"));
    } else if (op == "motion_setx") {
        defs.insert(attrKey(target, "POSITION_X"));
    } else if (op == "motion_sety") {
        defs.insert(attrKey(target, "POSITION_Y"));
    } else if (op == "motion_gotoxy" || op == "motion_goto") {
        defs.insert(attrKey(target, "POSITION_X"));
        defs.insert(attrKey(target, "POSITION_Y"));
    } else if (op == "motion_glideto" || op == "motion_glidesecstoxy") {
        defs.insert(attrKey(target, "POSITION_X"));
        defs.insert(attrKey(target, "POSITION_Y"));
        uses.insert(attrKey(target, "POSITION_X"));
        uses.insert(attrKey(target, "POSITION_Y"));
    } else if (op == "motion_movesteps") {
        defs.insert(attrKey(target, "POSITION_X"));
        defs.insert(attrKey(target, "POSITION_Y"));
        defs.insert(attrKey(target, "ROTATION"));
        uses.insert(attrKey(target, "POSITION_X"));
        uses.insert(attrKey(target, "POSITION_Y"));
        uses.insert(attrKey(target, "ROTATION"));
    } else if (op == "motion_pointindirection") {
        defs.insert(attrKey(target, "ROTATION"));
    } else if (op == "motion_pointtowards") {
        defs.insert(attrKey(target, "ROTATION"));
        uses.insert(attrKey(target, "POSITION_X"));
        uses.insert(attrKey(target, "POSITION_Y"));
    } else if (op == "motion_turnright" || op == "motion_turnleft") {
        defs.insert(attrKey(target, "ROTATION"));
        uses.insert(attrKey(target, "ROTATION"));
    } else if (op == "motion_ifonedgebounce") {
        defs.insert(attrKey(target, "POSITION_X"));
        defs.insert(attrKey(target, "POSITION_Y"));
        defs.insert(attrKey(target, "ROTATION"));
        uses.insert(attrKey(target, "POSITION_X"));
        uses.insert(attrKey(target, "POSITION_Y"));
        uses.insert(attrKey(target, "ROTATION"));
    } else if (op == "motion_setrotationstyle") {
        defs.insert(attrKey(target, "ROTATION_STYLE"));
    } else if (op == "sensing_setdragmode") {
        defs.insert(attrKey(target, "DRAG_MODE"));
    } else if (op == "videoSensing_videoToggle" || op == "videoSensing_turnVideoOn" ||
               op == "videoSensing_turnVideoOff") {
        defs.insert(attrKey(target, "VIDEO_STATE"));
    } else if (op == "videoSensing_videoOn") {
        uses.insert(attrKey(target, "VIDEO_STATE"));
    } else if (op == "videoSensing_setVideoTransparency") {
        defs.insert(attrKey(target, "VIDEO_TRANSPARENCY"));
    } else if (op == "data_addtolist" || op == "data_deleteoflist" ||
               op == "data_insertatlist" || op == "data_replaceitemoflist") {
        addListDef();
        addListUse();
    } else if (op == "data_deletealloflist") {
        addListDef();
    } else if (isListUseOpcode(op)) {
        addListUse();
    }

    for (const auto& [inputName, in] : b.inputs) {
        if (inputName == "SUBSTACK" || inputName == "SUBSTACK2") continue;
        collectInputUses(kc, b, in, uses);
    }
}

bool isHaltingOpcode(const Target& target, const Block& b) {
    const std::string& op = b.opcode;
    if (op == "control_wait" || op == "control_wait_until" ||
        op == "control_forever" || op == "control_repeat" ||
        op == "control_repeat_until" || op == "control_while" ||
        op == "control_for_each" ||
        op == "looks_sayforsecs" || op == "looks_thinkforsecs" ||
        op == "motion_glideto" || op == "motion_glidesecstoxy" ||
        op == "sound_playuntildone" ||
        op == "music_playDrumForBeats" || op == "music_playNoteForBeats" ||
        op == "music_restForBeats" ||
        op == "text2speech_speakAndWait" ||
        op == "sensing_askandwait" ||
        op == "event_broadcastandwait" ||
        op == "looks_switchbackdroptoandwait" ||
        op == "control_delete_this_clone") {
        return true;
    }
    if (op == "control_stop") {
        const std::string opt = getFieldValue(b, "STOP_OPTION");
        return opt != "other scripts in sprite" && opt != "other scripts in stage";
    }
    (void)target;
    return false;
}

bool stmtChainContainsHalting(const Target& target, const std::string& startId,
                              std::unordered_set<std::string>& visiting) {
    std::unordered_set<std::string> chainSeen;
    std::string id = startId;
    while (!id.empty() && chainSeen.insert(id).second) {
        const Block* b = target.getBlock(id);
        if (!b) break;
        if (visiting.insert(b->id).second) {
            if (isHaltingOpcode(target, *b)) return true;
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                const Input* in = getInput(*b, sub);
                if (in && !in->blockId.empty() &&
                    stmtChainContainsHalting(target, in->blockId, visiting)) {
                    return true;
                }
            }
        }
        id = b->next;
    }
    return false;
}

bool containsHaltingBlock(const Target& target, const Block& b) {
    if (isHaltingOpcode(target, b)) return true;
    std::unordered_set<std::string> visiting;
    for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
        const Input* in = getInput(b, sub);
        if (in && !in->blockId.empty() &&
            stmtChainContainsHalting(target, in->blockId, visiting)) {
            return true;
        }
    }
    return false;
}

bool isInterproceduralOpcode(const std::string& op) {
    return op == "event_broadcast" || op == "event_broadcastandwait" ||
           op == "control_create_clone_of" || op == "procedures_call";
}

struct CfgNode {
    int id = -1;
    std::string blockId;
    std::string opcode;
    bool reportable = false;
    bool isEntry = false;
    bool isExit = false;
    bool halting = false;
    bool interproc = false;
    std::set<std::string> defs;
    std::set<std::string> uses;
    std::vector<int> succ;
    std::vector<int> pred;
};

struct CfgParam {
    std::string name;
    std::string type;  // "boolean" or "string"
};

struct Cfg {
    const Target* target = nullptr;
    std::string scriptId;
    bool isProcedure = false;
    std::vector<CfgNode> nodes;
    int entry = -1;
    int exit = -1;
    std::vector<CfgParam> params;
    std::unordered_map<std::string, int> stmtNodeByBlock;
};

void addCfgEdge(Cfg& cfg, int from, int to) {
    if (from < 0 || to < 0) return;
    auto& succ = cfg.nodes[from].succ;
    if (std::find(succ.begin(), succ.end(), to) == succ.end()) {
        succ.push_back(to);
        cfg.nodes[to].pred.push_back(from);
    }
}

class CfgBuilder {
public:
    CfgBuilder(Cfg& cfg, const Program& program, const Target& target)
        : cfg_(cfg), program_(program), target_(target) {}

    void build(const RootInfo& root) {
        if (root.isProcedure) {
            cfg_.isProcedure = true;
            cfg_.nodes[cfg_.entry].opcode = "procedures_definition";
            cfg_.nodes[cfg_.entry].blockId = root.id;
            const Block* proto = procedurePrototype(target_, *root.root);
            if (proto) {
                const auto& names = proto->mutation.argumentNames;
                const auto& ids = proto->mutation.argumentIds;
                for (size_t i = 0; i < names.size(); ++i) {
                    std::string type = "string";
                    if (i < ids.size()) {
                        const Block* reporter = getInputBlock(target_, *proto, ids[i]);
                        if (reporter && reporter->opcode == "argument_reporter_boolean") {
                            type = "boolean";
                        }
                    }
                    cfg_.params.push_back(CfgParam{names[i], type});
                }
            }
        }

        std::vector<int> cur;
        if (root.bodyStart.empty()) {
            addCfgEdge(cfg_, cfg_.entry, cfg_.exit);
            return;
        }
        cur.push_back(cfg_.entry);
        buildList(cur, root.bodyStart);
        for (int n : cur) addCfgEdge(cfg_, n, cfg_.exit);
    }

private:
    Cfg& cfg_;
    const Program& program_;
    const Target& target_;

    int addStatement(const Block& b) {
        CfgNode n;
        n.id = static_cast<int>(cfg_.nodes.size());
        n.blockId = b.id;
        n.opcode = b.opcode;
        n.reportable = true;
        n.halting = containsHaltingBlock(target_, b);
        n.interproc = isInterproceduralOpcode(b.opcode);
        KeyCtx kc{program_, target_};
        collectNodeDefsUses(kc, b, n.defs, n.uses);
        cfg_.nodes.push_back(std::move(n));
        cfg_.stmtNodeByBlock[b.id] = static_cast<int>(cfg_.nodes.size()) - 1;
        return cfg_.nodes.size() - 1;
    }

    void buildList(std::vector<int>& cur, const std::string& startId) {
        std::string id = startId;
        std::unordered_set<std::string> seen;
        while (!id.empty() && seen.insert(id).second) {
            const Block* b = target_.getBlock(id);
            if (!b) break;
            if (isIgnoredInStmtList(b->opcode)) break;
            if (b->shadow && isArgumentReporter(b->opcode)) break;

            const int node = addStatement(*b);
            for (int p : cur) addCfgEdge(cfg_, p, node);
            cur.assign(1, node);

            if (b->opcode == "control_forever") {
                const Input* sub = getInput(*b, "SUBSTACK");
                if (sub && !sub->blockId.empty()) {
                    buildList(cur, sub->blockId);
                }
                for (int end : cur) addCfgEdge(cfg_, end, node);
                cur.assign(1, node);
                addCfgEdge(cfg_, node, cfg_.exit);
                cur.clear();
            } else if (b->opcode == "control_repeat" ||
                       b->opcode == "control_repeat_until" ||
                       b->opcode == "control_while" ||
                       b->opcode == "control_for_each") {
                const Input* sub = getInput(*b, "SUBSTACK");
                if (sub && !sub->blockId.empty()) {
                    buildList(cur, sub->blockId);
                }
                for (int end : cur) addCfgEdge(cfg_, end, node);
                cur.assign(1, node);
                if (b->opcode == "control_repeat_until" || b->opcode == "control_while") {
                    addCfgEdge(cfg_, node, cfg_.exit);
                }
            } else if (b->opcode == "control_wait_until") {
                addCfgEdge(cfg_, node, cfg_.exit);
            } else if (b->opcode == "control_if") {
                const Input* sub = getInput(*b, "SUBSTACK");
                if (sub && !sub->blockId.empty()) {
                    buildList(cur, sub->blockId);
                }
                if (std::find(cur.begin(), cur.end(), node) == cur.end()) {
                    cur.push_back(node);
                }
            } else if (b->opcode == "control_if_else") {
                const Input* sub1 = getInput(*b, "SUBSTACK");
                const Input* sub2 = getInput(*b, "SUBSTACK2");
                if (sub1 && !sub1->blockId.empty()) {
                    buildList(cur, sub1->blockId);
                }
                std::vector<int> thenEnds = cur;
                cur.assign(1, node);
                if (sub2 && !sub2->blockId.empty()) {
                    buildList(cur, sub2->blockId);
                }
                for (int n : thenEnds) {
                    if (std::find(cur.begin(), cur.end(), n) == cur.end()) {
                        cur.push_back(n);
                    }
                }
            } else if (b->opcode == "control_stop" ||
                       b->opcode == "control_delete_this_clone") {
                addCfgEdge(cfg_, node, cfg_.exit);
            }

            id = b->next;
        }
    }
};

std::vector<Cfg> buildAllCfgs(const Program& program) {
    std::vector<Cfg> cfgs;
    for (const auto& target : program.targets) {
        for (const auto& sid : target.scripts) {
            const Block* root = target.getBlock(sid);
            if (!root) continue;
            if (root->shadow) continue;
            if (isShadowOpcode(root->opcode)) continue;
            if (root->opcode == "procedures_prototype") continue;

            RootInfo info;
            info.target = &target;
            info.root = root;
            info.id = sid;
            if (root->opcode == "procedures_definition") {
                info.isProcedure = true;
                info.bodyStart = root->next;
            } else if (isTopLevelEventOpcode(root->opcode)) {
                info.bodyStart = root->next;
            } else {
                info.loose = true;
                info.bodyStart = root->id;
            }

            Cfg cfg;
            cfg.target = &target;
            cfg.scriptId = sid;
            cfg.entry = 0;
            cfg.exit = 1;
            CfgNode entryNode;
            entryNode.id = 0;
            entryNode.isEntry = true;
            entryNode.opcode = "entry";
            CfgNode exitNode;
            exitNode.id = 1;
            exitNode.isExit = true;
            exitNode.opcode = "exit";
            cfg.nodes.push_back(std::move(entryNode));
            cfg.nodes.push_back(std::move(exitNode));

            CfgBuilder builder(cfg, program, target);
            builder.build(info);
            cfgs.push_back(std::move(cfg));
        }
        std::unordered_set<std::string> scriptIds(target.scripts.begin(), target.scripts.end());
        for (const Block* def : procedureDefinitions(target)) {
            if (scriptIds.find(def->id) != scriptIds.end()) continue;
            RootInfo info;
            info.target = &target;
            info.root = def;
            info.id = def->id;
            info.isProcedure = true;
            info.bodyStart = def->next;
            Cfg cfg;
            cfg.target = &target;
            cfg.scriptId = def->id;
            cfg.entry = 0;
            cfg.exit = 1;
            CfgNode entryNode;
            entryNode.id = 0;
            entryNode.isEntry = true;
            entryNode.opcode = "entry";
            CfgNode exitNode;
            exitNode.id = 1;
            exitNode.isExit = true;
            exitNode.opcode = "exit";
            cfg.nodes.push_back(std::move(entryNode));
            cfg.nodes.push_back(std::move(exitNode));
            CfgBuilder builder(cfg, program, target);
            builder.build(info);
            cfgs.push_back(std::move(cfg));
        }
    }
    return cfgs;
}

// ---------------------------------------------------------------------------
// 8. RedundantAssignment
// ---------------------------------------------------------------------------

class RedundantAssignmentFinder final : public BugFinderBase {
public:
    RedundantAssignmentFinder()
        : BugFinderBase("redundant_assignment", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        auto cfgs = buildAllCfgs(program);
        for (const auto& cfg : cfgs) {
            if (ignoreLooseBlocks && !cfg.isProcedure) {
                const Block* root = cfg.target->getBlock(cfg.scriptId);
                if (root && !isTopLevelEventOpcode(root->opcode)) continue;
            }
            analyzeCfg(cfg, out);
        }
    }

private:
    void analyzeCfg(const Cfg& cfg, std::vector<Issue>& out) const {
        const int n = static_cast<int>(cfg.nodes.size());
        if (n == 0) return;

        // A key only affects the result of this analysis if it is defined in
        // this CFG: liveness is per-key, and reaching definitions only track
        // definitions in this CFG. Intern those keys so the dataflow facts fit
        // in fixed-width bitsets.
        std::size_t totalDefs = 0;
        for (const CfgNode& node : cfg.nodes) totalDefs += node.defs.size();
        if (totalDefs == 0) return;

        std::unordered_map<std::string, int> keyId;
        keyId.reserve(totalDefs * 2 + 1);
        int keyCount = 0;
        for (const CfgNode& node : cfg.nodes) {
            for (const std::string& key : node.defs) {
                auto [it, inserted] = keyId.emplace(key, -1);
                if (inserted) it->second = keyCount++;
            }
        }

        // One definition id per (node, key) pair. Definitions are numbered in
        // node order, so defsByKey[key] is ordered by definition node.
        std::vector<int> nodeDefStart(static_cast<std::size_t>(n) + 1, 0);
        std::vector<int> defNode;
        std::vector<int> defKey;
        defNode.reserve(totalDefs);
        defKey.reserve(totalDefs);
        std::vector<std::vector<int>> defsByKey(static_cast<std::size_t>(keyCount));
        for (int i = 0; i < n; ++i) {
            nodeDefStart[i] = static_cast<int>(defNode.size());
            const CfgNode& node = cfg.nodes[i];
            for (const std::string& key : node.defs) {
                const int kid = keyId.find(key)->second;
                const int d = static_cast<int>(defNode.size());
                defNode.push_back(i);
                defKey.push_back(kid);
                defsByKey[kid].push_back(d);
            }
        }
        nodeDefStart[n] = static_cast<int>(defNode.size());

        // ---- Liveness (backward may), bitset worklist ----
        const std::size_t lwords = (static_cast<std::size_t>(keyCount) + 63) / 64;
        const std::size_t totalL = static_cast<std::size_t>(n) * lwords;
        std::vector<uint64_t> lAll(lwords, ~uint64_t{0});
        if (keyCount % 64 != 0) {
            lAll.back() = (uint64_t{1} << (keyCount % 64)) - 1;
        }
        std::vector<uint64_t> liveIn(totalL, 0), liveOut(totalL, 0);
        std::vector<uint64_t> defMask(totalL, 0), useMask(totalL, 0);
        std::vector<unsigned char> implicit(n, 0);
        for (int i = 0; i < n; ++i) {
            const CfgNode& node = cfg.nodes[i];
            uint64_t* dm = &defMask[static_cast<std::size_t>(i) * lwords];
            for (int d = nodeDefStart[i]; d < nodeDefStart[i + 1]; ++d) {
                const int kid = defKey[d];
                dm[kid >> 6] |= uint64_t{1} << (kid & 63);
            }
            uint64_t* um = &useMask[static_cast<std::size_t>(i) * lwords];
            for (const std::string& key : node.uses) {
                auto it = keyId.find(key);
                if (it == keyId.end()) continue;
                const int kid = it->second;
                um[kid >> 6] |= uint64_t{1} << (kid & 63);
            }
            implicit[i] = (node.halting || node.interproc) ? 1 : 0;
        }

        std::vector<int> queue;
        queue.reserve(static_cast<std::size_t>(n) * 4);
        std::vector<unsigned char> inQueue(n, 0);
        for (int i = n - 1; i >= 0; --i) {
            queue.push_back(i);
            inQueue[i] = 1;
        }
        std::vector<uint64_t> newOutBits(lwords, 0);
        std::size_t head = 0;
        while (head < queue.size()) {
            const int i = queue[head++];
            inQueue[i] = 0;
            const CfgNode& node = cfg.nodes[i];
            const std::size_t row = static_cast<std::size_t>(i) * lwords;
            uint64_t* inRow = &liveIn[row];
            for (std::size_t w = 0; w < lwords; ++w) {
                uint64_t v = 0;
                if (i != cfg.exit) {
                    for (int s : node.succ) {
                        v |= liveOut[static_cast<std::size_t>(s) * lwords + w];
                    }
                }
                inRow[w] = v;
            }
            const uint64_t* dm = &defMask[row];
            const uint64_t* um = &useMask[row];
            const bool imp = implicit[i] != 0;
            uint64_t* outRow = &liveOut[row];
            bool changed = false;
            if (i == cfg.exit) {
                for (std::size_t w = 0; w < lwords; ++w) {
                    newOutBits[w] = lAll[w];
                    if (newOutBits[w] != outRow[w]) changed = true;
                }
            } else {
                for (std::size_t w = 0; w < lwords; ++w) {
                    uint64_t v = (inRow[w] & ~dm[w]) | um[w];
                    if (imp) v |= lAll[w];
                    newOutBits[w] = v;
                    if (v != outRow[w]) changed = true;
                }
            }
            if (changed) {
                for (std::size_t w = 0; w < lwords; ++w) outRow[w] = newOutBits[w];
                for (int p : node.pred) {
                    if (!inQueue[p]) {
                        inQueue[p] = 1;
                        queue.push_back(p);
                    }
                }
            }
        }

        std::set<std::pair<std::string, std::string>> reportedAlways;
        std::vector<unsigned char> alwaysFlag(defNode.size(), 0);
        for (int i = 0; i < n; ++i) {
            const CfgNode& node = cfg.nodes[i];
            if (!node.reportable || node.defs.empty()) continue;
            const uint64_t* inRow = &liveIn[static_cast<std::size_t>(i) * lwords];
            int d = nodeDefStart[i];
            for (const std::string& key : node.defs) {
                const int kid = defKey[d];
                const bool live = ((inRow[kid >> 6] >> (kid & 63)) & 1U) != 0;
                if (!live) {
                    alwaysFlag[d] = 1;
                    auto pr = std::make_pair(node.blockId, key);
                    if (reportedAlways.insert(pr).second) {
                        add(out, IssueSeverity::Medium, *cfg.target, cfg.scriptId,
                            node.blockId, "redundant_assignment_always");
                    }
                }
                ++d;
            }
        }

        // ---- Reaching definitions (forward may), bitset worklist ----
        // Each definition has two state bits: 2*d = reaching unused,
        // 2*d+1 = reaching used on at least one path.
        const std::size_t defCount = defNode.size();
        const std::size_t rwords = (2 * defCount + 63) / 64;
        const std::size_t totalR = static_cast<std::size_t>(n) * rwords;
        std::vector<uint64_t> allUnused(rwords, 0);
        for (std::size_t d = 0; d < defCount; ++d) {
            const std::size_t bit = 2 * d;
            allUnused[bit >> 6] |= uint64_t{1} << (bit & 63);
        }
        std::vector<uint64_t> reachIn(totalR, 0), reachOut(totalR, 0);
        std::vector<uint64_t> killMask(totalR, 0), useUnusedMask(totalR, 0),
            genMask(totalR, 0);
        for (int i = 0; i < n; ++i) {
            const CfgNode& node = cfg.nodes[i];
            const std::size_t row = static_cast<std::size_t>(i) * rwords;
            uint64_t* km = &killMask[row];
            uint64_t* um = &useUnusedMask[row];
            uint64_t* gm = &genMask[row];

            for (const std::string& key : node.defs) {
                const int kid = keyId.find(key)->second;
                for (int d : defsByKey[kid]) {
                    const std::size_t bit = 2 * static_cast<std::size_t>(d);
                    km[bit >> 6] |= uint64_t{1} << (bit & 63);
                    km[(bit + 1) >> 6] |= uint64_t{1} << ((bit + 1) & 63);
                }
            }
            if (node.halting || node.interproc) {
                for (std::size_t w = 0; w < rwords; ++w) um[w] = allUnused[w];
            } else {
                for (const std::string& key : node.uses) {
                    auto it = keyId.find(key);
                    if (it == keyId.end()) continue;
                    for (int d : defsByKey[it->second]) {
                        const std::size_t bit = 2 * static_cast<std::size_t>(d);
                        um[bit >> 6] |= uint64_t{1} << (bit & 63);
                    }
                }
            }
            for (int d = nodeDefStart[i]; d < nodeDefStart[i + 1]; ++d) {
                const std::size_t bit = 2 * static_cast<std::size_t>(d);
                gm[bit >> 6] |= uint64_t{1} << (bit & 63);
            }
        }

        queue.clear();
        std::fill(inQueue.begin(), inQueue.end(), 0);
        for (int i = 0; i < n; ++i) {
            queue.push_back(i);
            inQueue[i] = 1;
        }
        std::vector<uint64_t> newReachOut(rwords, 0);
        head = 0;
        while (head < queue.size()) {
            const int i = queue[head++];
            inQueue[i] = 0;
            const CfgNode& node = cfg.nodes[i];
            const std::size_t row = static_cast<std::size_t>(i) * rwords;
            uint64_t* inRow = &reachIn[row];
            for (std::size_t w = 0; w < rwords; ++w) {
                uint64_t v = 0;
                for (int p : node.pred) {
                    v |= reachOut[static_cast<std::size_t>(p) * rwords + w];
                }
                inRow[w] = v;
            }
            const uint64_t* km = &killMask[row];
            const uint64_t* um = &useUnusedMask[row];
            const uint64_t* gm = &genMask[row];
            uint64_t* outRow = &reachOut[row];
            bool changed = false;
            for (std::size_t w = 0; w < rwords; ++w) {
                const uint64_t alive = inRow[w] & ~km[w];
                const uint64_t newlyUsed = alive & um[w];
                const uint64_t v = (alive & ~um[w]) | (newlyUsed << 1) | gm[w];
                newReachOut[w] = v;
                if (v != outRow[w]) changed = true;
            }
            if (changed) {
                for (std::size_t w = 0; w < rwords; ++w) outRow[w] = newReachOut[w];
                for (int s : node.succ) {
                    if (!inQueue[s]) {
                        inQueue[s] = 1;
                        queue.push_back(s);
                    }
                }
            }
        }

        std::vector<unsigned char> reportedPossible(defCount, 0);
        for (int i = 0; i < n; ++i) {
            const CfgNode& node = cfg.nodes[i];
            if (!node.reportable || node.defs.empty()) continue;
            const uint64_t* inRow = &reachIn[static_cast<std::size_t>(i) * rwords];
            int curDef = nodeDefStart[i];
            for (const std::string& key : node.defs) {
                const int kid = defKey[curDef++];
                if (node.uses.find(key) != node.uses.end()) continue;
                for (int d : defsByKey[kid]) {
                    const std::size_t unusedBit = 2 * static_cast<std::size_t>(d);
                    if ((inRow[unusedBit >> 6] &
                         (uint64_t{1} << (unusedBit & 63))) == 0) {
                        continue;
                    }
                    const std::size_t usedBit = unusedBit + 1;
                    if ((inRow[usedBit >> 6] >> (usedBit & 63)) & 1U) continue;
                    const int dn = defNode[d];
                    if (dn < 0 || dn >= n) continue;
                    if (!cfg.nodes[dn].reportable) continue;
                    if (alwaysFlag[d]) continue;
                    if (!reportedPossible[d]) {
                        reportedPossible[d] = 1;
                        add(out, IssueSeverity::Medium, *cfg.target, cfg.scriptId,
                            cfg.nodes[dn].blockId, "redundant_assignment_possible");
                    }
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 10. TypeError
// ---------------------------------------------------------------------------

enum class LbType {
    Boolean,
    Number,
    String,
    Loudness,
    Position,
    Direction,
    Color,
    Any,
    Top,
    Bottom
};

bool isAnyLike(LbType t) {
    return t == LbType::Any || t == LbType::Top || t == LbType::Bottom;
}

bool typeCompatible(LbType expected, LbType actual) {
    if (isAnyLike(actual)) return true;
    if (expected == actual) return true;
    if (expected == LbType::Number) {
        return actual == LbType::Loudness || actual == LbType::Position ||
               actual == LbType::Direction;
    }
    return false;
}

LbType mergeTypes(LbType a, LbType b) {
    if (a == b) return a;
    if (a == LbType::Top || b == LbType::Top) return LbType::Top;
    if (a == LbType::Any || b == LbType::Any) return LbType::Any;
    return LbType::Top;
}

using TypeFacts = std::map<std::string, LbType>;

struct ExprInfo {
    LbType type = LbType::Any;
    bool isStringLiteral = false;
    bool isNumberLiteral = false;
    bool isComparable = false;
    std::string literalText;
    std::string blockId;
};

bool inputParseableAsNum(const Target& target, const Input& in) {
    if (in.isLiteral) {
        switch (in.literalType) {
            case 4:
            case 5:
            case 6:
            case 7:
            case 8:
            case 10:
                return isNumberLike(in.literalValue);
            default:
                return false;
        }
    }
    if (!in.blockId.empty()) {
        const Block* b = target.getBlock(in.blockId);
        if (b && isNumExprOpcode(b->opcode)) return true;
    }
    return false;
}

bool inputParseableAsString(const Target& target, const Input& in) {
    if (in.isLiteral) {
        return in.literalType == 10 || in.literalType == 9 || in.literalType == 11 ||
               (in.literalType >= 4 && in.literalType <= 8 && !isNumberLike(in.literalValue));
    }
    if (!in.blockId.empty()) {
        const Block* b = target.getBlock(in.blockId);
        if (b && isStringExprOpcode(b->opcode)) return true;
    }
    return false;
}

bool isVariableReporterInput(const Target& target, const Input& in) {
    if (in.isLiteral) return in.literalType == 12;
    if (in.blockId.empty()) return false;
    const Block* b = target.getBlock(in.blockId);
    if (!b) return false;
    return b->opcode == "data_variable";
}

class TypeChecker {
public:
    TypeChecker(const Program& program, const Target& target,
                const std::string& scriptId, const TypeFacts& facts,
                std::vector<Issue>& out, bool& localChanged)
        : program_(program), target_(target), scriptId_(scriptId),
          facts_(facts), out_(out), localChanged_(localChanged) {}

    void emit(const std::string& hint, const std::string& blockId) {
        Issue issue;
        issue.finderName = "type_error";
        issue.type = IssueType::Bug;
        issue.severity = IssueSeverity::Low;
        issue.actorName = target_.name;
        issue.scriptId = scriptId_;
        issue.blockId = blockId;
        issue.hint = hint;
        out_.push_back(std::move(issue));
    }

    LbType lookupVariable(const std::string& name, const std::string& id) {
        KeyCtx kc{program_, target_};
        const std::string key = varKey(kc, name, id);
        auto it = facts_.find(key);
        if (it != facts_.end()) return it->second;
        return LbType::Bottom;
    }

    LbType lookupParam(const std::string& name) {
        KeyCtx kc{program_, target_};
        const std::string key = varKey(kc, name, "");
        auto it = facts_.find(key);
        if (it != facts_.end()) return it->second;
        return LbType::Bottom;
    }

    void checkExpected(const ExprInfo& info, LbType expected,
                       const std::string& fallbackBlockId) {
        if (info.isStringLiteral) {
            if (info.literalText.empty()) return;
            if (expected == LbType::Number && isValidNumberString(info.literalText)) return;
        }
        if (!typeCompatible(expected, info.type)) {
            const std::string bid = info.blockId.empty() ? fallbackBlockId : info.blockId;
            emit("type_error_mismatch", bid);
        }
    }

    void checkInvalidNumLiteralIfNeeded(const Input& in, const std::string& containId) {
        if (!in.isLiteral) return;
        if (!inputParseableAsNum(target_, in)) return;
        if (isValidNumberString(in.literalValue)) return;
        ExprInfo lit;
        lit.type = LbType::String;
        lit.isStringLiteral = true;
        lit.literalText = in.literalValue;
        lit.blockId = containId;
        checkExpected(lit, LbType::Number, containId);
    }

    void checkComparison(const Block& b) {
        const Input* in1 = getInput(b, "OPERAND1");
        const Input* in2 = getInput(b, "OPERAND2");
        Input emptyInput;
        ExprInfo left = convertComparable(in1 ? *in1 : emptyInput, b.id, b.opcode, "OPERAND1");
        ExprInfo right = convertComparable(in2 ? *in2 : emptyInput, b.id, b.opcode, "OPERAND2");
        const LbType lt = left.type;
        const LbType rt = right.type;
        if (lt == LbType::Any || rt == LbType::Any ||
            lt == LbType::Top || rt == LbType::Top ||
            lt == LbType::Bottom || rt == LbType::Bottom) {
            return;
        }
        bool mismatch = false;
        const bool isOrdering = b.opcode == "operator_lt" || b.opcode == "operator_gt";
        if ((lt == LbType::Boolean && rt == LbType::Number) ||
            (lt == LbType::Number && rt == LbType::Boolean) ||
            (lt == LbType::Boolean && rt == LbType::String) ||
            (lt == LbType::String && rt == LbType::Boolean) ||
            (lt == LbType::Number && rt == LbType::String) ||
            (lt == LbType::String && rt == LbType::Number)) {
            mismatch = true;
        } else if (lt == LbType::Boolean && rt == LbType::Boolean && isOrdering) {
            mismatch = true;
        }
        if (mismatch) {
            emit("type_error_comparison", b.id);
        }
    }

    ExprInfo convertComparable(const Input& in, const std::string& containId,
                               const std::string& parentOp, const std::string& inputName) {
        if (in.blockId.empty() && !in.isLiteral) {
            ExprInfo info;
            info.type = LbType::Any;
            info.blockId = containId;
            return info;
        }
        if (inputParseableAsNum(target_, in)) {
            checkInvalidNumLiteralIfNeeded(in, containId);
            if (!in.blockId.empty()) {
                const Block* blk = target_.getBlock(in.blockId);
                if (blk) processNumExprBlock(*blk);
            }
            ExprInfo info;
            info.type = LbType::Number;
            info.isComparable = true;
            info.blockId = in.blockId.empty() ? containId : in.blockId;
            return info;
        }
        if (inputParseableAsString(target_, in)) {
            ExprInfo info = processStringInput(in, containId, parentOp, inputName);
            info.isComparable = true;
            return info;
        }
        ExprInfo info = processGenericExpr(in, containId, parentOp, inputName);
        if (info.isComparable) return info;
        // Wrapped in AsNumber.
        checkExpected(info, LbType::Number, containId);
        ExprInfo wrapped;
        wrapped.type = LbType::Number;
        wrapped.isComparable = true;
        wrapped.blockId = info.blockId.empty() ? containId : info.blockId;
        return wrapped;
    }

    void processNumExprBlock(const Block& b) {
        const std::string& op = b.opcode;
        if (op == "operator_add" || op == "operator_subtract" ||
            op == "operator_multiply" || op == "operator_divide" ||
            op == "operator_mod") {
            checkNumSlot(b, "NUM1");
            checkNumSlot(b, "NUM2");
        } else if (op == "operator_random") {
            checkNumSlot(b, "FROM");
            checkNumSlot(b, "TO");
        } else if (op == "operator_round" || op == "operator_mathop") {
            checkNumSlot(b, "NUM");
        } else if (op == "operator_length") {
            if (const Input* in = getInput(b, "STRING")) {
                processStringInput(*in, b.id, b.opcode, "STRING");
            }
        } else if (op == "data_itemnumoflist") {
            if (const Input* in = getInput(b, "ITEM")) {
                processGenericExpr(*in, b.id, b.opcode, "ITEM");
            }
        } else if (op == "sensing_distanceto") {
            processDistanceTo(b);
        }
    }

    void checkNumSlot(const Block& parent, const std::string& inputName) {
        const Input* in = getInput(parent, inputName);
        if (!in) return;
        if (in->blockId.empty() && !in->isLiteral) return;
        if (inputParseableAsNum(target_, *in)) {
            checkInvalidNumLiteralIfNeeded(*in, parent.id);
            if (!in->blockId.empty()) {
                const Block* b = target_.getBlock(in->blockId);
                if (b) processNumExprBlock(*b);
            }
            return;
        }
        ExprInfo info = processGenericExpr(*in, parent.id, parent.opcode, inputName);
        checkExpected(info, LbType::Number, parent.id);
    }

    ExprInfo processStringInput(const Input& in, const std::string& containId,
                                const std::string& parentOp, const std::string& inputName) {
        if (inputParseableAsString(target_, in)) {
            // Direct StringExpr conversion.
            if (in.isLiteral) {
                ExprInfo info;
                info.type = LbType::String;
                info.isStringLiteral = true;
                info.literalText = in.literalValue;
                info.blockId = containId;
                return info;
            }
            const Block* b = target_.getBlock(in.blockId);
            if (b) processStringExprBlock(*b);
            ExprInfo info;
            info.type = LbType::Any;  // generic StringExpr/Answer
            info.blockId = in.blockId;
            return info;
        }
        if (in.blockId.empty() && !in.isLiteral) {
            ExprInfo info;
            info.type = LbType::String;
            info.blockId = containId;
            return info;
        }
        // StringExprConverter wraps AsString(convertExpr(input)).
        ExprInfo inner = processGenericExpr(in, containId, parentOp, inputName);
        ExprInfo wrapped = inner;
        wrapped.type = LbType::String;
        if (inner.blockId.empty()) wrapped.blockId = containId;
        // AsString's own inferType special-cases Touching / Not.
        if (!in.blockId.empty()) {
            const Block* b = target_.getBlock(in.blockId);
            if (b && (b->opcode == "sensing_touchingobject" || b->opcode == "operator_not")) {
                wrapped.type = LbType::Boolean;
            }
        }
        wrapped.isStringLiteral = false;
        wrapped.isComparable = false;
        return wrapped;
    }

    void processStringExprBlock(const Block& b) {
        const std::string& op = b.opcode;
        if (op == "operator_join") {
            checkStringSlot(b, "STRING1");
            checkStringSlot(b, "STRING2");
        } else if (op == "operator_letter_of") {
            checkNumSlot(b, "LETTER");
            checkStringSlot(b, "STRING");
        } else if (op == "data_itemoflist") {
            checkNumSlot(b, "INDEX");
        } else if (op == "translate_getTranslate") {
            if (const Input* words = getInput(b, "WORDS")) {
                ExprInfo wi = processStringInput(*words, b.id, b.opcode, "WORDS");
                checkExpected(wi, LbType::String, b.id);
            }
            if (const Input* lang = getInput(b, "LANGUAGE")) {
                ExprInfo li = processStringInput(*lang, b.id, b.opcode, "LANGUAGE");
                checkExpected(li, LbType::String, b.id);
            }
        } else if (op == "sensing_of") {
            const Input* obj = getInput(b, "OBJECT");
            if (obj && !obj->blockId.empty()) {
                const Block* menu = target_.getBlock(obj->blockId);
                if (!menu || menu->opcode != "sensing_of_object_menu") {
                    processGenericExpr(*obj, b.id, b.opcode, "OBJECT");
                }
            }
        }
    }

    void checkStringSlot(const Block& parent, const std::string& inputName) {
        const Input* in = getInput(parent, inputName);
        if (!in) return;
        processStringInput(*in, parent.id, parent.opcode, inputName);
    }

    ExprInfo processGenericExpr(const Input& in, const std::string& containId,
                                const std::string& parentOp, const std::string& inputName) {
        (void)parentOp;
        (void)inputName;
        if (in.isLiteral) {
            if (in.literalType == 12) {
                ExprInfo info;
                info.type = lookupVariable(in.literalValue, in.literalId);
                info.blockId = containId;
                return info;
            }
            if (in.literalType == 13) {
                ExprInfo info;
                info.type = LbType::Bottom;
                info.blockId = containId;
                return info;
            }
            if (inputParseableAsNum(target_, in)) {
                if (!isValidNumberString(in.literalValue)) {
                    // parseLiteralNumberInput yields AsNumber(StringLiteral(...)).
                    ExprInfo lit;
                    lit.type = LbType::String;
                    lit.isStringLiteral = true;
                    lit.literalText = in.literalValue;
                    lit.blockId = containId;
                    checkExpected(lit, LbType::Number, containId);
                    ExprInfo info;
                    info.type = LbType::Number;
                    info.isComparable = true;
                    info.blockId = containId;
                    return info;
                }
                ExprInfo info;
                info.type = LbType::Number;
                info.isNumberLiteral = true;
                info.isComparable = true;
                info.literalText = in.literalValue;
                info.blockId = containId;
                return info;
            }
            if (in.literalType == 10 || in.literalType == 9 || in.literalType == 11 ||
                (in.literalType >= 4 && in.literalType <= 8)) {
                ExprInfo info;
                info.type = LbType::String;
                info.isStringLiteral = true;
                info.isComparable = true;
                info.literalText = in.literalValue;
                info.blockId = containId;
                return info;
            }
            ExprInfo info;
            info.type = LbType::Any;
            info.blockId = containId;
            return info;
        }

        if (in.blockId.empty()) {
            ExprInfo info;
            info.type = LbType::Any;
            info.blockId = containId;
            return info;
        }
        const Block* b = target_.getBlock(in.blockId);
        if (!b) {
            ExprInfo info;
            info.type = LbType::Any;
            info.blockId = containId;
            return info;
        }
        const std::string& op = b->opcode;
        if (isNumExprOpcode(op)) {
            processNumExprBlock(*b);
            ExprInfo info;
            info.type = LbType::Number;
            info.isComparable = true;
            info.blockId = b->id;
            return info;
        }
        if (isStringExprOpcode(op)) {
            processStringExprBlock(*b);
            ExprInfo info;
            info.type = LbType::Any;
            info.isComparable = true;
            info.blockId = b->id;
            return info;
        }
        if (isBoolExprOpcode(op)) {
            processBoolExprBlock(*b);
            ExprInfo info;
            info.type = LbType::Boolean;
            info.blockId = b->id;
            return info;
        }
        if (isArgumentReporter(op)) {
            ExprInfo info;
            info.type = lookupParam(getFieldValue(*b, "VALUE"));
            info.blockId = b->id;
            return info;
        }
        if (op == "data_variable") {
            ExprInfo info;
            info.type = lookupVariable(getFieldValue(*b, "VARIABLE"), getFieldId(*b, "VARIABLE"));
            info.blockId = b->id;
            return info;
        }
        if (op == "data_listcontents") {
            ExprInfo info;
            info.type = LbType::Bottom;
            info.blockId = b->id;
            return info;
        }
        if (op == "sensing_answer") {
            ExprInfo info;
            info.type = LbType::Any;
            info.blockId = b->id;
            return info;
        }
        ExprInfo info;
        info.type = LbType::Any;
        info.blockId = b->id;
        return info;
    }

    void processBoolExprBlock(const Block& b) {
        const std::string& op = b.opcode;
        if (op == "operator_gt" || op == "operator_lt" || op == "operator_equals") {
            checkComparison(b);
        } else if (op == "operator_and" || op == "operator_or") {
            checkBoolSlot(b, "OPERAND1");
            checkBoolSlot(b, "OPERAND2");
        } else if (op == "operator_not") {
            checkBoolSlot(b, "OPERAND");
        } else if (op == "operator_contains") {
            checkStringSlot(b, "STRING1");
            checkStringSlot(b, "STRING2");
        } else if (op == "data_listcontainsitem") {
            checkStringSlot(b, "ITEM");
        } else if (op == "sensing_touchingobject") {
            if (const Input* in = getInput(b, "TOUCHINGOBJECTMENU")) {
                if (!in->blockId.empty()) {
                    const Block* menu = target_.getBlock(in->blockId);
                    if (!menu || menu->opcode != "sensing_touchingobjectmenu") {
                        processGenericExpr(*in, b.id, b.opcode, "TOUCHINGOBJECTMENU");
                    }
                }
            }
        } else if (op == "sensing_touchingcolor") {
            processColorInput(b, "COLOR");
        } else if (op == "sensing_coloristouchingcolor") {
            processColorInput(b, "COLOR");
            processColorInput(b, "COLOR2");
        } else if (op == "sensing_keypressed") {
            if (const Input* in = getInput(b, "KEY_OPTION")) {
                if (!in->blockId.empty()) {
                    const Block* menu = target_.getBlock(in->blockId);
                    if (!menu || menu->opcode != "sensing_keyoptions") {
                        checkNumSlot(b, "KEY_OPTION");
                    }
                }
            }
        }
    }

    void checkBoolSlot(const Block& parent, const std::string& inputName) {
        const Input* in = getInput(parent, inputName);
        if (!in) return;
        if (in->blockId.empty() && !in->isLiteral) return;
        if (!in->blockId.empty() && !in->isLiteral) {
            const Block* b = target_.getBlock(in->blockId);
            if (b && isBoolExprOpcode(b->opcode)) {
                processBoolExprBlock(*b);
                return;
            }
        }
        if (in->isLiteral && in->literalType == 10 && in->literalValue.empty()) return;
        ExprInfo inner = processGenericExpr(*in, parent.id, parent.opcode, inputName);
        checkExpected(inner, LbType::Boolean, parent.id);
    }

    void processDistanceTo(const Block& b) {
        const Input* in = getInput(b, "DISTANCETOMENU");
        if (!in) return;
        bool isMenu = false;
        if (in->shadowType == 1 && !in->blockId.empty()) {
            const Block* menu = target_.getBlock(in->blockId);
            if (menu && menu->opcode == "sensing_distancetomenu") {
                isMenu = true;
            }
        }
        if (isMenu) return;
        if (in->blockId.empty() && !in->isLiteral) return;
        const bool parseStr = inputParseableAsString(target_, *in);
        if (!parseStr) {
            bool allowed = isVariableReporterInput(target_, *in);
            if (!allowed) {
                emit("type_error_weird_distance", b.id);
            }
            processGenericExpr(*in, b.id, b.opcode, "DISTANCETOMENU");
        } else {
            if (in->isLiteral) {
                // no child checks
            } else {
                const Block* expr = target_.getBlock(in->blockId);
                if (expr && isStringExprOpcode(expr->opcode)) {
                    processStringExprBlock(*expr);
                } else if (expr && isBoolExprOpcode(expr->opcode)) {
                    processBoolExprBlock(*expr);
                } else if (expr && isNumExprOpcode(expr->opcode)) {
                    processNumExprBlock(*expr);
                }
            }
            emit("type_error_weird_distance", b.id);
        }
    }

    void processColorInput(const Block& parent, const std::string& inputName) {
        const Input* in = getInput(parent, inputName);
        if (!in) return;
        if (in->isLiteral && in->literalType == 9) {
            const std::string& v = in->literalValue;
            if (v.size() == 7 && v[0] == '#') return;  // ColorLiteral
            // Non-hex colour literal falls through NumExprConverter.
            checkNumSlot(parent, inputName);
            return;
        }
        checkNumSlot(parent, inputName);
    }

    void processElementChoiceGeneric(const Block& parent, const std::string& inputName) {
        const Input* in = getInput(parent, inputName);
        if (!in || in->blockId.empty()) return;
        if (in->shadowType == 1) {
            const Block* menu = target_.getBlock(in->blockId);
            if (menu && (isDependentMenuOpcode(menu->opcode) || isShadowOpcode(menu->opcode))) {
                return;
            }
        }
        processGenericExpr(*in, parent.id, parent.opcode, inputName);
    }

    void checkStatement(const Block& b) {
        const std::string& op = b.opcode;
        if (op == "control_if" || op == "control_if_else" ||
            op == "control_repeat_until" || op == "control_while") {
            checkBoolSlot(b, "CONDITION");
        } else if (op == "control_wait_until") {
            checkBoolSlot(b, "CONDITION");
        } else if (op == "control_repeat") {
            checkNumSlot(b, "TIMES");
        } else if (op == "control_wait") {
            checkNumSlot(b, "DURATION");
        } else if (op == "data_changevariableby") {
            checkNumSlot(b, "VALUE");
        } else if (op == "data_setvariableto") {
            if (const Input* in = getInput(b, "VALUE")) {
                processGenericExpr(*in, b.id, b.opcode, "VALUE");
            }
        } else if (op == "motion_setx") {
            checkNumSlot(b, "X");
        } else if (op == "motion_sety") {
            checkNumSlot(b, "Y");
        } else if (op == "motion_changexby") {
            checkNumSlot(b, "DX");
        } else if (op == "motion_changeyby") {
            checkNumSlot(b, "DY");
        } else if (op == "motion_glideto") {
            checkNumSlot(b, "SECS");
            processPositionInput(b, "TO", "TO");
        } else if (op == "motion_glidesecstoxy") {
            checkNumSlot(b, "SECS");
            checkNumSlot(b, "X");
            checkNumSlot(b, "Y");
        } else if (op == "motion_goto") {
            processPositionInput(b, "TO", "TO");
        } else if (op == "motion_pointtowards") {
            processPositionInput(b, "TOWARDS", "TOWARDS");
        } else if (op == "motion_movesteps") {
            checkNumSlot(b, "STEPS");
        } else if (op == "motion_turnright" || op == "motion_turnleft") {
            checkNumSlot(b, "DEGREES");
        } else if (op == "motion_pointindirection") {
            checkNumSlot(b, "DIRECTION");
        } else if (op == "looks_setsizeto") {
            checkNumSlot(b, "SIZE");
        } else if (op == "looks_changesizeby") {
            checkNumSlot(b, "CHANGE");
        } else if (op == "looks_goforwardbackwardlayers") {
            checkNumSlot(b, "NUM");
        } else if (op == "looks_say" || op == "looks_think") {
            checkStringSlot(b, "MESSAGE");
        } else if (op == "looks_sayforsecs" || op == "looks_thinkforsecs") {
            checkStringSlot(b, "MESSAGE");
            checkNumSlot(b, "SECS");
        } else if (op == "looks_switchcostumeto") {
            processElementChoiceGeneric(b, "COSTUME");
        } else if (op == "looks_switchbackdropto" || op == "looks_switchbackdroptoandwait") {
            processElementChoiceGeneric(b, "BACKDROP");
        } else if (op == "looks_seteffectto") {
            checkNumSlot(b, "VALUE");
        } else if (op == "looks_changeeffectby") {
            checkNumSlot(b, "CHANGE");
        } else if (op == "sensing_askandwait") {
            checkStringSlot(b, "QUESTION");
        } else if (op == "sound_setvolumeto" || op == "sound_changevolumeby") {
            checkNumSlot(b, "VOLUME");
        } else if (op == "sound_seteffectto" || op == "sound_changeeffectby") {
            checkNumSlot(b, "VALUE");
        } else if (op == "pen_setPenColorToColor") {
            processColorInput(b, "COLOR");
        } else if (op == "pen_setPenSizeTo" || op == "pen_changePenSizeBy") {
            checkNumSlot(b, "SIZE");
        } else if (op == "pen_setPenColorParamTo" || op == "pen_changePenColorParamBy") {
            checkNumSlot(b, "VALUE");
            if (const Input* cp = getInput(b, "COLOR_PARAM")) {
                if (!cp->blockId.empty()) {
                    const Block* menu = target_.getBlock(cp->blockId);
                    if (!menu || menu->opcode != "pen_menu_colorParam") {
                        processStringInput(*cp, b.id, b.opcode, "COLOR_PARAM");
                    }
                }
            }
        } else if (op == "sensing_touchingcolor") {
            processColorInput(b, "COLOR");
        } else if (op == "sensing_coloristouchingcolor") {
            processColorInput(b, "COLOR");
            processColorInput(b, "COLOR2");
        } else if (op == "operator_gt" || op == "operator_lt" || op == "operator_equals" ||
                   op == "operator_and" || op == "operator_or" || op == "operator_not" ||
                   op == "operator_contains" || op == "sensing_touchingobject" ||
                   op == "sensing_keypressed" || op == "sensing_mousedown" ||
                   op == "operator_add" || op == "operator_subtract" ||
                   op == "operator_multiply" || op == "operator_divide" ||
                   op == "operator_mod" || op == "operator_random" ||
                   op == "operator_round" || op == "operator_mathop" ||
                   op == "operator_length" || op == "operator_join" ||
                   op == "operator_letter_of" || op == "data_itemoflist" ||
                   op == "data_itemnumoflist" || op == "data_lengthoflist" ||
                   op == "data_listcontainsitem" || op == "sensing_distanceto") {
            if (isBoolExprOpcode(op)) {
                processBoolExprBlock(b);
            } else if (isNumExprOpcode(op)) {
                processNumExprBlock(b);
            } else if (isStringExprOpcode(op)) {
                processStringExprBlock(b);
            }
        } else if (op == "data_addtolist" || op == "data_insertatlist" ||
                   op == "data_replaceitemoflist") {
            checkStringSlot(b, "ITEM");
            checkNumSlot(b, "INDEX");
        } else if (op == "data_deleteoflist") {
            checkNumSlot(b, "INDEX");
        } else if (op == "procedures_call") {
            for (const auto& argId : b.mutation.argumentIds) {
                const Input* in = getInput(b, argId);
                if (in) processGenericExpr(*in, b.id, b.opcode, argId);
            }
        } else if (op == "event_broadcast" || op == "event_broadcastandwait") {
            checkStringSlot(b, "BROADCAST_INPUT");
        } else if (op == "control_create_clone_of") {
            processElementChoiceGeneric(b, "CLONE_OPTION");
        } else if (op == "sound_play" || op == "sound_playuntildone") {
            processElementChoiceGeneric(b, "SOUND_MENU");
        } else if (op == "text2speech_speakAndWait") {
            const Input* in = getInput(b, "WORDS");
            if (in) {
                ExprInfo info = processStringInput(*in, b.id, b.opcode, "WORDS");
                checkExpected(info, LbType::String, b.id);
            }
        } else if (op == "text2speech_setVoice") {
            if (const Input* in = getInput(b, "VOICE")) {
                if (!in->blockId.empty()) {
                    const Block* menu = target_.getBlock(in->blockId);
                    if (!menu || menu->opcode != "text2speech_menu_voices") {
                        ExprInfo info = processGenericExpr(*in, b.id, b.opcode, "VOICE");
                        checkExpected(info, LbType::String, b.id);
                    }
                }
            }
        } else if (op == "text2speech_setLanguage") {
            if (const Input* in = getInput(b, "LANGUAGE")) {
                if (!in->blockId.empty()) {
                    const Block* menu = target_.getBlock(in->blockId);
                    if (!menu || menu->opcode != "text2speech_menu_languages") {
                        ExprInfo info = processGenericExpr(*in, b.id, b.opcode, "LANGUAGE");
                        checkExpected(info, LbType::String, b.id);
                    }
                }
            }
        } else if (op == "videoSensing_setVideoTransparency") {
            checkNumSlot(b, "TRANSPARENCY");
        } else if (op == "music_restForBeats" || op == "music_playDrumForBeats" ||
                   op == "music_playNoteForBeats") {
            checkNumSlot(b, "BEATS");
        } else if (op == "music_setTempo" || op == "music_changeTempo") {
            checkNumSlot(b, "TEMPO");
        }
    }

    void processPositionInput(const Block& parent, const std::string& inputName,
                              const std::string& fieldName);

    void checkScript(const std::string& startBlockId) {
        std::string id = startBlockId;
        std::unordered_set<std::string> seen;
        while (!id.empty() && seen.insert(id).second) {
            const Block* b = target_.getBlock(id);
            if (!b) break;
            checkStatement(*b);
            for (const char* sub : {"SUBSTACK", "SUBSTACK2"}) {
                const Input* in = getInput(*b, sub);
                if (in && !in->blockId.empty()) checkScript(in->blockId);
            }
            id = b->next;
        }
    }

private:
    const Program& program_;
    const Target& target_;
    std::string scriptId_;
    const TypeFacts& facts_;
    std::vector<Issue>& out_;
    bool& localChanged_;
};

void TypeChecker::processPositionInput(const Block& parent, const std::string& inputName,
                                       const std::string& fieldName) {
    (void)fieldName;
    const Input* in = getInput(parent, inputName);
    if (!in) return;
    if (in->shadowType == 1 && !in->blockId.empty()) {
        const Block* menu = target_.getBlock(in->blockId);
        if (menu) return;
    }
    if (in->blockId.empty() && !in->isLiteral) return;
    processStringInput(*in, parent.id, parent.opcode, inputName);
}

class TypeErrorFinder final : public BugFinderBase {
public:
    TypeErrorFinder()
        : BugFinderBase("type_error", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        auto cfgs = buildAllCfgs(program);
        for (const auto& cfg : cfgs) {
            if (ignoreLooseBlocks && !cfg.isProcedure) {
                const Block* root = cfg.target->getBlock(cfg.scriptId);
                if (root && !isTopLevelEventOpcode(root->opcode)) continue;
            }
            const std::vector<TypeFacts> inFacts = computeFactMap(program, cfg);
            const int n = static_cast<int>(cfg.nodes.size());
            bool dummyChanged = false;
            for (const auto& node : cfg.nodes) {
                if (!node.reportable || node.blockId.empty()) continue;
                const Block* b = cfg.target->getBlock(node.blockId);
                if (!b) continue;
                auto it = cfg.stmtNodeByBlock.find(node.blockId);
                const TypeFacts empty;
                const TypeFacts& facts =
                    (it != cfg.stmtNodeByBlock.end() && it->second >= 0 && it->second < n)
                        ? inFacts[it->second]
                        : empty;
                TypeChecker checker(program, *cfg.target, cfg.scriptId, facts, out, dummyChanged);
                checker.checkStatement(*b);
            }
        }
    }

private:
    static ExprInfo inferExprForFacts(const Program& program, const Target& target,
                                      const Input& in, const TypeFacts& facts) {
        std::vector<Issue> sink;
        bool changed = false;
        TypeChecker tc(program, target, "", facts, sink, changed);
        return tc.processGenericExpr(in, "", "", "");
    }

    static std::vector<TypeFacts> computeFactMap(const Program& program, const Cfg& cfg) {
        const int n = static_cast<int>(cfg.nodes.size());
        std::vector<TypeFacts> inFacts(n), outFacts(n);
        bool changed = true;
        while (changed) {
            changed = false;
            for (int i = 0; i < n; ++i) {
                const CfgNode& node = cfg.nodes[i];
                TypeFacts newIn;
                for (int p : node.pred) {
                    for (const auto& [key, type] : outFacts[p]) {
                        auto it = newIn.find(key);
                        if (it == newIn.end()) {
                            newIn[key] = type;
                        } else {
                            it->second = mergeTypes(it->second, type);
                        }
                    }
                }
                TypeFacts newOut = newIn;
                if (node.opcode == "procedures_definition") {
                    KeyCtx kc{program, *cfg.target};
                    for (const auto& p : cfg.params) {
                        newOut[varKey(kc, p.name, "")] =
                            p.type == "boolean" ? LbType::Boolean : LbType::String;
                    }
                } else if (const Block* b = cfg.target->getBlock(node.blockId)) {
                    KeyCtx kc{program, *cfg.target};
                    if (node.opcode == "data_setvariableto") {
                        const Input* in = getInput(*b, "VALUE");
                        LbType t = LbType::Any;
                        if (in) t = inferExprForFacts(program, *cfg.target, *in, newIn).type;
                        newOut[varKey(kc, getFieldValue(*b, "VARIABLE"),
                                       getFieldId(*b, "VARIABLE"))] = t;
                    } else if (node.opcode == "data_changevariableby") {
                        newOut[varKey(kc, getFieldValue(*b, "VARIABLE"),
                                       getFieldId(*b, "VARIABLE"))] = LbType::Number;
                    } else if (node.opcode == "sensing_askandwait") {
                        newOut[answerKey()] = LbType::Any;
                    }
                }
                if (inFacts[i] != newIn || outFacts[i] != newOut) {
                    inFacts[i] = std::move(newIn);
                    outFacts[i] = std::move(newOut);
                    changed = true;
                }
            }
        }
        return inFacts;
    }
};

// ---------------------------------------------------------------------------
// 11. VariableAsLiteral
// ---------------------------------------------------------------------------

std::unordered_set<std::string> variableNamesInScope(const Program& program,
                                                      const Target& current) {
    std::unordered_set<std::string> names;
    const Target* stage = program.stage();
    auto addTarget = [&](const Target& t) {
        for (const auto& [id, v] : t.variables) {
            (void)id;
            names.insert(v.name);
        }
        for (const auto& [id, l] : t.lists) {
            (void)id;
            names.insert(l.name);
        }
    };
    if (stage) addTarget(*stage);
    if (&current != stage) addTarget(current);
    return names;
}

class VariableAsLiteralFinder final : public BugFinderBase {
public:
    VariableAsLiteralFinder()
        : BugFinderBase("variable_as_literal", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            const auto names = variableNamesInScope(program, target);
            if (names.empty()) continue;

            forEachRoot(program, ignoreLooseBlocks, [&](const RootInfo& r) {
                if (r.target != &target) return;
                if (r.bodyStart.empty()) return;
                const std::string start = r.isProcedure ? r.bodyStart : r.root->id;
                if (start.empty()) return;
                walkScript(target, start, [&](const Block& b) {
                    for (const auto& [inputName, in] : b.inputs) {
                        if (inputName == "SUBSTACK" || inputName == "SUBSTACK2") continue;
                        auto occ = classifyLiteralOccurrence(b, inputName, in);
                        if (!occ) continue;
                        (void)occ->isStringLiteral;
                        if (names.find(occ->value) != names.end()) {
                            add(out, IssueSeverity::High, target, r.id, b.id,
                                "variable_as_literal");
                        }
                    }
                });
            });
        }
    }
};

}  // namespace

void registerBugsPart4(FinderList& out) {
    out.push_back(std::make_unique<MissingWaitUntilConditionFinder>());
    out.push_back(std::make_unique<NoWorkingScriptsFinder>());
    out.push_back(std::make_unique<OrphanedParameterFinder>());
    out.push_back(std::make_unique<OverwrittenVisualEffectFinder>());
    out.push_back(std::make_unique<ParameterAsLiteralFinder>());
    out.push_back(std::make_unique<ParameterOutOfScopeFinder>());
    out.push_back(std::make_unique<RecursiveCloningFinder>());
    out.push_back(std::make_unique<RedundantAssignmentFinder>());
    out.push_back(std::make_unique<TerminatedLoopFinder>());
    out.push_back(std::make_unique<TypeErrorFinder>());
    out.push_back(std::make_unique<VariableAsLiteralFinder>());
}

}  // namespace xyo::lint
