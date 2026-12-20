#include "xyo_lint/issue.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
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

bool startsWith(const std::string& s, const char* prefix) {
    const size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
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

bool isEventScriptRoot(const std::string& opcode) {
    return startsWith(opcode, "event_") ||
           opcode == "control_start_as_clone" ||
           opcode == "videoSensing_whenMotionGreaterThan";
}

bool isSpecificEmptyScriptEvent(const std::string& opcode) {
    return opcode == "event_whenflagclicked" ||
           opcode == "event_whenkeypressed" ||
           opcode == "event_whenbackdropswitchesto" ||
           opcode == "event_whengreaterthan" ||
           opcode == "event_whenbroadcastreceived" ||
           opcode == "event_whenthisspriteclicked" ||
           opcode == "event_whenstageclicked" ||
           opcode == "control_start_as_clone";
}

bool isRecognizedExpressionOpcode(const std::string& opcode) {
    if (isReporterBlock(opcode) || isBooleanBlock(opcode)) return true;
    return opcode == "videoSensing_videoOn" ||
           opcode == "music_getTempo" ||
           opcode == "translate_getTranslate" ||
           opcode == "translate_getViewerLanguage" ||
           opcode == "data_variable" ||
           opcode == "data_listcontents" ||
           opcode == "argument_reporter_string_number" ||
           opcode == "argument_reporter_boolean";
}

const Block* rootBlock(const Target& target, const std::string& id) {
    return target.getBlock(id);
}

bool isStmtListEmpty(const Target& target, const std::string& firstId) {
    if (firstId.empty()) return true;
    const Block* b = target.getBlock(firstId);
    if (!b) return true;
    if (isIgnoredInStmtList(b->opcode)) return true;
    if (b->shadow &&
        (b->opcode == "argument_reporter_string_number" ||
         b->opcode == "argument_reporter_boolean")) {
        return true;
    }
    return false;
}

int countStatements(const Target& target, const std::string& startId) {
    int count = 0;
    std::unordered_set<std::string> visited;
    std::function<void(const std::string&)> rec = [&](const std::string& id) {
        if (id.empty() || !visited.insert(id).second) return;
        const Block* b = target.getBlock(id);
        if (!b) return;
        if (b->opcode == "procedures_prototype") return;
        if (isDependentMenuOpcode(b->opcode)) return;
        count++;
        for (const auto& [name, input] : b->inputs) {
            if (name == "SUBSTACK" || name == "SUBSTACK2") {
                if (!input.blockId.empty()) rec(input.blockId);
            }
        }
        if (!b->next.empty()) rec(b->next);
    };
    rec(startId);
    return count;
}

void addSmellIssue(std::vector<Issue>& out,
                   const std::string& finderName,
                   IssueSeverity severity,
                   const Target& target,
                   const std::string& scriptId,
                   const std::string& blockId,
                   const std::string& hint) {
    Issue issue;
    issue.finderName = finderName;
    issue.type = IssueType::Smell;
    issue.severity = severity;
    issue.actorName = target.name;
    issue.scriptId = scriptId;
    issue.blockId = blockId;
    issue.hint = hint;
    out.push_back(std::move(issue));
}

class SmellFinderBase : public IssueFinder {
public:
    SmellFinderBase(std::string finderName, IssueSeverity severity)
        : finderName_(std::move(finderName)), severity_(severity) {}

    std::string name() const override { return finderName_; }
    IssueType issueType() const override { return IssueType::Smell; }
    IssueSeverity defaultSeverity() const override { return severity_; }

protected:
    void add(std::vector<Issue>& out, IssueSeverity severity,
             const Target& target, const std::string& scriptId,
             const std::string& blockId, const std::string& hint) const {
        addSmellIssue(out, finderName_, severity, target, scriptId, blockId, hint);
    }

    std::string finderName_;
    IssueSeverity severity_;
};

// ---------------------------------------------------------------------------
// 1. EmptyControlBody
// ---------------------------------------------------------------------------

class EmptyControlBodyFinder final : public SmellFinderBase {
public:
    EmptyControlBodyFinder()
        : SmellFinderBase("empty_control_body", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;

                const bool isProcedure = (root->opcode == "procedures_definition");
                const bool isEvent = isEventScriptRoot(root->opcode);
                const bool isLoose = !isProcedure && !isEvent;
                if (isLoose && ignoreLooseBlocks) continue;

                const std::string startId = isLoose ? root->id : root->next;
                if (startId.empty()) continue;

                walkStatements(target, startId, [&](const Block& block) {
                    const auto checkSubstack = [&](const char* inputName) {
                        const Input* input = getInput(block, inputName);
                        const std::string childId = input ? input->blockId : std::string();
                        if (isStmtListEmpty(target, childId)) {
                            add(out, IssueSeverity::Low, target, root->id,
                                block.id, "empty_control_body");
                        }
                    };

                    if (block.opcode == "control_if") {
                        checkSubstack("SUBSTACK");
                    } else if (block.opcode == "control_if_else") {
                        checkSubstack("SUBSTACK");
                        checkSubstack("SUBSTACK2");
                    } else if (block.opcode == "control_repeat" ||
                               block.opcode == "control_repeat_until" ||
                               block.opcode == "control_forever") {
                        checkSubstack("SUBSTACK");
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 2. EmptyCustomBlock
// ---------------------------------------------------------------------------

class EmptyCustomBlockFinder final : public SmellFinderBase {
public:
    EmptyCustomBlockFinder()
        : SmellFinderBase("empty_custom_block", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root || root->opcode != "procedures_definition") continue;
                if (isStmtListEmpty(target, root->next)) {
                    add(out, IssueSeverity::Low, target, root->id, root->id,
                        "empty_custom_block");
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 3. EmptyParameter
// ---------------------------------------------------------------------------

std::string specialParameterHint(const std::string& blockOpcode,
                                 const std::string& inputName) {
    if (blockOpcode == "motion_pointindirection" && inputName == "DIRECTION") {
        return "empty_parameter_direction";
    }
    if (blockOpcode == "pen_setPenColorToColor" && inputName == "COLOR") {
        return "empty_parameter_color";
    }
    if (blockOpcode == "sensing_touchingcolor" && inputName == "COLOR") {
        return "empty_parameter_color";
    }
    if (blockOpcode == "sensing_coloristouchingcolor" &&
        (inputName == "COLOR" || inputName == "COLOR2")) {
        return "empty_parameter_color";
    }
    if (blockOpcode == "motion_goto" && inputName == "TO") {
        return "empty_parameter_position";
    }
    if (blockOpcode == "motion_glideto" &&
        (inputName == "SECS" || inputName == "TO")) {
        return "empty_parameter_position";
    }
    if (blockOpcode == "motion_gotoxy" &&
        (inputName == "X" || inputName == "Y")) {
        return "empty_parameter_position";
    }
    if (blockOpcode == "motion_setx" && inputName == "X") {
        return "empty_parameter_position";
    }
    if (blockOpcode == "motion_sety" && inputName == "Y") {
        return "empty_parameter_position";
    }
    if (blockOpcode == "motion_glidesecstoxy" &&
        (inputName == "SECS" || inputName == "X" || inputName == "Y")) {
        return "empty_parameter_position";
    }
    return "";
}

bool isSayLikeBlock(const std::string& opcode) {
    return opcode == "looks_say" ||
           opcode == "looks_sayforsecs" ||
           opcode == "looks_think" ||
           opcode == "looks_thinkforsecs" ||
           opcode == "sensing_askandwait";
}

bool isBoolExprInput(const std::string& blockOpcode,
                     const std::string& inputName) {
    if (blockOpcode == "control_if" ||
        blockOpcode == "control_if_else" ||
        blockOpcode == "control_repeat_until" ||
        blockOpcode == "control_while" ||
        blockOpcode == "control_wait_until") {
        return inputName == "CONDITION";
    }
    if (blockOpcode == "operator_and" || blockOpcode == "operator_or") {
        return inputName == "OPERAND1" || inputName == "OPERAND2";
    }
    if (blockOpcode == "operator_not") {
        return inputName == "OPERAND";
    }
    return false;
}

bool shallowEmptyParameter(const Target& target, const Block& parent,
                           const Input& input) {
    if (input.isLiteral) {
        return input.literalValue.empty();
    }
    if (!input.blockId.empty()) {
        const Block* referenced = target.getBlock(input.blockId);
        if (!referenced) return true;
        if (isDependentMenuOpcode(referenced->opcode)) {
            if (referenced->opcode == "motion_goto_menu" ||
                referenced->opcode == "motion_glideto_menu") {
                auto it = referenced->fields.find("TO");
                if (it != referenced->fields.end()) {
                    return it->second.value.empty();
                }
            }
            return false;
        }
        if (!isRecognizedExpressionOpcode(referenced->opcode)) return true;
        if (referenced->opcode == "data_variable" ||
            referenced->opcode == "data_listcontents") {
            auto it = referenced->fields.find("VARIABLE");
            if (it == referenced->fields.end()) {
                it = referenced->fields.find("LIST");
            }
            if (it != referenced->fields.end()) return it->second.value.empty();
        }
        (void)parent;
        return false;
    }
    // Input entry exists with neither a literal value nor a block reference.
    return true;
}

class EmptyParameterFinder final : public SmellFinderBase {
public:
    EmptyParameterFinder()
        : SmellFinderBase("empty_parameter", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;

                const bool isProcedure = (root->opcode == "procedures_definition");
                const bool isEvent = isEventScriptRoot(root->opcode);
                const bool isLoose = !isProcedure && !isEvent;
                if (isLoose && ignoreLooseBlocks) continue;

                walkScript(target, root->id, [&](const Block& block) {
                    if (isDependentMenuOpcode(block.opcode)) return;
                    if (block.opcode == "procedures_prototype") return;

                    for (const auto& [inputName, input] : block.inputs) {
                        if (inputName == "SUBSTACK" ||
                            inputName == "SUBSTACK2" ||
                            inputName == "custom_block") {
                            continue;
                        }

                        const std::string special =
                            specialParameterHint(block.opcode, inputName);
                        const bool shallow =
                            shallowEmptyParameter(target, block, input);

                        if (!special.empty() && shallow) {
                            add(out, IssueSeverity::High, target, root->id,
                                block.id, special);
                            continue;
                        }

                        if (input.isLiteral) {
                            if (input.literalValue.empty()) {
                                if (isSayLikeBlock(block.opcode) &&
                                    (inputName == "MESSAGE" ||
                                     inputName == "QUESTION")) {
                                    continue;
                                }
                                add(out, IssueSeverity::High, target, root->id,
                                    block.id, "empty_parameter");
                            }
                            continue;
                        }

                        if (!input.blockId.empty()) {
                            const Block* referenced =
                                target.getBlock(input.blockId);
                            if (!referenced) {
                                add(out, IssueSeverity::High, target, root->id,
                                    block.id, "empty_parameter");
                            } else if (isDependentMenuOpcode(referenced->opcode)) {
                                // Menu values are handled by the typed block
                                // parsers rather than as string expressions.
                            } else if (!isRecognizedExpressionOpcode(referenced->opcode)) {
                                add(out, IssueSeverity::High, target, root->id,
                                    referenced->id, "empty_parameter");
                            }
                            continue;
                        }

                        // Present input with no literal or block value. Boolean
                        // conditions become UnspecifiedBoolExpr in LitterBox,
                        // which EmptyParameter does not report.
                        if (isBoolExprInput(block.opcode, inputName)) continue;
                        if (isSayLikeBlock(block.opcode) &&
                            (inputName == "MESSAGE" ||
                             inputName == "QUESTION")) {
                            continue;
                        }
                        add(out, IssueSeverity::High, target, root->id,
                            block.id, "empty_parameter");
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 4. EmptyProject
// ---------------------------------------------------------------------------

class EmptyProjectFinder final : public SmellFinderBase {
public:
    EmptyProjectFinder()
        : SmellFinderBase("empty_project", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        bool hasAny = false;
        for (const auto& target : program.targets) {
            if (!target.procedures.empty()) {
                hasAny = true;
                break;
            }
            for (const auto& id : target.scripts) {
                const Block* b = target.getBlock(id);
                if (!b) continue;
                if (isDependentMenuOpcode(b->opcode)) continue;
                hasAny = true;
                break;
            }
            if (hasAny) break;
        }

        if (!hasAny) {
            Issue issue;
            issue.finderName = finderName_;
            issue.type = IssueType::Smell;
            issue.severity = IssueSeverity::High;
            issue.actorName = program.targets.empty()
                                  ? std::string()
                                  : program.targets.front().name;
            issue.hint = "empty_project";
            out.push_back(std::move(issue));
        }
    }
};

// ---------------------------------------------------------------------------
// 5. EmptyScript
// ---------------------------------------------------------------------------

class EmptyScriptFinder final : public SmellFinderBase {
public:
    EmptyScriptFinder()
        : SmellFinderBase("empty_script", IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;
                if (!isSpecificEmptyScriptEvent(root->opcode)) continue;
                if (isStmtListEmpty(target, root->next)) {
                    add(out, IssueSeverity::Low, target, root->id, root->id,
                        "empty_script");
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 6. EmptySprite
// ---------------------------------------------------------------------------

class EmptySpriteFinder final : public SmellFinderBase {
public:
    EmptySpriteFinder()
        : SmellFinderBase("empty_sprite", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            if (target.isStage) continue;
            bool hasScript = false;
            for (const auto& id : target.scripts) {
                const Block* b = target.getBlock(id);
                if (b && !isDependentMenuOpcode(b->opcode)) {
                    hasScript = true;
                    break;
                }
            }
            if (!hasScript && target.procedures.empty()) {
                add(out, IssueSeverity::High, target, "", "", "empty_sprite");
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 7. InappropriateIntimacy
// ---------------------------------------------------------------------------

class InappropriateIntimacyFinder final : public SmellFinderBase {
public:
    InappropriateIntimacyFinder()
        : SmellFinderBase("inappropriate_intimacy", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            std::unordered_set<std::string> localVariables;
            for (const auto& [id, var] : target.variables) {
                (void)id;
                localVariables.insert(var.name);
            }

            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;
                if (root->opcode == "procedures_definition") continue;

                int ownAccesses = 0;
                std::map<std::string, int> otherSpriteAccesses;

                walkScript(target, root->id, [&](const Block& block) {
                    const std::string& op = block.opcode;

                    if (op == "looks_backdropnumbername" ||
                        op == "looks_costumenumbername" ||
                        op == "looks_size" ||
                        op == "motion_direction" ||
                        op == "motion_xposition" ||
                        op == "motion_yposition") {
                        ownAccesses++;
                    }

                    if (op == "sensing_of") {
                        const Input* object = getInput(block, "OBJECT");
                        if (object) {
                            std::optional<std::string> spriteName;
                            bool fromMenu = false;
                            if (object->isLiteral) {
                                if (object->literalType == 9 ||
                                    object->literalType == 10 ||
                                    object->literalType == 11) {
                                    spriteName = object->literalValue;
                                }
                            } else if (!object->blockId.empty()) {
                                const Block* referenced =
                                    target.getBlock(object->blockId);
                                if (referenced &&
                                    referenced->opcode == "sensing_of_object_menu") {
                                    if (object->shadowType == 1 || object->shadowType == 3) {
                                        auto it = referenced->fields.find("OBJECT");
                                        if (it != referenced->fields.end()) {
                                            spriteName = it->second.value;
                                            fromMenu = true;
                                        }
                                    } else if (object->shadowType == 2) {
                                        // Non-shadow reference to a menu block is
                                        // not an AttributeOf target in LitterBox.
                                    }
                                }
                            }
                            if (spriteName) {
                                otherSpriteAccesses[*spriteName]++;
                                if (fromMenu &&
                                    localVariables.count(*spriteName) > 0) {
                                    ownAccesses++;
                                }
                            }
                        }
                    }

                    for (const auto& [name, input] : block.inputs) {
                        if (!input.isLiteral) continue;
                        if (name == "SUBSTACK" || name == "SUBSTACK2") continue;
                        if ((input.literalType == 12 ||
                             input.literalType == 13) &&
                            localVariables.count(input.literalValue) > 0) {
                            ownAccesses++;
                        }
                    }

                    auto varField = block.fields.find("VARIABLE");
                    if (varField != block.fields.end() &&
                        localVariables.count(varField->second.value) > 0) {
                        ownAccesses++;
                    }
                    auto listField = block.fields.find("LIST");
                    if (listField != block.fields.end() &&
                        localVariables.count(listField->second.value) > 0) {
                        ownAccesses++;
                    }
                });

                for (const auto& [spriteName, count] : otherSpriteAccesses) {
                    if (count - ownAccesses >= 2) {
                        add(out, IssueSeverity::Medium, target, root->id,
                            root->id, "inappropriate_intimacy");
                        break;
                    }
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 8. LongScript
// ---------------------------------------------------------------------------

class LongScriptFinder final : public SmellFinderBase {
public:
    LongScriptFinder()
        : SmellFinderBase("long_script", IssueSeverity::High) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        constexpr int kMaxLength = 12;
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;

                if (root->opcode == "procedures_definition") {
                    const int count = 1 + countStatements(target, root->next);
                    if (count > kMaxLength) {
                        add(out, IssueSeverity::Low, target, root->id, root->id,
                            "long_script");
                    }
                    continue;
                }

                if (isEventScriptRoot(root->opcode)) {
                    const int count = 1 + countStatements(target, root->next);
                    if (count > kMaxLength) {
                        add(out, IssueSeverity::High, target, root->id, root->id,
                            "long_script");
                    }
                } else {
                    if (ignoreLooseBlocks) continue;
                    const int count = countStatements(target, root->id);
                    if (count > kMaxLength) {
                        add(out, IssueSeverity::High, target, root->id, root->id,
                            "long_script");
                    }
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 9. MessageNaming
// ---------------------------------------------------------------------------

std::string asciiLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool isAsciiWhitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' ||
           c == '\r' || c == '\f' || c == '\v';
}

std::string trimMessageName(const std::string& name) {
    size_t begin = 0;
    size_t end = name.size();
    while (begin < end &&
           static_cast<unsigned char>(name[begin]) <= 0x20) {
        begin++;
    }
    while (end > begin &&
           static_cast<unsigned char>(name[end - 1]) <= 0x20) {
        end--;
    }
    std::string s = name.substr(begin, end - begin);
    while (!s.empty()) {
        const unsigned char c = static_cast<unsigned char>(s.back());
        if ((c >= '0' && c <= '9') || isAsciiWhitespace(static_cast<char>(c))) {
            s.pop_back();
        } else {
            break;
        }
    }
    return s;
}

const std::unordered_set<std::string>& defaultMessageNames() {
    static const std::unordered_set<std::string> defaults = [] {
        static const char* const raw[] = {
            "메시지1", "bericht1", "berjocht1", "besked1", "boodskap1",
            "dæmiUmNafnÁSkilaboðum", "haber1", "ismarıc 1", "karere1",
            "ki hāŋa1", "meddelande1", "melding1", "mensache1",
            "mensagem 1", "Mensagem 1", "mensahe1", "mensaje1", "mensaxe1",
            "mesaĝo1", "mesaj1", "message1", "messaggio1", "messatge1",
            "mezua1", "missatge1", "molaetsa 1", "molaetša1", "Nachricht1",
            "neges1", "pesan1", "peyam1", "poruka1", "qillqa1", "saƙon1",
            "sporočilo1", "správa1", "teachdaireachd1", "teachtaireacht1",
            "teade1", "tin nhắn 1", "ujumbe1", "umyalezo1",
            "umyalezo wokuqala", "üzenet1", "viesti1", "wiadomość1",
            "xabar1", "ziņa1", "žinutė1", "zpráva1", "μήνυμα1",
            "ацҳамҭа1", "мэссэж1", "паведамленне1", "повідомлення1",
            "порука1", "сообщение1", "съобщение1", "хабарлама1",
            "შეტყობინება1", "հաղորդագրություն1", "מסר 1", "الرسالة 1",
            "پیام 1", "نامەی1", "መልእክት1", "বার্তা1", "ସନ୍ଦେଶ 1 ",
            "ข้อความ1", "សារ 1", "メッセージ1", "消息1"
        };
        std::unordered_set<std::string> result;
        for (const char* name : raw) {
            std::string s = asciiLower(name);
            s.erase(std::remove_if(s.begin(), s.end(), [](char c) {
                        return c >= '0' && c <= '9';
                    }),
                    s.end());
            result.insert(std::move(s));
        }
        return result;
    }();
    return defaults;
}

class MessageNamingFinder final : public SmellFinderBase {
public:
    MessageNamingFinder()
        : SmellFinderBase("message_naming", IssueSeverity::Low) {}

    bool badName(const std::string& name,
                 const std::vector<std::string>& visitedNames) const {
        const std::string trimmed = trimMessageName(name);
        if (defaultMessageNames().count(asciiLower(trimmed)) > 0) {
            return true;
        }
        for (const auto& visited : visitedNames) {
            if (name != visited && trimmed == trimMessageName(visited)) {
                return true;
            }
        }
        return false;
    }

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        std::vector<std::string> visitedNames;
        std::unordered_set<std::string> seenNames;
        for (const auto& target : program.targets) {
            for (const auto& [id, name] : target.broadcasts) {
                (void)id;
                if (seenNames.insert(name).second) {
                    visitedNames.push_back(name);
                }
            }
        }

        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;

                const bool isProcedure = (root->opcode == "procedures_definition");
                const bool isEvent = isEventScriptRoot(root->opcode);
                const bool isLoose = !isProcedure && !isEvent;
                if (isLoose && ignoreLooseBlocks) continue;

                walkScript(target, root->id, [&](const Block& block) {
                    if (block.opcode == "event_broadcast" ||
                        block.opcode == "event_broadcastandwait") {
                        const Input* input = getInput(block, "BROADCAST_INPUT");
                        if (!input || !input->isLiteral) return;
                        if (input->literalType != 11 &&
                            input->literalType != 10 &&
                            input->literalType != 9) {
                            return;
                        }
                        if (badName(input->literalValue, visitedNames)) {
                            add(out, IssueSeverity::Low, target, root->id,
                                block.id, "message_naming");
                        }
                    } else if (block.opcode == "event_whenbroadcastreceived") {
                        auto it = block.fields.find("BROADCAST_OPTION");
                        if (it == block.fields.end()) return;
                        if (badName(it->second.value, visitedNames)) {
                            add(out, IssueSeverity::Low, target, root->id,
                                block.id, "message_naming");
                        }
                    }
                });
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 10. MiddleMan
// ---------------------------------------------------------------------------

std::string normalizeProcCode(std::string code) {
    size_t pos = 0;
    while ((pos = code.find("%n", pos)) != std::string::npos) {
        code.replace(pos, 2, "%s");
        pos += 2;
    }
    return code;
}

std::string procedureCodeForDefinition(const Target& target, const Block& def) {
    if (const ProcedureInfo* info = target.findProcedureByDefBlock(def.id)) {
        return info->proccode;
    }
    const Block* prototype = getInputBlock(target, def, "custom_block");
    if (prototype && prototype->hasMutation) {
        return prototype->mutation.proccode;
    }
    return "";
}

class MiddleManFinder final : public SmellFinderBase {
public:
    MiddleManFinder()
        : SmellFinderBase("middle_man", IssueSeverity::Medium) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool /*ignoreLooseBlocks*/) const override {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;

                if (root->opcode == "event_whenbroadcastreceived") {
                    const std::string bodyId = root->next;
                    if (!bodyId.empty()) {
                        const Block* body = target.getBlock(bodyId);
                        if (body && body->next.empty() &&
                            (body->opcode == "event_broadcast" ||
                             body->opcode == "event_broadcastandwait")) {
                            add(out, IssueSeverity::Medium, target, root->id,
                                root->id, "middle_man_broadcast");
                        }
                    }
                } else if (root->opcode == "procedures_definition") {
                    const std::string bodyId = root->next;
                    if (bodyId.empty()) continue;
                    const Block* body = target.getBlock(bodyId);
                    if (!body || !body->next.empty()) continue;
                    if (body->opcode != "procedures_call") continue;

                    const std::string callCode =
                        normalizeProcCode(body->hasMutation
                                              ? body->mutation.proccode
                                              : std::string());
                    const std::string defCode =
                        normalizeProcCode(procedureCodeForDefinition(target, *root));
                    if (callCode != defCode) {
                        add(out, IssueSeverity::Medium, target, root->id,
                            root->id, "middle_man_procedure");
                    }
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// 11. MultiAttributeModification
// ---------------------------------------------------------------------------

enum class PrevKind {
    None,
    Var,
    X,
    Y,
    Size,
    Volume,
    GraphicEffect,
    SoundEffect,
    DragMode,
    RotationStyle,
    Visibility,
    Costume,
    Layer,
    SayThink,
    Rotation,
    PenSize,
    PenColor,
    PenColorParam
};

struct PrevModification {
    PrevKind kind = PrevKind::None;
    std::string blockId;
    std::string param;
};

std::string lowerAsciiCopy(const std::string& s) {
    return asciiLower(s);
}

std::string canonicalGraphicEffect(const std::string& effect) {
    return lowerAsciiCopy(effect);
}

std::string canonicalSoundEffect(const std::string& effect) {
    const std::string lower = lowerAsciiCopy(effect);
    if (startsWith(lower, "pan")) return "pan";
    if (startsWith(lower, "pitch")) return "pitch";
    return lower;
}

std::string penColorParamDescriptor(const Target& target, const Block& block) {
    const Input* input = getInput(block, "COLOR_PARAM");
    if (!input) return std::string();
    if (!input->blockId.empty()) {
        const Block* menu = target.getBlock(input->blockId);
        if (menu && menu->opcode == "pen_menu_colorParam") {
            auto it = menu->fields.find("colorParam");
            if (it == menu->fields.end()) {
                it = menu->fields.find("COLOR_PARAM");
            }
            if (it != menu->fields.end()) {
                return "fixed:" + lowerAsciiCopy(it->second.value);
            }
        }
    }
    if (input->isLiteral) {
        return "expr:" + input->literalValue;
    }
    if (!input->blockId.empty()) {
        return "block:" + input->blockId;
    }
    return "empty";
}

std::string variableNameOf(const Block& block) {
    auto it = block.fields.find("VARIABLE");
    return it == block.fields.end() ? std::string() : it->second.value;
}

class MultiAttributeModificationFinder final : public SmellFinderBase {
public:
    MultiAttributeModificationFinder()
        : SmellFinderBase("multiple_attribute_modifications",
                          IssueSeverity::Low) {}

    void check(const Program& program, std::vector<Issue>& out,
               bool ignoreLooseBlocks) const override {
        for (const auto& target : program.targets) {
            for (const auto& rootId : target.scripts) {
                const Block* root = rootBlock(target, rootId);
                if (!root) continue;
                if (isDependentMenuOpcode(root->opcode)) continue;

                const bool isProcedure = (root->opcode == "procedures_definition");
                const bool isEvent = isEventScriptRoot(root->opcode);
                const bool isLoose = !isProcedure && !isEvent;
                if (isLoose && ignoreLooseBlocks) continue;

                const std::string startId = isLoose ? root->id : root->next;
                if (startId.empty()) continue;

                std::string prevIdent;
                bool hasPrevIdent = false;
                PrevModification prev;

                const std::string scriptId = root->id;

                std::string currentId = startId;
                std::unordered_set<std::string> visited;
                while (!currentId.empty() && visited.insert(currentId).second) {
                    const Block* b = target.getBlock(currentId);
                    if (!b) break;
                    const Block& block = *b;
                    const std::string& op = block.opcode;

                    const auto emitCustom = [&]() {
                        add(out, IssueSeverity::Low, target, scriptId, block.id,
                            "multiple_attribute_modifications_custom");
                    };
                    const auto emitDefault = [&]() {
                        add(out, IssueSeverity::Low, target, scriptId, block.id,
                            "multiple_attribute_modifications");
                    };
                    const auto emitSayThink = [&]() {
                        add(out, IssueSeverity::Low, target, scriptId, block.id,
                            "multiple_attribute_modifications_saythink");
                    };

                    auto setPrevNode = [&](PrevKind kind, std::string param = {}) {
                        prev.kind = kind;
                        prev.blockId = block.id;
                        prev.param = std::move(param);
                    };

                    if (op == "data_setvariableto" || op == "data_changevariableby") {
                        const std::string ident = variableNameOf(block);
                        if (hasPrevIdent && prevIdent == ident) {
                            emitCustom();
                        }
                        prevIdent = ident;
                        hasPrevIdent = true;
                        setPrevNode(PrevKind::Var, ident);
                    } else if (op == "motion_changeyby" || op == "motion_sety") {
                        if (prev.kind == PrevKind::Y) emitCustom();
                        setPrevNode(PrevKind::Y);
                    } else if (op == "motion_changexby" || op == "motion_setx") {
                        if (prev.kind == PrevKind::X) emitCustom();
                        setPrevNode(PrevKind::X);
                    } else if (op == "looks_changesizeby" || op == "looks_setsizeto") {
                        if (prev.kind == PrevKind::Size) emitCustom();
                        setPrevNode(PrevKind::Size);
                    } else if (op == "sound_changevolumeby" || op == "sound_setvolumeto") {
                        if (prev.kind == PrevKind::Volume) emitCustom();
                        setPrevNode(PrevKind::Volume);
                    } else if (op == "looks_changeeffectby" || op == "looks_seteffectto") {
                        const std::string effect =
                            canonicalGraphicEffect(getFieldValue(block, "EFFECT"));
                        if (prev.kind == PrevKind::GraphicEffect &&
                            prev.param == effect) {
                            emitCustom();
                        }
                        setPrevNode(PrevKind::GraphicEffect, effect);
                    } else if (op == "sound_changeeffectby" || op == "sound_seteffectto") {
                        const std::string effect =
                            canonicalSoundEffect(getFieldValue(block, "EFFECT"));
                        if (prev.kind == PrevKind::SoundEffect &&
                            prev.param == effect) {
                            emitCustom();
                        }
                        setPrevNode(PrevKind::SoundEffect, effect);
                    } else if (op == "sensing_setdragmode") {
                        if (prev.kind == PrevKind::DragMode) emitDefault();
                        setPrevNode(PrevKind::DragMode);
                    } else if (op == "motion_setrotationstyle") {
                        if (prev.kind == PrevKind::RotationStyle) emitDefault();
                        setPrevNode(PrevKind::RotationStyle);
                    } else if (op == "looks_hide" || op == "looks_show") {
                        if (prev.kind == PrevKind::Visibility) emitCustom();
                        setPrevNode(PrevKind::Visibility);
                    } else if (op == "looks_switchcostumeto" || op == "looks_nextcostume") {
                        if (prev.kind == PrevKind::Costume) emitCustom();
                        setPrevNode(PrevKind::Costume);
                    } else if (op == "looks_gotofrontback" ||
                               op == "looks_goforwardbackwardlayers") {
                        if (prev.kind == PrevKind::Layer) emitCustom();
                        setPrevNode(PrevKind::Layer);
                    } else if (op == "looks_say" || op == "looks_think") {
                        if (prev.kind == PrevKind::SayThink) emitSayThink();
                        setPrevNode(PrevKind::SayThink);
                    } else if (op == "motion_pointindirection" ||
                               op == "motion_turnleft" ||
                               op == "motion_turnright") {
                        if (prev.kind == PrevKind::Rotation) emitCustom();
                        setPrevNode(PrevKind::Rotation);
                    } else if (op == "pen_setPenSizeTo" || op == "pen_changePenSizeBy") {
                        if (prev.kind == PrevKind::PenSize) emitDefault();
                        setPrevNode(PrevKind::PenSize);
                    } else if (op == "pen_setPenColorToColor") {
                        if (prev.kind == PrevKind::PenColor) emitDefault();
                        setPrevNode(PrevKind::PenColor);
                    } else if (op == "pen_changePenColorParamBy" ||
                               op == "pen_setPenColorParamTo") {
                        const std::string param =
                            penColorParamDescriptor(target, block);
                        if (prev.kind == PrevKind::PenColorParam &&
                            prev.param == param) {
                            emitDefault();
                        }
                        setPrevNode(PrevKind::PenColorParam, param);
                    } else {
                        // Any other statement resets the adjacency state and,
                        // as in LitterBox, is not traversed for nested
                        // statements.
                        hasPrevIdent = false;
                        prevIdent.clear();
                        prev = PrevModification{};
                    }

                    currentId = block.next;
                }
            }
        }
    }
};

} // namespace

void registerSmellsPart2(FinderList& out) {
    out.push_back(std::make_unique<EmptyControlBodyFinder>());
    out.push_back(std::make_unique<EmptyCustomBlockFinder>());
    out.push_back(std::make_unique<EmptyParameterFinder>());
    out.push_back(std::make_unique<EmptyProjectFinder>());
    out.push_back(std::make_unique<EmptyScriptFinder>());
    out.push_back(std::make_unique<EmptySpriteFinder>());
    out.push_back(std::make_unique<InappropriateIntimacyFinder>());
    out.push_back(std::make_unique<LongScriptFinder>());
    out.push_back(std::make_unique<MessageNamingFinder>());
    out.push_back(std::make_unique<MiddleManFinder>());
    out.push_back(std::make_unique<MultiAttributeModificationFinder>());
}

} // namespace xyo::lint
