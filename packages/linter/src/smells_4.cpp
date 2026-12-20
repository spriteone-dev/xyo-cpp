#include "xyo_lint/issue.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xyo::lint {

namespace {

bool isLitterboxEventOpcode(const std::string& opcode) {
    static const std::unordered_set<std::string> events = {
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
    return events.count(opcode) != 0;
}

bool isProcedureRoot(const Block& block) {
    return block.opcode == "procedures_definition";
}

bool isLooseScriptRoot(const Block& block) {
    return !isProcedureRoot(block) && !isLitterboxEventOpcode(block.opcode);
}

std::optional<double> parseNumberLiteral(const std::string& raw) {
    if (raw.empty()) return std::nullopt;
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin]))) begin++;
    while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1]))) end--;
    if (begin == end) return std::nullopt;
    std::string s = raw.substr(begin, end - begin);
    char* endPtr = nullptr;
    double value = std::strtod(s.c_str(), &endPtr);
    if (endPtr != s.c_str() + s.size()) return std::nullopt;
    return value;
}

std::optional<double> numberLiteralFromInput(const Target& target, const Input& input) {
    if (input.isLiteral) {
        if (input.hasObscuredShadow || input.shadowType == 3) return std::nullopt;
        int type = input.literalType;
        if (!((type >= 4 && type <= 8) || type == 10)) return std::nullopt;
        return parseNumberLiteral(input.literalValue);
    }
    if (!input.blockId.empty() && !input.hasObscuredShadow && input.shadowType != 3) {
        const Block* block = target.getBlock(input.blockId);
        if (block && block->opcode == "math_number") {
            return parseNumberLiteral(getFieldValue(*block, "NUM"));
        }
    }
    return std::nullopt;
}

std::optional<double> numberLiteralFromInputName(const Target& target, const Block& block,
                                                 const std::string& inputName) {
    const Input* input = getInput(block, inputName);
    if (!input) return std::nullopt;
    return numberLiteralFromInput(target, *input);
}

bool isUnnecessaryTimedInput(const Target& target, const Input* input) {
    if (!input) return false;
    if (input->isLiteral && !input->hasObscuredShadow && input->shadowType != 3) {
        int type = input->literalType;
        if (type == 9 || type == 11 || type == 12 || type == 13) return false;
        if ((type >= 4 && type <= 8) || type == 10) {
            auto number = parseNumberLiteral(input->literalValue);
            if (number) return *number <= 0.0;
            // LitterBox parses an empty literal string as AsNumber(StringLiteral("")).
            return input->literalValue.empty();
        }
        return false;
    }
    if (!input->blockId.empty() && !input->hasObscuredShadow && input->shadowType != 3) {
        const Block* block = target.getBlock(input->blockId);
        if (!block) return false;
        if (block->opcode == "math_number") {
            auto number = parseNumberLiteral(getFieldValue(*block, "NUM"));
            return number && *number <= 0.0;
        }
        if (block->opcode == "text") {
            return getFieldValue(*block, "TEXT").empty();
        }
    }
    return false;
}

bool isUnnecessaryTimedBlock(const Target& target, const Block& block, const std::string& inputName) {
    return isUnnecessaryTimedInput(target, getInput(block, inputName));
}

template <typename Fn>
void forEachVisitedBlock(const Target& target, bool ignoreLooseBlocks, Fn&& fn) {
    for (const std::string& scriptId : target.scripts) {
        const Block* root = target.getBlock(scriptId);
        if (!root) continue;
        bool proc = isProcedureRoot(*root);
        if (!proc && ignoreLooseBlocks && isLooseScriptRoot(*root)) continue;
        std::string start = proc ? root->next : scriptId;
        if (start.empty()) continue;
        walkScript(target, start, [&](const Block& block) {
            fn(block, scriptId);
        });
    }
}

std::string asciiLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool isDefaultVariableName(const std::string& name) {
    static const std::unordered_set<std::string> defaults = {
        "나의 변수",
        "abubuwa masu canzawa na",
        "a miña variábel",
        "a minha variável",
        "an caochladair agam",
        "az én változóm",
        "biến của tôi",
        "değişkenim",
        "fy newidyn",
        "guheroka min",
        "hukniraqni",
        "i-variable yam",
        "i-variable yami",
        "kibadilika changu",
        "la meva variable",
        "la mia variabile",
        "la mio variable",
        "lo mío variable",
        "mano kintamasis",
        "mans mainīgais",
        "m'athróg",
        "ma variabla",
        "ma variable",
        "meine variable",
        "mening o'zgaruvchim",
        "mia variablo",
        "mijn variabele",
        "minha variável",
        "minu muutuja",
        "min variabel",
        "mi variable",
        "moja spremenljivka",
        "moja varijabla",
        "moja zmienna",
        "moje proměnná",
        "muuttujani",
        "myn fariabele",
        "my variable",
        "my veranderlike",
        "nire aldagaia",
        "phapanyo ya ka",
        "pharologanyo ya me",
        "premenná",
        "taku taurangi",
        "toʾoku variable",
        "variabel saya",
        "variabila mea",
        "variable ko",
        "varyab mwen la",
        "η μεταβλητή μου",
        "исхатәу аҽеиҭак",
        "мая зменная",
        "менің айнымалым",
        "миний хувьсагч",
        "моја променљива",
        "моя змінна",
        "моя переменная",
        "моята променлива",
        "ჩემი ცვლადი",
        "իմ փոփոխականը",
        "המשתנה שלי",
        "گۆڕاوەکەم",
        "متغيري",
        "متغیر من",
        "আমার ভ্যারিয়েবল",
        "ମୋ ଭେରିଏବଲ୍",
        "ตัวแปรของฉัน",
        "អថេរខ្ញុំ",
        "へんすう",
        "変数",
        "我的变量",
    };
    return defaults.count(asciiLower(name)) != 0;
}

std::pair<std::string, std::string> resolveVariableReference(
    const Program& program, const Target& current, const std::string& id, const std::string& name) {
    if (!id.empty()) {
        auto it = current.variables.find(id);
        if (it != current.variables.end()) return {current.name, it->second.name};
        if (const Target* stage = program.stage()) {
            if (stage != &current) {
                auto sit = stage->variables.find(id);
                if (sit != stage->variables.end()) return {stage->name, sit->second.name};
            }
        }
        for (const Target& target : program.targets) {
            auto tit = target.variables.find(id);
            if (tit != target.variables.end()) return {target.name, tit->second.name};
        }
    }
    if (!name.empty()) {
        for (const auto& [vid, var] : current.variables) {
            (void)vid;
            if (var.name == name) return {current.name, var.name};
        }
        if (const Target* stage = program.stage()) {
            for (const auto& [vid, var] : stage->variables) {
                (void)vid;
                if (var.name == name) return {stage->name, var.name};
            }
        }
    }
    return {"Stage", name};
}

std::pair<std::string, std::string> resolveListReference(
    const Program& program, const Target& current, const std::string& id, const std::string& name) {
    if (!id.empty()) {
        auto it = current.lists.find(id);
        if (it != current.lists.end()) return {current.name, it->second.name};
        if (const Target* stage = program.stage()) {
            if (stage != &current) {
                auto sit = stage->lists.find(id);
                if (sit != stage->lists.end()) return {stage->name, sit->second.name};
            }
        }
        for (const Target& target : program.targets) {
            auto tit = target.lists.find(id);
            if (tit != target.lists.end()) return {target.name, tit->second.name};
        }
    }
    if (!name.empty()) {
        for (const auto& [lid, list] : current.lists) {
            (void)lid;
            if (list.name == name) return {current.name, list.name};
        }
        if (const Target* stage = program.stage()) {
            for (const auto& [lid, list] : stage->lists) {
                (void)lid;
                if (list.name == name) return {stage->name, list.name};
            }
        }
    }
    return {"Stage", name};
}

std::string normalizeProcCode(std::string code) {
    size_t pos = 0;
    while ((pos = code.find("%n", pos)) != std::string::npos) {
        code.replace(pos, 2, "%s");
        pos += 2;
    }
    return code;
}

std::string canonicalBlockSignature(const Program& program, const Target& target, const Block& block,
                                    int depth) {
    std::string sig = block.opcode;
    sig += "{";
    for (const auto& [name, field] : block.fields) {
        sig += name;
        sig += "=";
        sig += field.value;
        sig += ";";
    }
    if (depth < 32) {
        for (const auto& [name, input] : block.inputs) {
            sig += name;
            sig += ":";
            if (!input.blockId.empty()) {
                const Block* child = target.getBlock(input.blockId);
                if (child) sig += canonicalBlockSignature(program, target, *child, depth + 1);
                else sig += "<missing>";
            } else if (input.isLiteral) {
                sig += std::to_string(input.literalType);
                sig += ":";
                if (input.literalType == 12) {
                    auto ref = resolveVariableReference(program, target, input.literalId,
                                                        input.literalValue);
                    sig += ref.first;
                    sig += ".";
                    sig += ref.second;
                } else if (input.literalType == 13) {
                    auto ref = resolveListReference(program, target, input.literalId, input.literalValue);
                    sig += ref.first;
                    sig += ".";
                    sig += ref.second;
                } else {
                    sig += input.literalValue;
                }
            }
            sig += ";";
        }
    }
    sig += "}";
    return sig;
}

std::string eventSignature(const Program& program, const Target& target, const Block& root) {
    if (!isLitterboxEventOpcode(root.opcode)) return "Never";
    return canonicalBlockSignature(program, target, root, 0);
}

Issue makeIssue(const std::string& finderName, IssueType type, IssueSeverity severity,
                const std::string& actor, const std::string& scriptId, const std::string& blockId,
                const std::string& hint) {
    Issue issue;
    issue.finderName = finderName;
    issue.type = type;
    issue.severity = severity;
    issue.actorName = actor;
    issue.scriptId = scriptId;
    issue.blockId = blockId;
    issue.hint = hint;
    return issue;
}

class UnnecessaryMoveFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_move"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string& scriptId) {
                const char* inputName = nullptr;
                if (block.opcode == "motion_movesteps") inputName = "STEPS";
                else if (block.opcode == "motion_changexby") inputName = "DX";
                else if (block.opcode == "motion_changeyby") inputName = "DY";
                if (!inputName) return;
                auto value = numberLiteralFromInputName(target, block, inputName);
                if (value && *value == 0.0) {
                    out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                            scriptId, block.id, name()));
                }
            });
        }
    }
};

class UnnecessaryRotationFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_rotation"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string& scriptId) {
                if (block.opcode != "motion_turnright" && block.opcode != "motion_turnleft") return;
                auto value = numberLiteralFromInputName(target, block, "DEGREES");
                if (value && std::fmod(*value, 360.0) == 0.0) {
                    out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                            scriptId, block.id, name()));
                }
            });
        }
    }
};

class UnnecessarySizeChangeFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_size_change"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        constexpr double kMaxSize = 540.0;
        for (const Target& target : program.targets) {
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string& scriptId) {
                if (block.opcode == "looks_setsizeto") {
                    auto value = numberLiteralFromInputName(target, block, "SIZE");
                    if (value && (*value <= 0.0 || *value >= kMaxSize)) {
                        out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                                scriptId, block.id, name()));
                    }
                } else if (block.opcode == "looks_changesizeby") {
                    auto value = numberLiteralFromInputName(target, block, "CHANGE");
                    if (value && (*value == 0.0 || *value >= kMaxSize || *value <= -kMaxSize)) {
                        out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                                scriptId, block.id, name()));
                    }
                }
            });
        }
    }
};

class UnnecessaryStopScriptFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_stop_script"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const std::string& scriptId : target.scripts) {
                const Block* root = target.getBlock(scriptId);
                if (!root || isProcedureRoot(*root)) continue;
                if (ignoreLooseBlocks && isLooseScriptRoot(*root)) continue;
                std::string start = isLitterboxEventOpcode(root->opcode) ? root->next : scriptId;
                if (start.empty()) continue;
                std::unordered_set<std::string> seen;
                const Block* last = nullptr;
                std::string cur = start;
                while (!cur.empty() && seen.insert(cur).second) {
                    const Block* block = target.getBlock(cur);
                    if (!block) break;
                    last = block;
                    cur = block->next;
                }
                if (!last) continue;
                if (last->opcode == "control_stop" &&
                    getFieldValue(*last, "STOP_OPTION") == "this script") {
                    out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::High, target.name,
                                            scriptId, last->id, name()));
                }
            }
        }
    }
};

class UnnecessaryTimeFinder final : public IssueFinder {
public:
    std::string name() const override { return "unnecessary_time"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string& scriptId) {
                std::string hint;
                bool matched = false;
                if (block.opcode == "control_wait") {
                    matched = isUnnecessaryTimedBlock(target, block, "DURATION");
                    hint = "unnecessary_wait";
                } else if (block.opcode == "looks_thinkforsecs") {
                    matched = isUnnecessaryTimedBlock(target, block, "SECS");
                    hint = "unnecessary_think";
                } else if (block.opcode == "looks_sayforsecs") {
                    matched = isUnnecessaryTimedBlock(target, block, "SECS");
                    hint = "unnecessary_say";
                } else if (block.opcode == "motion_glideto") {
                    matched = isUnnecessaryTimedBlock(target, block, "SECS");
                    hint = "unnecessary_glide";
                } else if (block.opcode == "motion_glidesecstoxy") {
                    matched = isUnnecessaryTimedBlock(target, block, "SECS");
                    hint = "unnecessary_glide_xy";
                }
                if (matched) {
                    out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::High, target.name,
                                            scriptId, block.id, hint));
                }
            });
        }
    }
};

class UnusedAnswerFinder final : public IssueFinder {
public:
    std::string name() const override { return "unused_answer"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            std::vector<std::pair<std::string, std::string>> asks;
            bool answerUsed = false;
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string& scriptId) {
                if (block.opcode == "sensing_askandwait") {
                    asks.emplace_back(block.id, scriptId);
                } else if (block.opcode == "sensing_answer") {
                    answerUsed = true;
                }
            });
            if (answerUsed) continue;
            for (const auto& [blockId, scriptId] : asks) {
                out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                        scriptId, blockId, name()));
            }
        }
    }
};

class UnusedCustomBlockFinder final : public IssueFinder {
public:
    std::string name() const override { return "unused_custom_block"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            std::unordered_set<std::string> called;
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string&) {
                if (block.opcode == "procedures_call") {
                    called.insert(normalizeProcCode(block.mutation.proccode));
                }
            });
            for (const ProcedureInfo& proc : target.procedures) {
                if (called.count(normalizeProcCode(proc.proccode)) == 0) {
                    out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                            proc.defBlockId, proc.defBlockId, name()));
                }
            }
        }
    }
};

class UnusedParameterFinder final : public IssueFinder {
public:
    std::string name() const override { return "unused_parameter"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::Low; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        (void)ignoreLooseBlocks;
        for (const Target& target : program.targets) {
            for (const ProcedureInfo& proc : target.procedures) {
                std::unordered_set<std::string> usedNames;
                if (!proc.bodyFirstBlockId.empty()) {
                    walkScript(target, proc.bodyFirstBlockId, [&](const Block& block) {
                        if (block.opcode == "argument_reporter_string_number" ||
                            block.opcode == "argument_reporter_boolean") {
                            usedNames.insert(getFieldValue(block, "VALUE"));
                        }
                    });
                }
                const Block* proto = target.getBlock(proc.protoBlockId);
                size_t count = std::max(proc.argIds.size(), proc.argNames.size());
                for (size_t i = 0; i < count; ++i) {
                    std::string argName = i < proc.argNames.size() ? proc.argNames[i] : std::string();
                    if (usedNames.count(argName) != 0) continue;
                    std::string blockId;
                    if (proto && i < proc.argIds.size()) {
                        const Input* input = getInput(*proto, proc.argIds[i]);
                        if (input && !input->blockId.empty()) blockId = input->blockId;
                    }
                    out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::Low, target.name,
                                            proc.defBlockId, blockId, name()));
                }
            }
        }
    }
};

class UnusedVariableFinder final : public IssueFinder {
public:
    std::string name() const override { return "unused_variables"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        std::set<std::pair<std::string, std::string>> calls;
        for (const Target& target : program.targets) {
            forEachVisitedBlock(target, ignoreLooseBlocks, [&](const Block& block, const std::string&) {
                auto varField = block.fields.find("VARIABLE");
                if (varField != block.fields.end()) {
                    calls.insert(resolveVariableReference(program, target, varField->second.id,
                                                          varField->second.value));
                }
                auto listField = block.fields.find("LIST");
                if (listField != block.fields.end()) {
                    calls.insert(resolveListReference(program, target, listField->second.id,
                                                      listField->second.value));
                }
                for (const auto& [inputName, input] : block.inputs) {
                    (void)inputName;
                    if (!input.isLiteral) continue;
                    if (input.literalType == 12) {
                        calls.insert(resolveVariableReference(program, target, input.literalId,
                                                              input.literalValue));
                    } else if (input.literalType == 13) {
                        calls.insert(resolveListReference(program, target, input.literalId,
                                                          input.literalValue));
                    }
                }
            });
        }

        for (const Target& target : program.targets) {
            for (const auto& [id, variable] : target.variables) {
                (void)id;
                if (calls.count({target.name, variable.name}) != 0) continue;
                if (isDefaultVariableName(variable.name)) continue;
                out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::High, target.name,
                                        std::string(), std::string(), "unused_variables"));
            }
            for (const auto& [id, list] : target.lists) {
                (void)id;
                if (calls.count({target.name, list.name}) != 0) continue;
                out.push_back(makeIssue(name(), IssueType::Smell, IssueSeverity::High, target.name,
                                        std::string(), std::string(), "unused_variables_list"));
            }
        }
    }
};

struct WaitStmtList {
    std::vector<const Block*> stmts;
    const Block* parentBlock = nullptr;
    int branch = 0;
    bool topLevel = false;
};

struct WaitControlBranches {
    std::vector<const WaitStmtList*> children;
    const WaitStmtList* thenList = nullptr;
    const WaitStmtList* elseList = nullptr;
};

class ScriptWaitTree {
public:
    explicit ScriptWaitTree(const Target& target) : target_(&target) {}

    const WaitStmtList* build(const std::string& startId, const Block* parentBlock, int branch,
                              bool topLevel, int depth) {
        WaitStmtList* node = &lists_.emplace_back();
        node->parentBlock = parentBlock;
        node->branch = branch;
        node->topLevel = topLevel;
        if (depth > 512) return node;

        std::unordered_set<std::string> seen;
        std::string cur = startId;
        while (!cur.empty() && seen.insert(cur).second) {
            const Block* block = target_->getBlock(cur);
            if (!block) break;
            node->stmts.push_back(block);
            parentOfBlock_[block->id] = node;

            if (block->opcode == "control_if_else") {
                WaitControlBranches branches;
                branches.thenList = build(substackStart(*block, "SUBSTACK"), block, 1, false, depth + 1);
                branches.elseList = build(substackStart(*block, "SUBSTACK2"), block, 2, false, depth + 1);
                branches.children.push_back(branches.thenList);
                branches.children.push_back(branches.elseList);
                branches_[block->id] = branches;
            } else {
                std::vector<const WaitStmtList*> children;
                const Input* sub1 = getInput(*block, "SUBSTACK");
                if (sub1 && !sub1->blockId.empty()) {
                    children.push_back(build(sub1->blockId, block, 0, false, depth + 1));
                }
                const Input* sub2 = getInput(*block, "SUBSTACK2");
                if (sub2 && !sub2->blockId.empty()) {
                    children.push_back(build(sub2->blockId, block, 2, false, depth + 1));
                }
                if (!children.empty()) {
                    WaitControlBranches branches;
                    branches.children = children;
                    branches_[block->id] = branches;
                }
            }

            if (block->next.empty()) break;
            cur = block->next;
        }
        return node;
    }

    const WaitControlBranches* branchesFor(const std::string& blockId) const {
        auto it = branches_.find(blockId);
        return it == branches_.end() ? nullptr : &it->second;
    }

    bool hasOtherBlocks(const Block* node, const WaitStmtList* stmtList) const {
        if (!node) return false; // Script / ProcedureDefinition boundary (ScriptEntity)
        if (node->opcode == "control_if_else") {
            const WaitControlBranches* branches = branchesFor(node->id);
            if (branches) {
                bool otherBranchHasBlocks = false;
                if (stmtList != branches->thenList) {
                    otherBranchHasBlocks = checkStmtListOfIfElse(branches->thenList);
                } else if (stmtList != branches->elseList) {
                    otherBranchHasBlocks = checkStmtListOfIfElse(branches->elseList);
                }
                if (otherBranchHasBlocks) return true;
            }
        }
        auto pit = parentOfBlock_.find(node->id);
        if (pit == parentOfBlock_.end()) return false;
        const WaitStmtList* parentStmtList = pit->second;
        bool hasOtherStmts = parentStmtList->stmts.size() > 1;
        if (hasOtherStmts) {
            return !canOtherStmtsBeIgnored(node, parentStmtList);
        }
        return hasOtherBlocks(parentStmtList->parentBlock, parentStmtList);
    }

private:
    static std::string substackStart(const Block& block, const char* name) {
        const Input* input = getInput(block, name);
        return (input && !input->blockId.empty()) ? input->blockId : std::string();
    }

    bool canOtherStmtsBeIgnored(const Block* node, const WaitStmtList* parentStmtList) const {
        if (parentStmtList->topLevel) {
            if (parentStmtList->stmts.empty()) return false;
            return parentStmtList->stmts.back() == node;
        }
        return false;
    }

    static bool checkStmtListOfIfElse(const WaitStmtList* stmtList) {
        if (!stmtList) return false;
        if (stmtList->stmts.size() > 1) return true;
        if (stmtList->stmts.empty()) return false;
        const Block* stmt = stmtList->stmts.front();
        return stmt->opcode != "control_wait" && stmt->opcode != "control_wait_until";
    }

    const Target* target_;
    std::deque<WaitStmtList> lists_;
    std::unordered_map<std::string, const WaitStmtList*> parentOfBlock_;
    std::unordered_map<std::string, WaitControlBranches> branches_;
};

class UselessWaitFinder final : public IssueFinder {
public:
    std::string name() const override { return "useless_wait"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        for (const Target& target : program.targets) {
            for (const std::string& scriptId : target.scripts) {
                const Block* root = target.getBlock(scriptId);
                if (!root) continue;
                bool proc = isProcedureRoot(*root);
                if (!proc && ignoreLooseBlocks && isLooseScriptRoot(*root)) continue;
                std::string start;
                if (proc) start = root->next;
                else if (isLitterboxEventOpcode(root->opcode)) start = root->next;
                else start = scriptId;

                ScriptWaitTree tree(target);
                const WaitStmtList* top = tree.build(start, nullptr, 0, true, 0);
                visitList(tree, top, 0, 0, target, scriptId, out);
            }
        }
    }

private:
    static void visitList(const ScriptWaitTree& tree, const WaitStmtList* list, int loopCount,
                          int ifCount, const Target& target, const std::string& scriptId,
                          std::vector<Issue>& out) {
        if (!list) return;
        for (const Block* block : list->stmts) {
            if (block->opcode == "control_wait" && list->stmts.size() == 1) {
                bool useless = true;
                if (loopCount > 0 || ifCount > 0) {
                    useless = !tree.hasOtherBlocks(list->parentBlock, list);
                }
                if (useless) {
                    out.push_back(makeIssue("useless_wait", IssueType::Smell, IssueSeverity::High,
                                            target.name, scriptId, block->id, "useless_wait"));
                }
            }

            int nextLoop = loopCount;
            if (block->opcode == "control_forever" || block->opcode == "control_repeat" ||
                block->opcode == "control_repeat_until") {
                nextLoop++;
            }
            int nextIf = ifCount;
            if (block->opcode == "control_if" || block->opcode == "control_if_else") {
                nextIf++;
            }
            const WaitControlBranches* branches = tree.branchesFor(block->id);
            if (branches) {
                for (const WaitStmtList* child : branches->children) {
                    visitList(tree, child, nextLoop, nextIf, target, scriptId, out);
                }
            }
        }
    }
};

class VariableInitializationRaceFinder final : public IssueFinder {
public:
    std::string name() const override { return "variable_initialization_race"; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return IssueSeverity::High; }

    void check(const Program& program, std::vector<Issue>& out, bool ignoreLooseBlocks) const override {
        struct Instance {
            const Target* actor = nullptr;
            std::string scriptId;
            const Block* statement = nullptr;
            int scriptOrdinal = 0;
        };
        struct EventBucket {
            std::string eventKey;
            std::map<std::pair<std::string, std::string>, std::vector<Instance>> variables;
        };
        std::vector<EventBucket> buckets;
        int nextScriptOrdinal = 0;

        for (const Target& target : program.targets) {
            for (const std::string& scriptId : target.scripts) {
                const Block* root = target.getBlock(scriptId);
                if (!root || isProcedureRoot(*root)) continue;
                if (ignoreLooseBlocks && isLooseScriptRoot(*root)) continue;
                int ordinal = nextScriptOrdinal++;
                std::string eventKey = eventSignature(program, target, *root);
                std::string start = isLitterboxEventOpcode(root->opcode) ? root->next : scriptId;
                if (start.empty()) continue;

                std::vector<std::pair<std::string, std::string>> modifications;
                std::vector<const Block*> modificationBlocks;
                std::unordered_set<std::string> seen;
                std::string cur = start;
                while (!cur.empty() && seen.insert(cur).second) {
                    const Block* block = target.getBlock(cur);
                    if (!block) break;
                    if (block->opcode != "data_setvariableto" &&
                        block->opcode != "data_changevariableby") {
                        break;
                    }
                    auto field = block->fields.find("VARIABLE");
                    if (field != block->fields.end()) {
                        modifications.push_back(resolveVariableReference(
                            program, target, field->second.id, field->second.value));
                        modificationBlocks.push_back(block);
                    }
                    if (block->next.empty()) break;
                    cur = block->next;
                }
                if (modifications.empty()) continue;

                EventBucket* bucket = nullptr;
                for (EventBucket& existing : buckets) {
                    if (existing.eventKey == eventKey) {
                        bucket = &existing;
                        break;
                    }
                }
                if (!bucket) {
                    buckets.push_back(EventBucket{eventKey, {}});
                    bucket = &buckets.back();
                }
                for (size_t i = 0; i < modifications.size(); ++i) {
                    Instance inst;
                    inst.actor = &target;
                    inst.scriptId = scriptId;
                    inst.statement = modificationBlocks[i];
                    inst.scriptOrdinal = ordinal;
                    bucket->variables[modifications[i]].push_back(inst);
                }
            }
        }

        for (const EventBucket& bucket : buckets) {
            for (const auto& [identifier, instances] : bucket.variables) {
                (void)identifier;
                std::set<int> scriptOrdinals;
                for (const Instance& inst : instances) {
                    scriptOrdinals.insert(inst.scriptOrdinal);
                }
                if (scriptOrdinals.size() <= 1 || instances.empty()) continue;
                const Instance& first = instances.front();
                out.push_back(makeIssue("variable_initialization_race", IssueType::Smell,
                                        IssueSeverity::High, first.actor ? first.actor->name : std::string(),
                                        first.scriptId, first.statement ? first.statement->id : std::string(),
                                        "variable_initialization_race"));
            }
        }
    }
};

} // namespace

void registerSmellsPart4(FinderList& out) {
    out.push_back(std::make_unique<UnnecessaryMoveFinder>());
    out.push_back(std::make_unique<UnnecessaryRotationFinder>());
    out.push_back(std::make_unique<UnnecessarySizeChangeFinder>());
    out.push_back(std::make_unique<UnnecessaryStopScriptFinder>());
    out.push_back(std::make_unique<UnnecessaryTimeFinder>());
    out.push_back(std::make_unique<UnusedAnswerFinder>());
    out.push_back(std::make_unique<UnusedCustomBlockFinder>());
    out.push_back(std::make_unique<UnusedParameterFinder>());
    out.push_back(std::make_unique<UnusedVariableFinder>());
    out.push_back(std::make_unique<UselessWaitFinder>());
    out.push_back(std::make_unique<VariableInitializationRaceFinder>());
}

} // namespace xyo::lint
