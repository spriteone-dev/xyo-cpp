#include "xyo_lint/issue.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {

namespace {

// ---------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------

bool startsWith(const std::string& s, const char* prefix) {
    size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trimCopy(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool isAllowedNumberLikeChar(char c) {
    return (c >= '0' && c <= '9') || c == 'e' || c == 'E' || c == '.' || c == '+' || c == '-';
}

// Mirrors LitterBox NumberUtil.isNumberLike: parseable as a Java double, or
// consists only of characters allowed in a numeric string.
bool isNumberLike(const std::string& raw) {
    std::string t = trimCopy(raw);
    if (!t.empty()) {
        char* end = nullptr;
        std::strtod(t.c_str(), &end);
        if (end && end != t.c_str() && *end == '\0') return true;
    }
    if (t.empty()) return false;
    for (char c : t) {
        if (!isAllowedNumberLikeChar(c)) return false;
    }
    return true;
}

bool isValidDoubleString(const std::string& raw) {
    std::string t = trimCopy(raw);
    if (t.empty()) return false;
    char* end = nullptr;
    std::strtod(t.c_str(), &end);
    return end && end != t.c_str() && *end == '\0';
}

bool isNumberLiteralType(int literalType) {
    return literalType >= 4 && literalType <= 8;
}

bool isLooseScriptRoot(const Block& b) {
    return !isHatBlock(b.opcode);
}

std::vector<std::string> rootIdsForTarget(const Target& t) {
    std::vector<std::string> ids;
    auto addRoot = [&](const std::string& sid) {
        if (sid.empty()) return;
        for (const auto& existing : ids) {
            if (existing == sid) return;
        }
        ids.push_back(sid);
    };

    if (!t.scripts.empty()) {
        for (const auto& sid : t.scripts) addRoot(sid);
    } else {
        // Robust fallback for hand-constructed Targets.
        if (!t.blockOrder.empty()) {
            for (const auto& sid : t.blockOrder) {
                const Block* b = t.getBlock(sid);
                if (b && b->topLevel) addRoot(sid);
            }
        } else {
            for (const auto& kv : t.blocks) {
                if (kv.second.topLevel) addRoot(kv.first);
            }
        }
    }
    return ids;
}

std::vector<const Block*> orderedRoots(const Target& t) {
    std::vector<const Block*> procedures;
    std::vector<const Block*> scripts;
    for (const auto& sid : rootIdsForTarget(t)) {
        const Block* b = t.getBlock(sid);
        if (!b || b->shadow) continue;
        if (b->opcode == "procedures_definition") {
            procedures.push_back(b);
        } else {
            scripts.push_back(b);
        }
    }
    procedures.insert(procedures.end(), scripts.begin(), scripts.end());
    return procedures;
}

bool shouldSkipRoot(const Block& root, bool ignoreLooseBlocks) {
    if (root.opcode == "procedures_definition") return false;
    if (ignoreLooseBlocks && isLooseScriptRoot(root)) return true;
    return false;
}

template <typename Fn>
void walkDeep(const Target& target, const std::string& id,
              std::unordered_set<std::string>& visited, Fn& fn) {
    if (id.empty() || !visited.insert(id).second) return;
    const Block* b = target.getBlock(id);
    if (!b) return;
    fn(*b);

    for (const auto& [name, input] : b->inputs) {
        if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
        if (!input.blockId.empty()) {
            walkDeep(target, input.blockId, visited, fn);
        }
    }
    auto sub1 = b->inputs.find("SUBSTACK");
    if (sub1 != b->inputs.end() && !sub1->second.blockId.empty()) {
        walkDeep(target, sub1->second.blockId, visited, fn);
    }
    auto sub2 = b->inputs.find("SUBSTACK2");
    if (sub2 != b->inputs.end() && !sub2->second.blockId.empty()) {
        walkDeep(target, sub2->second.blockId, visited, fn);
    }
    if (!b->next.empty()) {
        walkDeep(target, b->next, visited, fn);
    }
}

template <typename Fn>
void forEachRootInTarget(const Target& target, bool ignoreLooseBlocks, Fn&& fn) {
    for (const Block* root : orderedRoots(target)) {
        if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
        fn(*root);
    }
}

template <typename Fn>
void forEachBlockInTarget(const Target& target, bool ignoreLooseBlocks, Fn&& fn) {
    for (const Block* root : orderedRoots(target)) {
        if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
        std::unordered_set<std::string> visited;
        auto wrapped = [&](const Block& b) { fn(b, root->id); };
        walkDeep(target, root->id, visited, wrapped);
    }
}

template <typename Fn>
void forEachBlockInProgram(const Program& program, bool ignoreLooseBlocks, Fn&& fn) {
    for (const Target& target : program.targets) {
        forEachBlockInTarget(target, ignoreLooseBlocks,
            [&](const Block& b, const std::string& scriptId) {
                fn(target, b, scriptId);
            });
    }
}

std::vector<const Block*> directStatementChain(const Target& target, const std::string& startId) {
    std::vector<const Block*> out;
    std::unordered_set<std::string> visited;
    std::string cur = startId;
    while (!cur.empty() && visited.insert(cur).second) {
        const Block* b = target.getBlock(cur);
        if (!b) break;
        out.push_back(b);
        cur = b->next;
    }
    return out;
}

std::string directSubstackStart(const Block& b) {
    auto it = b.inputs.find("SUBSTACK");
    if (it == b.inputs.end()) return std::string();
    return it->second.blockId;
}

std::string directSubstack2Start(const Block& b) {
    auto it = b.inputs.find("SUBSTACK2");
    if (it == b.inputs.end()) return std::string();
    return it->second.blockId;
}

void addIssueTo(std::vector<Issue>& out, const std::string& finderName,
                IssueSeverity severity, const std::string& actorName,
                const std::string& scriptId, const std::string& blockId,
                const std::string& hint) {
    Issue iss;
    iss.finderName = finderName;
    iss.type = IssueType::Perfume;
    iss.severity = severity;
    iss.actorName = actorName;
    iss.scriptId = scriptId;
    iss.blockId = blockId;
    iss.hint = hint.empty() ? finderName : hint;
    out.push_back(std::move(iss));
}

void addIssueOnBlock(std::vector<Issue>& out, const std::string& finderName,
                     IssueSeverity severity, const Target& target,
                     const std::string& scriptId, const Block& block,
                     const std::string& hint = std::string()) {
    addIssueTo(out, finderName, severity, target.name, scriptId, block.id, hint);
}

// Finder base with a configurable canonical name and severity.
class PerfumeFinderBase : public IssueFinder {
public:
    PerfumeFinderBase(std::string finderName, IssueSeverity severity)
        : finderName_(std::move(finderName)), severity_(severity) {}

    std::string name() const override { return finderName_; }
    IssueType issueType() const override { return IssueType::Perfume; }
    IssueSeverity defaultSeverity() const override { return severity_; }

protected:
    std::string finderName_;
    IssueSeverity severity_;
};

// --- input interpretation helpers ---

bool isUnspecifiedBoolInput(const Target& target, const Block& block,
                            const std::string& inputName) {
    const Input* in = getInput(block, inputName);
    if (!in) return true;
    if (!in->blockId.empty()) {
        return target.getBlock(in->blockId) == nullptr;
    }
    if (in->isLiteral) return false;
    return true;
}

// Literal classification for operator comparisons (BiggerThan/LessThan/Equals).
// LitterBox treats NumberLiteral and StringLiteral as literals. Variable/list
// array literals [12]/[13] are not literals.
bool isComparisonLiteral(const Target& target, const Input* in) {
    if (!in) return false;
    if (in->isLiteral) {
        const int t = in->literalType;
        if (isNumberLiteralType(t)) return true;
        if (t == 9 || t == 11) return true;
        if (t == 10) {
            std::string trimmed = trimCopy(in->literalValue);
            bool allowed = !trimmed.empty();
            for (char c : trimmed) {
                if (!isAllowedNumberLikeChar(c)) {
                    allowed = false;
                    break;
                }
            }
            // Invalid number-like strings are converted to AsNumber(StringLiteral),
            // which is neither NumberLiteral nor StringLiteral.
            if (allowed && !isValidDoubleString(trimmed)) return false;
            return true;
        }
        return false;
    }
    if (!in->blockId.empty()) {
        const Block* b = target.getBlock(in->blockId);
        if (b) {
            if (b->opcode == "math_number" || b->opcode == "text" ||
                b->opcode == "colour_picker") {
                return true;
            }
        }
    }
    return false;
}

bool isSpecifiedBoolInput(const Target& target, const Block& block,
                          const std::string& inputName) {
    return !isUnspecifiedBoolInput(target, block, inputName);
}

// Numeric literal (NumberLiteral) check, used for initialisation of position.
bool isNumericLiteralInput(const Target& target, const Input* in) {
    if (!in) return false;
    if (in->isLiteral) {
        if (isNumberLiteralType(in->literalType)) return true;
        if (in->literalType == 10) return isValidDoubleString(in->literalValue);
        return false;
    }
    if (!in->blockId.empty()) {
        const Block* b = target.getBlock(in->blockId);
        if (b) {
            if (b->opcode == "math_number") {
                auto it = b->fields.find("NUM");
                if (it != b->fields.end()) return isValidDoubleString(it->second.value);
                return true;
            }
            if (b->opcode == "text") {
                auto it = b->fields.find("TEXT");
                if (it != b->fields.end()) return isValidDoubleString(it->second.value);
            }
        }
    }
    return false;
}

std::string fieldIfPresent(const Block& b, const std::string& name) {
    auto it = b.fields.find(name);
    return it == b.fields.end() ? std::string() : it->second.value;
}

bool hasField(const Block& b, const std::string& name) {
    return b.fields.find(name) != b.fields.end();
}

// ---------------------------------------------------------------------------
// 1. AskAndAnswerPerfume
// ---------------------------------------------------------------------------

class AskAndAnswerPerfumeFinder : public PerfumeFinderBase {
public:
    AskAndAnswerPerfumeFinder()
        : PerfumeFinderBase("ask_and_answer_perfume", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachRootInTarget(target, ignoreLooseBlocks, [&](const Block& root) {
                const Block* lastAsk = nullptr;
                std::unordered_set<std::string> visited;
                auto fn = [&](const Block& b) {
                    if (b.opcode == "sensing_askandwait") {
                        lastAsk = &b;
                    } else if (b.opcode == "sensing_answer") {
                        if (lastAsk) {
                            addIssueOnBlock(out, finderName_, severity_, target,
                                            root.id, *lastAsk);
                            lastAsk = nullptr;
                        }
                    }
                };
                walkDeep(target, root.id, visited, fn);
            });
        }
    }
};

// ---------------------------------------------------------------------------
// 2. BackdropSwitch
// ---------------------------------------------------------------------------

enum class BackdropChoiceKind {
    Named,
    NextPrevRandom,
    Ignore
};

struct BackdropChoice {
    BackdropChoiceKind kind = BackdropChoiceKind::Ignore;
    std::string name;
};

bool isNumericExprOpcode(const std::string& opcode) {
    return opcode == "operator_add" || opcode == "operator_subtract" ||
           opcode == "operator_multiply" || opcode == "operator_divide" ||
           opcode == "operator_mod" || opcode == "operator_random" ||
           opcode == "operator_round" || opcode == "operator_mathop" ||
           opcode == "operator_length" || opcode == "motion_xposition" ||
           opcode == "motion_yposition" || opcode == "motion_direction" ||
           opcode == "looks_size" || opcode == "sound_volume" ||
           opcode == "sensing_timer" || opcode == "sensing_dayssince2000" ||
           opcode == "sensing_current" || opcode == "sensing_distanceto" ||
           opcode == "sensing_mousex" || opcode == "sensing_mousey" ||
           opcode == "sensing_loudness" || opcode == "music_getTempo" ||
           opcode == "data_lengthoflist" || opcode == "data_itemnumoflist" ||
           opcode == "videoSensing_videoOn";
}

BackdropChoice resolveBackdropMenuValue(const std::string& value) {
    if (value == "next backdrop" || value == "previous backdrop" ||
        value == "random backdrop") {
        BackdropChoice c;
        c.kind = BackdropChoiceKind::NextPrevRandom;
        return c;
    }
    BackdropChoice c;
    c.kind = BackdropChoiceKind::Named;
    c.name = value;
    return c;
}

BackdropChoice classifyBackdropInput(const Target& target, const Block& block) {
    const Input* in = getInput(block, "BACKDROP");
    if (!in) {
        if (hasField(block, "BACKDROP")) {
            return resolveBackdropMenuValue(fieldIfPresent(block, "BACKDROP"));
        }
        return {};
    }

    if (!in->blockId.empty()) {
        const Block* b = target.getBlock(in->blockId);
        if (!b) return {};
        if (b->opcode == "looks_backdrops" || (b->shadow && hasField(*b, "BACKDROP"))) {
            return resolveBackdropMenuValue(fieldIfPresent(*b, "BACKDROP"));
        }
        if (b->opcode == "math_number") {
            BackdropChoice c;
            c.kind = BackdropChoiceKind::NextPrevRandom;
            return c;
        }
        if (b->opcode == "text") {
            BackdropChoice c;
            c.kind = BackdropChoiceKind::Named;
            c.name = fieldIfPresent(*b, "TEXT");
            return c;
        }
        if (isNumericExprOpcode(b->opcode)) {
            BackdropChoice c;
            c.kind = BackdropChoiceKind::NextPrevRandom;
            return c;
        }
        // Other string/reporter expressions (variables, joins, etc.) are not
        // counted by LitterBox as either a named switch or next/random/prev.
        return {};
    }

    if (in->isLiteral) {
        const int t = in->literalType;
        if (isNumberLiteralType(t)) {
            BackdropChoice c;
            c.kind = BackdropChoiceKind::NextPrevRandom;
            return c;
        }
        if (t == 10) {
            if (isNumberLike(in->literalValue)) {
                BackdropChoice c;
                c.kind = BackdropChoiceKind::NextPrevRandom;
                return c;
            }
            BackdropChoice c;
            c.kind = BackdropChoiceKind::Named;
            c.name = in->literalValue;
            return c;
        }
        if (t == 9 || t == 11) {
            BackdropChoice c;
            c.kind = BackdropChoiceKind::Named;
            c.name = in->literalValue;
            return c;
        }
        return {};
    }

    if (hasField(block, "BACKDROP")) {
        return resolveBackdropMenuValue(fieldIfPresent(block, "BACKDROP"));
    }
    return {};
}

class BackdropSwitchFinder : public PerfumeFinderBase {
public:
    BackdropSwitchFinder()
        : PerfumeFinderBase("backdrop_switch", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        std::vector<std::string> switchedNames;
        bool nextRandPrev = false;

        struct ReceivedEvent {
            const Target* target = nullptr;
            const Block* eventBlock = nullptr;
            std::string scriptId;
            std::string backdropName;
            bool hasStatements = false;
        };
        std::vector<ReceivedEvent> received;

        for (const Target& target : program.targets) {
            forEachBlockInTarget(target, ignoreLooseBlocks,
                [&](const Block& b, const std::string&) {
                    if (b.opcode == "looks_switchbackdropto" ||
                        b.opcode == "looks_switchbackdroptoandwait") {
                        BackdropChoice c = classifyBackdropInput(target, b);
                        if (c.kind == BackdropChoiceKind::NextPrevRandom) {
                            nextRandPrev = true;
                        } else if (c.kind == BackdropChoiceKind::Named) {
                            switchedNames.push_back(c.name);
                        }
                    } else if (b.opcode == "looks_nextbackdrop") {
                        nextRandPrev = true;
                    }
                });

            for (const Block* root : orderedRoots(target)) {
                if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
                if (root->opcode != "event_whenbackdropswitchesto") continue;
                ReceivedEvent ev;
                ev.target = &target;
                ev.eventBlock = root;
                ev.scriptId = root->id;
                if (hasField(*root, "BACKDROP")) {
                    ev.backdropName = fieldIfPresent(*root, "BACKDROP");
                } else if (hasField(*root, "BACKDROP_OPTION")) {
                    ev.backdropName = fieldIfPresent(*root, "BACKDROP_OPTION");
                }
                ev.hasStatements = !root->next.empty() && target.getBlock(root->next) != nullptr;
                if (ev.hasStatements) received.push_back(ev);
            }
        }

        std::unordered_set<std::string> sentNames;
        for (const auto& ev : received) {
            for (const auto& sent : switchedNames) {
                if (ev.backdropName == sent) {
                    sentNames.insert(sent);
                    break;
                }
            }
        }

        for (const auto& ev : received) {
            if (sentNames.count(ev.backdropName) > 0 || nextRandPrev) {
                addIssueOnBlock(out, finderName_, severity_, *ev.target,
                                ev.scriptId, *ev.eventBlock);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 3. BoolExpression
// ---------------------------------------------------------------------------

class BoolExpressionFinder : public PerfumeFinderBase {
public:
    BoolExpressionFinder()
        : PerfumeFinderBase("boolean_expression", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachBlockInProgram(program, ignoreLooseBlocks,
            [&](const Target& target, const Block& b, const std::string& scriptId) {
                bool report = false;
                if (b.opcode == "operator_and" || b.opcode == "operator_or") {
                    report = isSpecifiedBoolInput(target, b, "OPERAND1") &&
                             isSpecifiedBoolInput(target, b, "OPERAND2");
                } else if (b.opcode == "operator_not") {
                    report = isSpecifiedBoolInput(target, b, "OPERAND");
                } else if (b.opcode == "operator_gt" || b.opcode == "operator_lt" ||
                           b.opcode == "operator_equals") {
                    const Input* op1 = getInput(b, "OPERAND1");
                    const Input* op2 = getInput(b, "OPERAND2");
                    report = !(isComparisonLiteral(target, op1) &&
                               isComparisonLiteral(target, op2));
                }
                if (report) {
                    addIssueOnBlock(out, finderName_, severity_, target, scriptId, b);
                }
            });
    }
};

// ---------------------------------------------------------------------------
// 4. Collision
// ---------------------------------------------------------------------------

bool isSpriteLookStatementOpcode(const std::string& opcode) {
    return opcode == "looks_show" || opcode == "looks_hide" ||
           opcode == "looks_switchcostumeto" || opcode == "looks_nextcostume" ||
           opcode == "looks_setsizeto" || opcode == "looks_changesizeby" ||
           opcode == "looks_say" || opcode == "looks_sayforsecs" ||
           opcode == "looks_think" || opcode == "looks_thinkforsecs" ||
           opcode == "looks_gotofrontback" || opcode == "looks_goforwardbackwardlayers";
}

bool isSpriteMotionStatementOpcode(const std::string& opcode) {
    if (!startsWith(opcode, "motion_")) return false;
    if (opcode == "motion_xposition" || opcode == "motion_yposition" ||
        opcode == "motion_direction" || opcode == "motion_rotationstyle" ||
        opcode == "motion_xscroll" || opcode == "motion_yscroll") {
        return false;
    }
    return true;
}

class CollisionFinder : public PerfumeFinderBase {
public:
    CollisionFinder() : PerfumeFinderBase("collision", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : orderedRoots(target)) {
                if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
                std::unordered_set<std::string> visited;
                bool inRepeatForever = false;
                walkChain(target, root->id, root->id, inRepeatForever, visited, out);
            }
        }
    }

private:
    void walkChain(const Target& target, const std::string& scriptId,
                   const std::string& startId, bool& inRepeatForever,
                   std::unordered_set<std::string>& visited,
                   std::vector<Issue>& out) const {
        std::string cur = startId;
        while (!cur.empty() && visited.insert(cur).second) {
            const Block* b = target.getBlock(cur);
            if (!b) break;

            if (b->opcode == "control_forever") {
                inRepeatForever = true;
                std::string body = directSubstackStart(*b);
                if (!body.empty()) {
                    walkChain(target, scriptId, body, inRepeatForever, visited, out);
                }
                inRepeatForever = false;
            } else if (b->opcode == "control_if") {
                if (inRepeatForever) {
                    const Block* cond = getInputBlock(target, *b, "CONDITION");
                    if (cond && cond->opcode == "sensing_touchingobject") {
                        bool changes = false;
                        std::string bodyStart = directSubstackStart(*b);
                        for (const Block* stmt : directStatementChain(target, bodyStart)) {
                            if (isSpriteLookStatementOpcode(stmt->opcode) ||
                                isSpriteMotionStatementOpcode(stmt->opcode)) {
                                changes = true;
                                break;
                            }
                        }
                        if (changes) {
                            addIssueOnBlock(out, finderName_, severity_, target,
                                            scriptId, *b);
                        }
                    } else {
                        std::string bodyStart = directSubstackStart(*b);
                        if (!bodyStart.empty()) {
                            walkChain(target, scriptId, bodyStart, inRepeatForever,
                                      visited, out);
                        }
                    }
                }
            } else if (b->opcode == "control_if_else") {
                std::string thenStart = directSubstackStart(*b);
                if (!thenStart.empty()) {
                    walkChain(target, scriptId, thenStart, inRepeatForever, visited, out);
                }
                std::string elseStart = directSubstack2Start(*b);
                if (!elseStart.empty()) {
                    walkChain(target, scriptId, elseStart, inRepeatForever, visited, out);
                }
            } else {
                std::string sub1 = directSubstackStart(*b);
                if (!sub1.empty()) {
                    walkChain(target, scriptId, sub1, inRepeatForever, visited, out);
                }
                std::string sub2 = directSubstack2Start(*b);
                if (!sub2.empty()) {
                    walkChain(target, scriptId, sub2, inRepeatForever, visited, out);
                }
            }

            cur = b->next;
        }
    }
};

// ---------------------------------------------------------------------------
// 5. ConditionalInsideLoop
// ---------------------------------------------------------------------------

bool isLoopForConditionalCheck(const std::string& opcode) {
    return opcode == "control_forever" || opcode == "control_repeat" ||
           opcode == "control_repeat_until" || opcode == "control_while" ||
           opcode == "control_for_each";
}

bool isIfStmtOpcode(const std::string& opcode) {
    return opcode == "control_if" || opcode == "control_if_else";
}

class ConditionalInsideLoopFinder : public PerfumeFinderBase {
public:
    ConditionalInsideLoopFinder()
        : PerfumeFinderBase("conditional_inside_loop", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachBlockInProgram(program, ignoreLooseBlocks,
            [&](const Target& target, const Block& b, const std::string& scriptId) {
                if (!isLoopForConditionalCheck(b.opcode)) return;
                std::string bodyStart = directSubstackStart(b);
                for (const Block* stmt : directStatementChain(target, bodyStart)) {
                    if (isIfStmtOpcode(stmt->opcode)) {
                        addIssueOnBlock(out, finderName_, severity_, target,
                                        scriptId, *stmt);
                    }
                }
            });
    }
};

// ---------------------------------------------------------------------------
// 6. ControlledBroadcastOrStop
// ---------------------------------------------------------------------------

bool isControlledBroadcastOrStopTarget(const std::string& opcode) {
    return opcode == "control_stop" || opcode == "event_broadcast" ||
           opcode == "event_broadcastandwait";
}

class ControlledBroadcastOrStopFinder : public PerfumeFinderBase {
public:
    ControlledBroadcastOrStopFinder()
        : PerfumeFinderBase("controlled_broadcast_or_stop", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : orderedRoots(target)) {
                if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
                std::unordered_set<std::string> visited;
                bool inLoop = false;
                walkChain(target, root->id, root->id, inLoop, visited, out);
            }
        }
    }

private:
    void walkChain(const Target& target, const std::string& scriptId,
                   const std::string& startId, bool& inLoop,
                   std::unordered_set<std::string>& visited,
                   std::vector<Issue>& out) const {
        std::string cur = startId;
        while (!cur.empty() && visited.insert(cur).second) {
            const Block* b = target.getBlock(cur);
            if (!b) break;

            if (b->opcode == "control_forever") {
                std::string bodyStart = directSubstackStart(*b);
                auto body = directStatementChain(target, bodyStart);
                if (body.size() > 1) {
                    inLoop = true;
                    walkChain(target, scriptId, bodyStart, inLoop, visited, out);
                    inLoop = false;
                }
            } else if (b->opcode == "control_if" || b->opcode == "control_if_else") {
                if (inLoop) {
                    std::string thenStart = directSubstackStart(*b);
                    for (const Block* stmt : directStatementChain(target, thenStart)) {
                        if (isControlledBroadcastOrStopTarget(stmt->opcode)) {
                            addIssueOnBlock(out, finderName_, severity_, target,
                                            scriptId, *stmt);
                        }
                    }
                }
                // LitterBox overrides IfStmt visits without visitChildren().
            } else {
                std::string sub1 = directSubstackStart(*b);
                if (!sub1.empty()) {
                    walkChain(target, scriptId, sub1, inLoop, visited, out);
                }
                std::string sub2 = directSubstack2Start(*b);
                if (!sub2.empty()) {
                    walkChain(target, scriptId, sub2, inLoop, visited, out);
                }
            }

            cur = b->next;
        }
    }
};

// ---------------------------------------------------------------------------
// 7. Coordination
// ---------------------------------------------------------------------------

class CoordinationFinder : public PerfumeFinderBase {
public:
    CoordinationFinder() : PerfumeFinderBase("coordination", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachBlockInProgram(program, ignoreLooseBlocks,
            [&](const Target& target, const Block& b, const std::string& scriptId) {
                if (b.opcode != "control_wait_until") return;
                if (!isUnspecifiedBoolInput(target, b, "CONDITION")) {
                    addIssueOnBlock(out, finderName_, severity_, target, scriptId, b);
                }
            });
    }
};

// ---------------------------------------------------------------------------
// 8. CorrectBroadcast
// ---------------------------------------------------------------------------

std::optional<std::string> literalMessageName(const Target& target, const Block& block) {
    const Input* in = getInput(block, "BROADCAST_INPUT");
    if (!in) return std::nullopt;
    if (in->isLiteral) {
        if (in->literalType == 11 || in->literalType == 10) {
            return in->literalValue;
        }
        return std::nullopt;
    }
    if (!in->blockId.empty()) {
        const Block* b = target.getBlock(in->blockId);
        if (!b) return std::nullopt;
        if (b->opcode == "text") {
            if (hasField(*b, "TEXT")) return fieldIfPresent(*b, "TEXT");
        }
        if (b->opcode.find("broadcast") != std::string::npos) {
            if (hasField(*b, "BROADCAST_OPTION")) return fieldIfPresent(*b, "BROADCAST_OPTION");
            if (hasField(*b, "BROADCAST")) return fieldIfPresent(*b, "BROADCAST");
        }
    }
    return std::nullopt;
}

class CorrectBroadcastFinder : public PerfumeFinderBase {
public:
    CorrectBroadcastFinder()
        : PerfumeFinderBase("correct_broadcast", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        struct SendRecord {
            const Target* target = nullptr;
            const Block* block = nullptr;
            std::string scriptId;
            std::string message;
        };
        std::vector<SendRecord> sends;
        std::vector<std::string> receives;

        for (const Target& target : program.targets) {
            forEachBlockInTarget(target, ignoreLooseBlocks,
                [&](const Block& b, const std::string& scriptId) {
                    if (b.opcode == "event_broadcast" ||
                        b.opcode == "event_broadcastandwait") {
                        auto msg = literalMessageName(target, b);
                        if (msg) {
                            SendRecord rec;
                            rec.target = &target;
                            rec.block = &b;
                            rec.scriptId = scriptId;
                            rec.message = *msg;
                            sends.push_back(std::move(rec));
                        }
                    } else if (b.opcode == "event_whenbroadcastreceived") {
                        if (hasField(b, "BROADCAST_OPTION")) {
                            receives.push_back(fieldIfPresent(b, "BROADCAST_OPTION"));
                        }
                    }
                });
        }

        for (const auto& send : sends) {
            std::string lowerSend = toLowerAscii(send.message);
            bool matched = false;
            for (const auto& recv : receives) {
                if (toLowerAscii(recv) == lowerSend) {
                    matched = true;
                    break;
                }
            }
            if (matched) {
                addIssueOnBlock(out, finderName_, severity_, *send.target,
                                send.scriptId, *send.block);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 9. CustomBlockUsage
// ---------------------------------------------------------------------------

std::string normalizeProccode(std::string s) {
    for (size_t pos = 0; (pos = s.find("%n", pos)) != std::string::npos;) {
        s.replace(pos, 2, "%s");
        pos += 2;
    }
    return s;
}

class CustomBlockUsageFinder : public PerfumeFinderBase {
public:
    CustomBlockUsageFinder()
        : PerfumeFinderBase("custom_block_usage", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            std::unordered_set<std::string> defined;
            for (const auto& proc : target.procedures) {
                if (!proc.proccode.empty()) {
                    defined.insert(normalizeProccode(proc.proccode));
                }
            }
            // Also derive definitions directly from procedure definition blocks,
            // in case ProcedureInfo was not populated.
            for (const auto& sid : rootIdsForTarget(target)) {
                const Block* def = target.getBlock(sid);
                if (!def || def->opcode != "procedures_definition") continue;
                const Block* proto = getInputBlock(target, *def, "custom_block");
                if (proto && proto->hasMutation) {
                    defined.insert(normalizeProccode(proto->mutation.proccode));
                }
            }

            forEachBlockInTarget(target, ignoreLooseBlocks,
                [&](const Block& b, const std::string& scriptId) {
                    if (b.opcode != "procedures_call") return;
                    std::string callCode = b.mutation.proccode;
                    if (callCode.empty()) return;
                    if (defined.count(normalizeProccode(callCode)) > 0) {
                        addIssueOnBlock(out, finderName_, severity_, target, scriptId, b);
                    }
                });
        }
    }
};

// ---------------------------------------------------------------------------
// 10. DirectedMotion
// ---------------------------------------------------------------------------

class DirectedMotionFinder : public PerfumeFinderBase {
public:
    DirectedMotionFinder()
        : PerfumeFinderBase("directed_motion", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : orderedRoots(target)) {
                if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
                if (root->opcode != "event_whenkeypressed") continue;
                bool pointInDirection = false;
                for (const Block* stmt : directStatementChain(target, root->next)) {
                    if (stmt->opcode == "motion_pointindirection") {
                        pointInDirection = true;
                    } else if (stmt->opcode == "motion_movesteps") {
                        if (pointInDirection) {
                            addIssueOnBlock(out, finderName_, severity_, target,
                                            root->id, *stmt);
                            break;
                        }
                    }
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 11. GlidingMotion
// ---------------------------------------------------------------------------

class GlidingMotionFinder : public PerfumeFinderBase {
public:
    GlidingMotionFinder()
        : PerfumeFinderBase("gliding_motion", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : orderedRoots(target)) {
                if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
                if (root->opcode != "event_whenkeypressed") continue;
                std::unordered_set<std::string> visited;
                auto fn = [&](const Block& b) {
                    if (b.opcode == "motion_glideto" ||
                        b.opcode == "motion_glidesecstoxy") {
                        addIssueOnBlock(out, finderName_, severity_, target,
                                        root->id, b);
                    }
                };
                walkDeep(target, root->id, visited, fn);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 12. InitialisationOfLooks
// ---------------------------------------------------------------------------

bool isLookInitialisationOpcode(const std::string& opcode) {
    return opcode == "looks_switchcostumeto" || opcode == "looks_setsizeto" ||
           opcode == "looks_show" || opcode == "looks_hide" ||
           opcode == "looks_cleargraphiceffects" || opcode == "looks_seteffectto" ||
           opcode == "looks_switchbackdropto";
}

class InitialisationOfLooksFinder : public PerfumeFinderBase {
public:
    InitialisationOfLooksFinder()
        : PerfumeFinderBase("initialisation_of_looks", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        (void)ignoreLooseBlocks;
        for (const Target& target : program.targets) {
            // ActorDefinition child order in LitterBox: procedures before scripts.
            for (const Block* root : orderedRoots(target)) {
                if (root->opcode == "procedures_definition") {
                    const Block* firstLook = nullptr;
                    for (const Block* stmt : directStatementChain(target, root->next)) {
                        if (isLookInitialisationOpcode(stmt->opcode)) {
                            firstLook = stmt;
                            break;
                        }
                    }
                    if (firstLook) {
                        emitLookIssue(out, target, root->id, *firstLook);
                    }
                } else if (root->opcode == "event_whenflagclicked") {
                    for (const Block* stmt : directStatementChain(target, root->next)) {
                        if (isLookInitialisationOpcode(stmt->opcode)) {
                            emitLookIssue(out, target, root->id, *stmt);
                        }
                    }
                }
            }
        }
    }

private:
    void emitLookIssue(std::vector<Issue>& out, const Target& target,
                       const std::string& scriptId, const Block& block) const {
        std::string hint = "initialisation_of_looks_sprite";
        if (target.isStage || block.opcode == "looks_switchbackdropto") {
            hint = "initialisation_of_looks_stage";
        }
        addIssueOnBlock(out, finderName_, severity_, target, scriptId, block, hint);
    }
};

// ---------------------------------------------------------------------------
// 13. InitialisationOfPosition
// ---------------------------------------------------------------------------

struct PositionInitState {
    bool initializedX = false;
    bool initializedY = false;
};

class InitialisationOfPositionFinder : public PerfumeFinderBase {
public:
    InitialisationOfPositionFinder()
        : PerfumeFinderBase("initialisation_of_position", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        (void)ignoreLooseBlocks;
        for (const Target& target : program.targets) {
            PositionInitState state;
            for (const Block* root : orderedRoots(target)) {
                if (root->opcode == "procedures_definition") {
                    for (const Block* stmt : directStatementChain(target, root->next)) {
                        handlePositionStatement(target, root->id, *stmt, state, out);
                    }
                } else if (root->opcode == "event_whenflagclicked") {
                    for (const Block* stmt : directStatementChain(target, root->next)) {
                        handlePositionStatement(target, root->id, *stmt, state, out);
                    }
                }
            }
        }
    }

private:
    void handlePositionStatement(const Target& target, const std::string& scriptId,
                                 const Block& block, PositionInitState& state,
                                 std::vector<Issue>& out) const {
        if (block.opcode == "motion_setx") {
            const Input* xIn = getInput(block, "X");
            if (isNumericLiteralInput(target, xIn)) {
                state.initializedX = true;
                if (state.initializedY) {
                    addIssueOnBlock(out, finderName_, severity_, target, scriptId, block);
                    state.initializedX = false;
                    state.initializedY = false;
                }
            }
        } else if (block.opcode == "motion_sety") {
            const Input* yIn = getInput(block, "Y");
            if (isNumericLiteralInput(target, yIn)) {
                state.initializedY = true;
                if (state.initializedX) {
                    addIssueOnBlock(out, finderName_, severity_, target, scriptId, block);
                    state.initializedX = false;
                    state.initializedY = false;
                }
            }
        } else if (block.opcode == "motion_gotoxy") {
            const Input* xIn = getInput(block, "X");
            const Input* yIn = getInput(block, "Y");
            if (isNumericLiteralInput(target, xIn) && isNumericLiteralInput(target, yIn)) {
                addIssueOnBlock(out, finderName_, severity_, target, scriptId, block);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 14. ListUsage
// ---------------------------------------------------------------------------

bool isListUsageOpcode(const std::string& opcode) {
    return opcode == "data_addtolist" || opcode == "data_deletealloflist" ||
           opcode == "data_deleteoflist" || opcode == "data_insertatlist" ||
           opcode == "data_replaceitemoflist" || opcode == "data_hidelist" ||
           opcode == "data_showlist";
}

class ListUsageFinder : public PerfumeFinderBase {
public:
    ListUsageFinder() : PerfumeFinderBase("list_usage", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        forEachBlockInProgram(program, ignoreLooseBlocks,
            [&](const Target& target, const Block& b, const std::string& scriptId) {
                if (isListUsageOpcode(b.opcode)) {
                    addIssueOnBlock(out, finderName_, severity_, target, scriptId, b);
                }
            });
    }
};

// ---------------------------------------------------------------------------
// 15. LoopSensing
// ---------------------------------------------------------------------------

bool isLoopSensingConditionOpcode(const std::string& opcode) {
    return opcode == "sensing_keypressed" ||
           opcode == "sensing_touchingobject" ||
           opcode == "sensing_mousedown" ||
           opcode == "sensing_coloristouchingcolor" ||
           opcode == "sensing_touchingcolor";
}

struct LoopSensingState {
    bool insideLoop = false;
    bool inCondition = false;
    std::vector<std::string> loops;
};

class LoopSensingFinder : public PerfumeFinderBase {
public:
    LoopSensingFinder() : PerfumeFinderBase("loop_sensing", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const Block* root : orderedRoots(target)) {
                if (shouldSkipRoot(*root, ignoreLooseBlocks)) continue;
                if (root->opcode != "event_whenflagclicked" &&
                    root->opcode != "control_start_as_clone") {
                    continue;
                }
                LoopSensingState state;
                std::unordered_set<std::string> visited;
                scanNode(target, root->id, root->id, state, visited, out);
            }
        }
    }

private:
    void scanNode(const Target& target, const std::string& scriptId,
                  const std::string& id, LoopSensingState& state,
                  std::unordered_set<std::string>& visited,
                  std::vector<Issue>& out) const {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;

        if (isLoopSensingConditionOpcode(b->opcode)) {
            if (state.insideLoop && state.inCondition) {
                // LitterBox MultiBlockIssue uses the loop node as code location.
                std::string loopId = state.loops.empty() ? b->id : state.loops.back();
                addIssueTo(out, finderName_, severity_, target.name, scriptId,
                           loopId, finderName_);
            }
            return; // LitterBox's sensing visits do not call visitChildren.
        }

        if (b->opcode == "control_forever" || b->opcode == "control_repeat_until" ||
            b->opcode == "control_while") {
            state.insideLoop = true;
            state.loops.push_back(b->id);
            // visitChildren: condition/other inputs first, then body substack(s).
            for (const auto& [name, input] : b->inputs) {
                if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                if (!input.blockId.empty()) {
                    scanNode(target, scriptId, input.blockId, state, visited, out);
                }
            }
            std::string sub1 = directSubstackStart(*b);
            if (!sub1.empty()) {
                scanNode(target, scriptId, sub1, state, visited, out);
            }
            state.loops.pop_back();
            state.insideLoop = false;
        } else if (b->opcode == "control_if" || b->opcode == "control_if_else") {
            if (state.insideLoop) {
                const Input* cond = getInput(*b, "CONDITION");
                if (cond && !cond->blockId.empty()) {
                    state.inCondition = true;
                    scanNode(target, scriptId, cond->blockId, state, visited, out);
                    state.inCondition = false;
                }
            }
            std::string thenStart = directSubstackStart(*b);
            if (!thenStart.empty()) {
                scanNode(target, scriptId, thenStart, state, visited, out);
            }
            if (b->opcode == "control_if_else") {
                std::string elseStart = directSubstack2Start(*b);
                if (!elseStart.empty()) {
                    scanNode(target, scriptId, elseStart, state, visited, out);
                }
            }
        } else {
            for (const auto& [name, input] : b->inputs) {
                (void)name;
                if (!input.blockId.empty()) {
                    scanNode(target, scriptId, input.blockId, state, visited, out);
                }
            }
        }

        if (!b->next.empty()) {
            scanNode(target, scriptId, b->next, state, visited, out);
        }
    }
};

} // namespace

void registerPerfumesPart1(FinderList& out) {
    out.push_back(std::make_unique<AskAndAnswerPerfumeFinder>());
    out.push_back(std::make_unique<BackdropSwitchFinder>());
    out.push_back(std::make_unique<BoolExpressionFinder>());
    out.push_back(std::make_unique<CollisionFinder>());
    out.push_back(std::make_unique<ConditionalInsideLoopFinder>());
    out.push_back(std::make_unique<ControlledBroadcastOrStopFinder>());
    out.push_back(std::make_unique<CoordinationFinder>());
    out.push_back(std::make_unique<CorrectBroadcastFinder>());
    out.push_back(std::make_unique<CustomBlockUsageFinder>());
    out.push_back(std::make_unique<DirectedMotionFinder>());
    out.push_back(std::make_unique<GlidingMotionFinder>());
    out.push_back(std::make_unique<InitialisationOfLooksFinder>());
    out.push_back(std::make_unique<InitialisationOfPositionFinder>());
    out.push_back(std::make_unique<ListUsageFinder>());
    out.push_back(std::make_unique<LoopSensingFinder>());
}

} // namespace xyo::lint
